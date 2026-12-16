#include "MMOnline.h"
#include "EnemyStateTable.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <vector>

#include <libultraship/bridge/consolevariablebridge.h>
#include <spdlog/spdlog.h>

extern "C" {
#include "z64.h"
extern PlayState* gPlayState;
void MMOnline_StartSongOfDoubleTimePrompt(PlayState* play);
void MMOnline_StartInvertedSongOfTimePrompt(PlayState* play);
s32 Player_TryCsAction(PlayState* play, Player* player, PlayerCsAction csAction);
bool MMOnline_IsPuppetActor(Actor* actor);
#include "overlays/actors/ovl_En_Elf/z_en_elf.h"
#include "overlays/actors/ovl_En_M_Thunder/z_en_m_thunder.h"
}

namespace {
// A player has one spin attack, or a few sword beams in the air.
constexpr size_t MAX_THUNDER = 4;

// The scene flags that the save editor shows, in one fixed order. Both sides
// of the flag sync use this order.
constexpr int SCENE_FLAG_WORDS = 11;

void SceneFlagWords(const ActorContextSceneFlags& flags, u32 out[SCENE_FLAG_WORDS]) {
    out[0] = flags.switches[0];
    out[1] = flags.switches[1];
    out[2] = flags.switches[2];
    out[3] = flags.switches[3];
    out[4] = flags.chest;
    out[5] = flags.clearedRoom;
    out[6] = flags.clearedRoomTemp;
    out[7] = flags.collectible[0];
    out[8] = flags.collectible[1];
    out[9] = flags.collectible[2];
    out[10] = flags.collectible[3];
}

void SetSceneFlagWords(ActorContextSceneFlags& flags, const u32 words[SCENE_FLAG_WORDS]) {
    flags.switches[0] = words[0];
    flags.switches[1] = words[1];
    flags.switches[2] = words[2];
    flags.switches[3] = words[3];
    flags.chest = words[4];
    flags.clearedRoom = words[5];
    flags.clearedRoomTemp = words[6];
    flags.collectible[0] = words[7];
    flags.collectible[1] = words[8];
    flags.collectible[2] = words[9];
    flags.collectible[3] = words[10];
}

// A flag word from a packet. A broken value counts as zero, so one bad packet
// cannot change a flag.
u32 WordOf(const nlohmann::json& value) {
    if (!value.is_number_integer()) {
        return 0;
    }
    s64 number = value.get<s64>();
    return number > 0 ? (u32)number : 0;
}

// A whole number field. A wrong type counts as the fallback.
int IntOf(const nlohmann::json& value, int fallback) {
    return value.is_number_integer() ? (int)value.get<s64>() : fallback;
}

// True when the packet comes from the scene and the room that this machine
// shows. Enemies live in one room, so a packet from another room must not move
// an enemy here.
bool SameRoom(const nlohmann::json& payload) {
    if (gPlayState == nullptr) {
        return false;
    }

    if (IntOf(payload.contains("sceneNum") ? payload["sceneNum"] : nlohmann::json(), -1) !=
        (int)gPlayState->sceneId) {
        return false;
    }

    return IntOf(payload.contains("roomNum") ? payload["roomNum"] : nlohmann::json(), -1) ==
           (int)gPlayState->roomCtx.curRoom.num;
}

// A position from a packet as [x, y, z].
bool JsonVec3(const nlohmann::json& payload, const char* key, Vec3f& out) {
    if (!payload.contains(key) || !payload[key].is_array() || payload[key].size() < 3) {
        return false;
    }

    const auto& list = payload[key];
    if (!list[0].is_number() || !list[1].is_number() || !list[2].is_number()) {
        return false;
    }

    out.x = list[0].get<f32>();
    out.y = list[1].get<f32>();
    out.z = list[2].get<f32>();

    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

nlohmann::json Vec3fToJson(const Vec3f& v) {
    return nlohmann::json::array({ v.x, v.y, v.z });
}

nlohmann::json Vec3sToJson(const Vec3s& v) {
    return nlohmann::json::array({ v.x, v.y, v.z });
}

Vec3f JsonToVec3f(const nlohmann::json& j, const Vec3f& fallback) {
    if (!j.is_array() || j.size() < 3) {
        return fallback;
    }

    return Vec3f{ j[0].get<f32>(), j[1].get<f32>(), j[2].get<f32>() };
}

Vec3s JsonToVec3s(const nlohmann::json& j, const Vec3s& fallback) {
    if (!j.is_array() || j.size() < 3) {
        return fallback;
    }

    return Vec3s{ (s16)j[0].get<s32>(), (s16)j[1].get<s32>(), (s16)j[2].get<s32>() };
}

const char* CVarName() {
    return CVarGetString(MMOnlineCVar::Name, "Link");
}

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// A server clock older than this is not trusted.
constexpr int64_t SERVER_TIME_MAX_AGE_MS = 2000;

// An NPC list older than this is not used. A stopped client must not hold the
// NPCs in place.
constexpr int64_t NPC_DATA_MAX_AGE_MS = 1000;

// Bookkeeping for the NPC sync log. It is file state, so ApplyRemoteNpcs has
// no static local variables.
struct NpcSyncState {
    uint32_t lastAuthority = 0;
    int64_t lastLogMs = 0;
};
NpcSyncState sNpcSync;

// Bookkeeping for the enemy sync log.
struct EnemySyncState {
    uint32_t lastMaster = 0;
    int64_t lastLogMs = 0;
};
EnemySyncState sEnemySync;

// The actors that this machine does not update (MMOnlineFrozenActors), and until
// when that holds, for the enemies and for the NPCs.
u8 sOwnFrozenActors = 0;
int64_t sFrozenUntilMs[2] = {};

// The enemy sync moves home.pos, because many enemy updates rebuild world.pos
// from home.pos every frame. The sort must keep using the home position from
// scene load, or the variant numbers would change and no longer match the
// authority.
struct EnemyHome {
    s16 id = 0;
    s16 params = 0;
    Vec3f pos = Vec3f{ 0.0f, 0.0f, 0.0f };
};
std::map<Actor*, EnemyHome> sEnemyHome;

// True while this machine kills an enemy because of a death packet. The kill
// must not go back to the other clients.
bool sApplyingRemoteDeath = false;

// Lowest health that this machine has seen or reported for each local enemy.
// The value only goes down. A follower compares its local health with this
// value to see a local hit, and reports that hit to the room master.
std::map<Actor*, u8> sEnemySyncedHealth;

// Enemies whose spawn this machine already sent, with the time of the last
// send. The room master repeats a spawn while a listener is near, because the
// server drops a spawn for a client that is not ready and the sender gets no
// answer. A pointer must leave the map with its actor, because a new actor can
// get the same address.
std::map<Actor*, int64_t> sSpawnSentMs;

// A local actor that follows the authority client. The state is a copy, so it
// stays valid when the next packet replaces the list.
struct FollowedEnemy {
    s16 id = 0;
    MMOnlineEnemyState state;
    bool updated = false;
    bool posed = false; // the pose was set in this frame
    // A player carries it, so it does not follow the room master.
    bool carried = false;
    bool wasHit = false;
};
std::map<Actor*, FollowedEnemy> sFollowedEnemies;
std::map<Actor*, FollowedEnemy> sFollowedNpcs;
// Actors of the last frame whose update did not run, for example because they
// are out of view. They still have to move.
std::set<Actor*> sUpdatedActors;

// Enemies that this machine has just hit, with the time when the local reaction
// ends. Until then the local copy wins. The state of the room master does not
// know about the hit yet, and it would cancel the reaction.
std::map<Actor*, int64_t> sLocalHitUntilMs;
constexpr int64_t LOCAL_HIT_MS = 500;
// Enemies that this machine killed. They finish their own death, with the
// animation and the item, when the death packet comes back.
std::set<Actor*> sLocalKills;

// The other players that the actors of this machine can notice. Made again every
// frame. The puppet is null when it is not shown.
struct RemoteTarget {
    uint32_t clientId = 0;
    Vec3f pos{};
    bool sameRoom = false;
    // In a menu, a cutscene or a conversation. Enemies leave the player alone.
    bool frozen = false;
    Actor* puppet = nullptr;
};
std::vector<RemoteTarget> sRemoteTargets;
// True when this machine runs the enemy AI and other players are in the room.
bool sRunsEnemiesForOthers = false;
// The remote player that each enemy is after. Enemies after the local player are
// not in the map.
std::map<Actor*, uint32_t> sEnemyTargets;
// The puppet that the next actor update sees as the player, or null.
Actor* sUpdateTarget = nullptr;
Actor* sSavedPlayer = nullptr;

constexpr f32 ENEMY_SYNC_DIST_SQ = 4000.0f * 4000.0f;
constexpr f32 NPC_SYNC_DIST_SQ = 2000.0f * 2000.0f;

f32 DistSqXZ(const Vec3f& a, const Vec3f& b) {
    return SQ(a.x - b.x) + SQ(a.z - b.z);
}

// Counts for the debug log: how many drawn poses were the authority's pose.
uint32_t sPoseChecked = 0;
uint32_t sPoseMatched = 0;
uint32_t sNpcPoseChecked = 0;
uint32_t sNpcPoseMatched = 0;
uint32_t sBehaviorApplied = 0;
uint32_t sNpcStateReceived = 0;
uint32_t sNpcStateApplied = 0;
// NPCs whose last packet had an AI state that fitted the local copy.
std::set<Actor*> sNpcAiSynced;

// True while this player talks to the actor. Player.talkActor alone is not
// enough: it is also set when the player only stands next to an NPC.
bool IsTalkingTo(Actor* actor) {
    Player* player = GET_PLAYER(gPlayState);
    return (actor == gPlayState->msgCtx.talkActor && gPlayState->msgCtx.msgMode != MSGMODE_NONE) ||
           ((player->stateFlags1 & PLAYER_STATE1_TALKING) && actor == player->talkActor);
}

// NPCs that are busy with the player of this machine: they talk, play a cutscene
// or hand over an item. The value is the time when that ends. Meanwhile the other
// machines only show the NPC, so its text, its cutscene and its item stay here.
std::map<Actor*, int64_t> sBusyNpcs;
constexpr int64_t NPC_BUSY_MS = 500;
// The NPC whose update runs now, or null.
Actor* sUpdatingNpc = nullptr;

// The NPC that the open textbox belongs to, or null.
Actor* sTextNpc = nullptr;
// The player whose textbox this machine showed last, in which frame, and for how
// many frames already.
struct ShownText {
    uint32_t clientId = 0;
    u32 lastFrame = 0;
    s32 frames = 0;
};
ShownText sShownText;

// The NPC that talks to this player now. A textbox without an NPC, for example for
// a found item, is private.
Actor* TalkingNpc() {
    if (sTextNpc == nullptr || gPlayState->msgCtx.msgMode == MSGMODE_NONE) {
        return nullptr;
    }
    // The NPC can be gone before its text is.
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor == sTextNpc) {
            return actor->update != nullptr ? actor : nullptr;
        }
    }
    return nullptr;
}

// True while the game shows something to this player that an NPC can wait for.
bool IsLocalPlayerOccupied() {
    Player* player = GET_PLAYER(gPlayState);
    return gPlayState->msgCtx.msgMode != MSGMODE_NONE || gPlayState->csCtx.state != CS_STATE_IDLE ||
           CutsceneManager_GetCurrentCsId() != CS_ID_NONE || player->csAction != PLAYER_CSACTION_NONE ||
           (player->stateFlags1 & (PLAYER_STATE1_TALKING | PLAYER_STATE1_400 | PLAYER_STATE1_20000000));
}

bool IsBusyWithLocalPlayer(Actor* actor) {
    return actor->category == ACTORCAT_NPC && (IsTalkingTo(actor) || sBusyNpcs.find(actor) != sBusyNpcs.end());
}

// The actors that this player carries or has just let go of, and until when this
// machine controls them.
std::map<Actor*, int64_t> sOwnCarried;
// The last packet had carried actors, so the others still follow them.
bool sSentCarried = false;
// A dog sits this long after a throw before it walks off.
constexpr int64_t CARRY_RELEASE_MS = 5000;

bool IsHeldByLocalPlayer(Actor* actor) {
    Player* player = GET_PLAYER(gPlayState);
    return player != nullptr && (player->heldActor == actor || actor->parent == &player->actor);
}

bool IsOwnCarried(Actor* actor) {
    return IsHeldByLocalPlayer(actor) || sOwnCarried.find(actor) != sOwnCarried.end();
}

// The categories with synced actors. NPCs and props have their own lists in the
// game, but the spawn point names them in the same way.
constexpr u8 SYNC_CATEGORIES[] = { ACTORCAT_ENEMY, ACTORCAT_NPC, ACTORCAT_PROP };

bool IsCarryProp(const Actor* actor) {
    if (actor->category != ACTORCAT_PROP) {
        return false;
    }
    const PropLayout* layout = PropTable_Find(actor->id);
    return layout != nullptr && layout->canCarry;
}

// Cuccos walk around, so the room master drives them like enemies. Their health
// and their death stay local.
bool IsEnemyOrCucco(const Actor* actor) {
    return actor->category == ACTORCAT_ENEMY || (actor->category == ACTORCAT_PROP && actor->id == ACTOR_EN_NIW);
}

// Where each NPC was last seen, and since when it stands there.
struct NpcStand {
    Vec3f pos{};
    int64_t sinceMs = 0;
};
std::map<Actor*, NpcStand> sNpcStand;
// NPCs that another player talks to, with the time of that news.
std::map<Actor*, int64_t> sHeldByOthersMs;

// An NPC that stands still looks at the nearest player and speaks to it. The
// client of that player controls it. An NPC that walks belongs to the authority,
// because every client has it at another point of its path.
bool IsNearestToStandingNpc(Actor* actor, int64_t now) {
    constexpr f32 NEAR_DIST_SQ = 200.0f * 200.0f;
    constexpr int64_t STAND_MS = 1000;

    auto [stand, added] = sNpcStand.try_emplace(actor, NpcStand{ actor->world.pos, now });
    if (!added && DistSqXZ(stand->second.pos, actor->world.pos) > SQ(2.0f)) {
        stand->second = NpcStand{ actor->world.pos, now };
    }
    if (now - stand->second.sinceMs < STAND_MS) {
        return false;
    }

    f32 ownDistSq = DistSqXZ(GET_PLAYER(gPlayState)->actor.world.pos, actor->world.pos);
    return ownDistSq < NEAR_DIST_SQ &&
           std::none_of(sRemoteTargets.begin(), sRemoteTargets.end(), [actor, ownDistSq](const RemoteTarget& target) {
               return DistSqXZ(target.pos, actor->world.pos) < ownDistSq;
           });
}

void UpdateOwnCarried() {
    constexpr int64_t PROP_RELEASE_MS = 300;
    constexpr int64_t CUCCO_RELEASE_MS = 2000;
    constexpr int64_t TALK_RELEASE_MS = 1000;
    constexpr int64_t HELD_BY_OTHERS_MS = 500;

    int64_t now = NowMs();
    bool occupied = IsLocalPlayerOccupied();
    std::set<Actor*> live;
    for (u8 category : SYNC_CATEGORIES) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || MMOnline_IsPuppetActor(actor)) {
                continue;
            }
            live.insert(actor);

            if (category == ACTORCAT_NPC) {
                auto held = sHeldByOthersMs.find(actor);
                bool heldByOther = held != sHeldByOthersMs.end() && now - held->second < HELD_BY_OTHERS_MS;
                bool nearest = IsNearestToStandingNpc(actor, now);
                // What a conversation started can go on after the text is closed.
                auto busy = sBusyNpcs.find(actor);
                if (IsTalkingTo(actor) || (busy != sBusyNpcs.end() && occupied)) {
                    sBusyNpcs[actor] = now + NPC_BUSY_MS;
                } else if (busy != sBusyNpcs.end() && now >= busy->second) {
                    sBusyNpcs.erase(busy);
                }
                if (IsBusyWithLocalPlayer(actor)) {
                    sOwnCarried[actor] = now + TALK_RELEASE_MS;
                } else if (nearest && !heldByOther && !(sOwnFrozenActors & MMONLINE_FROZEN_NPCS)) {
                    auto until = sOwnCarried.try_emplace(actor, 0).first;
                    until->second = std::max(until->second, now + 1);
                }
            } else if (IsHeldByLocalPlayer(actor)) {
                if (category == ACTORCAT_ENEMY) {
                    sOwnCarried[actor] = now + CARRY_RELEASE_MS;
                } else if (IsCarryProp(actor)) {
                    sOwnCarried[actor] = now + (actor->id == ACTOR_EN_NIW ? CUCCO_RELEASE_MS : PROP_RELEASE_MS);
                }
            }
        }
    }

    for (auto it = sOwnCarried.begin(); it != sOwnCarried.end();) {
        it = (now >= it->second || live.find(it->first) == live.end()) ? sOwnCarried.erase(it) : std::next(it);
    }
    for (auto it = sNpcStand.begin(); it != sNpcStand.end();) {
        it = (live.find(it->first) == live.end()) ? sNpcStand.erase(it) : std::next(it);
    }
    for (auto it = sBusyNpcs.begin(); it != sBusyNpcs.end();) {
        it = (live.find(it->first) == live.end()) ? sBusyNpcs.erase(it) : std::next(it);
    }
    for (auto it = sHeldByOthersMs.begin(); it != sHeldByOthersMs.end();) {
        it = (live.find(it->first) == live.end()) ? sHeldByOthersMs.erase(it) : std::next(it);
    }
}

