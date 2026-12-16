#include "MMOnline.h"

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
}

namespace {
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

// One actor in a sorted group of actors that share id and params.
struct ActorGroupEntry {
    Actor* actor = nullptr;
    s16 id = 0;
    s16 params = 0;
    s16 variant = 0;
};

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
    bool wasHit = false;
};
struct FollowedNpc {
    s16 id = 0;
    MMOnlineNpcState state;
    bool updated = false;
    bool posed = false;
};
std::map<Actor*, FollowedEnemy> sFollowedEnemies;
std::map<Actor*, FollowedNpc> sFollowedNpcs;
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

// True while this player talks to the actor. Player.talkActor alone is not
// enough: it is also set when the player only stands next to an NPC.
bool IsTalkingTo(Actor* actor) {
    Player* player = GET_PLAYER(gPlayState);
    return actor == gPlayState->msgCtx.talkActor ||
           ((player->stateFlags1 & PLAYER_STATE1_TALKING) && actor == player->talkActor);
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

void ApplyNpcState(Actor* actor, const MMOnlineNpcState& npc, const Vec3f& from) {
    MoveActorToward(actor, from, npc.pos);

    actor->world.rot.x = actor->shape.rot.x = npc.rotX;
    actor->world.rot.y = actor->shape.rot.y = npc.rotY;
    actor->world.rot.z = actor->shape.rot.z = npc.rotZ;

    if (std::isfinite(npc.velocity.x) && std::isfinite(npc.velocity.y) && std::isfinite(npc.velocity.z)) {
        actor->velocity = npc.velocity;
    }
    ActorSync::ApplySkeletons(actor, npc.skeletons, false);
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

bool SameHome(const Vec3f& a, const Vec3f& b) {
    f32 dx = a.x - b.x;
    f32 dz = a.z - b.z;
    return ((dx * dx) + (dz * dz)) <= (SAME_HOME_DIST * SAME_HOME_DIST);
}

// The spawn point from scene load names an enemy. It does not change when the
// enemy walks, so every client picks the same actor. A variant number would
// change as soon as two clients have a different number of enemies. An actor
// with no saved point has not moved yet, so its live home position is still the
// spawn point.
Actor* FindEnemyByHome(s16 id, s16 params, const Vec3f& home) {
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr || actor->id != id || actor->params != params) {
            continue;
        }

        auto it = sEnemyHome.find(actor);
        const Vec3f& spawn = (it != sEnemyHome.end()) ? it->second.pos : actor->home.pos;
        if (SameHome(spawn, home)) {
            return actor;
        }
    }

    return nullptr;
}

// Both machines sort a group by home position. Home positions never change,
// so the variant number of an actor is the same on every client and does not
// change when the actors walk around.
bool ActorGroupLess(const ActorGroupEntry& a, const ActorGroupEntry& b, const std::map<Actor*, EnemyHome>* home) {
    if (a.id != b.id) {
        return a.id < b.id;
    }
    if (a.params != b.params) {
        return a.params < b.params;
    }

    auto homeOf = [home](Actor* actor) -> const Vec3f& {
        if (home != nullptr) {
            auto it = home->find(actor);
            if (it != home->end()) {
                return it->second.pos;
            }
        }
        return actor->home.pos;
    };

    const Vec3f& aPos = homeOf(a.actor);
    const Vec3f& bPos = homeOf(b.actor);
    if (aPos.x != bPos.x) {
        return aPos.x < bPos.x;
    }
    if (aPos.z != bPos.z) {
        return aPos.z < bPos.z;
    }
    if (aPos.y != bPos.y) {
        return aPos.y < bPos.y;
    }
    // Same spawn point. Use the pointer as the last resort.
    return a.actor < b.actor;
}

