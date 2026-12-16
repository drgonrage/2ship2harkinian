#include "MMOnline.h"
#include "BossSync.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {

constexpr s16 ODOLWA = 0;
constexpr s16 ODOLWA_BUG = 10;

// The warp of the boss on this machine.
bool sHasWarp = false;
f32 sWarpX = 0.0f;
f32 sWarpZ = 0.0f;

// What the boss made on this machine since the last packet.
struct OwnEffect {
    s32 kind;
    Vec3f pos;
};
std::vector<OwnEffect> sOwnEffects;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Online, in the fight of this player and not silent for a while.
bool IsInRoom(uint32_t clientId, const MMOnlineClientState& client) {
    constexpr int64_t LOST_MS = 1500;
    return !client.self && clientId != MMOnline::Instance->ownClientId && client.online && client.isSaveLoaded &&
           client.sceneNum == gPlayState->sceneId && client.roomNum == gPlayState->roomCtx.curRoom.num &&
           NowMs() - client.boss.timeMs < LOST_MS;
}

bool AnyInStage(s32 stage) {
    return std::any_of(MMOnline::Instance->clients.begin(), MMOnline::Instance->clients.end(),
                       [stage](const auto& entry) {
                           return IsInRoom(entry.first, entry.second) && entry.second.boss.stage == stage;
                       });
}

bool IsReady() {
    return MMOnline::Instance != nullptr && MMOnline::Instance->isConnected && gPlayState != nullptr &&
           MMOnline::Instance->IsSaveLoaded();
}

} // namespace

namespace BossSync {

bool IsBoss(const Actor* actor) {
    return actor->id == ACTOR_BOSS_01 && actor->params == ODOLWA;
}

bool IsSynced(const Actor* actor) {
    return IsBoss(actor) || IsHelper(actor->id, actor->params);
}

bool IsHelper(s16 id, s16 params) {
    return id == ACTOR_BOSS_01 && params == ODOLWA_BUG;
}

Actor* Find() {
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first; actor != nullptr; actor = actor->next) {
        if (IsBoss(actor) && actor->update != nullptr && actor->init == nullptr) {
            return actor;
        }
    }
    return nullptr;
}

s32 Stage(Actor* actor) {
    return IsBoss(actor) ? Boss01_GetStage(actor) : (s32)BOSS_STAGE_NONE;
}

bool CanFollow(Actor* actor, uint32_t masterId) {
    if (!IsBoss(actor)) {
        return true;
    }
    auto master = MMOnline::Instance->clients.find(masterId);
    if (master == MMOnline::Instance->clients.end() || master->second.boss.stage != BOSS_STAGE_NONE ||
        master->second.boss.actorId != actor->id) {
        return false;
    }

    s32 stage = Boss01_GetStage(actor);
    if (stage == BOSS_STAGE_INTRO_WAIT) {
        // The others are in the middle of the fight already.
        MMO_DEBUG_LOG("[MMOnline] Boss {}: the fight already runs", actor->id);
        Boss01_SkipIntro(actor, gPlayState);
        return true;
    }
    return stage == BOSS_STAGE_NONE;
}

void Update() {
    static u32 sLastFrame = 0;
    static s16 sLastScene = -1;
    if (!IsReady()) {
        sHasWarp = false;
        sOwnEffects.clear();
        return;
    }
    if (gPlayState->state.frames < sLastFrame || gPlayState->sceneId != sLastScene) {
        sHasWarp = false;
        sOwnEffects.clear();
    }
    sLastFrame = gPlayState->state.frames;
    sLastScene = gPlayState->sceneId;
    if (std::none_of(MMOnline::Instance->clients.begin(), MMOnline::Instance->clients.end(),
                     [](const auto& entry) { return IsInRoom(entry.first, entry.second); })) {
        // Nobody gets them, also not somebody who comes in later.
        sOwnEffects.clear();
    }

    // The boss guards against a player who attacks. A puppet has no attack of its
    // own.
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (client.puppet != nullptr && MMOnline_IsPuppetActor(client.puppet)) {
            Player* puppet = (Player*)client.puppet;
            puppet->unk_ADC = client.boss.swing;
            puppet->unk_D57 = client.boss.shoot;
        }
    }

    Actor* actor = Find();
    if (actor == nullptr || gPlayState->transitionTrigger != TRANS_TRIGGER_OFF) {
        return;
    }

    // A player who comes in after the fight does not have to see its end.
    constexpr u32 JUST_ARRIVED_FRAMES = 60;
    s32 stage = Boss01_GetStage(actor);
    if (stage != BOSS_STAGE_NONE && stage != BOSS_STAGE_INTRO_WAIT) {
        return;
    }

    bool arrived = stage == BOSS_STAGE_INTRO_WAIT || gPlayState->state.frames < JUST_ARRIVED_FRAMES;
    if (arrived && AnyInStage(BOSS_STAGE_DEAD)) {
        MMO_DEBUG_LOG("[MMOnline] Boss {}: the others beat it already", actor->id);
        Boss01_SkipToDead(actor, gPlayState);
    } else if (actor->colChkInfo.health == 0 || AnyInStage(BOSS_STAGE_DEATH) || AnyInStage(BOSS_STAGE_DEAD)) {
        MMO_DEBUG_LOG("[MMOnline] Boss {}: dies here too", actor->id);
        Boss01_StartStage(actor, gPlayState, BOSS_STAGE_DEATH);
    } else if (stage == BOSS_STAGE_NONE && !Boss01_HasSummonedBugs(actor) && AnyInStage(BOSS_STAGE_SUMMON)) {
        MMO_DEBUG_LOG("[MMOnline] Boss {}: summons here too", actor->id);
        Boss01_StartStage(actor, gPlayState, BOSS_STAGE_SUMMON);
    }
}