// The hands of all remote players. A copy of a prop only checks that it has a
// parent: it is lifted while it has one, and thrown when it has none any more.
Actor sRemoteHands{};

// A prop in the hands of another player, or on its flight after that.
struct RemoteProp {
    s16 id = 0;
    uint32_t clientId = 0;
    bool held = false;
    bool seen = false;
    // The flight must not hurt an enemy a second time on this machine.
    bool noAttack = false;
    int64_t awakeUntilMs = 0;
};
std::map<Actor*, RemoteProp> sRemoteProps;

Collider* PropCollider(Actor* actor) {
    const PropLayout* layout = PropTable_Find(actor->id);
    return (Collider*)((u8*)actor + layout->collider);
}

ColliderElement* PropColliderElement(Actor* actor) {
    const PropLayout* layout = PropTable_Find(actor->id);
    if (layout->isJntSph) {
        ColliderJntSph* collider = (ColliderJntSph*)PropCollider(actor);
        return collider->elements != nullptr ? &collider->elements[0].base : nullptr;
    }
    return &((ColliderCylinder*)PropCollider(actor))->elem;
}

void ReleaseRemoteProp(Actor* actor, RemoteProp& prop) {
    constexpr int64_t FLIGHT_MS = 5000;

    prop.held = false;
    prop.awakeUntilMs = NowMs() + FLIGHT_MS;
    if (actor->parent == &sRemoteHands) {
        actor->parent = nullptr;
    }
    Collider* collider = PropCollider(actor);
    if (collider->atFlags & AT_ON) {
        collider->atFlags &= ~AT_ON;
        prop.noAttack = true;
    }
}

// Hits that other players made, for the props of this machine. A prop reads the
// damage type through this pointer, also some frames later.
ColliderElement sRemoteHits[32];
size_t sNextRemoteHit = 0;

bool IsRemoteHit(const ColliderElement* element) {
    return element >= &sRemoteHits[0] && element < &sRemoteHits[ARRAY_COUNT(sRemoteHits)];
}

// Some actors of the enemy category offer something to the player next to them:
// a dog can be carried, the undead talk to the right mask, and a dead enemy can
// be taken. They need the distance to the player of this machine, also when the
// room master is somewhere else.
bool OffersInteraction(Actor* actor) {
    switch (actor->id) {
        case ACTOR_EN_DG:
        case ACTOR_EN_NIW:
            return true;
        case ACTOR_EN_TALK_GIBUD:
        case ACTOR_EN_RAILGIBUD:
            return Player_GetMask(gPlayState) == PLAYER_MASK_GIBDO;
        case ACTOR_EN_RAIL_SKB:
            return Player_GetMask(gPlayState) == PLAYER_MASK_CAPTAIN;
        default:
            return actor->colChkInfo.health == 0;
    }
}

// Moves an actor toward its remote position. `from` is where it was drawn last.
// A short gap is closed over a few frames. A long one is a jump or a late
// packet, so the actor goes there at once.
void MoveActorToward(Actor* actor, const Vec3f& from, const Vec3f& target) {
    constexpr f32 SNAP_DIST = 300.0f;

    f32 dx = target.x - from.x;
    f32 dy = target.y - from.y;
    f32 dz = target.z - from.z;
    f32 t = ((dx * dx) + (dy * dy) + (dz * dz) > (SNAP_DIST * SNAP_DIST)) ? 1.0f : 0.6f;
    Vec3f pos = { from.x + (dx * t), from.y + (dy * t), from.z + (dz * t) };

    // The focus point is above the feet, so it moves by the same distance.
    actor->focus.pos.x += pos.x - actor->world.pos.x;
    actor->focus.pos.y += pos.y - actor->world.pos.y;
    actor->focus.pos.z += pos.z - actor->world.pos.z;
    actor->world.pos = pos;
}

// Sets the transform, the pose and the AI state.
void ApplyNpcState(Actor* actor, MMOnlineEnemyState& npc, const Vec3f& from) {
    MoveActorToward(actor, from, npc.pos);

    actor->world.rot.x = npc.worldRotX;
    actor->world.rot.y = npc.worldRotY;
    actor->world.rot.z = npc.worldRotZ;
    actor->shape.rot.x = npc.shapeRotX;
    actor->shape.rot.y = npc.shapeRotY;
    actor->shape.rot.z = npc.shapeRotZ;

    if (std::isfinite(npc.velocity.x) && std::isfinite(npc.velocity.y) && std::isfinite(npc.velocity.z)) {
        actor->velocity = npc.velocity;
    }
    if (std::isfinite(npc.speed)) {
        actor->speed = npc.speed;
    }
    if (std::isfinite(npc.shapeYOffset)) {
        actor->shape.yOffset = npc.shapeYOffset;
    }

    // Between two packets an NPC with synced AI goes on by itself.
    bool behavior = npc.fresh && ActorSync::ApplyBehavior(actor, npc.behavior);
    if (npc.fresh) {
        sNpcStateReceived++;
        sNpcStateApplied += behavior ? 1 : 0;
        if (behavior) {
            sNpcAiSynced.insert(actor);
        } else {
            sNpcAiSynced.erase(actor);
        }
    }
    if (npc.fresh || sNpcAiSynced.find(actor) == sNpcAiSynced.end()) {
        ActorSync::ApplySkeletons(actor, npc.skeletons, behavior);
    }
    npc.fresh = false;
}

// The part of an enemy that does not depend on where it stands: pose, AI state,
// speed and hit flash. Returns true when the AI state was set too.
bool ApplyEnemyAction(Actor* actor, const MMOnlineEnemyState& enemy) {
    bool behavior = enemy.fresh && ActorSync::ApplyBehavior(actor, enemy.behavior);
    // Between two packets, an enemy with synced AI goes on by itself. All other
    // enemies keep the last pose, because their own AI does something else.
    if (enemy.fresh || !enemy.behavior.valid) {
        ActorSync::ApplySkeletons(actor, enemy.skeletons, behavior);
    }

    if (std::isfinite(enemy.velocity.x) && std::isfinite(enemy.velocity.y) && std::isfinite(enemy.velocity.z)) {
        actor->velocity = enemy.velocity;
    }
    if (std::isfinite(enemy.speed)) {
        actor->speed = enemy.speed;
    }
    if (std::isfinite(enemy.gravity)) {
        actor->gravity = enemy.gravity;
    }
    if (enemy.fresh) {
        actor->freezeTimer = enemy.freezeTimer;
        actor->colorFilterParams = enemy.colorFilterParams;
        actor->colorFilterTimer = enemy.colorFilterTimer;
    }
    return behavior;
}

void ApplyEnemyState(Actor* actor, MMOnlineEnemyState& enemy, const Vec3f& from) {
    MoveActorToward(actor, from, enemy.pos);

    actor->world.rot.x = enemy.worldRotX;
    actor->world.rot.y = enemy.worldRotY;
    actor->world.rot.z = enemy.worldRotZ;
    actor->shape.rot.x = enemy.shapeRotX;
    actor->shape.rot.y = enemy.shapeRotY;
    actor->shape.rot.z = enemy.shapeRotZ;

    if (std::isfinite(enemy.scale.x) && std::isfinite(enemy.scale.y) && std::isfinite(enemy.scale.z)) {
        actor->scale = enemy.scale;
    }
    actor->bgCheckFlags = enemy.bgCheckFlags;
    if (std::isfinite(enemy.shapeYOffset)) {
        actor->shape.yOffset = enemy.shapeYOffset;
    }
    if (std::isfinite(enemy.shadowScale)) {
        actor->shape.shadowScale = enemy.shadowScale;
    }
    actor->shape.shadowAlpha = enemy.shadowAlpha;

    if (ApplyEnemyAction(actor, enemy)) {
        sBehaviorApplied++;
    }
    enemy.fresh = false;
}

// Health only goes down, and the lower value of the two machines wins.
void SyncEnemyHealth(Actor* actor, const MMOnlineEnemyState& enemy) {
    auto it = sEnemySyncedHealth.find(actor);
    u8 lowest = (it != sEnemySyncedHealth.end()) ? it->second : actor->colChkInfo.health;

    lowest = std::min(lowest, actor->colChkInfo.health);
    if (enemy.hasHealth) {
        lowest = std::min(lowest, enemy.health);
    }
    actor->colChkInfo.health = lowest;
    sEnemySyncedHealth[actor] = lowest;
}

// Two enemies with the same id and params are the same enemy when their spawn
// points are this close. The spawn point comes from scene load, so it is the
// same on every client.
constexpr f32 SAME_HOME_DIST = 80.0f;

// The spawn point from scene load names an enemy. It does not change when the
// enemy walks, so every client picks the same actor. A variant number would
// change as soon as two clients have a different number of enemies. An actor
// with no saved point has not moved yet, so its live home position is still the
// spawn point.
// Takes the nearest spawn point, because pots and NPCs can stand close together.
Actor* FindByHome(s16 id, s16 params, const Vec3f& home, u8 category, f32 maxDist) {
    Actor* best = nullptr;
    f32 bestDistSq = SQ(maxDist);

    for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr || actor->id != id || actor->params != params || MMOnline_IsPuppetActor(actor)) {
            continue;
        }

        auto it = sEnemyHome.find(actor);
        const Vec3f& spawn = (it != sEnemyHome.end()) ? it->second.pos : actor->home.pos;
        f32 distSq = DistSqXZ(spawn, home);
        if (distSq <= bestDistSq && (best == nullptr || distSq < bestDistSq)) {
            best = actor;
            bestDistSq = distSq;
        }
    }

    return best;
}

Actor* FindEnemyByHome(s16 id, s16 params, const Vec3f& home) {
    return FindByHome(id, params, home, ACTORCAT_ENEMY, SAME_HOME_DIST);
}

// The same for every synced actor: enemies, cuccos, NPCs and props.
Actor* FindSyncedByHome(s16 id, s16 params, const Vec3f& home) {
    // Props do not move before somebody takes them.
    constexpr f32 SAME_PROP_DIST = 5.0f;

    Actor* actor = FindEnemyByHome(id, params, home);
    if (actor == nullptr) {
        actor = FindByHome(id, params, home, ACTORCAT_NPC, SAME_HOME_DIST);
    }
    if (actor == nullptr && PropTable_Find(id) != nullptr) {
        actor = FindByHome(id, params, home, ACTORCAT_PROP, id == ACTOR_EN_NIW ? SAME_HOME_DIST : SAME_PROP_DIST);
    }
    return actor;
}

const Vec3f& HomeOf(Actor* actor) {
    auto home = sEnemyHome.find(actor);
    return home != sEnemyHome.end() ? home->second.pos : actor->home.pos;
}

// Saves the spawn point of every new actor, before its AI can change home.pos,
// and forgets the actors that are gone.
void RecordHomes() {
    std::set<Actor*> live;
    for (u8 category : SYNC_CATEGORIES) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || MMOnline_IsPuppetActor(actor) ||
                (category == ACTORCAT_PROP && PropTable_Find(actor->id) == nullptr)) {
                continue;
            }
            live.insert(actor);
            auto it = sEnemyHome.find(actor);
            if (it == sEnemyHome.end() || it->second.id != actor->id) {
                sEnemyHome[actor] = EnemyHome{ actor->id, actor->params, actor->home.pos };
            }
        }
    }
    for (auto it = sEnemyHome.begin(); it != sEnemyHome.end();) {
        it = (live.find(it->first) == live.end()) ? sEnemyHome.erase(it) : std::next(it);
    }
    for (auto it = sEnemySyncedHealth.begin(); it != sEnemySyncedHealth.end();) {
        it = (live.find(it->first) == live.end()) ? sEnemySyncedHealth.erase(it) : std::next(it);
    }
}

// One enemy with every detail that the other clients need.
nlohmann::json EnemyToJson(Actor* actor, const Vec3f& homePos) {
    nlohmann::json item = nlohmann::json::array(
        { (int)actor->id, (int)actor->params, homePos.x, homePos.y, homePos.z, actor->world.pos.x, actor->world.pos.y,
          actor->world.pos.z, (int)actor->world.rot.x, (int)actor->world.rot.y, (int)actor->world.rot.z,
          (int)actor->shape.rot.x, (int)actor->shape.rot.y, (int)actor->shape.rot.z, actor->velocity.x,
          actor->velocity.y, actor->velocity.z, actor->speed, actor->gravity, actor->scale.x, actor->scale.y,
          actor->scale.z, (int)actor->colChkInfo.health, (int)actor->colorFilterParams, (int)actor->colorFilterTimer,
          (int)actor->freezeTimer, (int)actor->bgCheckFlags, actor->shape.yOffset, actor->shape.shadowScale,
          (int)actor->shape.shadowAlpha });

    nlohmann::json behavior = ActorSync::BehaviorToJson(actor);
    item.push_back(ActorSync::SkeletonsToJson(actor, !behavior.is_null()));
    auto target = sEnemyTargets.find(actor);
    uint32_t targetId = (target != sEnemyTargets.end()) ? target->second : MMOnline::Instance->ownClientId;
    item.push_back(nlohmann::json::array(
        { actor->xzDistToPlayer, actor->playerHeightRel, (int)actor->yawTowardsPlayer, targetId }));
    item.push_back(std::move(behavior));
    int carry = MMONLINE_CARRY_NONE;
    if (IsHeldByLocalPlayer(actor) || IsBusyWithLocalPlayer(actor)) {
        carry = MMONLINE_CARRY_HELD;
    } else if (sOwnCarried.find(actor) != sOwnCarried.end()) {
        carry = MMONLINE_CARRY_RELEASED;
    }
    item.push_back(carry);
    return item;
}

// Reads what EnemyToJson wrote. The AI state is only used when the sender runs
// the same build.
bool EnemyFromJson(const nlohmann::json& entry, bool sameBuild, MMOnlineEnemyState& enemy) {
    if (!entry.is_array() || entry.size() < 30) {
        return false;
    }

    enemy.id = (s16)entry[0].get<int>();
    enemy.params = (s16)entry[1].get<int>();
    enemy.home.x = entry[2].get<f32>();
    enemy.home.y = entry[3].get<f32>();
    enemy.home.z = entry[4].get<f32>();
    enemy.pos.x = entry[5].get<f32>();
    enemy.pos.y = entry[6].get<f32>();
    enemy.pos.z = entry[7].get<f32>();
    enemy.worldRotX = (s16)entry[8].get<int>();
    enemy.worldRotY = (s16)entry[9].get<int>();
    enemy.worldRotZ = (s16)entry[10].get<int>();
    enemy.shapeRotX = (s16)entry[11].get<int>();
    enemy.shapeRotY = (s16)entry[12].get<int>();
    enemy.shapeRotZ = (s16)entry[13].get<int>();
    enemy.velocity.x = entry[14].get<f32>();
    enemy.velocity.y = entry[15].get<f32>();
    enemy.velocity.z = entry[16].get<f32>();
    enemy.speed = entry[17].get<f32>();
    enemy.gravity = entry[18].get<f32>();
    enemy.scale.x = entry[19].get<f32>();
    enemy.scale.y = entry[20].get<f32>();
    enemy.scale.z = entry[21].get<f32>();
    enemy.health = (u8)entry[22].get<int>();
    enemy.colorFilterParams = (u16)entry[23].get<int>();
    enemy.colorFilterTimer = (u8)entry[24].get<int>();
    enemy.hasHealth = true;
    enemy.freezeTimer = (u16)entry[25].get<int>();
    enemy.bgCheckFlags = (u16)entry[26].get<int>();
    enemy.shapeYOffset = entry[27].get<f32>();
    enemy.shadowScale = entry[28].get<f32>();
    enemy.shadowAlpha = (u8)entry[29].get<int>();

    if (entry.size() >= 33) {
        enemy.skeletons = ActorSync::SkeletonsFromJson(entry[30]);
        if (entry[31].is_array() && entry[31].size() >= 3) {
            enemy.hasTarget = true;
            enemy.xzDistToPlayer = entry[31][0].get<f32>();
            enemy.playerHeightRel = entry[31][1].get<f32>();
            enemy.yawTowardsPlayer = (s16)entry[31][2].get<int>();
            if (entry[31].size() >= 4) {
                enemy.targetClientId = entry[31][3].get<uint32_t>();
            }
        }
        if (sameBuild) {
            enemy.behavior = ActorSync::BehaviorFromJson(entry[32]);
        }
        if (entry.size() >= 34) {
            enemy.carry = (u8)entry[33].get<int>();
        }
    }
    return true;
}