// Collects the local actors of this category that share this id and params,
// in variant order. When enemyHome is set, the home positions from scene load
// are remembered and used for the order.
std::vector<ActorGroupEntry> CollectActorGroup(PlayState* play, u8 category, s16 id, s16 params,
                                               std::map<Actor*, EnemyHome>* enemyHome = nullptr) {
    std::vector<ActorGroupEntry> group;

    for (Actor* actor = play->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
        if (actor->id != id || actor->params != params) {
            continue;
        }

        ActorGroupEntry entry;
        entry.actor = actor;
        entry.id = id;
        entry.params = params;
        group.push_back(entry);
    }

    if (enemyHome != nullptr) {
        for (const ActorGroupEntry& entry : group) {
            auto it = enemyHome->find(entry.actor);
            if (it == enemyHome->end() || it->second.id != entry.id || it->second.params != entry.params) {
                (*enemyHome)[entry.actor] = EnemyHome{ entry.id, entry.params, entry.actor->home.pos };
            }
        }
    }

    std::sort(group.begin(), group.end(), [enemyHome](const ActorGroupEntry& a, const ActorGroupEntry& b) {
        return ActorGroupLess(a, b, enemyHome);
    });

    for (size_t i = 0; i < group.size(); i++) {
        group[i].variant = (s16)i;
    }

    return group;
}

// Drops cache entries whose actor pointer is no longer in the game's enemy
// list. After a scene reload the freed memory can be used by a new actor, and
// a stale pointer would then pick the wrong variant.
void PruneEnemyHome(const std::vector<ActorGroupEntry>& all) {
    for (auto it = sEnemyHome.begin(); it != sEnemyHome.end();) {
        bool found = false;
        for (const ActorGroupEntry& entry : all) {
            if (entry.actor == it->first) {
                found = true;
                break;
            }
        }
        if (found) {
            ++it;
        } else {
            it = sEnemyHome.erase(it);
        }
    }

    for (auto it = sEnemySyncedHealth.begin(); it != sEnemySyncedHealth.end();) {
        bool found = false;
        for (const ActorGroupEntry& entry : all) {
            if (entry.actor == it->first) {
                found = true;
                break;
            }
        }
        if (found) {
            ++it;
        } else {
            it = sEnemySyncedHealth.erase(it);
        }
    }
}

// Builds the packet list of one actor category: id, params, position,
// rotation, velocity and the variant number.
nlohmann::json BuildActorListJson(PlayState* play, u8 category, const std::vector<Vec3f>& origins, f32 maxDistSq,
                                  int maxCount) {
    std::vector<ActorGroupEntry> all;

    for (Actor* actor = play->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
        // Dead actors and the local player are not part of the list. A puppet
        // is a player actor in the NPC list, so it is skipped there.
        if (actor->update == nullptr) {
            continue;
        }
        if (category == ACTORCAT_NPC && actor->id == ACTOR_PLAYER) {
            continue;
        }

        ActorGroupEntry entry;
        entry.actor = actor;
        entry.id = actor->id;
        entry.params = actor->params;
        all.push_back(entry);
    }

    // Enemies use the saved scene-load home positions for the order, so the
    // authority and the followers give an actor the same variant number even
    // after home.pos has moved. NPCs need no such cache.
    std::map<Actor*, EnemyHome>* home = nullptr;
    if (category == ACTORCAT_ENEMY) {
        PruneEnemyHome(all);
        for (const ActorGroupEntry& entry : all) {
            auto it = sEnemyHome.find(entry.actor);
            if (it == sEnemyHome.end() || it->second.id != entry.id || it->second.params != entry.params) {
                sEnemyHome[entry.actor] = EnemyHome{ entry.id, entry.params, entry.actor->home.pos };
            }
        }
        home = &sEnemyHome;
    }

    std::sort(all.begin(), all.end(), [home](const ActorGroupEntry& a, const ActorGroupEntry& b) {
        return ActorGroupLess(a, b, home);
    });

    s16 lastId = 0;
    s16 lastParams = 0;
    s16 variant = 0;
    for (ActorGroupEntry& entry : all) {
        if (entry.id != lastId || entry.params != lastParams) {
            lastId = entry.id;
            lastParams = entry.params;
            variant = 0;
        }
        entry.variant = variant++;
    }

    nlohmann::json list = nlohmann::json::array();
    int count = 0;

    for (const ActorGroupEntry& entry : all) {
        Actor* actor = entry.actor;

        if (std::none_of(origins.begin(), origins.end(), [actor, maxDistSq](const Vec3f& origin) {
                return DistSqXZ(actor->world.pos, origin) <= maxDistSq;
            })) {
            continue;
        }

        nlohmann::json item =
            nlohmann::json::array({ (int)entry.id, (int)entry.params, actor->world.pos.x, actor->world.pos.y,
                                    actor->world.pos.z, (int)actor->shape.rot.x, (int)actor->shape.rot.y,
                                    (int)actor->shape.rot.z, actor->velocity.x, actor->velocity.y, actor->velocity.z,
                                    (int)entry.variant, (int)actor->colChkInfo.health,
                                    (int)actor->colorFilterParams, (int)actor->colorFilterTimer });

        // The spawn point names the enemy. The NPC list needs no name.
        if (category == ACTORCAT_ENEMY) {
            const Vec3f& homePos = sEnemyHome[actor].pos;
            item.push_back(homePos.x);
            item.push_back(homePos.z);
        } else {
            item.push_back(ActorSync::SkeletonsToJson(actor, false));
        }

        list.push_back(item);

        if (++count >= maxCount) {
            break;
        }
    }

    return list;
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
    }
    return true;
}