void AddToPayload(nlohmann::json& payload) {
    Player* player = GET_PLAYER(gPlayState);
    Actor* actor = Find();
    if (actor == nullptr) {
        return;
    }
    payload["boss"] = nlohmann::json{
        { "id", (int)actor->id },
        { "stage", (int)Stage(actor) },
        { "swing", (int)player->unk_ADC },
        { "shoot", (int)player->unk_D57 },
    };
    if (sHasWarp) {
        payload["boss"]["warp"] = nlohmann::json::array({ sWarpX, sWarpZ });
    }
}

void ReadFromPayload(const nlohmann::json& payload, MMOnlineClientState& client) {
    client.boss = MMOnlineBossState{};
    client.boss.timeMs = NowMs();
    if (!payload.contains("boss") || !payload["boss"].is_object()) {
        return;
    }
    const auto& entry = payload["boss"];
    int stage = entry.value("stage", 0);
    if (stage < 0 || stage >= BOSS_STAGE_MAX) {
        return;
    }
    client.boss.actorId = (s16)entry.value("id", -1);
    client.boss.stage = (u8)stage;
    client.boss.swing = (s8)std::clamp(entry.value("swing", 0), -100, 100);
    client.boss.shoot = (u8)std::clamp(entry.value("shoot", 0), 0, 100);
    if (entry.contains("warp") && entry["warp"].is_array() && entry["warp"].size() >= 2 &&
        entry["warp"][0].is_number() && entry["warp"][1].is_number()) {
        f32 x = entry["warp"][0].get<f32>();
        f32 z = entry["warp"][1].get<f32>();
        if (std::isfinite(x) && std::isfinite(z) && fabsf(x) < 1000.0f && fabsf(z) < 1000.0f) {
            client.boss.hasWarp = true;
            client.boss.warpX = x;
            client.boss.warpZ = z;
        }
    }
}

void AddEffects(nlohmann::json& payload) {
    if (sOwnEffects.empty()) {
        return;
    }
    payload["bossEffects"] = nlohmann::json::array();
    for (const OwnEffect& effect : sOwnEffects) {
        payload["bossEffects"].push_back(
            nlohmann::json::array({ effect.kind, effect.pos.x, effect.pos.y, effect.pos.z }));
    }
    sOwnEffects.clear();
}

void ReadEffects(const nlohmann::json& payload) {
    constexpr size_t MAX_EFFECTS = 32;
    if (!payload.contains("bossEffects") || !payload["bossEffects"].is_array() ||
        gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }
    Actor* actor = Find();
    if (actor == nullptr || Stage(actor) != BOSS_STAGE_NONE) {
        return;
    }
    size_t count = 0;
    for (const auto& entry : payload["bossEffects"]) {
        if (!entry.is_array() || entry.size() < 4 || ++count > MAX_EFFECTS ||
            !std::all_of(entry.begin(), entry.begin() + 4, [](const auto& value) { return value.is_number(); })) {
            continue;
        }
        int kind = entry[0].get<int>();
        Vec3f pos = { entry[1].get<f32>(), entry[2].get<f32>(), entry[3].get<f32>() };
        if (kind >= 0 && kind < BOSS_EFFECT_MAX && std::isfinite(pos.x) && std::isfinite(pos.y) &&
            std::isfinite(pos.z)) {
            MMO_DEBUG_LOG("[MMOnline] Boss effect {} at ({:.0f},{:.0f})", kind, pos.x, pos.z);
            Boss01_SpawnRemoteEffect(gPlayState, kind, &pos);
        }
    }
}

} // namespace BossSync

