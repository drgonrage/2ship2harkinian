#include "MMOnline.h"
#include "CartSync.h"
#include "MenuPause.h"
#include "WorldSync.h"

#include <algorithm>
#include <cmath>
#include <map>

#include <spdlog/spdlog.h>

#include "2s2h/BenGui/Notification.h"

extern "C" {
#include "z64.h"
#include "macros.h"
#include "functions.h"
#include "variables.h"
#include "overlays/actors/ovl_Obj_Um/z_obj_um.h"
#include "overlays/actors/ovl_En_In/z_en_in.h"
#include "overlays/actors/ovl_En_Arrow/z_en_arrow.h"

// z_obj_um.c
void ObjUm_RanchWait(ObjUm* cart, PlayState* play);
void ObjUm_TerminaFieldIdle(ObjUm* cart, PlayState* play);
void ObjUm_WaitForRiders(ObjUm* cart, PlayState* play);
void ObjUm_RunMinigame(ObjUm* cart, PlayState* play);
void func_80B7A614(ObjUm* cart, PlayState* play);
void func_80B7A7AC(ObjUm* cart, PlayState* play);
void ObjUm_ShowBanditHit(EnHorse* bandit);
// z_en_arrow.c
void func_8088ACE0(EnArrow* arrow, PlayState* play);
}

namespace {
constexpr int64_t STALE_MS = 1500;
// Longer than a scene takes to load.
constexpr int64_t RIDE_GAP_MS = 20000;
constexpr s32 BANDIT_FLAGS = OBJ_UM_FLAG_0200 | OBJ_UM_FLAG_0400;

// The cart of this frame. Only valid until the next one.
ObjUm* sCart = nullptr;
u32 sLastFrame = 0;
CartStage sStage = CartStage::None;
// The ride goes on until this player was on no cart for RIDE_GAP_MS.
int64_t sRideMs = 0;
int64_t sReadyMs = 0;
int64_t sYieldUntilMs = 0;
int64_t sCartOutUntilMs = 0;
int64_t sLastOutMs = 0;
bool sSaidWaiting = false;
bool sWasConnected = false;
uint32_t sOwner = 0;
uint32_t sStarter = 0;
int sResult = CART_RESULT_NONE;

int sOwnHits[2]{};
int sOwnKnocks[2]{};
int64_t sOwnHitMs[2]{};
BanditHit sPendingHits[2]{};
// Every hit that counted, in the numbers of the game that runs the chase.
int sBanditHits[2]{};

struct Rider {
    int64_t seenMs = 0;
    bool counted = false;
    int hits[2]{};
    int knocks[2]{};
};
std::map<uint32_t, Rider> sRiders;
std::map<uint32_t, Vec3f> sSeats;
Vec3f sOwnSeat{ 2000.0f, 1070.0f, 0.0f };

int64_t Now() {
    return RemoteMotion::Now();
}

ObjUm* FindRide() {
    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || gPlayState == nullptr || !online->IsSaveLoaded()) {
        return nullptr;
    }
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->id != ACTOR_OBJ_UM || actor->update == nullptr || actor->init != nullptr) {
            continue;
        }
        ObjUm* cart = (ObjUm*)actor;
        if (cart->actionFunc == nullptr || cart->actionFunc == ObjUm_RanchWait ||
            cart->actionFunc == ObjUm_TerminaFieldIdle ||
            // Cremia leaves without a player.
            (cart->type == OBJ_UM_TYPE_RANCH && !CHECK_WEEKEVENTREG(WEEKEVENTREG_31_80))) {
            continue;
        }
        return cart;
    }
    return nullptr;
}

CartStage StageOf(const ObjUm* cart) {
    if (cart->type == OBJ_UM_TYPE_POST_MILK_RUN) {
        return CartStage::Home;
    }
    if (cart->type != OBJ_UM_TYPE_MILK_RUN_MINIGAME) {
        return CartStage::Intro;
    }
    if (cart->actionFunc == func_80B7A614 || cart->actionFunc == func_80B7A7AC) {
        return CartStage::Chase;
    }
    return cart->actionFunc == ObjUm_RunMinigame     ? CartStage::Ending
           : cart->actionFunc == ObjUm_WaitForRiders ? CartStage::Ready
                                                     : CartStage::Intro;
}