// Builds the enemy list of the room master. The list holds every detail that
// the followers need: transform, animation pose and effects.
nlohmann::json BuildSyncListJson(u8 category, const std::vector<Vec3f>& origins, f32 maxDistSq, int maxCount) {
    nlohmann::json list = nlohmann::json::array();

    for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
        if ((int)list.size() >= maxCount) {
            break;
        }
        if (actor->update == nullptr || MMOnline_IsPuppetActor(actor) ||
            (category == ACTORCAT_PROP && !IsEnemyOrCucco(actor))) {
            continue;
        }
        if (std::none_of(origins.begin(), origins.end(), [actor, maxDistSq](const Vec3f& origin) {
                return DistSqXZ(actor->world.pos, origin) <= maxDistSq;
            })) {
            continue;
        }
        list.push_back(EnemyToJson(actor, HomeOf(actor)));
    }

    return list;
}
} // namespace

// MARK: - Outgoing

nlohmann::json MMOnline::PrepClientState() {
    nlohmann::json state;

    state["name"] = CVarName();
    state["room"] = CVarGetString(MMOnlineCVar::Room, "default");
    state["version"] = ClientVersion;
    state["online"] = true;

    if (IsSaveLoaded()) {
        state["isSaveLoaded"] = true;
        state["sceneNum"] = (int)gPlayState->sceneId;
        state["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
        state["entranceIndex"] = gSaveContext.save.entrance;
        state["form"] = (int)gSaveContext.save.playerForm;
    } else {
        state["isSaveLoaded"] = false;
        state["sceneNum"] = -1;
        state["roomNum"] = -1;
        state["entranceIndex"] = 0;
        state["form"] = (int)PLAYER_FORM_HUMAN;
    }

    return state;
}

void MMOnline::SendPacket_Handshake() {
    nlohmann::json payload;
    payload["type"] = HANDSHAKE;
    payload["clientId"] = ownClientId;
    payload["room"] = CVarGetString(MMOnlineCVar::Room, "default");
    payload["state"] = PrepClientState();

    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_UpdateClientState() {
    nlohmann::json payload;
    payload["type"] = UPDATE_CLIENT_STATE;
    payload["clientId"] = ownClientId;
    payload["state"] = PrepClientState();

    SendJsonToRemote(payload);
}

// Tatl, and the spin attack light and sword beams of the local player.
static void AddPlayerEffects(nlohmann::json& payload, Player* player) {
    EnElf* tatl = (EnElf*)player->tatlActor;
    // 8: the fairy is hidden.
    if (tatl != nullptr && tatl->actor.id == ACTOR_EN_ELF && tatl->actor.update != nullptr &&
        !(tatl->fairyFlags & 8)) {
        // She leaves sparkles when she is fast, returns to the player (2) or
        // flies in or out of the hat (modes 5 and 9).
        bool sparkles = tatl->actor.speed >= 5.0f || (tatl->fairyFlags & 2) || tatl->unk_244 == 5 ||
                        tatl->unk_244 == 9;
        payload["fairy"] = nlohmann::json{
            { "pos", Vec3fToJson(tatl->actor.world.pos) },
            { "yaw", (int)tatl->actor.shape.rot.y },
            { "scale", tatl->actor.scale.x },
            { "glow", (int)tatl->lightInfoGlow.params.point.radius },
            { "sparkles", sparkles },
            { "inner", { (int)tatl->innerColor.r, (int)tatl->innerColor.g, (int)tatl->innerColor.b } },
            { "outer", { (int)tatl->outerColor.r, (int)tatl->outerColor.g, (int)tatl->outerColor.b } },
        };
    }

    nlohmann::json thunder = nlohmann::json::array();
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ITEMACTION].first; actor != nullptr;
         actor = actor->next) {
        if (actor->id != ACTOR_EN_M_THUNDER || actor->update == nullptr || actor->draw == nullptr ||
            thunder.size() >= MAX_THUNDER) {
            continue;
        }
        EnMThunder* effect = (EnMThunder*)actor;
        // Other enemies make their own light with this type.
        if (effect->type == ENMTHUNDER_TYPE_UNK) {
            continue;
        }
        thunder.push_back(nlohmann::json{
            { "pos", Vec3fToJson(actor->world.pos) },
            { "rot", Vec3sToJson(actor->shape.rot) },
            { "scale", actor->scale.x },
            { "scroll", effect->scroll },
            { "alpha", effect->alphaFrac },
            { "charge", effect->unk1B0 },
            { "chargeAlpha", (int)effect->chargingAlpha },
            { "subtype", (int)effect->subtype },
            { "type", (int)effect->type },
        });
    }
    if (!thunder.empty()) {
        payload["thunder"] = thunder;
    }
}

static Color_RGB8 JsonToColor(const nlohmann::json& j) {
    Vec3s color = JsonToVec3s(j, Vec3s{ 255, 255, 255 });
    return Color_RGB8{ (u8)color.x, (u8)color.y, (u8)color.z };
}

static void ReadFloats(const nlohmann::json& object, const char* key, f32 (&out)[6]) {
    auto it = object.find(key);
    if (it == object.end() || !it->is_array() || it->size() != std::size(out)) {
        return;
    }
    for (size_t i = 0; i < std::size(out); i++) {
        out[i] = (*it)[i].get<f32>();
    }
}

static void ReadPlayerEffects(const nlohmann::json& payload, MMOnlineClientState& client) {
    client.fairy.visible = false;
    client.thunder.clear();

    if (payload.contains("fairy") && payload["fairy"].is_object()) {
        const auto& fairy = payload["fairy"];
        client.fairy.pos = JsonToVec3f(fairy.at("pos"), client.posRot.pos);
        client.fairy.yaw = (s16)fairy.value("yaw", 0);
        client.fairy.scale = std::clamp(fairy.value("scale", 0.0f), 0.0f, 0.05f);
        client.fairy.glowRadius = (s16)std::clamp(fairy.value("glow", 0), 0, 200);
        client.fairy.sparkles = fairy.value("sparkles", false);
        client.fairy.inner = JsonToColor(fairy.at("inner"));
        client.fairy.outer = JsonToColor(fairy.at("outer"));
        client.fairy.visible = true;
    }

    if (payload.contains("thunder") && payload["thunder"].is_array()) {
        for (const auto& entry : payload["thunder"]) {
            if (client.thunder.size() >= MAX_THUNDER) {
                break;
            }
            MMOnlineThunderState state;
            state.pos = JsonToVec3f(entry.at("pos"), client.posRot.pos);
            state.rot = JsonToVec3s(entry.at("rot"), Vec3s{});
            state.scale = std::clamp(entry.value("scale", 0.0f), 0.0f, 20.0f);
            state.scroll = std::clamp(entry.value("scroll", 0.0f), 0.0f, 1000.0f);
            state.alpha = std::clamp(entry.value("alpha", 0.0f), 0.0f, 1.0f);
            state.charge = entry.value("charge", 0.0f);
            state.chargeAlpha = (u8)entry.value("chargeAlpha", 0);
            state.subtype = (u8)entry.value("subtype", 0);
            state.type = (u8)entry.value("type", 0);
            client.thunder.push_back(state);
        }
    }
}

void MMOnline::SendPacket_PlayerUpdate() {
    if (!isConnected || !IsSaveLoaded()) {
        return;
    }

    Player* player = GET_PLAYER(gPlayState);
    if (player == nullptr) {
        return;
    }

    // Only send when somebody else can use the data.
    std::vector<uint32_t> targets;
    for (auto& [clientId, client] : clients) {
        if (client.self || !client.online || !client.isSaveLoaded) {
            continue;
        }
        if (client.sceneNum != gPlayState->sceneId) {
            continue;
        }
        targets.push_back(clientId);
    }

    if (targets.empty()) {
        return;
    }

    nlohmann::json payload;
    payload["type"] = PLAYER_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["entranceIndex"] = gSaveContext.save.entrance;
    payload["pos"] = Vec3fToJson(player->actor.world.pos);
    payload["rot"] = Vec3sToJson(player->actor.shape.rot);
    payload["form"] = (int)player->transformation;
    payload["modelGroup"] = (int)player->modelGroup;
    payload["mask"] = (int)player->currentMask;
    payload["sword"] = (int)GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SWORD);
    payload["shield"] = (int)player->currentShield;
    payload["prevTransl"] = Vec3sToJson(player->skelAnime.prevTransl);
    payload["frozen"] = (int)sOwnFrozenActors;

    // The pose that Player_Draw reads for the form-specific visuals: the Deku
    // flower, the Goron roll (ball, charge aura, trail) and the Zora fins.
    // trail and spinPos come from the last frame before the draw, because the
    // draw changes them (see CaptureLocalDrawState).
    payload["pose"] = nlohmann::json{
        { "flags1", (u32)(player->stateFlags1 & MMOnline::DrawStateFlags1) },
        { "flags3", (u32)(player->stateFlags3 & MMOnline::DrawStateFlags3) },
        { "trail", (int)capturedTrail },
        { "sink", player->unk_ABC },
        { "barrier", (int)player->unk_B62 },
        { "angle", (int)player->unk_B86[0] },
        { "spikes", (int)player->unk_B86[1] },
        { "axis", (int)player->unk_B28 },
        { "tilt", (int)player->unk_AAA },
        { "barrierRoll", (int)player->unk_B8E },
        { "charge", (int)player->av1.actionVar1 },
        { "anim", (int)DrawAnimIndex(player->skelAnime.animation) },
        { "frame", player->skelAnime.curFrame },
        { "scales", capturedScales },
        { "values", player->unk_B10 },
        { "twist", (int)player->unk_B8A },
        { "velY", player->actor.velocity.y },
        { "head", Vec3sToJson(player->headLimbRot) },
        { "upper", Vec3sToJson(player->upperLimbRot) },
        { "held", (int)player->heldItemAction },
        { "item", (int)player->itemAction },
        { "stretch", player->unk_B08 },
        { "length", player->unk_B0C },
    };

    // The sword trail. The trail of a fast Zora swim has another colour and stays
    // longer, see Player_OverrideBlureColors.
    EffectBlure* blure = (EffectBlure*)Effect_GetByIndex(player->meleeWeaponEffectIndex[0]);
    if (blure != nullptr) {
        payload["pose"]["swing"] = player->meleeWeaponState != PLAYER_MELEE_WEAPON_STATE_0 ? 1 : 0;
        payload["pose"]["swingAnim"] = (int)player->meleeWeaponAnimation;
        payload["pose"]["combo"] = (int)capturedCombo;
        payload["pose"]["trailDuration"] = (int)blure->elemDuration;
    }

    AddPlayerEffects(payload, player);
    RemoteAudio::AddToPayload(payload);

    // The hookshot tip draws the chain on the puppets of the other clients.
    if (player->heldActor != nullptr && player->heldActor->id == ACTOR_ARMS_HOOK) {
        payload["hook"] = Vec3fToJson(player->heldActor->world.pos);
    }

    MMOnlineTextState text;
    Actor* talkingNpc = TalkingNpc();
    if (talkingNpc != nullptr && Message_CaptureText(gPlayState, &text)) {
        payload["text"] = nlohmann::json{
            { "build", ActorSync::BuildId() },
            { "npc", Vec3fToJson(talkingNpc->world.pos) },
            { "state", ActorSync::EncodeBytes(&text, sizeof(text)) },
        };
    }

    nlohmann::json joints = nlohmann::json::array();
    int limbCount = player->skelAnime.jointTable != nullptr ? (int)player->skelAnime.limbCount : 0;
    limbCount = std::min(limbCount, (int)PLAYER_LIMB_MAX);
    for (int i = 0; i < limbCount; i++) {
        Vec3s& joint = player->skelAnime.jointTable[i];
        joints.push_back(joint.x);
        joints.push_back(joint.y);
        joints.push_back(joint.z);
    }
    payload["joints"] = joints;

    for (uint32_t targetId : targets) {
        payload["targetClientId"] = targetId;
        SendJsonToRemote(payload);
    }
}

