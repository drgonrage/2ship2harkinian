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
    int64_t lastLogMs = 0;
};
EnemySyncState sEnemySync;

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

// Enemies whose spawn this machine already sent, with the time of the last
// send. The room master repeats a spawn while a listener is near, because the
// server drops a spawn for a client that is not ready and the sender gets no
// answer. A pointer must leave the map with its actor, because a new actor can
// get the same address.
std::map<Actor*, int64_t> sSpawnSentMs;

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
}

// Builds the packet list of one actor category: id, params, position,
// rotation, velocity and the variant number.
nlohmann::json BuildActorListJson(PlayState* play, u8 category, const Vec3f& origin, f32 maxDistSq, int maxCount) {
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

        f32 dx = actor->world.pos.x - origin.x;
        f32 dz = actor->world.pos.z - origin.z;
        if ((dx * dx) + (dz * dz) > maxDistSq) {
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
        }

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

    // Only send when another player is in the same scene.
    if (!HasOtherPlayerInScene()) {
        return;
    }

    constexpr int MAX_NPCS = 48;
    constexpr f32 MAX_DIST_SQ = 2000.0f * 2000.0f;

    nlohmann::json npcs =
        BuildActorListJson(gPlayState, ACTORCAT_NPC, local->actor.world.pos, MAX_DIST_SQ, MAX_NPCS);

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

void MMOnline::SendPacket_SongOfTimeRequest() {
    if (!isConnected) {
        return;
    }

    SendJsonToRemote(nlohmann::json{ { "type", SOT_REQUEST }, { "clientId", ownClientId } });
}

void MMOnline::SendPacket_SongOfTimeVote(bool agree) {
    if (!isConnected) {
        return;
    }

    SendJsonToRemote(nlohmann::json{ { "type", SOT_VOTE }, { "clientId", ownClientId }, { "agree", agree } });
}

void MMOnline::OnLocalSongOfTimePlayed() {
    if (!isEnabled || !isConnected || !IsSaveLoaded()) {
        return;
    }

    // A prompt of this client is already in the vote.
    if (sotLocalRequest || sotPromptOpen || sotPromptQueued) {
        return;
    }

    sotLocalRequest = true;
    SendPacket_SongOfTimeRequest();
}

void MMOnline::OnSongOfTimeChoice(bool agree) {
    if (!isEnabled || !isConnected) {
        return;
    }

    sotLocalRequest = false;
    sotPromptOpen = false;
    SendPacket_SongOfTimeVote(agree);
}

void MMOnline::ResetSongOfTimeState() {
    sotLocalRequest = false;
    sotPromptQueued = false;
    sotPromptOpen = false;
    sotResetPending = false;
}

void MMOnline::HandlePacket_SongOfTimePrompt(nlohmann::json& payload) {
    if (!isEnabled || gPlayState == nullptr || !IsSaveLoaded()) {
        // This client cannot answer, so it must not hold the vote. A no vote
        // cancels the vote and closes the prompt of the other clients.
        SendPacket_SongOfTimeVote(false);
        return;
    }

    sotPromptQueued = true;
}

void MMOnline::HandlePacket_SongOfTimeCancel(nlohmann::json& payload) {
    bool involved = sotLocalRequest || sotPromptOpen || sotPromptQueued;
    sotLocalRequest = false;
    sotPromptQueued = false;
    sotPromptOpen = false;

    if (!involved || gPlayState == nullptr) {
        return;
    }

    u8 mode = gPlayState->msgCtx.ocarinaMode;
    if ((mode == OCARINA_MODE_PROCESS_SOT || mode == OCARINA_MODE_PROCESS_SOT_MMO) &&
        gPlayState->msgCtx.msgMode != MSGMODE_NONE) {
        gPlayState->msgCtx.ocarinaMode = OCARINA_MODE_END;
        Message_CloseTextbox(gPlayState);
    }
}

void MMOnline::HandlePacket_SongOfTimeReset(nlohmann::json& payload) {
    sotLocalRequest = false;
    sotPromptQueued = false;
    sotPromptOpen = false;
    sotResetPending = true;

    if (gPlayState != nullptr) {
        u8 mode = gPlayState->msgCtx.ocarinaMode;
        if ((mode == OCARINA_MODE_PROCESS_SOT || mode == OCARINA_MODE_PROCESS_SOT_MMO) &&
            gPlayState->msgCtx.msgMode != MSGMODE_NONE) {
            gPlayState->msgCtx.ocarinaMode = OCARINA_MODE_END;
            Message_CloseTextbox(gPlayState);
        }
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

    if (sotPromptQueued && msgCtx->msgMode == MSGMODE_NONE && gPlayState->csCtx.state == CS_STATE_IDLE &&
        gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        sotPromptQueued = false;
        sotPromptOpen = true;
        Message_StartTextbox(gPlayState, 0x1B8A, NULL);
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_SOT_MMO;
    }

    if (sotResetPending && msgCtx->msgMode == MSGMODE_NONE &&
        gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        sotResetPending = false;
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_SOT;
        msgCtx->msgMode = MSGMODE_NEW_CYCLE_0;
        // Message_Update skips the mode switch when the text length is zero.
        // The prompt textbox is already closed here, so give it a value to
        // let the new cycle cases run.
        msgCtx->msgLength = 1;
    }
}

extern "C" void MMOnline_NotifySongOfTimePlayed(void) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnLocalSongOfTimePlayed();
    }
}