void ResetRide() {
    sRideMs = sReadyMs = 0;
    sSaidWaiting = false;
    sOwner = sStarter = 0;
    sResult = CART_RESULT_NONE;
    for (int i = 0; i < 2; i++) {
        sOwnHits[i] = sOwnKnocks[i] = sBanditHits[i] = 0;
        sOwnHitMs[i] = 0;
        sPendingHits[i] = BANDIT_HIT_NONE;
    }
    sRiders.clear();
    sSeats.clear();
}

bool IsPaused() {
    return MMOnline_IsWorldStopped(gPlayState);
}

// On the cart of the same scene, with fresh news.
bool IsOnThisCart(const MMOnlineClientState& client) {
    return sCart != nullptr && !client.self && client.clientId != MMOnline::Instance->ownClientId && client.online &&
           client.sceneNum == gPlayState->sceneId && client.cart.stage != CartStage::None &&
           client.cart.type == sCart->type && Now() - client.cart.timeMs < STALE_MS;
}

// Who runs the chase: whoever runs it already, else the one who started the ride, else the
// lowest id. Every game comes to the same answer.
void ChooseOwner() {
    MMOnline* online = MMOnline::Instance;
    const uint32_t self = online->ownClientId;
    uint32_t before = sOwner;
    uint32_t starter = sStarter;
    for (const auto& [id, client] : online->clients) {
        if (IsOnThisCart(client) && client.cart.starter != 0 && (starter == 0 || client.cart.starter < starter)) {
            starter = client.cart.starter;
        }
    }
    sStarter = starter;

    auto canRun = [](CartStage stage, bool paused) {
        return !paused && (stage == CartStage::Ready || stage == CartStage::Chase);
    };
    uint32_t best = 0;
    bool bestRuns = false;
    auto consider = [&](uint32_t id, bool runs) {
        bool isBetter = best == 0 || (runs != bestRuns ? runs : best != starter && (id == starter || id < best));
        if (isBetter) {
            best = id;
            bestRuns = runs;
        }
    };
    if (self != 0 && canRun(sStage, IsPaused())) {
        consider(self, before == self && sStage == CartStage::Chase && Now() >= sYieldUntilMs);
    }
    for (const auto& [id, client] : online->clients) {
        if (IsOnThisCart(client) && canRun(client.cart.stage, client.cart.paused)) {
            consider(id, client.cart.runs);
        }
    }
    sOwner = best;
    if (sOwner != before) {
        sPendingHits[0] = sPendingHits[1] = BANDIT_HIT_NONE;
        SPDLOG_INFO("[MMOnline] Cart: client {} runs the chase (this is {})", sOwner, self);
    }
}

void ReadRiders() {
    for (const auto& [id, client] : MMOnline::Instance->clients) {
        if (!IsOnThisCart(client)) {
            continue;
        }
        Rider& rider = sRiders[id];
        rider.seenMs = Now();
        for (int i = 0; i < 2; i++) {
            // The hits from before this game knew the rider are counted already.
            if (rider.counted && client.cart.ownHits[i] > rider.hits[i] && sStage == CartStage::Chase &&
                sOwner == MMOnline::Instance->ownClientId) {
                const bool isKnock = client.cart.ownKnocks[i] > rider.knocks[i];
                sPendingHits[i] = std::max(sPendingHits[i], isKnock ? BANDIT_HIT_ATTACKING : BANDIT_HIT_HURT);
            }
            rider.hits[i] = client.cart.ownHits[i];
            rider.knocks[i] = client.cart.ownKnocks[i];
        }
        rider.counted = true;
        if (sResult == CART_RESULT_NONE && client.cart.result != CART_RESULT_NONE) {
            sResult = client.cart.result;
            SPDLOG_INFO("[MMOnline] Cart: the ride of client {} is {}", id,
                        sResult == CART_RESULT_WON ? "won" : "lost");
        }
    }
}

