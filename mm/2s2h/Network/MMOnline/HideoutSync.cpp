#include "MMOnline.h"
#include "HideoutSync.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include <spdlog/spdlog.h>

extern "C" {
#include "macros.h"
#include "functions.h"
#include "variables.h"
#include "overlays/actors/ovl_En_Test3/z_en_test3.h"

// z_en_test3.c
extern s32 sSakonHideoutPhase;
void EnTest3_Draw(Actor* thisx, PlayState* play);
// z_obj_nozoki.c
extern s32 D_80BA36B0;
}

namespace {
constexpr int64_t STALE_MS = 1500;
// Players who come in together see the opening together.
constexpr int OPENING_TOGETHER_MS = 3000;
// The doors have this long to load after joining.
constexpr int64_t JOIN_MS = 2000;
// A door opens within this time everywhere.
constexpr int64_t CONTROL_MS = 2500;
constexpr s32 RESULTS = ACTORCTX_FLAG_5 | ACTORCTX_FLAG_6;
// The rows of doors, from the entrance on.
constexpr f32 DOOR_ROWS[] = { 66.0f, -262.0f, -590.0f, -918.0f };

int64_t sOpeningMs = 0;
int64_t sJoinMs = 0;
bool sIsReady = false;
bool sHasBelt = false;
uint32_t sDoors = 0;
uint32_t sJoinDoors = 0;
HideoutBelt sBelt{};

int64_t Now() {
    return RemoteMotion::Now();
}

bool IsHere() {
    return MMOnline::Instance != nullptr && MMOnline::Instance->isConnected && MMOnline::Instance->IsSaveLoaded() &&
           gPlayState != nullptr && gPlayState->sceneId == SCENE_SECOM;
}

EnTest3* FindKafei() {
    for (int category : { ACTORCAT_NPC, ACTORCAT_PLAYER }) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->id == ACTOR_EN_TEST3 && actor->update != nullptr && actor->init == nullptr) {
                return (EnTest3*)actor;
            }
        }
    }
    return nullptr;
}

bool PlaysKafei() {
    Player* player = GET_PLAYER(gPlayState);
    return player != nullptr && player->actor.id == ACTOR_EN_TEST3;
}

// The lower half are the doors with a switch, the upper half those that wait for the enemies.
uint32_t DoorBit(s32 params) {
    return 1u << (((params & 0x7F) & 0xF) + ((params & 0x200) != 0 ? 16 : 0));
}

bool IsInHideout(const MMOnlineClientState& client) {
    return !client.self && client.online && client.isSaveLoaded && client.sceneNum == SCENE_SECOM &&
           client.roomNum == gPlayState->roomCtx.curRoom.num && client.hideout.timeMs != 0 &&
           Now() - client.hideout.timeMs < STALE_MS;
}

// Every game comes to the same answer: the lowest id of those who are past the opening.
const MMOnlineClientState* FindLeader() {
    const MMOnlineClientState* leader = nullptr;
    for (const auto& [id, client] : MMOnline::Instance->clients) {
        if (IsInHideout(client) && client.hideout.isReady && (leader == nullptr || id < leader->clientId)) {
            leader = &client;
        }
    }
    return leader;
}

int RowOf(f32 z) {
    return (int)std::count_if(std::begin(DOOR_ROWS), std::end(DOOR_ROWS), [z](f32 row) { return z < row; });
}

bool IsGood(const Vec3f& pos) {
    return std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z) && std::fabs(pos.x) < 5000.0f &&
           std::fabs(pos.y) < 5000.0f && std::fabs(pos.z) < 5000.0f;
}

// Past the walls: a player takes the last position from the home position (Player_UpdateCommon).
void MoveTo(Actor* actor, const Vec3f& pos) {
    actor->world.pos = actor->prevPos = actor->home.pos = pos;
}

nlohmann::json PosToJson(const Vec3f& pos) {
    return nlohmann::json::array({ pos.x, pos.y, pos.z });
}

bool ReadPos(const nlohmann::json& entry, const char* key, Vec3f& pos) {
    auto value = entry.find(key);
    if (value == entry.end() || !value->is_array() || value->size() < 3) {
        return false;
    }
    Vec3f read{ (*value)[0].get<f32>(), (*value)[1].get<f32>(), (*value)[2].get<f32>() };
    if (!IsGood(read)) {
        return false;
    }
    pos = read;
    return true;
}
} // namespace

// The game that runs the belt, or nullptr when it is this one.
static const MMOnlineClientState* FollowedClient() {
    if (!IsHere()) {
        return nullptr;
    }
    const MMOnlineClientState* leader = FindLeader();
    if (leader == nullptr || (sIsReady && sHasBelt && MMOnline::Instance->ownClientId < leader->clientId)) {
        return nullptr;
    }
    return leader;
}

extern "C" void MMOnline_SetHideoutBelt(const HideoutBelt* belt) {
    sBelt = *belt;
    sHasBelt = true;
}