extern "C" int MMOnline_IsSongOfTimeRequest(void) {
    return (MMOnline::Instance != nullptr && MMOnline::Instance->sotLocalRequest) ? 1 : 0;
}

extern "C" void MMOnline_NotifySongOfTimeChoice(int agree) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnSongOfTimeChoice(agree != 0);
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

// The owner of an enemy is the nearest player in the same scene and room. The
// lowest client id wins a tie. The distance is rounded to a bucket, so a small
// step does not move the ownership back and forth, and every client gets the
// same answer from the same data.
uint32_t MMOnline::EnemyOwnerClientId(const Vec3f& home) const {
    if (gPlayState == nullptr || ownClientId == 0) {
        return 0;
    }

    constexpr f32 OWNER_DIST_BUCKET = 150.0f;
    Player* local = GET_PLAYER(gPlayState);

    uint32_t bestId = 0;
    s32 bestBucket = 0x7FFFFFFF;

    for (const auto& [clientId, client] : clients) {
        if (!client.online || !client.isSaveLoaded) {
            continue;
        }
        if (client.sceneNum != (s16)gPlayState->sceneId || client.roomNum != (s8)gPlayState->roomCtx.curRoom.num) {
            continue;
        }

        // The local entry has no position from the server. Use the live player.
        Vec3f pos = client.posRot.pos;
        if (clientId == ownClientId) {
            if (local == nullptr) {
                continue;
            }
            pos = local->actor.world.pos;
        }

        f32 dx = pos.x - home.x;
        f32 dz = pos.z - home.z;
        s32 bucket = (s32)(std::sqrt((dx * dx) + (dz * dz)) / OWNER_DIST_BUCKET);

        if (bucket < bestBucket || (bucket == bestBucket && (bestId == 0 || clientId < bestId))) {
            bestBucket = bucket;
            bestId = clientId;
        }
    }

    return bestId;
}

// True when the owner is near this enemy and its latest enemy list does not
// have it. A report for an enemy that is far from the owner would only make a
// copy that no client moves, so that case is not a reason to report.
bool MMOnline::OwnerLacksEnemy(uint32_t owner, s16 id, s16 params, const Vec3f& spawn) const {
    auto ownerIt = clients.find(owner);
    if (ownerIt == clients.end()) {
        return false;
    }

    constexpr f32 MAX_DIST_SQ = 2000.0f * 2000.0f;
    f32 dx = ownerIt->second.posRot.pos.x - spawn.x;
    f32 dz = ownerIt->second.posRot.pos.z - spawn.z;
    if ((dx * dx) + (dz * dz) > MAX_DIST_SQ) {
        return false;
    }

    auto list = remoteEnemies.find(owner);
    auto stamp = remoteEnemyTimeMs.find(owner);
    if (list == remoteEnemies.end() || stamp == remoteEnemyTimeMs.end() ||
        (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS) {
        return false;
    }

    for (const MMOnlineEnemyState& enemy : list->second) {
        if (enemy.id == id && enemy.params == params && SameHome(enemy.home, spawn)) {
            return false;
        }
    }

    return true;
}

void MMOnline::SendPacket_EnemyUpdate() {
    if (!isConnected || !IsSaveLoaded()) {
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr || !HasOtherPlayerInScene()) {
        return;
    }

    constexpr int MAX_ENEMIES = 32;
    constexpr f32 MAX_DIST_SQ = 2000.0f * 2000.0f;

    nlohmann::json enemies =
        BuildActorListJson(gPlayState, ACTORCAT_ENEMY, local->actor.world.pos, MAX_DIST_SQ, MAX_ENEMIES);

    nlohmann::json payload;
    payload["type"] = ENEMY_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["enemies"] = enemies;

    SendJsonToRemote(payload);
}

void MMOnline::SendEnemySpawns() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || ownClientId == 0) {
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

        auto homeIt = sEnemyHome.find(actor);
        const Vec3f& spawn = (homeIt != sEnemyHome.end()) ? homeIt->second.pos : actor->home.pos;

        // The owner reports the enemy. Every client computes the same owner, so
        // two clients do not report the same enemy. A client also reports an
        // enemy that the owner does not have, for example one that only this
        // machine started, so the owner makes it too.
        uint32_t owner = EnemyOwnerClientId(spawn);
        if (owner != ownClientId && !OwnerLacksEnemy(owner, actor->id, actor->params, spawn)) {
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

    // Each entry is: id, params, x, y, z, rotX, rotY, rotZ, vx, vy, vz, variant.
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

        list.push_back(npc);
    }
}