void UpdateResult() {
    if (sResult != CART_RESULT_NONE || sCart->type != OBJ_UM_TYPE_MILK_RUN_MINIGAME) {
        return;
    }
    if (sCart->flags & OBJ_UM_FLAG_MINIGAME_FINISHED) {
        sResult = sCart->areAllPotsBroken ? CART_RESULT_LOST : CART_RESULT_WON;
        SPDLOG_INFO("[MMOnline] Cart: the ride is {}", sResult == CART_RESULT_WON ? "won" : "lost");
    } else if (CHECK_WEEKEVENTREG(WEEKEVENTREG_ESCORTED_CREMIA)) {
        // The others have left the track before this player saw the end.
        sResult = CART_RESULT_WON;
    } else if (CHECK_WEEKEVENTREG(WEEKEVENTREG_52_02)) {
        sResult = CART_RESULT_LOST;
    }
}

// The places on the bed of the cart, in the units of its model. The pots are at x 6800.
constexpr Vec3f SEATS[] = { { 2000.0f, 1070.0f, -1300.0f }, { 2000.0f, 1070.0f, 1300.0f },
                            { 3900.0f, 1070.0f, 0.0f },     { 100.0f, 1070.0f, 0.0f },
                            { 3900.0f, 1070.0f, -1700.0f }, { 3900.0f, 1070.0f, 1700.0f },
                            { 100.0f, 1070.0f, -1700.0f },  { 100.0f, 1070.0f, 1700.0f } };

nlohmann::json BanditToJson(const EnHorse* bandit, int hits) {
    return nlohmann::json::array({ bandit->banditPosition.x, bandit->actor.world.pos.y, bandit->banditPosition.z,
                                   (int)bandit->actor.shape.rot.y, bandit->unk_540.x, bandit->unk_540.y,
                                   bandit->unk_540.z, bandit->unk_54C, bandit->unk_550, bandit->unk_558,
                                   bandit->unk_55C, bandit->unk_560, bandit->unk_564, bandit->curRaceWaypoint,
                                   bandit->unk_554, bandit->unk_568, hits });
}

bool IsGood(const Vec3f& pos) {
    constexpr f32 MAX_COORD = 32000.0f;
    // False for NaN too.
    return fabsf(pos.x) <= MAX_COORD && fabsf(pos.y) <= MAX_COORD && fabsf(pos.z) <= MAX_COORD;
}

bool ReadBandit(const nlohmann::json& row, MMOnlineBanditState& bandit, int64_t now) {
    if (!row.is_array() || row.size() < 17) {
        return false;
    }
    Vec3f pos{ row[0].get<f32>(), row[1].get<f32>(), row[2].get<f32>() };
    Vec3f from{ row[4].get<f32>(), row[5].get<f32>(), row[6].get<f32>() };
    if (!IsGood(pos) || !IsGood(from)) {
        return false;
    }
    bandit.pos = pos;
    bandit.motion.Push(pos, now);
    bandit.yaw = (s16)row[3].get<int>();
    bandit.from = from;
    for (int i = 0; i < 8; i++) {
        bandit.values[i] = row[7 + i].get<int>();
    }
    // The place next to the cart (an index of unk_360), and a time that it divides by.
    bandit.values[1] = std::clamp(bandit.values[1], 0, 15);
    bandit.values[4] = std::max(bandit.values[4], 1);
    bandit.side = row[15].get<f32>();
    bandit.hits = row[16].get<int>();
    return true;
}