extern "C" s32 MMOnline_GetHideoutStage(s32 stage) {
    if (IsHere()) {
        for (const auto& [id, client] : MMOnline::Instance->clients) {
            if (IsInHideout(client)) {
                stage = std::max(stage, client.hideout.belt.stage);
            }
        }
    }
    return stage;
}

extern "C" s32 MMOnline_FollowsHideoutBelt(HideoutBelt* belt) {
    const MMOnlineClientState* leader = FollowedClient();
    if (leader == nullptr) {
        return false;
    }
    *belt = leader->hideout.belt;
    return true;
}

extern "C" s32 MMOnline_IsBehindInHideout(void) {
    if (!IsHere() || sOpeningMs != 0 || sJoinMs != 0) {
        return false;
    }
    return std::any_of(MMOnline::Instance->clients.begin(), MMOnline::Instance->clients.end(), [](const auto& entry) {
        return IsInHideout(entry.second) &&
               (entry.second.hideout.isReady || entry.second.hideout.openingMs > OPENING_TOGETHER_MS);
    });
}

extern "C" HideoutJoin MMOnline_JoinHideout(void) {
    if (!MMOnline_IsBehindInHideout()) {
        return HIDEOUT_JOIN_NONE;
    }
    const MMOnlineClientState* leader = FindLeader();
    if (leader == nullptr) {
        return HIDEOUT_JOIN_WAIT;
    }
    const MMOnlineHideoutState& state = leader->hideout;
    sJoinMs = Now();
    sJoinDoors = state.doors;
    sIsReady = true;
    D_80BA36B0 = 1;
    if (state.playsKafei) {
        gPlayState->actorCtx.flags |= ACTORCTX_FLAG_4;
    }
    MMOnline_CatchUpInHideout(&GET_PLAYER(gPlayState)->actor);
    if (EnTest3* kafei = FindKafei()) {
        MoveTo(&kafei->player.actor, state.kafei);
    }
    SPDLOG_INFO("[MMOnline] Joined client {} in Sakon's Hideout, belt at {}", leader->clientId, state.belt.distance);
    return HIDEOUT_JOIN_NOW;
}

extern "C" void MMOnline_OnHideoutOpening(void) {
    sOpeningMs = Now();
}

extern "C" s32 MMOnline_HasJoinedHideout(void) {
    return sJoinMs != 0;
}

extern "C" s32 MMOnline_IsHideoutDoorOpen(s32 params) {
    return sJoinMs != 0 && Now() - sJoinMs < JOIN_MS && (sJoinDoors & DoorBit(params)) != 0;
}

extern "C" s32 MMOnline_MayOpenHideoutDoor(s32 params, s32 isClear) {
    const MMOnlineClientState* leader = FollowedClient();
    return leader != nullptr ? (leader->hideout.doors & DoorBit(params)) != 0 : isClear;
}

extern "C" s32 MMOnline_IsHideoutControlWrong(void) {
    static int64_t sWrongMs = 0;
    const MMOnlineClientState* leader = FollowedClient();
    if (leader == nullptr || Play_InCsMode(gPlayState) ||
        (gPlayState->actorCtx.flags & (ACTORCTX_FLAG_4 | RESULTS)) != 0 || leader->hideout.playsKafei == PlaysKafei()) {
        sWrongMs = 0;
        return false;
    }
    if (sWrongMs == 0) {
        sWrongMs = Now();
    }
    if (Now() - sWrongMs < CONTROL_MS) {
        return false;
    }
    sWrongMs = 0;
    SPDLOG_INFO("[MMOnline] The others play {} in the hideout", leader->hideout.playsKafei ? "Kafei" : "Link");
    return true;
}

extern "C" void MMOnline_SetHideoutDoor(s32 params, s32 isOpen) {
    if (isOpen) {
        sDoors |= DoorBit(params);
    } else {
        sDoors &= ~DoorBit(params);
    }
}

extern "C" void MMOnline_CatchUpInHideout(Actor* actor) {
    if (!IsHere()) {
        return;
    }
    const bool isKafei = actor->id == ACTOR_EN_TEST3;
    int row = RowOf(actor->world.pos.z);
    const Vec3f* target = nullptr;
    for (const auto& [id, client] : MMOnline::Instance->clients) {
        if (!IsInHideout(client) || !client.hideout.isReady) {
            continue;
        }
        const Vec3f& pos = isKafei ? client.hideout.kafei : client.hideout.link;
        if (RowOf(pos.z) > row) {
            row = RowOf(pos.z);
            target = &pos;
        }
    }
    if (target == nullptr) {
        return;
    }
    MoveTo(actor, *target);
    SPDLOG_INFO("[MMOnline] {} moved up to the others in the hideout", isKafei ? "Kafei" : "Link");
}

extern "C" s32 MMOnline_IsHideoutInUse(void) {
    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected) {
        return false;
    }
    return std::any_of(online->clients.begin(), online->clients.end(), [](const auto& entry) {
        const MMOnlineClientState& client = entry.second;
        return !client.self && client.online && client.isSaveLoaded &&
               (client.sceneNum == SCENE_IKANA || client.sceneNum == SCENE_SECOM);
    });
}

