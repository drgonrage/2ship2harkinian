#include "MMOnline.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <map>
#include <vector>

#include <libultraship/bridge/consolevariablebridge.h>
#include <spdlog/spdlog.h>

extern "C" {
#include "z64.h"
extern PlayState* gPlayState;
}

namespace {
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

        list.push_back(nlohmann::json::array({ (int)entry.id, (int)entry.params, actor->world.pos.x,
                                               actor->world.pos.y, actor->world.pos.z, (int)actor->shape.rot.x,
                                               (int)actor->shape.rot.y, (int)actor->shape.rot.z, actor->velocity.x,
                                               actor->velocity.y, actor->velocity.z, (int)entry.variant,
                                               (int)actor->colChkInfo.health, (int)actor->colorFilterParams,
                                               (int)actor->colorFilterTimer }));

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

    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_FlagState() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr) {
        return;
    }

    if (CVarGetInteger(MMOnlineCVar::FlagSync, 0) == 0 || !HasOtherPlayerInScene()) {
        return;
    }

    // These are the scene flags that the save editor toggles: the switches,
    // the chest, the cleared rooms and the collectibles of this scene.
    const ActorContextSceneFlags& flags = gPlayState->actorCtx.sceneFlags;

    nlohmann::json payload;
    payload["type"] = FLAG_STATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["flags"] =
        nlohmann::json::array({ flags.switches[0], flags.switches[1], flags.switches[2], flags.switches[3],
                                flags.chest, flags.clearedRoom, flags.clearedRoomTemp, flags.collectible[0],
                                flags.collectible[1], flags.collectible[2], flags.collectible[3] });

    SendJsonToRemote(payload);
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
    payload["enemies"] = enemies;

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

    // Drop the list when the sender is not in this scene any more. The saved
    // home positions are pruned against the local actors every frame, so they
    // need no reset here.
    if (payload.value("sceneNum", -1) != (int)gPlayState->sceneId) {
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
    // variant, health, colorFilterParams, colorFilterTimer. The last three are
    // optional, so an older client still works.
    for (auto& entry : payload["enemies"]) {
        if (!entry.is_array() || entry.size() < 12) {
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
        enemy.variant = (s16)entry[11].get<int>();

        if (entry.size() >= 15) {
            enemy.health = (u8)entry[12].get<int>();
            enemy.colorFilterParams = (u16)entry[13].get<int>();
            enemy.colorFilterTimer = (u8)entry[14].get<int>();
            enemy.hasHealth = true;
        }

        list.push_back(enemy);
    }
}

void MMOnline::ApplyRemoteEnemies() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    uint32_t authority = AuthorityClientId();
    if (authority == 0 || ownClientId == 0 || authority >= ownClientId) {
        return;
    }

    auto list = remoteEnemies.find(authority);
    if (list == remoteEnemies.end()) {
        return;
    }

    auto stamp = remoteEnemyTimeMs.find(authority);
    if (stamp == remoteEnemyTimeMs.end() || (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS) {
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
    uint32_t skippedVariant = 0;

    Actor* farActor = nullptr;
    const MMOnlineEnemyState* farEnemy = nullptr;
    f32 farDistSq = 0.0f;

    // The first entry of the packet list, for the log. With the furthest
    // entry it shows that a moving enemy both aims at its target and reaches it.
    Actor* firstActor = nullptr;
    const MMOnlineEnemyState* firstEnemy = nullptr;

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

    for (const MMOnlineEnemyState& enemy : list->second) {
        if (!std::isfinite(enemy.pos.x) || !std::isfinite(enemy.pos.y) || !std::isfinite(enemy.pos.z)) {
            continue;
        }
        if ((fabsf(enemy.pos.x) > MAX_COORD) || (fabsf(enemy.pos.y) > MAX_COORD) ||
            (fabsf(enemy.pos.z) > MAX_COORD)) {
            continue;
        }

        // Pick the actor by its variant number, never by distance.
        std::vector<ActorGroupEntry> group =
            CollectActorGroup(gPlayState, ACTORCAT_ENEMY, enemy.id, enemy.params, &sEnemyHome);
        if (enemy.variant < 0 || (size_t)enemy.variant >= group.size()) {
            skippedVariant++;
            continue;
        }

        Actor* best = group[enemy.variant].actor;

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

        if (bestDist > farDistSq) {
            farDistSq = bestDist;
            farActor = best;
            farEnemy = &enemy;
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
        // Item drops use world.pos, not home.pos, so a kill still drops where
        // the enemy dies. The step uses the same 0.25 and 40 unit limits as
        // world.pos, so home.pos cannot jump either.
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

        if (std::isfinite(enemy.velocity.x) && std::isfinite(enemy.velocity.y) && std::isfinite(enemy.velocity.z)) {
            best->velocity = enemy.velocity;
        }

        // Health and the damage flash come from the authority. Copy the raw
        // filter fields, so the follower shows the same hit flash.
        if (enemy.hasHealth) {
            best->colChkInfo.health = enemy.health;
            best->colorFilterParams = enemy.colorFilterParams;
            best->colorFilterTimer = enemy.colorFilterTimer;
        }

        best->focus.pos = best->world.pos;
        best->focus.rot = best->shape.rot;
    }

    int64_t nowMs = NowMs();
    if ((nowMs - sEnemySync.lastLogMs) < 1000 || matched == 0) {
        return;
    }

    sEnemySync.lastLogMs = nowMs;

    if (farActor == nullptr || farEnemy == nullptr) {
        MMO_DEBUG_LOG("[MMOnline] Enemy sync: client {} matched {} moved {} skippedFar {} skippedVar {}", authority,
                      matched, moved, skippedFar, skippedVariant);
        return;
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy sync: client {} matched {} moved {} skippedFar {} skippedVar {} furthest id {} v{} at ({:.0f},{:.0f},{:.0f}) target ({:.0f},{:.0f},{:.0f}) first id {} v{} hp {} at ({:.0f},{:.0f},{:.0f}) target ({:.0f},{:.0f},{:.0f})",
                  authority, matched, moved, skippedFar, skippedVariant, farEnemy->id, farEnemy->variant,
                  farActor->world.pos.x, farActor->world.pos.y, farActor->world.pos.z, farEnemy->pos.x,
                  farEnemy->pos.y, farEnemy->pos.z, firstEnemy->id, firstEnemy->variant,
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

    // Only the authority owns the enemy state. A follower that kills its own
    // copy because of a death packet must not send the death back.
    if (ownClientId == 0 || AuthorityClientId() != ownClientId) {
        return;
    }

    std::vector<ActorGroupEntry> group =
        CollectActorGroup(gPlayState, ACTORCAT_ENEMY, actor->id, actor->params, &sEnemyHome);

    s16 variant = -1;
    for (const ActorGroupEntry& entry : group) {
        if (entry.actor == actor) {
            variant = entry.variant;
            break;
        }
    }

    if (variant < 0) {
        return;
    }

    nlohmann::json payload;
    payload["type"] = ENEMY_DEATH;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)actor->params;
    payload["variant"] = (int)variant;

    MMO_DEBUG_LOG("[MMOnline] Enemy death sent: id {} v{} at ({:.0f},{:.0f},{:.0f})", actor->id, variant,
                  actor->world.pos.x, actor->world.pos.y, actor->world.pos.z);
    SendJsonToRemote(payload);
}

void MMOnline::HandlePacket_EnemyDeath(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId || gPlayState == nullptr) {
        return;
    }

    if (payload.value("sceneNum", -1) != (int)gPlayState->sceneId) {
        return;
    }

    s16 id = (s16)payload.value("id", -1);
    s16 params = (s16)payload.value("params", 0);
    s16 variant = (s16)payload.value("variant", -1);
    if (id < 0 || variant < 0) {
        return;
    }

    std::vector<ActorGroupEntry> group = CollectActorGroup(gPlayState, ACTORCAT_ENEMY, id, params, &sEnemyHome);
    if ((size_t)variant >= group.size()) {
        return;
    }

    Actor* actor = group[variant].actor;
    if (actor == nullptr || actor->update == nullptr) {
        return;
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy death: client {} killed id {} v{} at ({:.0f},{:.0f},{:.0f})", clientId, id,
                  variant, actor->world.pos.x, actor->world.pos.y, actor->world.pos.z);
    Actor_Kill(actor);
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

    // The flags belong to the scene of the sender. Do not put them on another
    // scene, because the same bits mean other things there.
    if (payload.value("sceneNum", -1) != (int)gPlayState->sceneId) {
        return;
    }

    if (!payload.contains("flags") || !payload["flags"].is_array() || payload["flags"].size() < 11) {
        return;
    }

    // Add the flags, so a flag that one player sets is set for both. No flag is
    // cleared, so the two players cannot undo each other.
    const auto& remote = payload["flags"];
    ActorContextSceneFlags& flags = gPlayState->actorCtx.sceneFlags;
    flags.switches[0] |= (u32)remote[0].get<uint64_t>();
    flags.switches[1] |= (u32)remote[1].get<uint64_t>();
    flags.switches[2] |= (u32)remote[2].get<uint64_t>();
    flags.switches[3] |= (u32)remote[3].get<uint64_t>();
    flags.chest |= (u32)remote[4].get<uint64_t>();
    flags.clearedRoom |= (u32)remote[5].get<uint64_t>();
    flags.clearedRoomTemp |= (u32)remote[6].get<uint64_t>();
    flags.collectible[0] |= (u32)remote[7].get<uint64_t>();
    flags.collectible[1] |= (u32)remote[8].get<uint64_t>();
    flags.collectible[2] |= (u32)remote[9].get<uint64_t>();
    flags.collectible[3] |= (u32)remote[10].get<uint64_t>();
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

    // Stop trusting a clock that the server no longer sends.
    constexpr int64_t SERVER_TIME_MAX_AGE_MS = 2000;
    if ((NowMs() - serverTimeMs) > SERVER_TIME_MAX_AGE_MS) {
        return;
    }

    // Never change the day here. A day jump would move the moon and the
    // schedule of the whole town. A client on another day keeps its clock.
    if (serverDay != gSaveContext.save.day) {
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

    gSaveContext.save.time = serverTime;
    MMO_DEBUG_LOG("[MMOnline] Server clock applied: 0x{:04X} day {}", gSaveContext.save.time,
                  (int)gSaveContext.save.day);
}

void MMOnline::HandlePacket_ServerMessage(nlohmann::json& payload) {
    SPDLOG_INFO("[MMOnline] Server: {}", payload.value("message", std::string("")));
}