void ShowBandit(EnHorse* horse, const MMOnlineBanditState& state, int index) {
    if (horse == nullptr || horse->actor.update == nullptr) {
        return;
    }
    Vec3f from = horse->actor.world.pos;
    // The horse moves there in its own update, and finds the floor itself.
    horse->banditPosition = state.motion.Position(from, state.pos, Now());
    if (fabsf(from.y - state.pos.y) > 100.0f) {
        horse->actor.world.pos.y = state.pos.y;
        horse->actor.velocity.y = 0.0f;
    }
    Math_SmoothStepToS(&horse->actor.shape.rot.y, state.yaw, 2, 0x640, 0x10);
    horse->unk_540 = state.from;
    horse->unk_54C = state.values[0];
    horse->unk_550 = state.values[1];
    horse->unk_558 = state.values[2];
    horse->unk_55C = state.values[3];
    horse->unk_560 = state.values[4];
    horse->unk_564 = state.values[5];
    horse->curRaceWaypoint = std::max(state.values[6], 0);
    horse->unk_568 = state.side;
    horse->unk_588 = sCart->dyna.actor.shape.rot.y;

    constexpr int64_t OWN_HIT_MS = 1000;
    if (state.hits > sBanditHits[index] && Now() - sOwnHitMs[index] > OWN_HIT_MS) {
        ObjUm_ShowBanditHit(horse);
    }
    sBanditHits[index] = state.hits;
}

void LogBanditHit(const char* what, int index) {
    // Without other players there is no shared cart.
    const EnHorse* horse = sCart == nullptr ? nullptr : index == 0 ? sCart->bandit1 : sCart->bandit2;
    if (horse != nullptr) {
        MMO_DEBUG_LOG("[MMOnline] Cart: {} bandit {} at place {} from {}, {} frames left", what, index, horse->unk_550,
                      horse->unk_54C, horse->unk_55C);
    }
}
} // namespace

// MARK: - Called by the cart

extern "C" s32 MMOnline_RidesCart(void) {
    MMOnline* online = MMOnline::Instance;
    return online != nullptr && ((online->isConnected && CHECK_WEEKEVENTREG(WEEKEVENTREG_31_80)) ||
                                 (sRideMs != 0 && Now() - sRideMs < RIDE_GAP_MS));
}

extern "C" s32 MMOnline_IsCartOut(void) {
    return MMOnline::Instance != nullptr && MMOnline::Instance->isConnected && Now() < sCartOutUntilMs;
}

extern "C" s32 MMOnline_GetCartResult(void) {
    return MMOnline_RidesCart() ? sResult : CART_RESULT_NONE;
}

extern "C" s32 MMOnline_HasCartStarted(void) {
    if (!MMOnline_RidesCart()) {
        return false;
    }
    if (sResult != CART_RESULT_NONE) {
        return true;
    }
    if (!MMOnline::Instance->isConnected) {
        return false;
    }
    for (const auto& [id, client] : MMOnline::Instance->clients) {
        if (IsOnThisCart(client) && client.cart.stage >= CartStage::Chase) {
            return true;
        }
    }
    return false;
}

extern "C" s32 MMOnline_MayCartStart(void) {
    // Somebody whose game loads, and somebody who reads what Cremia says.
    constexpr int64_t LOAD_WAIT_MS = 10000;
    constexpr int64_t READ_WAIT_MS = 30000;
    constexpr int64_t SAY_MS = 1000;

    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected || MMOnline_HasCartStarted()) {
        return true;
    }
    int64_t now = Now();
    if (sReadyMs == 0) {
        sReadyMs = now;
    }
    bool isWaiting = false;
    for (const auto& [id, rider] : sRiders) {
        auto it = online->clients.find(id);
        if (it == online->clients.end() || !it->second.online || id == online->ownClientId) {
            continue;
        }
        bool isHere = IsOnThisCart(it->second);
        if (isHere && it->second.cart.stage >= CartStage::Ready) {
            continue;
        }
        isWaiting = isWaiting || now - sReadyMs < (isHere ? READ_WAIT_MS : LOAD_WAIT_MS);
    }
    if (isWaiting) {
        if (!sSaidWaiting && now - sReadyMs > SAY_MS) {
            sSaidWaiting = true;
            Notification::Emit({ .message = "Waiting for the others on the cart.", .remainingTime = 5.0f });
        }
        return false;
    }
    // The others follow this one. Without an answer yet, it is this game.
    return sOwner == 0 || sOwner == online->ownClientId;
}