// Builds the enemy list of the room master. The list holds every detail that
// the followers need: transform, animation pose and effects.
nlohmann::json BuildEnemyListJson(PlayState* play, const std::vector<Vec3f>& origins, f32 maxDistSq, int maxCount) {
    std::vector<ActorGroupEntry> all;

    for (Actor* actor = play->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr) {
            continue;
        }
        ActorGroupEntry entry;
        entry.actor = actor;
        entry.id = actor->id;
        entry.params = actor->params;
        all.push_back(entry);
    }

    PruneEnemyHome(all);
    for (const ActorGroupEntry& entry : all) {
        if (sEnemyHome.find(entry.actor) == sEnemyHome.end()) {
            sEnemyHome[entry.actor] = EnemyHome{ entry.id, entry.params, entry.actor->home.pos };
        }
    }

    nlohmann::json list = nlohmann::json::array();
    int count = 0;

    for (const ActorGroupEntry& entry : all) {
        Actor* actor = entry.actor;

        bool near = origins.empty();
        for (const Vec3f& origin : origins) {
            f32 dx = actor->world.pos.x - origin.x;
            f32 dz = actor->world.pos.z - origin.z;
            if ((dx * dx) + (dz * dz) <= maxDistSq) {
                near = true;
                break;
            }
        }
        if (!near) {
            continue;
        }

        nlohmann::json item = EnemyToJson(actor, sEnemyHome[actor].pos);
        list.push_back(item);

        if (++count >= maxCount) {
            break;
        }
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
        { "zoraFin", player->heldItemAction == PLAYER_IA_ZORA_BOOMERANG ? 1 : 0 },
        { "sink", player->unk_ABC },
        { "glow", player->unk_B10[0] },
        { "barrier", (int)player->unk_B62 },
        { "spinPos", Vec3fToJson(capturedSpinPos) },
        { "angle", (int)player->unk_B86[0] },
        { "spikes", (int)player->unk_B86[1] },
        { "axis", (int)player->unk_B28 },
        { "tilt", (int)player->unk_AAA },
        { "barrierRoll", (int)player->unk_B8E },
        { "charge", (int)player->av1.actionVar1 },
    };

    // The hookshot tip draws the chain on the puppets of the other clients.
    if (player->heldActor != nullptr && player->heldActor->id == ACTOR_ARMS_HOOK) {
        payload["hook"] = Vec3fToJson(player->heldActor->world.pos);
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
    nlohmann::json npcs = BuildActorListJson(gPlayState, ACTORCAT_NPC, points, NPC_SYNC_DIST_SQ, MAX_NPCS);

    nlohmann::json payload;
    payload["type"] = NPC_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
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
    state.applyPending = true;
    CloseSongVoteTextbox(promptMode, remotePromptMode);
}