uint32_t MMOnline::AuthorityClientId() const {
    if (gPlayState == nullptr || ownClientId == 0) {
        // Without our own id we cannot tell if we are the authority, so never
        // follow anybody.
        return 0;
    }

    // The server must list us. When our own entry is missing, another client
    // would look like the lowest id by mistake, and we would follow NPC
    // positions that are not ours to follow.
    if (clients.find(ownClientId) == clients.end()) {
        return 0;
    }

    // The lowest id in this scene wins, so all clients agree on one copy of
    // each NPC and do not fight over the position. Our own entry is judged by
    // the local game state, not by the state the server remembers for us,
    // because that copy can be old.
    uint32_t authority = 0;
    for (auto& [clientId, client] : clients) {
        bool usable;
        if (clientId == ownClientId) {
            usable = IsSaveLoaded();
        } else {
            usable = client.online && client.isSaveLoaded && client.sceneNum == gPlayState->sceneId;
        }

        if (!usable) {
            continue;
        }

        if (authority == 0 || clientId < authority) {
            authority = clientId;
        }
    }

    return authority;
}

// The lowest client id in this scene and room. That client is the room master
// for the enemies: it runs the enemy AI, sends their state, spawns and deaths.
// All other clients in the room only show what it sends.
uint32_t MMOnline::RoomAuthorityClientId() const {
    if (gPlayState == nullptr || ownClientId == 0) {
        return 0;
    }

    if (clients.find(ownClientId) == clients.end()) {
        return 0;
    }

    uint32_t authority = 0;
    for (auto& [clientId, client] : clients) {
        bool usable;
        if (clientId == ownClientId) {
            usable = IsSaveLoaded();
        } else {
            usable = client.online && client.isSaveLoaded &&
                     client.sceneNum == gPlayState->sceneId &&
                     client.roomNum == gPlayState->roomCtx.curRoom.num;
        }

        if (!usable) {
            continue;
        }

        if (authority == 0 || clientId < authority) {
            authority = clientId;
        }
    }

    return authority;
}