extern "C" s32 MMOnline_FollowsCart(void) {
    MMOnline* online = MMOnline::Instance;
    return online != nullptr && online->isConnected && sOwner != 0 && sOwner != online->ownClientId;
}

extern "C" void MMOnline_FollowCart(ObjUm* cart, PlayState* play) {
    auto it = MMOnline::Instance->clients.find(sOwner);
    if (it == MMOnline::Instance->clients.end() || cart != sCart || !it->second.cart.hasChase) {
        return;
    }
    const MMOnlineCartState& state = it->second.cart;
    Actor* actor = &cart->dyna.actor;

    actor->world.pos = state.motion.Position(actor->world.pos, state.pos, Now());
    actor->velocity = gZeroVec3f;
    actor->speed = 8.0f;
    Math_SmoothStepToS(&actor->shape.rot.y, state.yaw, 2, 0x640, 0x10);
    actor->world.rot.y = actor->shape.rot.y;
    if (cart->donkey != nullptr) {
        Math_SmoothStepToS(&cart->donkey->actor.shape.rot.y, state.donkeyYaw, 2, 0x640, 0x10);
    }
    if (state.point >= 0 && state.point < play->setupPathList[cart->pathIndex].count) {
        cart->pointIndex = state.point;
    }
    cart->flags = (cart->flags & ~BANDIT_FLAGS) | (state.flags & BANDIT_FLAGS);

    for (int i = 0; i < MILK_POTS_COUNT; i++) {
        int life = std::clamp(state.pots[i], 1, 5);
        if (life < cart->potsLife[i]) {
            cart->wasPotHit[i] = true;
            Audio_PlaySfx_AtPos(&cart->potPos[i], life == 1 ? NA_SE_EV_MILK_POT_BROKEN : NA_SE_EV_MILK_POT_DAMAGE);
        }
        cart->potsLife[i] = life;
    }

    ShowBandit(cart->bandit1, state.bandits[0], 0);
    ShowBandit(cart->bandit2, state.bandits[1], 1);
}

extern "C" void MMOnline_SendBanditHit(s32 bandit, s32 isAttacking) {
    sOwnHits[bandit]++;
    sOwnKnocks[bandit] += isAttacking ? 1 : 0;
    sOwnHitMs[bandit] = Now();
    LogBanditHit("hit", bandit);
}

extern "C" s32 MMOnline_TakeBanditHit(s32 bandit) {
    return std::exchange(sPendingHits[bandit], BANDIT_HIT_NONE);
}

extern "C" void MMOnline_OnBanditHit(s32 bandit) {
    sBanditHits[bandit]++;
    LogBanditHit("counted a hit on", bandit);
}

extern "C" s32 MMOnline_IsCartMaskWorn(s32 mask) {
    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected || sCart == nullptr) {
        return false;
    }
    return std::any_of(online->clients.begin(), online->clients.end(), [mask](const auto& entry) {
        return IsOnThisCart(entry.second) && entry.second.currentMask == mask;
    });
}

extern "C" void MMOnline_PlaceCartSeats(ObjUm* cart) {
    // One unit of the world for each frame, when somebody comes or goes.
    constexpr f32 STEP = 100.0f;
    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || cart != sCart || sCart == nullptr) {
        return;
    }
    sSeats.clear();
    int count = 0;
    int own = 0;
    if (online->isConnected) {
        // Sorted by id, so everybody has the same seat in each game.
        for (const auto& [id, client] : online->clients) {
            if (id == online->ownClientId) {
                own = count++;
            } else if (IsOnThisCart(client)) {
                Vec3f seat = SEATS[count++ % ARRAY_COUNT(SEATS)];
                Matrix_MultVec3f(&seat, &sSeats[id]);
            }
        }
    }
    Vec3f target = count > 1 ? SEATS[own % ARRAY_COUNT(SEATS)] : Vec3f{ 2000.0f, 1070.0f, 0.0f };
    Math_StepToF(&sOwnSeat.x, target.x, STEP);
    Math_StepToF(&sOwnSeat.z, target.z, STEP);
    Matrix_MultVec3f(&sOwnSeat, &cart->unk_308);
}