void MMOnline::SendPacket_NpcUpdate() {
    if (!isConnected || !IsSaveLoaded()) {
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr) {
        return;
    }

    // Only send when another player is in the same scene, and only as the
    // authority. Nobody uses the list of another client.
    if (!HasOtherPlayerInScene() || AuthorityClientId() != ownClientId) {
        return;
    }

    constexpr int MAX_NPCS = 48;

    // The NPCs near every player in the scene, not only near this one.
    std::vector<Vec3f> points = { local->actor.world.pos };
    for (const RemoteTarget& target : sRemoteTargets) {
        points.push_back(target.pos);
    }
    nlohmann::json npcs = BuildSyncListJson(ACTORCAT_NPC, points, NPC_SYNC_DIST_SQ, MAX_NPCS);

    nlohmann::json payload;
    payload["type"] = NPC_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["build"] = ActorSync::BuildId();
    payload["npcs"] = npcs;

    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_TimeState() {
    if (!isConnected) {
        return;
    }

    // The game only moves the clock in normal gameplay. A pause menu, a
    // message or a cutscene holds it, and this report tells the server so.
    bool loaded = IsSaveLoaded();
    bool paused = true;
    if (loaded) {
        paused = (gPlayState->pauseCtx.state != PAUSE_STATE_OFF) || (gPlayState->msgCtx.msgMode != MSGMODE_NONE) ||
                 (gPlayState->csCtx.state != CS_STATE_IDLE);
    }

    nlohmann::json payload;
    payload["type"] = TIME_STATE;
    payload["clientId"] = ownClientId;
    payload["isSaveLoaded"] = loaded;
    payload["paused"] = paused;
    payload["time"] = (int)gSaveContext.save.time;
    payload["day"] = (int)gSaveContext.save.day;
    // The server starts the room clock only when a client is in Clock Town.
    payload["sceneNum"] = gPlayState != nullptr ? (int)gPlayState->sceneId : -1;

    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_SongRequest(const std::string& type) {
    if (!isConnected) {
        return;
    }

    SendJsonToRemote(nlohmann::json{ { "type", type }, { "clientId", ownClientId } });
}

void MMOnline::SendPacket_SongVote(const std::string& type, bool agree) {
    if (!isConnected) {
        return;
    }

    SendJsonToRemote(nlohmann::json{ { "type", type }, { "clientId", ownClientId }, { "agree", agree } });
}

void MMOnline::OnLocalSongPlayed(MMOnlineTimeVoteState& state, const std::string& requestType) {
    if (!isEnabled || !isConnected || !IsSaveLoaded()) {
        return;
    }

    // A prompt of this client is already in the vote.
    if (state.localRequest || state.promptOpen || state.promptQueued) {
        return;
    }

    state.localRequest = true;
    SendPacket_SongRequest(requestType);
}

void MMOnline::OnSongChoice(MMOnlineTimeVoteState& state, const std::string& voteType, bool agree) {
    if (!isEnabled || !isConnected) {
        return;
    }

    state.localRequest = false;
    state.promptOpen = false;
    SendPacket_SongVote(voteType, agree);
}

void MMOnline::HandleSongVotePrompt(MMOnlineTimeVoteState& state, const std::string& voteType) {
    if (!isEnabled || gPlayState == nullptr || !IsSaveLoaded()) {
        // This client cannot answer, so it must not hold the vote. A no vote
        // cancels the vote and closes the prompt of the other clients.
        SendPacket_SongVote(voteType, false);
        return;
    }

    state.promptQueued = true;
}

void MMOnline::CloseSongVoteTextbox(u8 promptMode, u8 remotePromptMode) {
    if (gPlayState == nullptr) {
        return;
    }

    u8 mode = gPlayState->msgCtx.ocarinaMode;
    if ((mode == promptMode || mode == remotePromptMode) && gPlayState->msgCtx.msgMode != MSGMODE_NONE) {
        gPlayState->msgCtx.ocarinaMode = OCARINA_MODE_END;
        Message_CloseTextbox(gPlayState);
    }
}

void MMOnline::HandleSongVoteCancel(MMOnlineTimeVoteState& state, u8 promptMode, u8 remotePromptMode) {
    bool involved = state.localRequest || state.promptOpen || state.promptQueued;
    state.Reset();

    if (!involved) {
        return;
    }

    CloseSongVoteTextbox(promptMode, remotePromptMode);
}

void MMOnline::HandleSongVoteApply(MMOnlineTimeVoteState& state, u8 promptMode, u8 remotePromptMode) {
    state.Reset();
    if (gSaveContext.gameMode != GAMEMODE_NORMAL) {
        // No game runs here. The next save that loads must not get the song.
        return;
    }
    state.applyPending = true;
    CloseSongVoteTextbox(promptMode, remotePromptMode);
}

void MMOnline::ResetSongVoteStates() {
    sotVote.Reset();
    sdtVote.Reset();
    istVote.Reset();
    timeSong = TimeSong::None;
}

void MMOnline::StartTimeSong(TimeSong song) {
    if (gSaveContext.gameMode != GAMEMODE_NORMAL) {
        return;
    }
    timeSong = song;
    m_timeSongStartMs = NowMs();
    m_sawNewCycle = false;
}

void MMOnline::UpdateTimeSong() {
    // Longer than any cutscene. Only a lost transition takes this long.
    constexpr int64_t MAX_MS = 5 * 60 * 1000;

    if (timeSong == TimeSong::None) {
        return;
    }
    if (gSaveContext.gameMode != GAMEMODE_NORMAL || (NowMs() - m_timeSongStartMs) > MAX_MS) {
        timeSong = TimeSong::None;
        return;
    }

    s32 day = gSaveContext.save.day;
    if (timeSong == TimeSong::Reset) {
        // The cutscene sets day 0, and "Dawn of the First Day" makes it day 1.
        m_sawNewCycle = m_sawNewCycle || day == 0;
        if (m_sawNewCycle && day >= 1 && day <= 3 && IsSaveLoaded()) {
            timeSong = TimeSong::None;
        }
    } else if (timeSong == TimeSong::Settling && IsSaveLoaded() && !Play_InCsMode(gPlayState)) {
        if ((u16)(gSaveContext.save.time - m_timeSongTarget) >= CLOCK_TIME_MINUTE) {
            timeSong = TimeSong::None;
        }
    }

    if (timeSong == TimeSong::None) {
        MMO_DEBUG_LOG("[MMOnline] Time song done at 0x{:04X} day {}", gSaveContext.save.time, day);
    }
}

void MMOnline::ApplySongOfTimeState() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    MessageContext* msgCtx = &gPlayState->msgCtx;

    // The Song of Time new cycle sets ocarinaMode to APPLY_SOT. Run the
    // transition (cutscene and Clock Tower entrance) here, so it happens on
    // every client even though no one played the ocarina locally.
    if (msgCtx->ocarinaMode == OCARINA_MODE_APPLY_SOT &&
        gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        if (gSaveContext.save.saveInfo.playerData.threeDayResetCount == 1) {
            gPlayState->nextEntrance = ENTRANCE(CUTSCENE, 1);
        } else {
            gPlayState->nextEntrance = ENTRANCE(CUTSCENE, 0);
        }
        gSaveContext.nextCutsceneIndex = 0xFFF7;
        gPlayState->transitionTrigger = TRANS_TRIGGER_START;
        msgCtx->ocarinaMode = OCARINA_MODE_END;
        msgCtx->msgMode = MSGMODE_NONE;
        msgCtx->msgLength = 0;
    }

    if (sotVote.promptQueued && msgCtx->msgMode == MSGMODE_NONE && gPlayState->csCtx.state == CS_STATE_IDLE &&
        gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        sotVote.promptQueued = false;
        sotVote.promptOpen = true;
        Message_StartTextbox(gPlayState, 0x1B8A, NULL);
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_SOT_MMO;
    }

    if (sotVote.applyPending && msgCtx->msgMode == MSGMODE_NONE &&
        gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        sotVote.applyPending = false;
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_SOT;
        msgCtx->msgMode = MSGMODE_NEW_CYCLE_0;
        // Message_Update skips the mode switch when the text length is zero.
        // The prompt textbox is already closed here, so give it a value to
        // let the new cycle cases run.
        msgCtx->msgLength = 1;
    }
}

void MMOnline::ApplySongOfDoubleTimeState() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    MessageContext* msgCtx = &gPlayState->msgCtx;

    if (sdtVote.promptQueued && msgCtx->msgMode == MSGMODE_NONE && gPlayState->csCtx.state == CS_STATE_IDLE &&
        gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        sdtVote.promptQueued = false;
        sdtVote.promptOpen = true;
        MMOnline_StartSongOfDoubleTimePrompt(gPlayState);
    }

    if (sdtVote.applyPending && msgCtx->msgMode == MSGMODE_NONE &&
        gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        sdtVote.applyPending = false;
        // As the base game does it: the clock stands at the new time during the
        // cutscene, and after it EnTest4 sees the dawn or the night.
        if (m_timeSongTarget != CLOCK_TIME(6, 0) && m_timeSongTarget != CLOCK_TIME(18, 0)) {
            u16 time = gSaveContext.save.time;
            bool isNight = time >= CLOCK_TIME(18, 0) || time < CLOCK_TIME(6, 0);
            m_timeSongTarget = isNight ? CLOCK_TIME(6, 0) : CLOCK_TIME(18, 0);
        }
        gSaveContext.save.time = (u16)m_timeSongTarget;
        timeSong = TimeSong::Settling;
        StartSongOfTimeEffect(OCARINA_MODE_APPLY_DOUBLE_SOT);
        msgCtx->ocarinaMode = OCARINA_MODE_END;
    }
}

void MMOnline::ApplyInvertedSongOfTimeState() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    MessageContext* msgCtx = &gPlayState->msgCtx;

    if (istVote.promptQueued && msgCtx->msgMode == MSGMODE_NONE && gPlayState->csCtx.state == CS_STATE_IDLE &&
        gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        istVote.promptQueued = false;
        istVote.promptOpen = true;
        MMOnline_StartInvertedSongOfTimePrompt(gPlayState);
    }

    if (istVote.applyPending && msgCtx->msgMode == MSGMODE_NONE &&
        gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        istVote.applyPending = false;
        u8 mode = (gSaveContext.save.timeSpeedOffset == -2) ? OCARINA_MODE_APPLY_INV_SOT_SLOW
                                                            : OCARINA_MODE_APPLY_INV_SOT_FAST;
        StartSongOfTimeEffect(mode);
        msgCtx->ocarinaMode = OCARINA_MODE_END;
    }
}

void MMOnline::StartSongOfTimeEffect(u8 ocarinaMode) {
    Player* player = GET_PLAYER(gPlayState);
    if (player == nullptr) {
        return;
    }

    gSaveContext.timerStates[TIMER_ID_MOON_CRASH] = TIMER_STATE_OFF;
    if (gPlayState->playerCsIds[PLAYER_CS_ID_SONG_WARP] == CS_ID_NONE) {
        // This scene has no camera for the effect. The effect actor removes
        // itself here, so nothing would release the player.
        return;
    }
    gPlayState->interfaceCtx.bButtonInterfaceDoActionActive = false;
    CutsceneManager_Stop(gPlayState->playerCsIds[PLAYER_CS_ID_ITEM_OCARINA]);
    player->actor.flags &= ~ACTOR_FLAG_OCARINA_INTERACTION;

    // Same spawn as the Song of Time branches of Player_Action_63. The local
    // player did not play the ocarina in multiplayer, so start the effect here
    // on every client.
    Actor* actor = Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_EN_TEST6, player->actor.world.pos.x,
                               player->actor.world.pos.y, player->actor.world.pos.z, 0, 0, 0, ocarinaMode);
    if (actor != NULL) {
        player->stateFlags1 &= ~PLAYER_STATE1_20000000;
        player->csAction = PLAYER_CSACTION_NONE;
        Player_TryCsAction(gPlayState, NULL, PLAYER_CSACTION_19);
        player->stateFlags1 |= PLAYER_STATE1_10000000 | PLAYER_STATE1_20000000;
    }
}

extern "C" void MMOnline_NotifySongOfDoubleTimePlayed(void) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnLocalSongPlayed(MMOnline::Instance->sdtVote, MMOnline::SDT_REQUEST);
    }
}

extern "C" int MMOnline_IsSongOfDoubleTimeRequest(void) {
    return (MMOnline::Instance != nullptr && MMOnline::Instance->sdtVote.localRequest) ? 1 : 0;
}

extern "C" void MMOnline_NotifySongOfDoubleTimeChoice(int agree) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnSongChoice(MMOnline::Instance->sdtVote, MMOnline::SDT_VOTE, agree != 0);
    }
}

extern "C" void MMOnline_NotifyInvertedSongOfTimePlayed(void) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnLocalSongPlayed(MMOnline::Instance->istVote, MMOnline::IST_REQUEST);
    }
}

extern "C" int MMOnline_IsInvertedSongOfTimeRequest(void) {
    return (MMOnline::Instance != nullptr && MMOnline::Instance->istVote.localRequest) ? 1 : 0;
}

extern "C" void MMOnline_NotifyInvertedSongOfTimeChoice(int agree) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnSongChoice(MMOnline::Instance->istVote, MMOnline::IST_VOTE, agree != 0);
    }
}

extern "C" void MMOnline_NotifySongOfTimePlayed(void) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnLocalSongPlayed(MMOnline::Instance->sotVote, MMOnline::SOT_REQUEST);
    }
}

extern "C" int MMOnline_IsSongOfTimeRequest(void) {
    return (MMOnline::Instance != nullptr && MMOnline::Instance->sotVote.localRequest) ? 1 : 0;
}

extern "C" void MMOnline_NotifySongOfTimeChoice(int agree) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnSongChoice(MMOnline::Instance->sotVote, MMOnline::SOT_VOTE, agree != 0);
    }
}

extern "C" int MMOnline_IsConnected(void) {
    return (MMOnline::Instance != nullptr && MMOnline::Instance->isConnected) ? 1 : 0;
}

extern "C" int MMOnline_GetServerDay(void) {
    if (MMOnline::Instance == nullptr || !MMOnline::Instance->isConnected) {
        return -1;
    }
    // Day 4 only means that the moon falls. It is not a day to play.
    int day = (int)MMOnline::Instance->serverDay;
    return day > 3 ? 0 : day;
}

// -1: no server clock, so the local clock decides. 0: it is still night on the
// server. 1: the server has started the new day.
extern "C" int MMOnline_GetDawnState(void) {
    MMOnline* mmo = MMOnline::Instance;
    if (mmo == nullptr || !mmo->isConnected || !mmo->hasServerTime || mmo->serverDay > 3) {
        return -1;
    }
    if (mmo->serverTime >= CLOCK_TIME(6, 0) && mmo->serverTime < CLOCK_TIME(18, 0)) {
        return 1;
    }
    // Do not wait for a server that no longer sends the clock.
    return (NowMs() - mmo->serverTimeMs) > SERVER_TIME_MAX_AGE_MS ? -1 : 0;
}

// The cutscene of a time song is next, so the dawn and the night have to wait.
extern "C" int MMOnline_IsTimeSongStarting(void) {
    MMOnline* mmo = MMOnline::Instance;
    return (mmo != nullptr && (mmo->timeSong == MMOnline::TimeSong::Reset ||
                               mmo->timeSong == MMOnline::TimeSong::DoubleTime))
               ? 1
               : 0;
}

extern "C" int MMOnline_IsMoonCrashPending(void) {
    MMOnline* mmo = MMOnline::Instance;
    return (mmo != nullptr && mmo->isConnected && mmo->moonCrash == MMOnline::MoonCrash::Pending) ? 1 : 0;
}

void MMOnline::OnMoonCrashStart() {
    moonCrash = MoonCrash::Falling;
}

// The cutscenes after the moon crash use the day for their own state: 4 while
// the moon falls, then 0 or 9 from the old save. The new cycle starts on day 1.
void MMOnline::UpdateMoonCrash() {
    s32 day = gSaveContext.save.day;
    bool inMenu = gSaveContext.gameMode == GAMEMODE_TITLE_SCREEN || gSaveContext.gameMode == GAMEMODE_FILE_SELECT;

    if (inMenu || (moonCrash == MoonCrash::Falling && day >= 1 && day <= 3)) {
        moonCrash = MoonCrash::None;
    }
}

void MMOnline::SendPacket_FlagState() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr) {
        return;
    }

    if (CVarGetInteger(MMOnlineCVar::FlagSync, 0) == 0 || !HasOtherPlayerInScene()) {
        return;
    }

    u32 words[SCENE_FLAG_WORDS];
    SceneFlagWords(gPlayState->actorCtx.sceneFlags, words);

    nlohmann::json payload;
    payload["type"] = FLAG_STATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["flags"] = nlohmann::json::array();
    for (u32 word : words) {
        payload["flags"].push_back(word);
    }

    SendJsonToRemote(payload);
}

// The room master for enemies is the lowest client id in this scene and room.
// Every client computes it from the same client list, so all clients agree.
bool MMOnline::IsEnemyRoomMaster() const {
    if (gPlayState == nullptr || ownClientId == 0) {
        return false;
    }
    return RoomAuthorityClientId() == ownClientId;
}

void MMOnline::SendPacket_EnemyUpdate() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || ownClientId == 0) {
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr || !HasOtherPlayerInScene()) {
        return;
    }

    // Only the room master sends enemy state. The other clients only show
    // what it sends.
    if (!IsEnemyRoomMaster()) {
        return;
    }

    // Send the enemies near this player and near every other player in the same
    // scene and room. A follower far from the room master still gets the
    // enemies near itself.
    constexpr size_t MAX_POINTS = 8;
    std::vector<Vec3f> points;
    points.push_back(local->actor.world.pos);
    for (const auto& [clientId, client] : clients) {
        if (client.self || clientId == ownClientId || !client.online || !client.isSaveLoaded) {
            continue;
        }
        if (client.sceneNum != (s16)gPlayState->sceneId || client.roomNum != (s8)gPlayState->roomCtx.curRoom.num) {
            continue;
        }
        if (points.size() >= MAX_POINTS) {
            break;
        }
        points.push_back(client.posRot.pos);
    }

    constexpr int MAX_ENEMIES = 64;

    nlohmann::json enemies = BuildSyncListJson(ACTORCAT_ENEMY, points, ENEMY_SYNC_DIST_SQ, MAX_ENEMIES);
    constexpr int MAX_CUCCOS = 16;
    for (auto& cucco : BuildSyncListJson(ACTORCAT_PROP, points, ENEMY_SYNC_DIST_SQ, MAX_CUCCOS)) {
        enemies.push_back(std::move(cucco));
    }

    nlohmann::json payload;
    payload["type"] = ENEMY_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["build"] = ActorSync::BuildId();
    payload["enemies"] = enemies;

    SendJsonToRemote(payload);
}

// Sends the actors that this client controls in place of the authority: in the
// hands of its player, in a conversation with it, or looking at it.
void MMOnline::SendPacket_Carried() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || ownClientId == 0 || !HasOtherPlayerInScene()) {
        return;
    }

    // The last list is empty, so the others know that the player is done.
    UpdateOwnCarried();
    if (sOwnCarried.empty() && !sSentCarried) {
        return;
    }
    sSentCarried = !sOwnCarried.empty();

    nlohmann::json payload;
    payload["type"] = ENEMY_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["build"] = ActorSync::BuildId();
    payload["carried"] = true;
    payload["enemies"] = nlohmann::json::array();
    for (const auto& [actor, until] : sOwnCarried) {
        payload["enemies"].push_back(EnemyToJson(actor, HomeOf(actor)));
    }
    SendJsonToRemote(payload);
}