// MARK: - Called by the bosses

extern "C" void MMOnline_NotifyBossEffect(s32 effect, Vec3f* pos) {
    constexpr size_t MAX_WAITING = 32;
    if (IsReady() && sOwnEffects.size() < MAX_WAITING && MMOnline::Instance->IsEnemyRoomMaster()) {
        sOwnEffects.push_back(OwnEffect{ effect, *pos });
    }
}

extern "C" s32 MMOnline_JoinsBossIntro(PlayState* play) {
    if (!IsReady()) {
        return false;
    }
    Player* player = GET_PLAYER(play);
    // Not in the middle of walking in.
    if (play->transitionTrigger != TRANS_TRIGGER_OFF || play->transitionMode != TRANS_MODE_OFF ||
        player->csAction != PLAYER_CSACTION_NONE ||
        (player->stateFlags1 & (PLAYER_STATE1_1 | PLAYER_STATE1_DEAD | PLAYER_STATE1_TALKING | PLAYER_STATE1_20000000))) {
        return false;
    }
    return AnyInStage(BOSS_STAGE_INTRO);
}

extern "C" f32 MMOnline_BossCutsceneOffsetX(void) {
    constexpr f32 SPACE = 45.0f;
    constexpr int MAX_STEPS = 2;
    if (!IsReady()) {
        return 0.0f;
    }
    // Sorted by id, so every client counts the same way.
    int rank = 0;
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (clientId >= MMOnline::Instance->ownClientId) {
            break;
        }
        rank += IsInRoom(clientId, client) ? 1 : 0;
    }
    int step = std::min((rank + 1) / 2, MAX_STEPS);
    return (rank % 2 != 0 ? SPACE : -SPACE) * (f32)step;
}

extern "C" s32 MMOnline_FindRemoteBomb(Vec3f* from, f32 maxDist, Vec3f* pos) {
    if (!IsReady()) {
        return false;
    }
    f32 bestSq = maxDist > 0.0f ? SQ(maxDist) : SQ(10000.0f);
    bool found = false;
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (!IsInRoom(clientId, client)) {
            continue;
        }
        for (const MMOnlineShotState& shot : client.shots) {
            if (shot.hidden || shot.kind == MMOnlineShotKind::Arrow) {
                continue;
            }
            f32 distSq = Math3D_Vec3fDistSq(from, (Vec3f*)&shot.pos);
            if (distSq < bestSq) {
                bestSq = distSq;
                *pos = shot.pos;
                found = true;
            }
        }
    }
    return found;
}

// The players beat the boss at almost the same time, so "the first one decides" is
// not enough: everybody names a place some seconds before, or the place that somebody
// else named already. In the end the one of the lowest client id counts.
static bool FindBossWarp(bool withOwn, f32* x, f32* z) {
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (withOwn && sHasWarp && clientId >= MMOnline::Instance->ownClientId) {
            break;
        }
        if (IsInRoom(clientId, client) && client.boss.hasWarp) {
            *x = client.boss.warpX;
            *z = client.boss.warpZ;
            return true;
        }
    }
    if (withOwn && sHasWarp) {
        *x = sWarpX;
        *z = sWarpZ;
        return true;
    }
    return false;
}

extern "C" void MMOnline_ProposeBossWarp(f32 x, f32 z) {
    if (!IsReady()) {
        return;
    }
    FindBossWarp(false, &x, &z);
    sHasWarp = true;
    sWarpX = x;
    sWarpZ = z;
}

extern "C" s32 MMOnline_IsRemotePlayerNear(f32 x, f32 z, f32 dist) {
    if (!IsReady()) {
        return false;
    }
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (IsInRoom(clientId, client) && client.puppet != nullptr && MMOnline_IsPuppetActor(client.puppet) &&
            fabsf(x - client.puppet->world.pos.x) < dist && fabsf(z - client.puppet->world.pos.z) < dist) {
            return true;
        }
    }
    return false;
}

extern "C" void MMOnline_PlaceBossWarp(f32* x, f32* z) {
    if (!IsReady()) {
        return;
    }
    FindBossWarp(true, x, z);
    sHasWarp = true;
    sWarpX = *x;
    sWarpZ = *z;
}