// MARK: - Called by the sync

namespace CartSync {
void OnStart(uint32_t starter) {
    ResetRide();
    sStarter = starter;
    sRideMs = Now();
    if (starter != 0 && starter != MMOnline::Instance->ownClientId) {
        sRiders[starter].seenMs = Now();
    }
}

void OnCartOut() {
    constexpr int64_t OUT_MS = 15000;
    sCartOutUntilMs = Now() + OUT_MS;
}

bool IsRiding() {
    return sCart != nullptr;
}

bool Owns(const Actor* actor) {
    if (sCart == nullptr) {
        return false;
    }
    if (actor == &sCart->dyna.actor) {
        return true;
    }
    for (const EnHorse* bandit : { sCart->bandit1, sCart->bandit2 }) {
        if (bandit != nullptr && (actor == &bandit->actor || actor == (const Actor*)bandit->rider)) {
            return true;
        }
    }
    return false;
}

bool ShowsPlayer(const MMOnlineClientState& client) {
    if (sCart == nullptr) {
        // Their cart is only in the games of the players on it.
        return !client.isInCart && !CHECK_WEEKEVENTREG(WEEKEVENTREG_31_80);
    }
    return sStage >= CartStage::Ready && IsOnThisCart(client) && sSeats.contains(client.clientId);
}

bool PlacePlayer(const MMOnlineClientState& client, Actor* puppet) {
    auto seat = sSeats.find(client.clientId);
    if (sCart == nullptr || seat == sSeats.end() || !IsOnThisCart(client)) {
        return false;
    }
    puppet->world.pos = puppet->prevPos = puppet->focus.pos = seat->second;
    puppet->shape.rot = client.posRot.rot;
    puppet->shape.rot.y = sCart->dyna.actor.shape.rot.y + client.cart.playerYaw;
    puppet->world.rot.y = puppet->shape.rot.y;
    puppet->focus.rot = puppet->shape.rot;
    return true;
}

void AddToPayload(nlohmann::json& payload) {
    if (sCart == nullptr) {
        return;
    }
    const uint32_t self = MMOnline::Instance->ownClientId;
    const Actor* actor = &sCart->dyna.actor;
    bool runs = sOwner == self && self != 0 && sStage == CartStage::Chase && Now() >= sYieldUntilMs;
    nlohmann::json cart{
        { "stage", (int)sStage },
        { "type", (int)sCart->type },
        { "runs", runs },
        { "paused", IsPaused() },
        { "result", sResult },
        { "starter", sStarter },
        { "hits", { sOwnHits[0], sOwnHits[1] } },
        { "knocks", { sOwnKnocks[0], sOwnKnocks[1] } },
        { "yaw", (int)(s16)(GET_PLAYER(gPlayState)->actor.shape.rot.y - actor->shape.rot.y) },
    };
    if (runs && sCart->bandit1 != nullptr && sCart->bandit2 != nullptr) {
        cart["chase"] = nlohmann::json::array(
            { actor->world.pos.x, actor->world.pos.y, actor->world.pos.z, (int)actor->shape.rot.y,
              sCart->donkey != nullptr ? (int)sCart->donkey->actor.shape.rot.y : (int)actor->shape.rot.y,
              sCart->pointIndex, sCart->flags & BANDIT_FLAGS, sCart->potsLife[0], sCart->potsLife[1],
              sCart->potsLife[2], BanditToJson(sCart->bandit1, sBanditHits[0]),
              BanditToJson(sCart->bandit2, sBanditHits[1]) });
    }
    payload["cart"] = std::move(cart);
}

void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client) {
    auto entry = payload.find("cart");
    if (entry == payload.end() || !entry->is_object()) {
        client.cart = MMOnlineCartState{};
        return;
    }
    int64_t now = Now();
    MMOnlineCartState& state = client.cart;
    state.stage = (CartStage)std::clamp(entry->value("stage", 0), 0, (int)CartStage::Home);
    state.type = entry->value("type", 0);
    state.runs = entry->value("runs", false);
    state.paused = entry->value("paused", false);
    state.result = std::clamp(entry->value("result", 0), 0, (int)CART_RESULT_LOST);
    state.starter = entry->value("starter", 0u);
    state.playerYaw = (s16)entry->value("yaw", 0);
    state.timeMs = now;
    auto hits = entry->find("hits");
    if (hits != entry->end() && hits->is_array() && hits->size() >= 2) {
        state.ownHits[0] = (*hits)[0].get<int>();
        state.ownHits[1] = (*hits)[1].get<int>();
    }
    auto knocks = entry->find("knocks");
    if (knocks != entry->end() && knocks->is_array() && knocks->size() >= 2) {
        state.ownKnocks[0] = (*knocks)[0].get<int>();
        state.ownKnocks[1] = (*knocks)[1].get<int>();
    }

    auto chase = entry->find("chase");
    if (chase == entry->end() || !chase->is_array() || chase->size() < 12) {
        state.hasChase = false;
        return;
    }
    const auto& row = *chase;
    Vec3f pos{ row[0].get<f32>(), row[1].get<f32>(), row[2].get<f32>() };
    if (!IsGood(pos) || !ReadBandit(row[10], state.bandits[0], now) || !ReadBandit(row[11], state.bandits[1], now)) {
        return;
    }
    state.pos = pos;
    state.motion.Push(pos, now);
    state.yaw = (s16)row[3].get<int>();
    state.donkeyYaw = (s16)row[4].get<int>();
    state.point = row[5].get<int>();
    state.flags = row[6].get<int>();
    for (int i = 0; i < 3; i++) {
        state.pots[i] = row[7 + i].get<int>();
    }
    state.hasChase = true;
}