void MMOnline::SendEnemySpawns() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || ownClientId == 0) {
        return;
    }

    // Only the room master sends enemy spawns. The other clients only show
    // what it sends.
    if (!IsEnemyRoomMaster()) {
        return;
    }

    // The enemies of this frame, with the spawn point of each one. Every client
    // needs the spawn point: it names the enemy in every packet. A dead actor
    // must leave the maps, because a new actor can get the same address.
    std::set<Actor*> current;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr) {
            continue;
        }
        current.insert(actor);
    }

    for (auto it = sSpawnSentMs.begin(); it != sSpawnSentMs.end();) {
        it = (current.find(it->first) == current.end()) ? sSpawnSentMs.erase(it) : std::next(it);
    }

    // With no other player in the scene the spawns are not needed. Forget the
    // actors, so the next player who joins gets the enemies that are here now.
    if (!HasOtherPlayerInScene()) {
        sSpawnSentMs.clear();
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr) {
        return;
    }

    // The reference points are the other players in this room, not this player.
    // The other player can stand next to an enemy while this machine is far
    // away. Only the other player needs that spawn.
    constexpr size_t MAX_POINTS = 8;
    Vec3f points[MAX_POINTS];
    size_t pointCount = 0;
    for (const auto& [clientId, client] : clients) {
        if (client.self || clientId == ownClientId || !client.online || !client.isSaveLoaded) {
            continue;
        }
        if (client.sceneNum != (s16)gPlayState->sceneId || client.roomNum != (s8)gPlayState->roomCtx.curRoom.num) {
            continue;
        }
        if (pointCount >= MAX_POINTS) {
            break;
        }
        points[pointCount++] = client.posRot.pos;
    }
    // No position from the other player yet. Use this player, so a spawn near
    // this machine is not lost.
    if (pointCount == 0) {
        points[pointCount++] = local->actor.world.pos;
    }

    constexpr f32 MAX_DIST_SQ = 2000.0f * 2000.0f;
    constexpr int MAX_SPAWNS_PER_TICK = 8;
    // A spawn is repeated until it is this old. A single send can be lost: the
    // server drops it for a client that has no scene yet, and a follower drops
    // it during a cutscene.
    constexpr int64_t RESEND_MS = 3000;
    int64_t nowMs = NowMs();
    int sent = 0;

    for (Actor* actor : current) {
        auto known = sSpawnSentMs.find(actor);
        if (known != sSpawnSentMs.end() && (nowMs - known->second) < RESEND_MS) {
            continue;
        }

        // Not sent, so the actor stays unmarked. A later tick sends it.
        bool near = false;
        for (size_t i = 0; i < pointCount; i++) {
            f32 dx = actor->world.pos.x - points[i].x;
            f32 dz = actor->world.pos.z - points[i].z;
            if ((dx * dx) + (dz * dz) <= MAX_DIST_SQ) {
                near = true;
                break;
            }
        }
        if (!near) {
            continue;
        }
        // The rest waits for the next tick, so no enemy is passed over.
        if (sent >= MAX_SPAWNS_PER_TICK) {
            break;
        }

        SendPacket_EnemySpawn(actor);
        sSpawnSentMs[actor] = nowMs;
        sent++;
    }
}

void MMOnline::SendPacket_EnemySpawn(Actor* actor) {
    nlohmann::json payload;
    payload["type"] = ENEMY_SPAWN;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)actor->params;
    // The spawn point from scene load names the enemy. The live home position
    // moves with the enemy, so it must not go out here: the receiver would
    // save it as the name of the enemy and then report it back as a new one.
    auto homeIt = sEnemyHome.find(actor);
    payload["home"] = Vec3fToJson(homeIt != sEnemyHome.end() ? homeIt->second.pos : actor->home.pos);
    payload["pos"] = Vec3fToJson(actor->world.pos);
    payload["rot"] =
        nlohmann::json::array({ (int)actor->shape.rot.x, (int)actor->shape.rot.y, (int)actor->shape.rot.z });
    payload["health"] = (int)actor->colChkInfo.health;

    MMO_DEBUG_LOG("[MMOnline] Enemy spawn sent: id {} at ({:.0f},{:.0f},{:.0f})", actor->id, actor->world.pos.x,
                  actor->world.pos.y, actor->world.pos.z);
    SendJsonToRemote(payload);
}

// MARK: - Incoming

void MMOnline::HandlePacket_AllClientState(nlohmann::json& payload) {
    if (!payload.contains("state") || !payload["state"].is_array()) {
        return;
    }

    std::map<uint32_t, MMOnlineClientState> updated;

    for (auto& entry : payload["state"]) {
        uint32_t clientId = entry.value("clientId", 0u);
        if (clientId == 0) {
            continue;
        }

        MMOnlineClientState& client = updated[clientId];
        client.clientId = clientId;
        client.name = entry.value("name", std::string("Player"));
        client.room = entry.value("room", std::string("default"));
        client.version = entry.value("version", std::string(""));
        client.online = entry.value("online", false);
        client.self = entry.value("self", false);
        client.isSaveLoaded = entry.value("isSaveLoaded", false);
        client.sceneNum = (s16)entry.value("sceneNum", -1);
        client.roomNum = (s8)entry.value("roomNum", -1);
        client.entranceIndex = entry.value("entranceIndex", 0);
        client.form = (u8)entry.value("form", (int)PLAYER_FORM_HUMAN);

        if (client.self) {
            if (ownClientId != 0 && ownClientId != clientId) {
                // A new client id means a new session. The enemy home
                // positions of the old session must not be used.
                ResetEnemySyncState();
            }
            ownClientId = clientId;
        }

        auto existing = clients.find(clientId);
        if (existing != clients.end()) {
            // Keep the realtime fields that ALL_CLIENT_STATE does not carry.
            client.posRot = existing->second.posRot;
            std::copy(std::begin(existing->second.joints), std::end(existing->second.joints),
                      std::begin(client.joints));
            client.puppet = existing->second.puppet;
            client.hookTip = existing->second.hookTip;
            client.hookActive = existing->second.hookActive;
            client.frozenActors = existing->second.frozenActors;
        }
    }

    // Any client that the server no longer lists is gone. Kill its puppet
    // before the map is replaced, or the actor would stay in the scene and
    // look like a duplicate of the player after a reconnect.
    for (auto& [clientId, client] : clients) {
        if (updated.find(clientId) == updated.end()) {
            KillPuppetForClient(clientId);
        }
    }

    // Mark this machine's own entry as self, even if the server flag says
    // otherwise. This keeps a local puppet of yourself from spawning.
    if (ownClientId != 0) {
        auto self = updated.find(ownClientId);
        if (self != updated.end()) {
            self->second.self = true;
        } else {
            ownClientId = 0;
        }
    }

    clients = std::move(updated);

    // Always refresh. This also brings puppets back after a reconnect, when
    // neither the scene nor the client set changes from this side.
    RefreshPuppets();
}

void MMOnline::HandlePacket_UpdateClientState(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || !payload.contains("state")) {
        return;
    }

    auto& state = payload["state"];
    MMOnlineClientState& client = clients[clientId];
    client.clientId = clientId;
    client.name = state.value("name", client.name);
    client.room = state.value("room", client.room);
    client.version = state.value("version", client.version);
    client.online = state.value("online", client.online);
    client.isSaveLoaded = state.value("isSaveLoaded", false);

    s16 previousScene = client.sceneNum;
    client.sceneNum = (s16)state.value("sceneNum", -1);
    client.roomNum = (s8)state.value("roomNum", -1);
    client.entranceIndex = state.value("entranceIndex", 0);
    client.form = (u8)state.value("form", (int)PLAYER_FORM_HUMAN);

    if (previousScene != client.sceneNum) {
        RefreshPuppets();
    }
}

void MMOnline::HandlePacket_PlayerUpdate(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    uint32_t targetId = payload.value("targetClientId", 0u);

    // The server routes per target. Ignore anything else.
    if (targetId != 0 && ownClientId != 0 && targetId != ownClientId) {
        return;
    }

    if (clientId == 0) {
        return;
    }

    MMOnlineClientState& client = clients[clientId];
    client.clientId = clientId;

    s16 previousScene = client.sceneNum;
    client.sceneNum = (s16)payload.value("sceneNum", client.sceneNum);
    client.roomNum = (s8)payload.value("roomNum", client.roomNum);
    client.entranceIndex = payload.value("entranceIndex", client.entranceIndex);
    client.form = (u8)payload.value("form", (int)client.form);
    client.modelGroup = (u8)payload.value("modelGroup", 0);
    client.currentMask = (u8)payload.value("mask", 0);
    client.frozenActors = (u8)payload.value("frozen", 0);
    client.sword = (u8)payload.value("sword", (int)client.sword);
    client.shield = (u8)payload.value("shield", (int)client.shield);
    if (payload.contains("hook") && payload["hook"].is_array()) {
        client.hookTip = JsonToVec3f(payload["hook"], client.hookTip);
        client.hookActive = true;
    } else {
        client.hookActive = false;
    }

    if (payload.contains("pos")) {
        client.posRot.pos = JsonToVec3f(payload["pos"], client.posRot.pos);
    }
    if (payload.contains("rot")) {
        client.posRot.rot = JsonToVec3s(payload["rot"], client.posRot.rot);
    }
    if (payload.contains("prevTransl")) {
        client.prevTransl = JsonToVec3s(payload["prevTransl"], client.prevTransl);
    }

    if (payload.contains("pose") && payload["pose"].is_object()) {
        const auto& pose = payload["pose"];
        client.pose.flags1 = pose.value("flags1", 0u) & MMOnline::DrawStateFlags1;
        client.pose.flags3 = pose.value("flags3", 0u) & MMOnline::DrawStateFlags3;
        client.pose.trail = (u8)pose.value("trail", 0);
        client.pose.sink = pose.value("sink", 0.0f);
        client.pose.barrier = (s16)pose.value("barrier", 0);
        client.pose.rollAngle = (s16)pose.value("angle", 0);
        client.pose.spikes = (s16)pose.value("spikes", 0);
        client.pose.rollAxis = (s16)pose.value("axis", 0);
        client.pose.tilt = (s16)pose.value("tilt", 0);
        client.pose.barrierRoll = (s16)pose.value("barrierRoll", 0);
        client.pose.charge = (s16)pose.value("charge", 0);
        client.pose.anim = (u8)pose.value("anim", 0);
        client.pose.animFrame = pose.value("frame", 0.0f);
        ReadFloats(pose, "scales", client.pose.scales);
        ReadFloats(pose, "values", client.pose.values);
        client.pose.twist = (s16)pose.value("twist", 0);
        client.pose.velocityY = pose.value("velY", 0.0f);
        client.pose.headRot = JsonToVec3s(pose.value("head", nlohmann::json()), Vec3s{});
        client.pose.upperRot = JsonToVec3s(pose.value("upper", nlohmann::json()), Vec3s{});
        client.pose.heldItem = (s8)pose.value("held", 0);
        client.pose.item = (s8)pose.value("item", 0);
        client.pose.stretch = std::clamp(pose.value("stretch", 0.0f), -2.0f, 2.0f);
        client.pose.length = std::clamp(pose.value("length", 0.0f), -2.0f, 2.0f);
        client.pose.swing = (u8)pose.value("swing", 0);
        client.pose.swingAnim = (s8)pose.value("swingAnim", 0);
        client.pose.combo = (s8)pose.value("combo", 0);
        client.pose.trailDuration = (u8)pose.value("trailDuration", 0);
    }

    ReadPlayerEffects(payload, client);
    RemoteAudio::ReadFromPayload(payload, client);

    client.textActive = false;
    if (payload.contains("text") && payload["text"].is_object()) {
        const auto& text = payload["text"];
        if (text.value("build", 0u) == ActorSync::BuildId() && text.contains("npc") && text.contains("state") &&
            ActorSync::DecodeBytes(text["state"], &client.text, sizeof(client.text))) {
            client.textNpcPos = JsonToVec3f(text["npc"], client.posRot.pos);
            client.textTimeMs = NowMs();
            client.textActive = true;
        }
    }

    if (payload.contains("joints") && payload["joints"].is_array()) {
        const auto& joints = payload["joints"];
        int count = std::min((int)joints.size() / 3, (int)PLAYER_LIMB_MAX);
        for (int i = 0; i < count; i++) {
            client.joints[i].x = (s16)joints[i * 3].get<s32>();
            client.joints[i].y = (s16)joints[i * 3 + 1].get<s32>();
            client.joints[i].z = (s16)joints[i * 3 + 2].get<s32>();
        }
    }

    if (previousScene != client.sceneNum) {
        RefreshPuppets();
    }
}

// Reads a list that EnemyToJson made.
static std::vector<MMOnlineEnemyState> ParseSyncList(const nlohmann::json& entries, bool sameBuild) {
    std::vector<MMOnlineEnemyState> list;
    for (const auto& entry : entries) {
        MMOnlineEnemyState state;
        try {
            if (EnemyFromJson(entry, sameBuild, state)) {
                list.push_back(std::move(state));
            }
        } catch (const nlohmann::json::exception&) {
            // For example a NaN, which arrives as null. The other actors are
            // still good.
        }
    }
    return list;
}

void MMOnline::HandlePacket_NpcUpdate(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId || gPlayState == nullptr) {
        return;
    }

    // Drop the list when the sender is not in this scene any more.
    if (payload.value("sceneNum", -1) != (int)gPlayState->sceneId) {
        remoteNpcs.erase(clientId);
        return;
    }

    if (!payload.contains("npcs") || !payload["npcs"].is_array()) {
        return;
    }

    remoteNpcTimeMs[clientId] = NowMs();

    remoteNpcs[clientId] = ParseSyncList(payload["npcs"], payload.value("build", 0u) == ActorSync::BuildId());
}

// The lowest client id in this scene, or in this scene and room, that updates
// the actors. The lowest id wins, so all clients agree on one copy of each actor
// and do not fight over it. A client whose actors stand still is passed over,
// unless that is true for every client.
uint32_t MMOnline::LowestActiveClientId(bool sameRoom, u8 frozenMask) const {
    if (gPlayState == nullptr || ownClientId == 0) {
        // Without our own id we cannot tell if we are the authority, so never
        // follow anybody.
        return 0;
    }

    // The server must list us. When our own entry is missing, another client
    // would look like the lowest id by mistake, and we would follow positions
    // that are not ours to follow.
    if (clients.find(ownClientId) == clients.end()) {
        return 0;
    }

    // The map is sorted by id, so the first match is the lowest. Our own entry
    // is judged by the local game state, not by the state the server remembers
    // for us, because that copy can be old.
    uint32_t lowest = 0;
    for (const auto& [clientId, client] : clients) {
        bool usable;
        u8 frozen;
        if (clientId == ownClientId) {
            usable = IsSaveLoaded();
            frozen = sOwnFrozenActors;
        } else {
            usable = client.online && client.isSaveLoaded && client.sceneNum == gPlayState->sceneId &&
                     (!sameRoom || client.roomNum == gPlayState->roomCtx.curRoom.num);
            frozen = client.frozenActors;
        }

        if (!usable) {
            continue;
        }
        if (!(frozen & frozenMask)) {
            return clientId;
        }
        if (lowest == 0) {
            lowest = clientId;
        }
    }

    return lowest;
}

// The client that drives the NPCs of this scene.
uint32_t MMOnline::AuthorityClientId() const {
    return LowestActiveClientId(false, MMONLINE_FROZEN_NPCS);
}

// The room master for the enemies: it runs the enemy AI, sends their state,
// spawns and deaths. All other clients in the room only show what it sends.
uint32_t MMOnline::RoomAuthorityClientId() const {
    return LowestActiveClientId(true, MMONLINE_FROZEN_ENEMIES);
}

