#ifndef MMONLINE_HIDEOUT_SYNC_H
#define MMONLINE_HIDEOUT_SYNC_H

// Sakon's Hideout. Every player plays both Link and Kafei. The switches, the blocks and the
// enemies are shared, and with them who is in control. One game runs the conveyor belt with the
// Sun's Mask, and decides for all whether it is saved.

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HideoutBelt {
    f32 distance;
    f32 speed;
    Vec3f mask;
    s32 stage;
    s32 mode;
    s32 timer;
    // ACTORCTX_FLAG_5 when the mask is lost, ACTORCTX_FLAG_6 when it is saved.
    s32 result;
} HideoutBelt;

typedef enum HideoutJoin { HIDEOUT_JOIN_NONE, HIDEOUT_JOIN_WAIT, HIDEOUT_JOIN_NOW } HideoutJoin;

// The belt of this game, once for each frame that it can move.
void MMOnline_SetHideoutBelt(const HideoutBelt* belt);
// How far the belt may run by now. Any player can bring that on: the first one past a door.
s32 MMOnline_GetHideoutStage(s32 stage);
// True when another game runs the belt. Fills in where it is.
s32 MMOnline_FollowsHideoutBelt(HideoutBelt* belt);
// Whether to play the opening here, to wait for the end of the opening of the others, or to go along with them.
HideoutJoin MMOnline_JoinHideout(void);
void MMOnline_OnHideoutOpening(void);
// The others are further than this game, which has not joined them yet.
s32 MMOnline_IsBehindInHideout(void);
// Just after joining: this door stands open for the others.
s32 MMOnline_IsHideoutDoorOpen(s32 params);
// Whether a door that waits for the enemies may open. `isClear` is what this game sees.
s32 MMOnline_MayOpenHideoutDoor(s32 params, s32 isClear);
void MMOnline_SetHideoutDoor(s32 params, s32 isOpen);
s32 MMOnline_HasJoinedHideout(void);
// The one in control here is not the one in control for the others, and that for longer than a door takes.
s32 MMOnline_IsHideoutControlWrong(void);
// Moves Link or Kafei up to the others, when a door has closed between them.
void MMOnline_CatchUpInHideout(Actor* actor);
// Another player is at the entrance of the hideout, or inside.
s32 MMOnline_IsHideoutInUse(void);

#ifdef __cplusplus
}

#include <cstdint>
#include <nlohmann/json.hpp>

struct MMOnlineClientState;

struct MMOnlineHideoutState {
    int64_t timeMs = 0;
    // Past the opening, so that the others can go along with this player.
    bool isReady = false;
    int openingMs = 0;
    // This player is in control of Kafei.
    bool drawsKafei = false;
    // The same, once a door that opens has handed over the control.
    bool playsKafei = false;
    uint32_t doors = 0;
    HideoutBelt belt{};
    Vec3f link{};
    Vec3f kafei{};
};

namespace HideoutSync {
void OnSceneInit();
void AddToPayload(nlohmann::json& payload);
void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client);
// Draws a player who is in control of Kafei as Kafei. False when they are not.
bool DrawKafei(const MMOnlineClientState& client, Player* puppet, PlayState* play);
} // namespace HideoutSync
#endif

#endif