void Update() {
    constexpr int64_t OUT_EVERY_MS = 5000;
    constexpr int64_t YIELD_MS = 2000;
    MMOnline* online = MMOnline::Instance;
    int64_t now = Now();
    ObjUm* cart = FindRide();
    if (cart == nullptr) {
        sCart = nullptr;
        sStage = CartStage::None;
        sOwner = 0;
        sReadyMs = 0;
        sSeats.clear();
        if (sRideMs != 0 && now - sRideMs > RIDE_GAP_MS) {
            ResetRide();
        }
        sWasConnected = online->isConnected;
        return;
    }
    if (sRideMs != 0 && now - sRideMs > RIDE_GAP_MS) {
        ResetRide();
    }
    if (cart != sCart || gPlayState->state.frames < sLastFrame) {
        sOwner = 0;
        sReadyMs = 0;
        sSaidWaiting = false;
        sSeats.clear();
        sOwnSeat = { 2000.0f, 1070.0f, 0.0f };
    }
    sLastFrame = gPlayState->state.frames;
    sCart = cart;
    sStage = StageOf(cart);
    if (!online->isConnected) {
        // It goes on alone. What the others do is not known any more.
        sWasConnected = false;
        if (sRideMs != 0) {
            sRideMs = now;
        }
        UpdateResult();
        return;
    }
    if (!sWasConnected) {
        // The others may have gone on without this player.
        sWasConnected = true;
        sYieldUntilMs = now + YIELD_MS;
        sRiders.clear();
    }
    sRideMs = now;
    ReadRiders();
    UpdateResult();
    ChooseOwner();
    if (now - sLastOutMs > OUT_EVERY_MS) {
        sLastOutMs = now;
        WorldSync::SendCartOut();
    }

    constexpr int64_t LOG_MS = 1000;
    static int64_t sNextLogMs = 0;
    if (now >= sNextLogMs) {
        sNextLogMs = now + LOG_MS;
        const Vec3f& pos = cart->dyna.actor.world.pos;
        const Vec3f& own = GET_PLAYER(gPlayState)->actor.world.pos;
        const Vec3f* first = cart->bandit1 != nullptr ? &cart->bandit1->actor.world.pos : &gZeroVec3f;
        const Vec3f* second = cart->bandit2 != nullptr ? &cart->bandit2->actor.world.pos : &gZeroVec3f;
        MMO_DEBUG_LOG(
            "[MMOnline] Cart: type {} stage {} run by {} (this is {}), pots {} {} {}, at {:.0f} {:.0f} {:.0f}, "
            "bandits {:.0f} {:.0f} {:.0f} and {:.0f} {:.0f} {:.0f}, player {:.0f} {:.0f} {:.0f}, others {}",
            cart->type, (int)sStage, sOwner, online->ownClientId, cart->potsLife[0], cart->potsLife[1],
            cart->potsLife[2], pos.x, pos.y, pos.z, first->x, first->y, first->z, second->x, second->y, second->z,
            own.x, own.y, own.z, sSeats.size());
    }
}