void MMOnline::UpdateActorAuthority() {
    // The same conditions that stop Actor_UpdateAll, and the player states that
    // freeze each category there (sCategoryFreezeMasks).
    constexpr u32 NPC_FREEZE = PLAYER_STATE1_2 | PLAYER_STATE1_DEAD | PLAYER_STATE1_200;
    constexpr u32 ENEMY_FREEZE =
        NPC_FREEZE | PLAYER_STATE1_TALKING | PLAYER_STATE1_10000000 | PLAYER_STATE1_20000000;
    // After a pause this machine follows for a little longer. Its actors are
    // then up to date before it runs them again.
    constexpr int64_t TAKE_BACK_MS = 400;

    u8 frozen = 0;
    if (IsSaveLoaded()) {
        u32 playerState = GET_PLAYER(gPlayState)->stateFlags1;
        bool all = gPlayState->pauseCtx.state != PAUSE_STATE_OFF || gPlayState->csCtx.state != CS_STATE_IDLE ||
                   gPlayState->haltAllActors || gPlayState->soaringCsOrSoTCsPlaying;
        if (all || (playerState & ENEMY_FREEZE)) {
            frozen |= MMONLINE_FROZEN_ENEMIES;
        }
        if (all || (playerState & NPC_FREEZE)) {
            frozen |= MMONLINE_FROZEN_NPCS;
        }
    }

    int64_t now = NowMs();
    sOwnFrozenActors = 0;
    for (u8 bit : { MMONLINE_FROZEN_ENEMIES, MMONLINE_FROZEN_NPCS }) {
        int64_t& until = sFrozenUntilMs[bit == MMONLINE_FROZEN_NPCS];
        if (frozen & bit) {
            until = now + TAKE_BACK_MS;
        }
        if (now < until) {
            sOwnFrozenActors |= bit;
        }
    }

    // A list that the new authority sent before its own pause is old. Applying
    // it would move the actors back.
    constexpr int64_t FRESH_MS = 200;
    uint32_t npcAuthority = AuthorityClientId();
    if (npcAuthority != sNpcSync.lastAuthority) {
        sNpcSync.lastAuthority = npcAuthority;
        MMO_DEBUG_LOG("[MMOnline] NPC authority is client {}", npcAuthority);
        auto stamp = remoteNpcTimeMs.find(npcAuthority);
        if (stamp != remoteNpcTimeMs.end() && (now - stamp->second) > FRESH_MS) {
            remoteNpcs.erase(npcAuthority);
        }
    }

    uint32_t master = RoomAuthorityClientId();
    if (master != sEnemySync.lastMaster) {
        sEnemySync.lastMaster = master;
        MMO_DEBUG_LOG("[MMOnline] Enemy master is client {}", master);
        auto stamp = remoteEnemyTimeMs.find(master);
        if (stamp != remoteEnemyTimeMs.end() && (now - stamp->second) > FRESH_MS) {
            remoteEnemies.erase(master);
        }
        if (master == ownClientId) {
            // These belong to a follower. Left over, they would report old
            // damage as a new hit the next time this machine follows.
            sEnemySyncedHealth.clear();
            sLocalHitUntilMs.clear();
            sLocalKills.clear();
        }
    }
}

// True when this client controls the actor, so it must not follow the packet. A
// player who holds the actor or talks to it keeps it. A player who only let go of
// it or stands next to it gives way to one who holds it.
static bool YieldsToOwnPlayer(Actor* actor, const MMOnlineEnemyState& state) {
    if (state.carry == MMONLINE_CARRY_HELD && actor->category == ACTORCAT_NPC) {
        sHeldByOthersMs[actor] = NowMs();
    }
    if (IsHeldByLocalPlayer(actor) || IsBusyWithLocalPlayer(actor)) {
        return true;
    }
    if (sOwnCarried.find(actor) == sOwnCarried.end()) {
        return false;
    }
    if (state.carry != MMONLINE_CARRY_HELD) {
        return true;
    }
    sOwnCarried.erase(actor);
    return false;
}

void MMOnline::ApplyRemoteNpcs() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    // The authority can have a higher id than this client while this client is
    // paused.
    uint32_t authority = AuthorityClientId();
    if (authority == 0 || ownClientId == 0 || authority == ownClientId) {
        return;
    }

    auto list = remoteNpcs.find(authority);
    if (list == remoteNpcs.end()) {
        return;
    }

    auto stamp = remoteNpcTimeMs.find(authority);
    if (stamp == remoteNpcTimeMs.end() || (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS) {
        return;
    }

    // Do not move NPCs while a cutscene plays.
    if (gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    // Safety limits. Bad or old data must not throw an NPC across the map.
    constexpr f32 MAX_SYNC_DIST = 3000.0f;  // skip targets further away than this
    constexpr f32 MAX_COORD = 20000.0f;     // anything bigger is junk

    // Counters for the one debug log line of this second.
    uint32_t matched = 0;
    uint32_t moved = 0;
    uint32_t skippedFar = 0;
    uint32_t skippedHome = 0;

    std::set<Actor*> taken;
    for (MMOnlineEnemyState& npc : list->second) {
        // The comparison is false for NaN, so it rejects that too.
        if (!(fabsf(npc.pos.x) <= MAX_COORD && fabsf(npc.pos.y) <= MAX_COORD && fabsf(npc.pos.z) <= MAX_COORD)) {
            continue;
        }

        // Pick the actor by its spawn point, like an enemy. Its position is not
        // a name: two NPCs can pass each other.
        Actor* best = FindByHome(npc.id, npc.params, npc.home, ACTORCAT_NPC, SAME_HOME_DIST);
        if (best == nullptr || !taken.insert(best).second) {
            skippedHome++;
            continue;
        }

        matched++;

        // A target further than the limit is treated as bad data, not as a
        // move. This also keeps a wrong actor match from a teleport.
        f32 distSq = DistSqXZ(best->world.pos, npc.pos) + SQ(best->world.pos.y - npc.pos.y);
        if (distSq > (MAX_SYNC_DIST * MAX_SYNC_DIST)) {
            skippedFar++;
            continue;
        }

        if (YieldsToOwnPlayer(best, npc)) {
            continue;
        }

        if (distSq > 0.0f) {
            moved++;
        }

        if (sUpdatedActors.find(best) == sUpdatedActors.end()) {
            ApplyNpcState(best, npc, best->world.pos);
        }
        FollowedEnemy followed;
        followed.id = best->id;
        followed.state = npc;
        sFollowedNpcs[best] = followed;
        npc.fresh = false;
    }

    int64_t nowMs = NowMs();
    if ((nowMs - sNpcSync.lastLogMs) < 1000 || matched == 0) {
        return;
    }

    sNpcSync.lastLogMs = nowMs;

    MMO_DEBUG_LOG("[MMOnline] NPC poses {}/{} ai {}/{}", sNpcPoseMatched, sNpcPoseChecked, sNpcStateApplied,
                  sNpcStateReceived);
    sNpcPoseMatched = sNpcPoseChecked = sNpcStateApplied = sNpcStateReceived = 0;
    MMO_DEBUG_LOG("[MMOnline] NPC sync: client {} matched {} moved {} skippedFar {} skippedHome {} clock 0x{:04X} day {}",
                  authority, matched, moved, skippedFar, skippedHome, gSaveContext.save.time,
                  (int)gSaveContext.save.day);
}

void MMOnline::HandlePacket_EnemyUpdate(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId || gPlayState == nullptr) {
        return;
    }

    // Only the room master sends enemy state. Every other client may send the
    // actors that its player carries.
    bool carried = payload.value("carried", false);
    uint32_t master = RoomAuthorityClientId();
    if (!carried && (master == 0 || master == ownClientId || clientId != master)) {
        return;
    }

    std::map<uint32_t, std::vector<MMOnlineEnemyState>>& lists = carried ? remoteCarried : remoteEnemies;

    // Drop the list when the sender is not in this room any more. The saved
    // home positions are pruned against the local actors every frame, so they
    // need no reset here.
    // A carried actor can be in another room of the scene.
    bool here = carried ? payload.value("sceneNum", -1) == (int)gPlayState->sceneId : SameRoom(payload);
    if (!here) {
        lists.erase(clientId);
        return;
    }

    if (!payload.contains("enemies") || !payload["enemies"].is_array()) {
        return;
    }

    if (carried) {
        remoteCarriedTimeMs[clientId] = NowMs();
    } else {
        remoteEnemyTimeMs[clientId] = NowMs();
    }

    lists[clientId] = ParseSyncList(payload["enemies"], payload.value("build", 0u) == ActorSync::BuildId());
}

// Lifts or throws the copy of a prop that another player carries. Returns true
// while the copy has to follow the packets.
static bool ApplyRemoteProp(Actor* actor, MMOnlineEnemyState& state, uint32_t clientId) {
    auto prop = sRemoteProps.find(actor);

    if (state.carry == MMONLINE_CARRY_HELD) {
        if (prop == sRemoteProps.end() || !prop->second.held) {
            if (actor->parent != nullptr) {
                return false;
            }
            MMO_DEBUG_LOG("[MMOnline] Prop lifted: id {} home ({:.0f},{:.0f})", actor->id, state.home.x, state.home.z);
            prop = sRemoteProps.try_emplace(actor).first;
            prop->second.id = actor->id;
            prop->second.clientId = clientId;
            prop->second.held = true;
            actor->parent = &sRemoteHands;
        }
        prop->second.seen = true;
        return true;
    }

    if (prop != sRemoteProps.end() && prop->second.held) {
        MMO_DEBUG_LOG("[MMOnline] Prop thrown: id {} at ({:.0f},{:.0f},{:.0f}) speed {:.1f}", actor->id, state.pos.x,
                      state.pos.y, state.pos.z, state.speed);
        // From here the copy flies and breaks by itself.
        ApplyEnemyState(actor, state, state.pos);
        ReleaseRemoteProp(actor, prop->second);
    }
    // A cucco walks on after the throw, so it keeps following.
    return actor->id == ACTOR_EN_NIW;
}

// The actors that another client controls. This runs on every client, also on the
// authority.
void MMOnline::ApplyRemoteCarried() {
    if (gPlayState == nullptr || !IsSaveLoaded() || gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    for (auto it = sRemoteProps.begin(); it != sRemoteProps.end();) {
        auto home = sEnemyHome.find(it->first);
        if (home == sEnemyHome.end() || home->second.id != it->second.id) {
            it = sRemoteProps.erase(it);
            continue;
        }
        it->second.seen = false;
        ++it;
    }

    constexpr f32 MAX_COORD = 20000.0f;
    for (auto& [clientId, list] : remoteCarried) {
        auto stamp = remoteCarriedTimeMs.find(clientId);
        if (stamp == remoteCarriedTimeMs.end() || (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS) {
            continue;
        }

        for (MMOnlineEnemyState& state : list) {
            // The comparison is false for NaN, so it rejects that too.
            if (!(fabsf(state.pos.x) <= MAX_COORD && fabsf(state.pos.y) <= MAX_COORD &&
                  fabsf(state.pos.z) <= MAX_COORD)) {
                continue;
            }

            Actor* actor = FindSyncedByHome(state.id, state.params, state.home);
            if (actor == nullptr || YieldsToOwnPlayer(actor, state)) {
                continue;
            }

            if (IsCarryProp(actor) && !ApplyRemoteProp(actor, state, clientId)) {
                continue;
            }

            bool isNpc = actor->category == ACTORCAT_NPC;
            if (sUpdatedActors.find(actor) == sUpdatedActors.end()) {
                if (isNpc) {
                    ApplyNpcState(actor, state, actor->world.pos);
                } else {
                    ApplyEnemyState(actor, state, actor->world.pos);
                }
            }
            FollowedEnemy followed;
            followed.id = actor->id;
            followed.state = state;
            followed.carried = true;
            (isNpc ? sFollowedNpcs : sFollowedEnemies)[actor] = followed;
            state.fresh = false;
        }
    }

    // The prop broke on the other machine, or the player left. The copy falls from
    // where it is. A player whose game only hangs for a moment keeps the prop.
    for (auto& [actor, prop] : sRemoteProps) {
        if (!prop.held || prop.seen) {
            continue;
        }
        auto client = clients.find(prop.clientId);
        bool here = client != clients.end() && client->second.online && client->second.isSaveLoaded &&
                    client->second.sceneNum == gPlayState->sceneId;
        auto stamp = remoteCarriedTimeMs.find(prop.clientId);
        bool hangs = stamp != remoteCarriedTimeMs.end() && (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS;
        if (!here || !hangs) {
            MMO_DEBUG_LOG("[MMOnline] Prop dropped: id {}", actor->id);
            ReleaseRemoteProp(actor, prop);
        }
    }
}

void MMOnline::ApplyRemoteEnemies() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    if (ownClientId == 0) {
        return;
    }

    // Only the room master drives the enemies. Its machine runs the enemy AI
    // from the local game, so there is nothing to apply there.
    uint32_t master = RoomAuthorityClientId();
    if (master == 0 || master == ownClientId) {
        return;
    }

    // Do not move enemies while a cutscene plays.
    if (gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    for (auto it = sLocalKills.begin(); it != sLocalKills.end();) {
        it = (sEnemyHome.find(*it) == sEnemyHome.end()) ? sLocalKills.erase(it) : std::next(it);
    }
    int64_t now = NowMs();
    for (auto it = sLocalHitUntilMs.begin(); it != sLocalHitUntilMs.end();) {
        it = (now >= it->second || sEnemyHome.find(it->first) == sEnemyHome.end()) ? sLocalHitUntilMs.erase(it)
                                                                                  : std::next(it);
    }

    auto list = remoteEnemies.find(master);
    auto stamp = remoteEnemyTimeMs.find(master);
    if (list == remoteEnemies.end() || stamp == remoteEnemyTimeMs.end() ||
        (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS) {
        return;
    }

    // Same safety limits as the NPC sync. Bad data must not teleport an enemy.
    constexpr f32 MAX_SYNC_DIST = 3000.0f;  // skip targets further away than this
    constexpr f32 MAX_COORD = 20000.0f;     // anything bigger is junk

    uint32_t matched = 0;
    uint32_t moved = 0;
    uint32_t skippedFar = 0;
    uint32_t skippedMatch = 0;

    // The first enemy that this machine applied, for the log.
    Actor* firstActor = nullptr;
    const MMOnlineEnemyState* firstEnemy = nullptr;

    for (MMOnlineEnemyState& enemy : list->second) {
        if (!std::isfinite(enemy.pos.x) || !std::isfinite(enemy.pos.y) || !std::isfinite(enemy.pos.z)) {
            continue;
        }
        if ((fabsf(enemy.pos.x) > MAX_COORD) || (fabsf(enemy.pos.y) > MAX_COORD) ||
            (fabsf(enemy.pos.z) > MAX_COORD)) {
            continue;
        }
        if (!std::isfinite(enemy.home.x) || !std::isfinite(enemy.home.y) || !std::isfinite(enemy.home.z)) {
            skippedMatch++;
            continue;
        }

        // Pick the actor by its spawn point, never by its position or by a
        // number in a list. Two clients that have a different set of enemies
        // still agree on the spawn points that both of them have.
        Actor* best = FindSyncedByHome(enemy.id, enemy.params, enemy.home);
        if (best == nullptr) {
            skippedMatch++;
            continue;
        }

        f32 cdx = best->world.pos.x - enemy.pos.x;
        f32 cdy = best->world.pos.y - enemy.pos.y;
        f32 cdz = best->world.pos.z - enemy.pos.z;
        f32 bestDist = (cdx * cdx) + (cdy * cdy) + (cdz * cdz);

        matched++;

        if (bestDist > (MAX_SYNC_DIST * MAX_SYNC_DIST)) {
            skippedFar++;
            continue;
        }

        if (firstActor == nullptr) {
            firstActor = best;
            firstEnemy = &enemy;
        }

        if (bestDist > 0.0f) {
            moved++;
        }

        if (YieldsToOwnPlayer(best, enemy)) {
            continue;
        }

        // The update did not run in the last frame, so do its part here.
        bool localHit = sLocalHitUntilMs.find(best) != sLocalHitUntilMs.end();
        if (!localHit && best->update != nullptr && sUpdatedActors.find(best) == sUpdatedActors.end()) {
            if (best->category == ACTORCAT_ENEMY) {
                SyncEnemyHealth(best, enemy);
            }
            ApplyEnemyState(best, enemy, best->world.pos);
        }

        sFollowedEnemies[best] = FollowedEnemy{ best->id, enemy };
        enemy.fresh = false;
    }

    int64_t nowMs = NowMs();
    if ((nowMs - sEnemySync.lastLogMs) < 1000 || matched == 0) {
        return;
    }

    sEnemySync.lastLogMs = nowMs;

    if (firstActor == nullptr || firstEnemy == nullptr) {
        MMO_DEBUG_LOG("[MMOnline] Enemy sync: master {} matched {} moved {} skippedFar {} skippedHome {}", master,
                      matched, moved, skippedFar, skippedMatch);
        return;
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy sync: master {} matched {} moved {} skippedFar {} skippedHome {} first id {} home {:.0f} hp {} poses {}/{} ai {} at ({:.0f},{:.0f},{:.0f}) target ({:.0f},{:.0f},{:.0f})",
                  master, matched, moved, skippedFar, skippedMatch, firstEnemy->id, firstEnemy->home.x,
                  (int)firstActor->colChkInfo.health, sPoseMatched, sPoseChecked, sBehaviorApplied, firstActor->world.pos.x,
                  firstActor->world.pos.y, firstActor->world.pos.z, firstEnemy->pos.x, firstEnemy->pos.y,
                  firstEnemy->pos.z);
    sPoseMatched = sPoseChecked = sBehaviorApplied = 0;
}

void MMOnline::BeginActorSyncFrame() {
    // The draw of this frame is done, so the pose of an actor is now the one
    // that was on the screen.
    bool debug = DebugLogsEnabled() && gPlayState != nullptr;

    sUpdatedActors.clear();
    for (auto& [actor, followed] : sFollowedEnemies) {
        if (!followed.updated) {
            continue;
        }
        sUpdatedActors.insert(actor);
        if (debug && followed.posed && actor->update != nullptr && !followed.state.skeletons.empty()) {
            sPoseChecked++;
            sPoseMatched += ActorSync::HasPose(actor, followed.state.skeletons) ? 1 : 0;
        }
    }
    for (auto& [actor, followed] : sFollowedNpcs) {
        if (!followed.updated) {
            continue;
        }
        sUpdatedActors.insert(actor);
        if (debug && followed.posed && actor->update != nullptr && !followed.state.skeletons.empty()) {
            sNpcPoseChecked++;
            sNpcPoseMatched += ActorSync::HasPose(actor, followed.state.skeletons) ? 1 : 0;
        }
    }
    // The matches are made again every frame, so no actor stays in the list
    // after it is gone or after the connection is lost.
    sFollowedEnemies.clear();
    sFollowedNpcs.clear();
    sRunsEnemiesForOthers = false;
    if (gPlayState != nullptr && MMOnline::Instance != nullptr && MMOnline::Instance->isConnected) {
        RecordHomes();
    }
}

void MMOnline::WakeActorsNearRemotePlayers() {
    sRemoteTargets.clear();
    sRunsEnemiesForOthers = false;
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    // A prop that another player lifts, throws or hits has to react, also when
    // this camera does not see it.
    for (auto it = sRemoteProps.begin(); it != sRemoteProps.end();) {
        auto& [actor, prop] = *it;
        auto home = sEnemyHome.find(actor);
        if (home == sEnemyHome.end() || home->second.id != prop.id) {
            it = sRemoteProps.erase(it);
        } else if (prop.held || NowMs() < prop.awakeUntilMs) {
            actor->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
            ++it;
        } else {
            if (prop.noAttack) {
                PropCollider(actor)->atFlags |= AT_ON;
            }
            it = sRemoteProps.erase(it);
        }
    }

    for (const auto& [clientId, client] : clients) {
        if (client.self || clientId == ownClientId || !client.online || !client.isSaveLoaded ||
            client.sceneNum != gPlayState->sceneId) {
            continue;
        }
        const Vec3f& pos = client.posRot.pos;
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) {
            continue;
        }
        bool sameRoom = client.roomNum == gPlayState->roomCtx.curRoom.num;
        sRemoteTargets.push_back(
            RemoteTarget{ clientId, pos, sameRoom, (client.frozenActors & MMONLINE_FROZEN_ENEMIES) != 0, client.puppet });
        sRunsEnemiesForOthers = sRunsEnemiesForOthers || sameRoom;
    }
    sRunsEnemiesForOthers = sRunsEnemiesForOthers && IsEnemyRoomMaster();

    // The draw of this frame has set the flag for this camera. The next update
    // reads it, and the next draw sets it again.
    auto wake = [](u8 category, bool onlySameRoom, f32 maxDistSq) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            for (const RemoteTarget& target : sRemoteTargets) {
                if ((target.sameRoom || !onlySameRoom) && DistSqXZ(actor->world.pos, target.pos) <= maxDistSq) {
                    actor->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
                    break;
                }
            }
        }
    };
    if (sRunsEnemiesForOthers) {
        wake(ACTORCAT_ENEMY, true, ENEMY_SYNC_DIST_SQ);
        for (const auto& [actor, home] : sEnemyHome) {
            if (actor->category == ACTORCAT_PROP && IsEnemyOrCucco(actor)) {
                actor->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
            }
        }
    }
    if (!sRemoteTargets.empty() && AuthorityClientId() == ownClientId) {
        wake(ACTORCAT_NPC, false, NPC_SYNC_DIST_SQ);
    }
}

// While an enemy updates, the player it is after takes the place of the local
// player, so GET_PLAYER in its AI gives the right one.
extern "C" void MMOnline_BeginActorTarget(PlayState* play) {
    if (sUpdateTarget != nullptr) {
        sSavedPlayer = play->actorCtx.actorLists[ACTORCAT_PLAYER].first;
        play->actorCtx.actorLists[ACTORCAT_PLAYER].first = sUpdateTarget;
    }
}

extern "C" void MMOnline_EndActorTarget(PlayState* play) {
    if (sSavedPlayer != nullptr) {
        play->actorCtx.actorLists[ACTORCAT_PLAYER].first = sSavedPlayer;
        sSavedPlayer = nullptr;
    }
    sUpdateTarget = nullptr;
    sUpdatingNpc = nullptr;
}

// An NPC starts a text, a cutscene or a player action, or offers an item. From now
// on it belongs to this player.
extern "C" void MMOnline_NotifyNpcBusy(void) {
    if (sUpdatingNpc != nullptr) {
        sBusyNpcs[sUpdatingNpc] = NowMs() + NPC_BUSY_MS;
    }
}

// A textbox opens. It belongs to the actor that talks, or to the NPC that opened
// it in its own update.
extern "C" void MMOnline_NotifyTextbox(Actor* actor) {
    MMOnline_NotifyNpcBusy();
    sTextNpc = (actor != nullptr && actor->category == ACTORCAT_NPC) ? actor : sUpdatingNpc;
}

extern "C" void MMOnline_DrawRemoteText(PlayState* play, Gfx** gfxP) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->DrawRemoteText(play, gfxP);
    }
}