namespace HideoutSync {
void OnSceneInit() {
    sOpeningMs = sJoinMs = 0;
    sIsReady = sHasBelt = false;
    sDoors = sJoinDoors = 0;
    sBelt = {};
}

void AddToPayload(nlohmann::json& payload) {
    if (gPlayState->sceneId != SCENE_SECOM) {
        return;
    }
    EnTest3* kafei = FindKafei();
    if (kafei == nullptr) {
        return;
    }
    // The opening ends after the first door has closed again.
    if (!sIsReady && sOpeningMs != 0 && D_80BA36B0 != 0 && !Play_InCsMode(gPlayState)) {
        sIsReady = true;
    }
    const bool playsKafei = PlaysKafei();
    // A door that opens hands over the control a little later.
    const bool isHandingOver = (gPlayState->actorCtx.flags & ACTORCTX_FLAG_4) != 0;
    Player* link = kafei->link != nullptr ? kafei->link : GET_PLAYER(gPlayState);

    nlohmann::json hideout = {
        { "ready", sIsReady && sHasBelt },
        { "opening", sOpeningMs != 0 ? (int)std::min<int64_t>(Now() - sOpeningMs, 60000) : 0 },
        { "drawKafei", playsKafei },
        { "playsKafei", playsKafei != isHandingOver },
        { "doors", sDoors },
        { "link", PosToJson(link->actor.world.pos) },
        { "kafei", PosToJson(kafei->player.actor.world.pos) },
    };
    if (sHasBelt) {
        hideout["belt"] = nlohmann::json::array({ sBelt.distance, sBelt.speed, sBelt.stage, sBelt.mode, sBelt.timer,
                                                  gPlayState->actorCtx.flags & RESULTS });
        hideout["mask"] = PosToJson(sBelt.mask);
    }
    payload["hideout"] = std::move(hideout);
}

void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client) {
    auto entry = payload.find("hideout");
    if (entry == payload.end() || !entry->is_object()) {
        client.hideout = MMOnlineHideoutState{};
        return;
    }
    MMOnlineHideoutState state;
    state.timeMs = Now();
    state.openingMs = entry->value("opening", 0);
    state.drawsKafei = entry->value("drawKafei", false);
    state.playsKafei = entry->value("playsKafei", false);
    state.doors = entry->value("doors", 0u);
    const bool hasPlaces = ReadPos(*entry, "link", state.link) && ReadPos(*entry, "kafei", state.kafei);
    auto belt = entry->find("belt");
    if (hasPlaces && belt != entry->end() && belt->is_array() && belt->size() >= 6 &&
        ReadPos(*entry, "mask", state.belt.mask)) {
        state.belt.distance = (*belt)[0].get<f32>();
        state.belt.speed = (*belt)[1].get<f32>();
        state.belt.stage = std::clamp((*belt)[2].get<int>(), 0, 2);
        state.belt.mode = std::clamp((*belt)[3].get<int>(), 0, 2);
        state.belt.timer = std::clamp((*belt)[4].get<int>(), 0, 80);
        state.belt.result = (*belt)[5].get<int>() & RESULTS;
        state.isReady =
            entry->value("ready", false) && std::isfinite(state.belt.distance) && std::isfinite(state.belt.speed);
    }
    client.hideout = state;
}

bool DrawKafei(const MMOnlineClientState& client, Player* puppet, PlayState* play) {
    if (!IsHere() || !client.hideout.drawsKafei || !IsInHideout(client)) {
        return false;
    }
    EnTest3* own = FindKafei();
    if (own == nullptr || own->player.skelAnime.skeleton == nullptr || puppet->skelAnime.jointTable == nullptr) {
        return false;
    }
    // The own Kafei lends the model, the puppet has the pose.
    static EnTest3 sKafei;
    sKafei = *own;
    Player& kafei = sKafei.player;
    kafei.actor = puppet->actor;
    kafei.actor.id = ACTOR_EN_TEST3;
    kafei.skelAnime.jointTable = puppet->skelAnime.jointTable;
    kafei.skelAnime.movementFlags = puppet->skelAnime.movementFlags;
    kafei.stateFlags1 = kafei.stateFlags2 = kafei.stateFlags3 = 0;
    kafei.invincibilityTimer = 0;
    kafei.meleeWeaponState = PLAYER_MELEE_WEAPON_STATE_0;
    kafei.getItemDrawIdPlusOne = GID_NONE + 1;
    kafei.heldActor = nullptr;
    kafei.focusActor = nullptr;
    kafei.headLimbRot = puppet->headLimbRot;
    kafei.upperLimbRot = puppet->upperLimbRot;
    kafei.upperLimbYawSecondary = puppet->upperLimbYawSecondary;
    kafei.unk_AAA = puppet->unk_AAA;
    kafei.unk_AB8 = puppet->unk_AB8;
    EnTest3_Draw(&kafei.actor, play);
    puppet->actor.focus.pos = kafei.actor.focus.pos;
    std::copy(std::begin(kafei.bodyPartsPos), std::end(kafei.bodyPartsPos), std::begin(puppet->bodyPartsPos));
    return true;
}
} // namespace HideoutSync
