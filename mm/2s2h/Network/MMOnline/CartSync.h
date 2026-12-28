#ifndef MM_ONLINE_CART_SYNC_H
#define MM_ONLINE_CART_SYNC_H

#include "z64.h"

// Cremia's milk run with everybody on one cart. Each game has its own cart, cutscenes and
// texts, but one game runs the chase: it moves the cart and the bandits and breaks the pots.
// The others show that, send their hits, and take over when that game stops. All of them
// get the same result, and each one leaves the track with it.

struct ObjUm;

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { CART_RESULT_NONE, CART_RESULT_WON, CART_RESULT_LOST } CartResult;

// How another player hit a bandit. Only one that rides at the pots is knocked back.
typedef enum { BANDIT_HIT_NONE, BANDIT_HIT_HURT, BANDIT_HIT_ATTACKING } BanditHit;

// MARK: - Called by the cart (z_obj_um.c)

// This player is on a ride that is shared, also between two of its scenes.
s32 MMOnline_RidesCart(void);
// Another player is away with Cremia, so she is not at the ranch.
s32 MMOnline_IsCartOut(void);
// The chase runs already, or is over: a player who is late skips to it.
s32 MMOnline_HasCartStarted(void);
// The intro is over here. True when the others are ready too, or took too long.
s32 MMOnline_MayCartStart(void);
// How the chase ended, for everybody on the cart (CartResult).
s32 MMOnline_GetCartResult(void);
// Another game runs the chase.
s32 MMOnline_FollowsCart(void);
void MMOnline_FollowCart(struct ObjUm* cart, PlayState* play);
// The player of this game hit a bandit that another game runs. The news takes a moment, so it says
// whether the bandit was attacking when it was hit.
void MMOnline_SendBanditHit(s32 bandit, s32 isAttacking);
// Another player hit a bandit that this game runs (BanditHit). Once for each hit.
s32 MMOnline_TakeBanditHit(s32 bandit);
// A hit counted here, by any player. The others show it.
void MMOnline_OnBanditHit(s32 bandit);
// Another player on the cart wears this mask.
s32 MMOnline_IsCartMaskWorn(s32 mask);
// Called while the cart is drawn, with the matrix of its bed.
void MMOnline_PlaceCartSeats(struct ObjUm* cart);

#ifdef __cplusplus
}

#include <cstdint>
#include <nlohmann/json.hpp>
#include "RemoteMotion.h"

struct MMOnlineClientState;

// What the cart of another player does.
enum class CartStage : u8 { None, Intro, Ready, Chase, Ending, Home };

struct MMOnlineBanditState {
    Vec3f pos{};
    RemoteMotion motion;
    s16 yaw = 0;
    Vec3f from{};
    int values[8]{};
    f32 side = 0.0f;
    int hits = 0;
};

struct MMOnlineCartState {
    CartStage stage = CartStage::None;
    int type = 0;
    // This game runs the chase.
    bool runs = false;
    bool paused = false;
    int result = CART_RESULT_NONE;
    // Who started the ride.
    uint32_t starter = 0;
    int ownHits[2]{};
    // Those of them that hit an attacking bandit.
    int ownKnocks[2]{};
    s16 playerYaw = 0;
    int64_t timeMs = 0;

    bool hasChase = false;
    Vec3f pos{};
    RemoteMotion motion;
    s16 yaw = 0;
    s16 donkeyYaw = 0;
    int point = 0;
    int flags = 0;
    int pots[3]{};
    MMOnlineBanditState bandits[2];
};

namespace CartSync {
void Update();
void OnDisconnect();
void OnSceneInit();
// `starter` said yes to Cremia, and this player goes along.
void OnStart(uint32_t starter);
void OnCartOut();
bool IsRiding();
// The cart and its bandits have their own packets, and not those of the NPCs.
bool Owns(const Actor* actor);
bool ShowsPlayer(const MMOnlineClientState& client);
// Puts another rider on their seat. False when they are not on this cart.
bool PlacePlayer(const MMOnlineClientState& client, Actor* puppet);
void AddToPayload(nlohmann::json& payload);
void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client);
// See MMOnlineCVar::DebugStoryTest.
void DebugStep(bool skipsIntro, bool hitsBandits, bool shootsBandits);
} // namespace CartSync
#endif

#endif // MM_ONLINE_CART_SYNC_H