void MMOnline::ApplyRemoteNpcs() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    uint32_t authority = AuthorityClientId();

    if (authority != sNpcSync.lastAuthority) {
        sNpcSync.lastAuthority = authority;
        MMO_DEBUG_LOG("[MMOnline] NPC authority is client {}", authority);
    }

    // Follow only a strictly lower id. This also rejects our own id and the
    // case where our own entry is not known yet.
    if (authority == 0 || ownClientId == 0 || authority >= ownClientId) {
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

    // Do not move NPCs while a message is open or a cutscene plays. The NPC
    // that talks must stay where the local game puts it.
    if (gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }
    if (gPlayState->msgCtx.talkActor != nullptr) {
        return;
    }

    // Safety limits. Bad or old data must not throw an NPC across the map.
    constexpr f32 MAX_SYNC_DIST = 3000.0f;  // skip targets further away than this
    constexpr f32 MAX_STEP = 40.0f;         // units a frame, so no teleport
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

        // Move a part of the way each frame, and never more than MAX_STEP, so
        // the NPC walks to the target instead of jumping.
        f32 dx = npc.pos.x - best->world.pos.x;
        f32 dy = npc.pos.y - best->world.pos.y;
        f32 dz = npc.pos.z - best->world.pos.z;
        f32 gap = std::sqrt((dx * dx) + (dy * dy) + (dz * dz));
        f32 step = gap * 0.25f;
        if (step > MAX_STEP) {
            step = MAX_STEP;
        }
        f32 t = (gap > 0.001f) ? (step / gap) : 0.0f;

        best->world.pos.x += dx * t;
        best->world.pos.y += dy * t;
        best->world.pos.z += dz * t;

        if (t > 0.0f) {
            moved++;
        }

        best->world.rot.x = npc.rotX;
        best->world.rot.y = npc.rotY;
        best->world.rot.z = npc.rotZ;
        best->shape.rot.x = npc.rotX;
        best->shape.rot.y = npc.rotY;
        best->shape.rot.z = npc.rotZ;

        if (std::isfinite(npc.velocity.x) && std::isfinite(npc.velocity.y) && std::isfinite(npc.velocity.z)) {
            best->velocity = npc.velocity;
        }

        best->focus.pos = best->world.pos;
        best->focus.rot = best->shape.rot;
    }

    // One log line per second, with the counts and the NPC that is still
    // furthest from its target.
    int64_t nowMs = NowMs();
    if ((nowMs - sNpcSync.lastLogMs) < 1000 || matched == 0) {
        return;
    }

    sNpcSync.lastLogMs = nowMs;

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

    // Each entry is: id, params, x, y, z, rotX, rotY, rotZ, vx, vy, vz,
    // variant, health, colorFilterParams, colorFilterTimer, homeX, homeZ. The
    // enemy needs the spawn point, so an entry without it is dropped.
    for (auto& entry : payload["enemies"]) {
        if (!entry.is_array() || entry.size() < 17) {
            continue;
        }

        MMOnlineEnemyState enemy;
        enemy.id = (s16)entry[0].get<int>();
        enemy.params = (s16)entry[1].get<int>();
        enemy.pos.x = entry[2].get<f32>();
        enemy.pos.y = entry[3].get<f32>();
        enemy.pos.z = entry[4].get<f32>();
        enemy.rotX = (s16)entry[5].get<int>();
        enemy.rotY = (s16)entry[6].get<int>();
        enemy.rotZ = (s16)entry[7].get<int>();
        enemy.velocity.x = entry[8].get<f32>();
        enemy.velocity.y = entry[9].get<f32>();
        enemy.velocity.z = entry[10].get<f32>();
        enemy.health = (u8)entry[12].get<int>();
        enemy.colorFilterParams = (u16)entry[13].get<int>();
        enemy.colorFilterTimer = (u8)entry[14].get<int>();
        enemy.hasHealth = true;
        enemy.home.x = entry[15].get<f32>();
        enemy.home.z = entry[16].get<f32>();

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

    // Do not move enemies while a cutscene plays.
    if (gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    // Same safety limits as the NPC sync. Bad data must not teleport an enemy.
    constexpr f32 MAX_SYNC_DIST = 3000.0f;  // skip targets further away than this
    constexpr f32 MAX_STEP = 40.0f;         // units a frame, so no teleport
    constexpr f32 MAX_COORD = 20000.0f;     // anything bigger is junk

    uint32_t matched = 0;
    uint32_t moved = 0;
    uint32_t skippedFar = 0;
    uint32_t skippedMatch = 0;

    // The first enemy that this machine applied, for the log.
    Actor* firstActor = nullptr;
    const MMOnlineEnemyState* firstEnemy = nullptr;
    // The client whose state this machine applied first, for the log.
    uint32_t firstSender = 0;

    // Drop saved homes of actors that left the list, for example after a
    // scene reload put a new actor at the same address.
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
    }

    // Every client reports the enemies near it. The owner of an enemy drives its
    // position and its angle. Any client can lower its health, because any
    // client can hit it.
    for (const auto& [senderId, list] : remoteEnemies) {
        if (senderId == ownClientId) {
            continue;
        }

        auto stamp = remoteEnemyTimeMs.find(senderId);
        if (stamp == remoteEnemyTimeMs.end() || (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS) {
            continue;
        }

        for (const MMOnlineEnemyState& enemy : list) {
            if (!std::isfinite(enemy.pos.x) || !std::isfinite(enemy.pos.y) || !std::isfinite(enemy.pos.z)) {
                continue;
            }
            if ((fabsf(enemy.pos.x) > MAX_COORD) || (fabsf(enemy.pos.y) > MAX_COORD) ||
                (fabsf(enemy.pos.z) > MAX_COORD)) {
                continue;
            }

            // Pick the actor by its spawn point, never by its position or by a
            // number in a list. Two clients that have a different set of enemies
            // still agree on the spawn points that both of them have.
            if (!std::isfinite(enemy.home.x) || !std::isfinite(enemy.home.z)) {
                skippedMatch++;
                continue;
            }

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

            // The owner of this enemy, as every client computes it. The owner
            // drives the position and the angle, and a client that does not own the
            // enemy cannot move it. Any client can lower the health.
            bool fromOwner = (EnemyOwnerClientId(enemy.home) == senderId);

            if (fromOwner) {
                if (firstActor == nullptr) {
                    firstActor = best;
                    firstEnemy = &enemy;
                    firstSender = senderId;
                }

                f32 dx = enemy.pos.x - best->world.pos.x;
                f32 dy = enemy.pos.y - best->world.pos.y;
                f32 dz = enemy.pos.z - best->world.pos.z;
                f32 gap = std::sqrt((dx * dx) + (dy * dy) + (dz * dz));
                f32 step = gap * 0.25f;
                if (step > MAX_STEP) {
                    step = MAX_STEP;
                }
                f32 t = (gap > 0.001f) ? (step / gap) : 0.0f;

                best->world.pos.x += dx * t;
                best->world.pos.y += dy * t;
                best->world.pos.z += dz * t;

                // Many enemies rebuild world.pos from home.pos in their own update,
                // so the home position must move too. The sort above uses the saved
                // scene-load home, so the variant numbers stay the same.
                //
                // Item drops use world.pos, not home.pos, so a kill still drops
                // where the enemy dies. The step uses the same 0.25 and 40 unit
                // limits as world.pos, so home.pos cannot jump either.
                best->home.pos.x += dx * t;
                best->home.pos.y += dy * t;
                best->home.pos.z += dz * t;

                if (t > 0.0f) {
                    moved++;
                }

                best->world.rot.x = enemy.rotX;
                best->world.rot.y = enemy.rotY;
                best->world.rot.z = enemy.rotZ;
                best->shape.rot.x = enemy.rotX;
                best->shape.rot.y = enemy.rotY;
                best->shape.rot.z = enemy.rotZ;

                if (std::isfinite(enemy.velocity.x) && std::isfinite(enemy.velocity.y) &&
                    std::isfinite(enemy.velocity.z)) {
                    best->velocity = enemy.velocity;
                }

                best->focus.pos = best->world.pos;
                best->focus.rot = best->shape.rot;
            }

            // Health only goes down: any client can hit the enemy. The hit flash
            // comes from the owner, or from the client that lowered the health.
            if (enemy.hasHealth) {
                bool lower = enemy.health < best->colChkInfo.health;
                if (lower) {
                    best->colChkInfo.health = enemy.health;
                }
                if (lower || fromOwner) {
                    best->colorFilterParams = enemy.colorFilterParams;
                    best->colorFilterTimer = enemy.colorFilterTimer;
                }
            }
        }
    }

    int64_t nowMs = NowMs();
    if ((nowMs - sEnemySync.lastLogMs) < 1000 || matched == 0) {
        return;
    }

    sEnemySync.lastLogMs = nowMs;

    if (firstActor == nullptr || firstEnemy == nullptr) {
        MMO_DEBUG_LOG("[MMOnline] Enemy sync: client {} matched {} moved {} skippedFar {} skippedHome {}",
                      firstSender, matched, moved, skippedFar, skippedMatch);
        return;
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy sync: client {} matched {} moved {} skippedFar {} skippedHome {} first id {} home {:.0f} hp {} at ({:.0f},{:.0f},{:.0f}) target ({:.0f},{:.0f},{:.0f})",
                  firstSender, matched, moved, skippedFar, skippedMatch, firstEnemy->id, firstEnemy->home.x,
                  (int)firstActor->colChkInfo.health, firstActor->world.pos.x, firstActor->world.pos.y,
                  firstActor->world.pos.z, firstEnemy->pos.x, firstEnemy->pos.y, firstEnemy->pos.z);
}

void MMOnline::SendPacket_EnemyDeath(Actor* actor) {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || actor == nullptr) {
        return;
    }

    if (actor->category != ACTORCAT_ENEMY) {
        return;
    }

    // Every client may report a death, because every client can damage the
    // enemy that it sees. The authority is still the only client that sends the
    // enemy state.
    if (ownClientId == 0 || sApplyingRemoteDeath) {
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

void MMOnline::HandlePacket_EnemyDeath(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId || gPlayState == nullptr) {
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
    sSpawnSentMs.clear();
    sEnemySync.lastLogMs = 0;
}

void MMOnline::HandlePacket_WorldTime(nlohmann::json& payload) {
    if (!payload.contains("time") || !payload["time"].is_number()) {
        return;
    }

    serverTime = (u16)payload["time"].get<int>();
    serverDay = (u8)payload.value("day", (int)gSaveContext.save.day);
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