// From the seat of the player to where the bandit is when the arrow gets there.
void ShootAtBandit(const EnHorse* bandit) {
    constexpr f32 SPEED = 150.0f;
    Vec3f from = GET_PLAYER(gPlayState)->actor.world.pos;
    from.y += 50.0f;
    Vec3f to = bandit->actor.world.pos;
    const f32 frames = Math_Vec3f_DistXYZ(&from, &to) / SPEED;
    to.x += (to.x - bandit->actor.prevPos.x) * frames;
    to.y += 100.0f; // the middle of its cylinder
    to.z += (to.z - bandit->actor.prevPos.z) * frames;
    auto* arrow = (EnArrow*)Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_EN_ARROW, from.x, from.y, from.z,
                                        Math_Vec3f_Pitch(&from, &to), Math_Vec3f_Yaw(&from, &to), 0, ARROW_TYPE_NORMAL);
    if (arrow == nullptr) {
        return;
    }
    arrow->actor.flags |= ACTOR_FLAG_DRAW_CULLING_DISABLED | ACTOR_FLAG_UPDATE_CULLING_DISABLED;
    // As the bow does. On the cart arrows only fly as long as this counts down.
    GET_PLAYER(gPlayState)->unk_D57 = 4;
    arrow->actionFunc = func_8088ACE0;
    arrow->unk_228 = arrow->actor.world.pos;
    arrow->unk_260 = 16;
    Actor_SetSpeeds(&arrow->actor, SPEED);
}

void DebugStep(bool skipsIntro, bool hitsBandits, bool shootsBandits) {
    if (sCart == nullptr || sCart->type != OBJ_UM_TYPE_MILK_RUN_MINIGAME) {
        return;
    }
    if (skipsIntro && sStage == CartStage::Intro && gPlayState->csCtx.state == CS_STATE_RUN) {
        Message_CloseTextbox(gPlayState);
        gPlayState->csCtx.state = CS_STATE_STOP;
    }
    // Just before the bandit reaches the pots, where the news of a hit may come too late.
    constexpr s32 LATE_FRAMES = 8;
    if (shootsBandits && sStage == CartStage::Chase && gPlayState->state.frames % 4 == 0) {
        for (const EnHorse* bandit : { sCart->bandit1, sCart->bandit2 }) {
            if (bandit != nullptr && bandit->unk_550 == 3 && bandit->unk_55C <= LATE_FRAMES) {
                ShootAtBandit(bandit);
            }
        }
    }
    if (hitsBandits && sStage == CartStage::Chase && MMOnline_FollowsCart()) {
        const EnHorse* bandits[] = { sCart->bandit1, sCart->bandit2 };
        for (int i = 0; i < 2; i++) {
            // As an arrow does. The number is the place where a bandit reaches the pots.
            if (bandits[i] != nullptr && bandits[i]->unk_550 == 3) {
                sCart->banditsCollisions[i].base.acFlags |= AC_HIT;
            }
        }
    }
}

// The cart of the last scene is gone.
void OnSceneInit() {
    sCart = nullptr;
    sStage = CartStage::None;
    sSeats.clear();
}

void OnDisconnect() {
    sOwner = 0;
    sWasConnected = false;
    sCartOutUntilMs = 0;
    sSeats.clear();
}
} // namespace CartSync
