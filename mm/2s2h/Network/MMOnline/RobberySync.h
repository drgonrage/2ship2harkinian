#ifndef MMONLINE_ROBBERY_SYNC_H
#define MMONLINE_ROBBERY_SYNC_H

// Sakon while he flees with the bag of the Bomb Shop's lady: the hits of every player count in every game, and
// the chase ends for all. The texts of the robbery are a shared scene (SceneSync).

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SakonHit {
    SAKON_HIT_NONE,
    SAKON_HIT_BAG,  // he drops the bag
    SAKON_HIT_DEAD, // an arrow or a bomb kills him, and the bag is lost
} SakonHit;

// Takes the hit on the Sakon of this game, and returns the one that counts for everybody.
SakonHit MMOnline_ShareSakonHit(SakonHit hit);
// The bag falls while he is drawn. True when this game did not see that, and has to drop it now.
s32 MMOnline_MissedSakonsBag(void);
// Takes whether he is at the end of his way in this game, and returns whether the chase is over.
s32 MMOnline_ShareSakonsEscape(s32 hasEscaped);

#ifdef __cplusplus
}

#include <cstdint>
#include <nlohmann/json.hpp>

struct MMOnlineClientState;

struct MMOnlineRobberyState {
    int64_t timeMs = 0;
    int hit = SAKON_HIT_NONE;
    bool hasEscaped = false;
};

namespace RobberySync {
void OnSceneInit();
// True for a moment after a hit. Another game that does not know it yet would undo it.
bool RunsHere(const Actor* actor);
void AddToPayload(nlohmann::json& payload);
void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client);
} // namespace RobberySync
#endif

#endif