void MMOnline::ResetSongVoteStates() {
    sotVote.Reset();
    sdtVote.Reset();
    istVote.Reset();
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
    return (int)MMOnline::Instance->serverDay;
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

    // Only the room master sends enemy state. The other clients only show
    // what it sends.
    if (!IsEnemyRoomMaster()) {
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr || !HasOtherPlayerInScene()) {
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

    nlohmann::json enemies = BuildEnemyListJson(gPlayState, points, ENEMY_SYNC_DIST_SQ, MAX_ENEMIES);

    nlohmann::json payload;
    payload["type"] = ENEMY_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["build"] = ActorSync::BuildId();
    payload["enemies"] = enemies;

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
        if (sEnemyHome.find(actor) == sEnemyHome.end()) {
            sEnemyHome[actor] = EnemyHome{ actor->id, actor->params, actor->home.pos };
        }
    }

    for (auto it = sSpawnSentMs.begin(); it != sSpawnSentMs.end();) {
        it = (current.find(it->first) == current.end()) ? sSpawnSentMs.erase(it) : std::next(it);
    }
    for (auto it = sEnemyHome.begin(); it != sEnemyHome.end();) {
        it = (current.find(it->first) == current.end()) ? sEnemyHome.erase(it) : std::next(it);
    }
    for (auto it = sEnemySyncedHealth.begin(); it != sEnemySyncedHealth.end();) {
        it = (current.find(it->first) == current.end()) ? sEnemySyncedHealth.erase(it) : std::next(it);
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
        client.pose.zoraFin = (u8)pose.value("zoraFin", 0);
        client.pose.sink = pose.value("sink", 0.0f);
        client.pose.glow = pose.value("glow", 0.0f);
        client.pose.barrier = (s16)pose.value("barrier", 0);
        if (pose.contains("spinPos")) {
            client.pose.spinPos = JsonToVec3f(pose["spinPos"], client.pose.spinPos);
        }
        client.pose.rollAngle = (s16)pose.value("angle", 0);
        client.pose.spikes = (s16)pose.value("spikes", 0);
        client.pose.rollAxis = (s16)pose.value("axis", 0);
        client.pose.tilt = (s16)pose.value("tilt", 0);
        client.pose.barrierRoll = (s16)pose.value("barrierRoll", 0);
        client.pose.charge = (s16)pose.value("charge", 0);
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

    std::vector<MMOnlineNpcState>& list = remoteNpcs[clientId];
    list.clear();

    // Each entry is: id, params, x, y, z, rotX, rotY, rotZ, vx, vy, vz, variant,
    // health, colorFilterParams, colorFilterTimer, skeletons.
    for (auto& entry : payload["npcs"]) {
        if (!entry.is_array() || entry.size() < 12) {
            continue;
        }

        MMOnlineNpcState npc;
        npc.id = (s16)entry[0].get<int>();
        npc.params = (s16)entry[1].get<int>();
        npc.pos.x = entry[2].get<f32>();
        npc.pos.y = entry[3].get<f32>();
        npc.pos.z = entry[4].get<f32>();
        npc.rotX = (s16)entry[5].get<int>();
        npc.rotY = (s16)entry[6].get<int>();
        npc.rotZ = (s16)entry[7].get<int>();
        npc.velocity.x = entry[8].get<f32>();
        npc.velocity.y = entry[9].get<f32>();
        npc.velocity.z = entry[10].get<f32>();
        npc.variant = (s16)entry[11].get<int>();
        if (entry.size() >= 16) {
            npc.skeletons = ActorSync::SkeletonsFromJson(entry[15]);
        }

        list.push_back(npc);
    }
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
    uint32_t skippedVariant = 0;

    // The NPC that is furthest from its target this frame, for the log.
    Actor* farActor = nullptr;
    const MMOnlineNpcState* farNpc = nullptr;
    f32 farDistSq = 0.0f;

    for (const MMOnlineNpcState& npc : list->second) {
        // Reject numbers that are not finite and values that are too large.
        if (!std::isfinite(npc.pos.x) || !std::isfinite(npc.pos.y) || !std::isfinite(npc.pos.z)) {
            continue;
        }
        if ((fabsf(npc.pos.x) > MAX_COORD) || (fabsf(npc.pos.y) > MAX_COORD) || (fabsf(npc.pos.z) > MAX_COORD)) {
            continue;
        }

        // Pick the actor by its variant number, never by distance. With two
        // actors that share id and params, distance can swap between them and
        // move the wrong one.
        std::vector<ActorGroupEntry> group = CollectActorGroup(gPlayState, ACTORCAT_NPC, npc.id, npc.params);
        if (npc.variant < 0 || (size_t)npc.variant >= group.size()) {
            skippedVariant++;
            continue;
        }

        Actor* best = group[npc.variant].actor;

        f32 cdx = best->world.pos.x - npc.pos.x;
        f32 cdy = best->world.pos.y - npc.pos.y;
        f32 cdz = best->world.pos.z - npc.pos.z;
        f32 bestDist = (cdx * cdx) + (cdy * cdy) + (cdz * cdz);

        matched++;

        // A target further than the limit is treated as bad data, not as a
        // move. This also keeps a wrong actor match from a teleport.
        if (bestDist > (MAX_SYNC_DIST * MAX_SYNC_DIST)) {
            skippedFar++;
            continue;
        }

        if (bestDist > farDistSq) {
            farDistSq = bestDist;
            farActor = best;
            farNpc = &npc;
        }

        // The NPC that talks must stay where the local game puts it.
        if (IsTalkingTo(best)) {
            continue;
        }

        if (bestDist > 0.0f) {
            moved++;
        }

        if (sUpdatedActors.find(best) == sUpdatedActors.end()) {
            ApplyNpcState(best, npc, best->world.pos);
        }
        sFollowedNpcs[best] = FollowedNpc{ best->id, npc };
    }

    // One log line per second, with the counts and the NPC that is still
    // furthest from its target.
    int64_t nowMs = NowMs();
    if ((nowMs - sNpcSync.lastLogMs) < 1000 || matched == 0) {
        return;
    }

    sNpcSync.lastLogMs = nowMs;

    MMO_DEBUG_LOG("[MMOnline] NPC poses {}/{}", sNpcPoseMatched, sNpcPoseChecked);
    sNpcPoseMatched = sNpcPoseChecked = 0;

    if (farActor == nullptr || farNpc == nullptr) {
        MMO_DEBUG_LOG("[MMOnline] NPC sync: client {} matched {} moved {} skippedFar {} skippedVar {} clock 0x{:04X} day {}",
                      authority, matched, moved, skippedFar, skippedVariant, gSaveContext.save.time,
                      (int)gSaveContext.save.day);
        return;
    }

    MMO_DEBUG_LOG("[MMOnline] NPC sync: client {} matched {} moved {} skippedFar {} skippedVar {} clock 0x{:04X} day {} furthest id {} v{} at ({:.0f},{:.0f},{:.0f}) target ({:.0f},{:.0f},{:.0f})",
                  authority, matched, moved, skippedFar, skippedVariant, gSaveContext.save.time,
                  (int)gSaveContext.save.day, farNpc->id, farNpc->variant, farActor->world.pos.x,
                  farActor->world.pos.y, farActor->world.pos.z, farNpc->pos.x, farNpc->pos.y, farNpc->pos.z);
}

void MMOnline::HandlePacket_EnemyUpdate(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId || gPlayState == nullptr) {
        return;
    }

    // Only the room master sends enemy state. Ignore other clients.
    uint32_t master = RoomAuthorityClientId();
    if (master == 0 || master == ownClientId || clientId != master) {
        return;
    }

    // Drop the list when the sender is not in this room any more. The saved
    // home positions are pruned against the local actors every frame, so they
    // need no reset here.
    if (!SameRoom(payload)) {
        remoteEnemies.erase(clientId);
        return;
    }

    if (!payload.contains("enemies") || !payload["enemies"].is_array()) {
        return;
    }

    remoteEnemyTimeMs[clientId] = NowMs();

    std::vector<MMOnlineEnemyState>& list = remoteEnemies[clientId];
    list.clear();

    bool sameBuild = payload.value("build", 0u) == ActorSync::BuildId();
    for (auto& entry : payload["enemies"]) {
        MMOnlineEnemyState enemy;
        try {
            if (!EnemyFromJson(entry, sameBuild, enemy)) {
                continue;
            }
        } catch (const nlohmann::json::exception&) {
            // For example a NaN, which arrives as null. The other enemies are
            // still good.
            continue;
        }

        list.push_back(enemy);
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

    // Drop saved homes and health of actors that left the list, for example
    // after a scene reload put a new actor at the same address.
    {
        std::vector<ActorGroupEntry> allEnemies;
        for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr;
             actor = actor->next) {
            ActorGroupEntry entry;
            entry.actor = actor;
            entry.id = actor->id;
            entry.params = actor->params;
            allEnemies.push_back(entry);
        }
        PruneEnemyHome(allEnemies);
        for (auto it = sLocalKills.begin(); it != sLocalKills.end();) {
            it = (sEnemyHome.find(*it) == sEnemyHome.end()) ? sLocalKills.erase(it) : std::next(it);
        }
        int64_t now = NowMs();
        for (auto it = sLocalHitUntilMs.begin(); it != sLocalHitUntilMs.end();) {
            it = (now >= it->second || sEnemyHome.find(it->first) == sEnemyHome.end()) ? sLocalHitUntilMs.erase(it)
                                                                                      : std::next(it);
        }
        // Keep the spawn point of every local enemy, so matching stays stable
        // when the enemy changes its own home position.
        for (const ActorGroupEntry& entry : allEnemies) {
            if (sEnemyHome.find(entry.actor) == sEnemyHome.end()) {
                sEnemyHome[entry.actor] = EnemyHome{ entry.id, entry.params, entry.actor->home.pos };
            }
        }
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
        Actor* best = FindEnemyByHome(enemy.id, enemy.params, enemy.home);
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

        // The update did not run in the last frame, so do its part here.
        bool localHit = sLocalHitUntilMs.find(best) != sLocalHitUntilMs.end();
        if (!localHit && best->update != nullptr && sUpdatedActors.find(best) == sUpdatedActors.end()) {
            SyncEnemyHealth(best, enemy);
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
}

void MMOnline::WakeActorsNearRemotePlayers() {
    sRemoteTargets.clear();
    sRunsEnemiesForOthers = false;
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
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
}

void MMOnline::BeforeActorUpdate(Actor* actor) {
    sUpdateTarget = nullptr;
    if (actor->category != ACTORCAT_ENEMY) {
        return;
    }

    // A touch is always about the local player, because a puppet takes no
    // damage. The damage and the knockback must not go to a puppet.
    bool canTarget = ActorSync::CanTargetPuppet(actor) && !ActorSync::HasPlayerContact(actor);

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
            return;
        }

        sEnemyTargets[actor] = nearest->clientId;
        actor->xzDistToPlayer = std::sqrt(DistSqXZ(actor->world.pos, nearest->pos));
        actor->playerHeightRel = nearest->pos.y - actor->world.pos.y;
        actor->xyzDistToPlayerSq = nearestSq;
        actor->yawTowardsPlayer = Math_Vec3f_Yaw(&actor->world.pos, (Vec3f*)&nearest->pos);
        sUpdateTarget = MMOnline_IsPuppetActor(nearest->puppet) ? nearest->puppet : nullptr;
        return;
    }

    auto it = sFollowedEnemies.find(actor);
    if (it == sFollowedEnemies.end() || it->second.id != actor->id) {
        return;
    }

    FollowedEnemy& followed = it->second;
    followed.wasHit = ActorSync::HasPendingHit(actor);

    // The AI of this copy must react to the same player as the room master's
    // copy. With its own distance it would start other actions, with their
    // sounds and projectiles, that the next packet then cancels.
    // When the enemy is after this player, the local distance is the right one.
    if (followed.state.hasTarget && followed.state.targetClientId != ownClientId &&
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
            if (!IsTalkingTo(actor)) {
                ApplyNpcState(actor, it->second.state, actor->prevPos);
                it->second.posed = true;
            }
            it->second.updated = true;
        }
        return;
    }

    if (actor->category != ACTORCAT_ENEMY) {
        return;
    }

    auto it = sFollowedEnemies.find(actor);
    if (it == sFollowedEnemies.end() || it->second.id != actor->id) {
        return;
    }

    FollowedEnemy& followed = it->second;
    followed.updated = true;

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

void MMOnline::HandlePacket_EnemyHit(nlohmann::json& payload) {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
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
    constexpr int64_t SERVER_TIME_MAX_AGE_MS = 2000;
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
