#ifndef MMONLINE_ROBBERY_SYNC_H
#define MMONLINE_ROBBERY_SYNC_H

// Sakon robs the lady of the Bomb Shop. Every game plays the scene, but only one player turns the
// texts: the lowest id of those who are in it. The other games go on when that player does.
// When that player hangs, leaves or does nothing, the others can go on. Whoever is behind catches up.

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

// The parts of the scene, in their order. Those of her thanks come after the scene has loaded again.
typedef enum RobberyStep {
    ROBBERY_STEP_NONE,
    ROBBERY_STEP_START,
    ROBBERY_STEP_OUCH,
    ROBBERY_STEP_THIEF,
    ROBBERY_STEP_CHASE,
    ROBBERY_STEP_THANKS,
    ROBBERY_STEP_MASK,
    ROBBERY_STEP_GOODBYE,
    ROBBERY_STEP_DONE,
} RobberyStep;

void MMOnline_SetRobberyStep(RobberyStep step);
// Whether the text of this step is over. For the player who turns the texts that is a press of A at its end.
s32 MMOnline_IsRobberyTextOver(PlayState* play, RobberyStep step);

typedef enum SakonHit {
    SAKON_HIT_NONE,
    SAKON_HIT_BAG,  // he drops the bag
    SAKON_HIT_DEAD, // an arrow or a bomb kills him, and the bag is lost
} SakonHit;

// Takes the hit on the Sakon of this game, and returns the one that counts for everybody.
SakonHit MMOnline_ShareSakonHit(SakonHit hit);
// The bag falls while he is drawn. True when this game did not see that, and has to drop it now.
s32 MMOnline_MissedSakonsBag(void);

#ifdef __cplusplus
}

#include <cstdint>
#include <nlohmann/json.hpp>

struct MMOnlineClientState;

struct MMOnlineRobberyState {
    int64_t timeMs = 0;
    int step = ROBBERY_STEP_NONE;
    int hit = SAKON_HIT_NONE;
};

namespace RobberySync {
void OnSceneInit();
// True while this game plays the scene itself, and a moment after a hit. Its Sakon must not follow another
// game then. The clocks are not quite the same, and a Sakon who waits for a text there would not start the
// scene here. One who was not hit there yet would undo the hit.
bool RunsHere(const Actor* actor);
void AddToPayload(nlohmann::json& payload);
void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client);
} // namespace RobberySync
#endif

#endif