void MMOnline::DrawRemoteText(PlayState* play, Gfx** gfxP) {
    // This player must be this close to the NPC and to the player who talks to it.
    constexpr f32 TEXT_DIST_SQ = 500.0f * 500.0f;

    if (!isConnected || play != gPlayState || !IsSaveLoaded() || play->msgCtx.msgMode != MSGMODE_NONE ||
        play->pauseCtx.state != PAUSE_STATE_OFF || play->pauseCtx.bombersNotebookOpen ||
        play->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    auto distSq = [](const Vec3f& a, const Vec3f& b) { return SQ(a.x - b.x) + SQ(a.y - b.y) + SQ(a.z - b.z); };
    const Vec3f& own = GET_PLAYER(play)->actor.world.pos;
    const MMOnlineClientState* nearest = nullptr;
    f32 nearestSq = TEXT_DIST_SQ;
    for (const auto& [clientId, client] : clients) {
        if (client.self || clientId == ownClientId || !client.online || !client.isSaveLoaded || !client.textActive ||
            client.sceneNum != play->sceneId || (NowMs() - client.textTimeMs) > NPC_DATA_MAX_AGE_MS ||
            !(distSq(own, client.posRot.pos) <= TEXT_DIST_SQ)) {
            continue;
        }
        f32 npcSq = distSq(own, client.textNpcPos);
        if (npcSq <= nearestSq) {
            nearest = &client;
            nearestSq = npcSq;
        }
    }
    if (nearest == nullptr) {
        return;
    }

    u32 frame = play->state.frames;
    if (sShownText.clientId != nearest->clientId || frame - sShownText.lastFrame > 1) {
        sShownText.clientId = nearest->clientId;
        sShownText.frames = 0;
        MMO_DEBUG_LOG("[MMOnline] Showing the conversation of client {}", nearest->clientId);
    }
    sShownText.lastFrame = frame;
    Message_DrawCapturedText(play, gfxP, &nearest->text, sShownText.frames++);
}

bool MMOnline::BeforeActorUpdate(Actor* actor) {
    sUpdateTarget = nullptr;
    sUpdatingNpc = nullptr;

    if (actor->category == ACTORCAT_NPC) {
        auto npc = sFollowedNpcs.find(actor);
        if (npc != sFollowedNpcs.end() && npc->second.id == actor->id &&
            npc->second.state.carry == MMONLINE_CARRY_HELD && !IsBusyWithLocalPlayer(actor)) {
            ApplyNpcState(actor, npc->second.state, actor->prevPos);
            ActorSync::SetNpcCollision(actor);
            npc->second.posed = npc->second.updated = true;
            return false;
        }
        if (isConnected && !MMOnline_IsPuppetActor(actor)) {
            sUpdatingNpc = actor;
        }
        return true;
    }

    // The update is about to handle a hit on a prop. Repeat it on the copies of
    // the other players.
    if (actor->category == ACTORCAT_PROP && PropTable_Find(actor->id) != nullptr &&
        (PropCollider(actor)->acFlags & AC_HIT)) {
        ColliderElement* element = PropColliderElement(actor);
        if (element != nullptr && element->acHitElem != nullptr && !IsRemoteHit(element->acHitElem)) {
            SendPacket_PropHit(actor, element->acHitElem->atDmgInfo.dmgFlags);
        }
    }

    if (!IsEnemyOrCucco(actor)) {
        return true;
    }

    // A touch is always about the local player, because a puppet takes no
    // damage. The damage and the knockback must not go to a puppet.
    bool canTarget = ActorSync::CanTargetPuppet(actor) && !ActorSync::HasPlayerContact(actor);

    // Nobody can take an actor out of the hands of another player.
    auto carried = sFollowedEnemies.find(actor);
    if (carried != sFollowedEnemies.end() && carried->second.id == actor->id &&
        carried->second.state.carry == MMONLINE_CARRY_HELD) {
        constexpr f32 OUT_OF_REACH = 30000.0f;
        actor->xzDistToPlayer = OUT_OF_REACH;
        actor->xyzDistToPlayerSq = SQ(OUT_OF_REACH);
        return true;
    }

    if (sRunsEnemiesForOthers) {
        // The enemy goes after the nearest player.
        const RemoteTarget* nearest = nullptr;
        f32 nearestSq = actor->xyzDistToPlayerSq;
        for (const RemoteTarget& target : sRemoteTargets) {
            f32 distSq = DistSqXZ(actor->world.pos, target.pos) + SQ(target.pos.y - actor->world.pos.y);
            if (target.sameRoom && !target.frozen && distSq < nearestSq) {
                nearest = &target;
                nearestSq = distSq;
            }
        }

        if (!canTarget || nearest == nullptr) {
            sEnemyTargets.erase(actor);
            return true;
        }

        sEnemyTargets[actor] = nearest->clientId;
        actor->xzDistToPlayer = std::sqrt(DistSqXZ(actor->world.pos, nearest->pos));
        actor->playerHeightRel = nearest->pos.y - actor->world.pos.y;
        actor->xyzDistToPlayerSq = nearestSq;
        actor->yawTowardsPlayer = Math_Vec3f_Yaw(&actor->world.pos, (Vec3f*)&nearest->pos);
        sUpdateTarget = MMOnline_IsPuppetActor(nearest->puppet) ? nearest->puppet : nullptr;
        return true;
    }

    auto it = sFollowedEnemies.find(actor);
    if (it == sFollowedEnemies.end() || it->second.id != actor->id) {
        return true;
    }

    FollowedEnemy& followed = it->second;
    followed.wasHit = ActorSync::HasPendingHit(actor);

    // The AI of this copy must react to the same player as the room master's
    // copy. With its own distance it would start other actions, with their
    // sounds and projectiles, that the next packet then cancels.
    // When the enemy is after this player, the local distance is the right one.
    if (followed.state.hasTarget && followed.state.targetClientId != ownClientId && !OffersInteraction(actor) &&
        sLocalHitUntilMs.find(actor) == sLocalHitUntilMs.end()) {
        if (canTarget) {
            for (const RemoteTarget& target : sRemoteTargets) {
                if (target.clientId == followed.state.targetClientId && MMOnline_IsPuppetActor(target.puppet)) {
                    sUpdateTarget = target.puppet;
                }
            }
        }
        actor->xzDistToPlayer = followed.state.xzDistToPlayer;
        actor->playerHeightRel = followed.state.playerHeightRel;
        actor->yawTowardsPlayer = followed.state.yawTowardsPlayer;
        actor->xyzDistToPlayerSq = SQ(actor->xzDistToPlayer) + SQ(actor->playerHeightRel);
    }
    return true;
}

void MMOnline::AfterActorUpdate(Actor* actor) {
    // The actor may have killed itself in its update.
    if (actor->update == nullptr) {
        return;
    }

    if (actor->category == ACTORCAT_NPC) {
        auto it = sFollowedNpcs.find(actor);
        if (it != sFollowedNpcs.end() && it->second.id == actor->id) {
            // A conversation can start in the update.
            if (!IsBusyWithLocalPlayer(actor) && !IsOwnCarried(actor)) {
                it->second.posed = it->second.state.fresh || sNpcAiSynced.find(actor) == sNpcAiSynced.end();
                ApplyNpcState(actor, it->second.state, actor->prevPos);
            }
            it->second.updated = true;
        }
        return;
    }

    if (actor->category != ACTORCAT_ENEMY && actor->category != ACTORCAT_PROP) {
        return;
    }

    auto it = sFollowedEnemies.find(actor);
    if (it == sFollowedEnemies.end() || it->second.id != actor->id) {
        return;
    }

    // The player can pick it up or talk to it in this update.
    if (IsOwnCarried(actor) || IsTalkingTo(actor)) {
        return;
    }

    FollowedEnemy& followed = it->second;
    followed.updated = true;

    if (followed.carried || actor->category == ACTORCAT_PROP) {
        followed.posed = true;
        ApplyEnemyState(actor, followed.state, actor->prevPos);
        return;
    }

    // The local player hit this copy. Show the reaction, and tell the room
    // master about it.
    auto synced = sEnemySyncedHealth.find(actor);
    bool damaged = synced != sEnemySyncedHealth.end() && actor->colChkInfo.health < synced->second;
    if (damaged || followed.wasHit) {
        sLocalHitUntilMs[actor] = NowMs() + LOCAL_HIT_MS;
        if (damaged && actor->colChkInfo.health == 0) {
            sLocalKills.insert(actor);
        }
        SendPacket_EnemyHit(actor, actor->colChkInfo.health, followed.wasHit);
    }

    SyncEnemyHealth(actor, followed.state);
    if (sLocalHitUntilMs.find(actor) != sLocalHitUntilMs.end()) {
        return;
    }

    followed.posed = followed.state.fresh || !followed.state.behavior.valid;
    ApplyEnemyState(actor, followed.state, actor->prevPos);
}

void MMOnline::SendPacket_EnemyDeath(Actor* actor) {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || actor == nullptr) {
        return;
    }

    if (actor->category != ACTORCAT_ENEMY) {
        return;
    }

    // Only the room master reports a death. A follower reports its hits to the
    // room master through ENEMY_HIT.
    if (ownClientId == 0 || sApplyingRemoteDeath || !IsEnemyRoomMaster()) {
        return;
    }

    // The spawn point names the enemy, so every client kills the same one.
    auto home = sEnemyHome.find(actor);
    if (home == sEnemyHome.end()) {
        return;
    }

    nlohmann::json payload;
    payload["type"] = ENEMY_DEATH;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)actor->params;
    payload["homeX"] = home->second.pos.x;
    payload["homeZ"] = home->second.pos.z;

    MMO_DEBUG_LOG("[MMOnline] Enemy death sent: id {} home {:.0f} at ({:.0f},{:.0f},{:.0f})", actor->id,
                  home->second.pos.x, actor->world.pos.x, actor->world.pos.y, actor->world.pos.z);
    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_EnemyHit(Actor* actor, u8 health, bool force) {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || actor == nullptr) {
        return;
    }

    if (actor->category != ACTORCAT_ENEMY) {
        return;
    }

    // Only a follower reports a hit. The room master owns the health and the
    // death of every enemy.
    if (ownClientId == 0 || sApplyingRemoteDeath || IsEnemyRoomMaster()) {
        return;
    }

    // Report only a lower health. A despawn kills the local actor without a
    // hit, so its health is not lower and no packet goes out.
    auto healthIt = sEnemySyncedHealth.find(actor);
    if (healthIt == sEnemySyncedHealth.end() || (healthIt->second <= health && !force)) {
        return;
    }
    healthIt->second = std::min(healthIt->second, health);

    auto home = sEnemyHome.find(actor);
    if (home == sEnemyHome.end()) {
        return;
    }

    nlohmann::json payload;
    payload["type"] = ENEMY_HIT;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)actor->params;
    payload["homeX"] = home->second.pos.x;
    payload["homeY"] = home->second.pos.y;
    payload["homeZ"] = home->second.pos.z;
    payload["health"] = (int)health;
    // The reaction of this copy. An actor that is already gone has none.
    if (actor->update != nullptr) {
        payload["build"] = ActorSync::BuildId();
        payload["state"] = EnemyToJson(actor, home->second.pos);
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy hit sent: id {} home {:.0f} health {}", actor->id, home->second.pos.x, (int)health);
    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_PropHit(Actor* actor, u32 dmgFlags) {
    if (!isConnected || !IsSaveLoaded() || ownClientId == 0 || !HasOtherPlayerInScene()) {
        return;
    }

    // The server only passes on the types it knows, so this goes out as a hit on
    // an enemy with a mark.
    const Vec3f& home = HomeOf(actor);
    nlohmann::json payload;
    payload["type"] = ENEMY_HIT;
    payload["prop"] = true;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)actor->params;
    payload["home"] = Vec3fToJson(home);
    payload["dmgFlags"] = dmgFlags;
    MMO_DEBUG_LOG("[MMOnline] Prop hit sent: id {} home ({:.0f},{:.0f}) damage 0x{:X}", actor->id, home.x, home.z,
                  dmgFlags);
    SendJsonToRemote(payload);
}

void MMOnline::HandlePacket_PropHit(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    Vec3f home;
    if (clientId == 0 || clientId == ownClientId || !JsonVec3(payload, "home", home) ||
        payload.value("sceneNum", -1) != (int)gPlayState->sceneId) {
        return;
    }

    s16 id = (s16)payload.value("id", -1);
    if (PropTable_Find(id) == nullptr) {
        return;
    }
    Actor* actor = FindSyncedByHome(id, (s16)payload.value("params", 0), home);
    if (actor == nullptr || actor->category != ACTORCAT_PROP || actor->init != nullptr) {
        return;
    }
    ColliderElement* element = PropColliderElement(actor);
    if (element == nullptr) {
        return;
    }

    // The next update of the prop sees this like a hit of the local player.
    ColliderElement& hit = sRemoteHits[sNextRemoteHit++ % ARRAY_COUNT(sRemoteHits)];
    hit.atDmgInfo.dmgFlags = payload.value("dmgFlags", 0u);
    element->acHitElem = &hit;
    PropCollider(actor)->acFlags |= AC_HIT;

    RemoteProp& prop = sRemoteProps.try_emplace(actor).first->second;
    prop.id = actor->id;
    prop.awakeUntilMs = std::max(prop.awakeUntilMs, NowMs() + 500);
    MMO_DEBUG_LOG("[MMOnline] Prop hit: client {} id {} home ({:.0f},{:.0f})", clientId, id, home.x, home.z);
}

void MMOnline::HandlePacket_EnemyHit(nlohmann::json& payload) {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    if (payload.value("prop", false)) {
        HandlePacket_PropHit(payload);
        return;
    }

    // Only the room master applies hits.
    if (!IsEnemyRoomMaster()) {
        return;
    }

    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId) {
        return;
    }

    if (!SameRoom(payload)) {
        return;
    }

    s16 id = (s16)IntOf(payload.contains("id") ? payload["id"] : nlohmann::json(), -1);
    s16 params = (s16)IntOf(payload.contains("params") ? payload["params"] : nlohmann::json(), 0);
    if (id < 0 || !payload.contains("homeX") || !payload.contains("homeZ") || !payload.contains("health")) {
        return;
    }

    Vec3f home;
    home.x = payload["homeX"].is_number() ? payload["homeX"].get<f32>() : 0.0f;
    home.y = (payload.contains("homeY") && payload["homeY"].is_number()) ? payload["homeY"].get<f32>() : 0.0f;
    home.z = payload["homeZ"].is_number() ? payload["homeZ"].get<f32>() : 0.0f;

    int health = IntOf(payload["health"], 0);
    if (health < 0) {
        health = 0;
    }
    if (health > 255) {
        health = 255;
    }

    Actor* actor = FindEnemyByHome(id, params, home);
    if (actor == nullptr) {
        return;
    }

    if ((int)actor->colChkInfo.health > health) {
        actor->colChkInfo.health = (u8)health;
    }

    // Take over the reaction, so the enemy flinches, is stunned or plays its
    // death here too. After that the local AI goes on with it and drops the
    // item.
    MMOnlineEnemyState state;
    bool sameBuild = payload.value("build", 0u) == ActorSync::BuildId();
    bool reacts = sameBuild && payload.contains("state") && EnemyFromJson(payload["state"], true, state) &&
                  state.id == id && state.behavior.valid && ApplyEnemyAction(actor, state);

    if (actor->colChkInfo.health == 0 && !reacts) {
        MMO_DEBUG_LOG("[MMOnline] Enemy hit: client {} killed id {} home {:.0f}", clientId, id, home.x);
        Actor_Kill(actor);
    } else if (!reacts) {
        Actor_SetColorFilter(actor, COLORFILTER_COLORFLAG_RED, 255, COLORFILTER_BUFFLAG_OPA, 8);
    }
}

void MMOnline::HandlePacket_EnemyDeath(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId || gPlayState == nullptr) {
        return;
    }

    // Only the room master reports a death.
    uint32_t master = RoomAuthorityClientId();
    if (master == 0 || master == ownClientId || clientId != master) {
        return;
    }

    if (!SameRoom(payload)) {
        return;
    }

    s16 id = (s16)IntOf(payload.contains("id") ? payload["id"] : nlohmann::json(), -1);
    s16 params = (s16)IntOf(payload.contains("params") ? payload["params"] : nlohmann::json(), 0);
    if (id < 0 || !payload.contains("homeX") || !payload.contains("homeZ")) {
        return;
    }

    Vec3f home;
    home.x = payload["homeX"].is_number() ? payload["homeX"].get<f32>() : 0.0f;
    home.z = payload["homeZ"].is_number() ? payload["homeZ"].get<f32>() : 0.0f;

    Actor* actor = FindEnemyByHome(id, params, home);
    if (actor == nullptr) {
        return;
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy death: client {} killed id {} home {:.0f} at ({:.0f},{:.0f},{:.0f})", clientId,
                  id, home.x, actor->world.pos.x, actor->world.pos.y, actor->world.pos.z);
    if (sLocalKills.find(actor) != sLocalKills.end()) {
        return;
    }
    sApplyingRemoteDeath = true;
    Actor_Kill(actor);
    sApplyingRemoteDeath = false;
}

void MMOnline::HandlePacket_FlagState(nlohmann::json& payload) {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr) {
        return;
    }

    if (CVarGetInteger(MMOnlineCVar::FlagSync, 0) == 0) {
        return;
    }

    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId) {
        return;
    }

    // The bits belong to the scene of the sender, so the sender must be in the
    // scene that this machine shows.
    if (!payload.contains("sceneNum") || IntOf(payload["sceneNum"], -1) != (int)gPlayState->sceneId) {
        return;
    }

    if (!payload.contains("flags") || !payload["flags"].is_array() || payload["flags"].size() < SCENE_FLAG_WORDS) {
        return;
    }

    // Add the flags, never clear one, so two players cannot undo each other.
    ActorContextSceneFlags& flags = gPlayState->actorCtx.sceneFlags;
    u32 local[SCENE_FLAG_WORDS];
    u32 merged[SCENE_FLAG_WORDS];
    SceneFlagWords(flags, local);

    const auto& remote = payload["flags"];
    for (int i = 0; i < SCENE_FLAG_WORDS; i++) {
        merged[i] = local[i] | WordOf(remote[i]);
    }

    // Write only a real change, so the flags are not touched every second.
    if (std::equal(std::begin(local), std::end(local), std::begin(merged))) {
        return;
    }

    SetSceneFlagWords(flags, merged);
    MMO_DEBUG_LOG("[MMOnline] Flag sync: took flags from client {}", clientId);
}

void MMOnline::HandlePacket_EnemySpawn(nlohmann::json& payload) {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr) {
        return;
    }

    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId) {
        return;
    }

    // Only the room master creates enemies.
    uint32_t master = RoomAuthorityClientId();
    if (master == 0 || master == ownClientId || clientId != master) {
        return;
    }

    if (!SameRoom(payload)) {
        return;
    }

    // A new actor in the middle of a cutscene can break the scene change.
    if (gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    s16 id = (s16)IntOf(payload.contains("id") ? payload["id"] : nlohmann::json(), -1);
    if (id <= 0 || id >= 0x200) {
        return;
    }

    s16 params = (s16)IntOf(payload.contains("params") ? payload["params"] : nlohmann::json(), 0);

    // The home position is the spawn point. Use the world position when the
    // sender did not send a home position.
    Vec3f home;
    if (!JsonVec3(payload, "home", home) && !JsonVec3(payload, "pos", home)) {
        return;
    }

    // The scene load already put this enemy here.
    if (FindEnemyByHome(id, params, home) != nullptr) {
        return;
    }

    s16 rot[3] = { 0, 0, 0 };
    if (payload.contains("rot") && payload["rot"].is_array() && payload["rot"].size() >= 3) {
        rot[0] = (s16)IntOf(payload["rot"][0], 0);
        rot[1] = (s16)IntOf(payload["rot"][1], 0);
        rot[2] = (s16)IntOf(payload["rot"][2], 0);
    }

    Actor* actor =
        Actor_Spawn(&gPlayState->actorCtx, gPlayState, id, home.x, home.y, home.z, rot[0], rot[1], rot[2], params);
    if (actor == nullptr) {
        MMO_DEBUG_LOG("[MMOnline] Enemy spawn: client {} id {} did not start", clientId, id);
        return;
    }

    // The spawn point is the home of the actor, so every client gives it the
    // same variant number.
    actor->home.pos = home;
    if (payload.contains("health")) {
        actor->colChkInfo.health = (u8)IntOf(payload["health"], actor->colChkInfo.health);
    }

    // This machine has the actor now, so it must not report it back. Save the
    // spawn point too, or a repeated spawn of the same enemy would make a
    // second actor and the death packet would not find this one.
    sEnemyHome[actor] = EnemyHome{ actor->id, actor->params, home };
    sSpawnSentMs[actor] = NowMs();

    MMO_DEBUG_LOG("[MMOnline] Enemy spawn: client {} id {} at ({:.0f},{:.0f},{:.0f})", clientId, id, home.x, home.y,
                  home.z);
}

void MMOnline::DebugKillNearbyEnemies() {
    if (gPlayState == nullptr || !IsSaveLoaded() || !HasOtherPlayerInScene()) {
        return;
    }

    // Give the follower time to receive and show the enemy state first.
    static int64_t sKillAtMs = 0;
    if (sKillAtMs == 0) {
        sKillAtMs = NowMs() + 8000;
        return;
    }
    if (NowMs() < sKillAtMs) {
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr) {
        return;
    }

    sKillAtMs = 0;

    constexpr f32 MAX_DIST_SQ = 2000.0f * 2000.0f;
    uint32_t killed = 0;

    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr) {
            continue;
        }

        f32 dx = actor->world.pos.x - local->actor.world.pos.x;
        f32 dz = actor->world.pos.z - local->actor.world.pos.z;
        if ((dx * dx) + (dz * dz) > MAX_DIST_SQ) {
            continue;
        }

        // The normal kill path, so the death packet and the drop logic run.
        Actor_Kill(actor);
        killed++;
    }

    if (killed != 0) {
        MMO_DEBUG_LOG("[MMOnline] Debug kill: killed {} enemies", killed);
        CVarSetInteger(MMOnlineCVar::DebugKillEnemies, 0);
    }
}

void MMOnline::ResetEnemySyncState() {
    sEnemyHome.clear();
    sEnemySyncedHealth.clear();
    sSpawnSentMs.clear();
    sLocalHitUntilMs.clear();
    sLocalKills.clear();
    sEnemyTargets.clear();
    sOwnCarried.clear();
    sSentCarried = false;
    sRemoteProps.clear();
    sNpcStand.clear();
    sHeldByOthersMs.clear();
    sEnemySync.lastLogMs = 0;
}

void MMOnline::HandlePacket_WorldTime(nlohmann::json& payload) {
    if (!payload.contains("time") || !payload["time"].is_number()) {
        return;
    }

    serverTime = (u16)payload["time"].get<int>();
    serverDay = (u8)payload.value("day", (int)gSaveContext.save.day);
    serverTimeSpeedOffset = (s8)payload.value("timeSpeedOffset", 0);
    serverTimeMs = NowMs();

    if (!hasServerTime) {
        hasServerTime = true;
        MMO_DEBUG_LOG("[MMOnline] Server clock 0x{:04X} day {}", serverTime, (int)serverDay);
    }
}

void MMOnline::ApplyServerTime() {
    if (gPlayState == nullptr || !IsSaveLoaded() || !hasServerTime) {
        return;
    }

    // The clock of the server is already behind the song. See TimeSong.
    if (timeSong != TimeSong::None) {
        return;
    }

    // The server goes to day 4 when the third night is over, and waits there.
    // EnTest4 starts the cutscene as soon as the player is free. A client that
    // is on another day, for example after the cutscene, keeps its own clock
    // until the server starts the new cycle.
    if (serverDay > 3 && gSaveContext.save.day == 3 && moonCrash == MoonCrash::None) {
        moonCrash = MoonCrash::Pending;
        MMO_DEBUG_LOG("[MMOnline] The third day is over");
    }
    if (serverDay > 3 || moonCrash != MoonCrash::None) {
        return;
    }

    // The server owns the clock speed too. This keeps the local clock in step
    // with the server after an Inverted Song of Time vote.
    if (gSaveContext.save.timeSpeedOffset != serverTimeSpeedOffset) {
        gSaveContext.save.timeSpeedOffset = serverTimeSpeedOffset;
    }

    // If the day differs, the client is desynced. Fix the day and the time
    // right away, even if the last packet is a little old.
    if (serverDay != gSaveContext.save.day) {
        gSaveContext.save.day = serverDay;
        gSaveContext.save.time = serverTime;
        MMO_DEBUG_LOG("[MMOnline] Server clock applied: 0x{:04X} day {}", gSaveContext.save.time,
                      (int)gSaveContext.save.day);
        return;
    }

    // Stop trusting a clock that the server no longer sends.
    if ((NowMs() - serverTimeMs) > SERVER_TIME_MAX_AGE_MS) {
        return;
    }

    // The clock is a 16 bit ring. Compare the short way around.
    s32 diff = (s32)serverTime - (s32)gSaveContext.save.time;
    if (diff > 0x8000) {
        diff -= 0x10000;
    } else if (diff < -0x8000) {
        diff += 0x10000;
    }

    // Small differences are left alone, so the local clock is not written
    // every packet. 50 units are about 0.8 seconds of game time.
    if (diff <= 50 && diff >= -50) {
        return;
    }
    gSaveContext.save.day = serverDay;
    gSaveContext.save.time = serverTime;
    MMO_DEBUG_LOG("[MMOnline] Server clock applied: 0x{:04X} day {}", gSaveContext.save.time,
                  (int)gSaveContext.save.day);
}

void MMOnline::HandlePacket_ServerMessage(nlohmann::json& payload) {
    SPDLOG_INFO("[MMOnline] Server: {}", payload.value("message", std::string("")));
}
