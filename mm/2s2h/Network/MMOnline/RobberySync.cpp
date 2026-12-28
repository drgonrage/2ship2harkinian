#include "MMOnline.h"
#include "RobberySync.h"

#include <algorithm>

extern "C" {
#include "macros.h"
#include "functions.h"
#include "variables.h"
}

namespace {
// A player whose connection hangs does not hold up the others for longer.
constexpr int64_t STALE_MS = 3000;
// The same for one who does nothing. Then everybody can turn the text.
constexpr int64_t IDLE_MS = 15000;

int sStep = ROBBERY_STEP_NONE;
int64_t sStepMs = 0;

// So long the Sakon of this game shows a hit by himself. The other games have it by then.
constexpr int64_t HIT_MS = 1000;
constexpr int64_t BAG_MS = 200;

int sHit = SAKON_HIT_NONE;
int64_t sHitMs = 0;

void SetStep(int step) {
    if (sStep != step) {
        sStep = step;
        sStepMs = RemoteMotion::Now();
    }
}

struct Others {
    // Somebody is further already. This game goes along, also when it is the one that turns the texts:
    // it can have been away for a moment.
    bool isAnyFurther = false;
    // The text belongs to another player, who has a lower id.
    bool isTurnedByOther = false;
};

Others FindOthers() {
    Others others;
    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected || gPlayState == nullptr) {
        return others;
    }
    // Somebody who still chases Sakon has nothing to say about her thanks.
    int first = sStep >= ROBBERY_STEP_THANKS ? ROBBERY_STEP_THANKS : ROBBERY_STEP_START;
    int64_t now = RemoteMotion::Now();
    for (const auto& [id, client] : online->clients) {
        if (client.self || !client.online || !client.isSaveLoaded || client.sceneNum != gPlayState->sceneId ||
            client.robbery.step < first || now - client.robbery.timeMs > STALE_MS) {
            continue;
        }
        others.isAnyFurther = others.isAnyFurther || client.robbery.step > sStep;
        others.isTurnedByOther = others.isTurnedByOther || id < online->ownClientId;
    }
    return others;
}
} // namespace

extern "C" void MMOnline_SetRobberyStep(RobberyStep step) {
    SetStep(step);
}

extern "C" s32 MMOnline_IsRobberyTextOver(PlayState* play, RobberyStep step) {
    u8 textState = Message_GetState(&play->msgCtx);
    if (textState == TEXT_STATE_NONE) {
        // A player who came in late has the Sakon of the others, but no text. Nobody may wait for them.
        SetStep(ROBBERY_STEP_NONE);
        return false;
    }
    if (sStep > step) {
        // This is the message of the Bombers' Notebook, after her last text.
        return false;
    }
    SetStep(step);
    Others others = FindOthers();
    bool mayTurn = !others.isTurnedByOther || RemoteMotion::Now() - sStepMs > IDLE_MS;
    bool isOver = others.isAnyFurther || (mayTurn && textState == TEXT_STATE_EVENT && Message_ShouldAdvance(play));
    if (isOver) {
        MMO_DEBUG_LOG("[MMOnline] Robbery: step {} is over ({})", (int)step,
                      others.isAnyFurther ? "another player" : "this player");
        SetStep(step + 1);
    }
    return isOver;
}

extern "C" SakonHit MMOnline_ShareSakonHit(SakonHit hit) {
    // With two hits at the same moment he is dead for everybody.
    int most = std::max(sHit, (int)hit);
    MMOnline* online = MMOnline::Instance;
    if (online != nullptr && online->isConnected && gPlayState != nullptr) {
        for (const auto& [id, client] : online->clients) {
            if (!client.self && client.online && client.isSaveLoaded && client.sceneNum == gPlayState->sceneId &&
                RemoteMotion::Now() - client.robbery.timeMs < STALE_MS) {
                most = std::max(most, client.robbery.hit);
            }
        }
    }
    if (most != sHit) {
        MMO_DEBUG_LOG("[MMOnline] Robbery: Sakon is hit ({}, {})", most, most == hit ? "here" : "by another player");
        sHit = most;
        sHitMs = RemoteMotion::Now();
    }
    return (SakonHit)sHit;
}

extern "C" s32 MMOnline_MissedSakonsBag(void) {
    return sHit == SAKON_HIT_BAG && RemoteMotion::Now() - sHitMs > BAG_MS;
}

namespace RobberySync {
void OnSceneInit() {
    SetStep(ROBBERY_STEP_NONE);
    sHit = SAKON_HIT_NONE;
}

bool RunsHere(const Actor* actor) {
    if (actor->id != ACTOR_EN_SUTTARI) {
        return false;
    }
    return (sStep >= ROBBERY_STEP_START && sStep <= ROBBERY_STEP_THIEF) ||
           (sHit != SAKON_HIT_NONE && RemoteMotion::Now() - sHitMs < HIT_MS);
}

void AddToPayload(nlohmann::json& payload) {
    if (sStep != ROBBERY_STEP_NONE) {
        payload["robbery"] = sStep;
    }
    if (sHit != SAKON_HIT_NONE) {
        payload["sakonHit"] = sHit;
    }
}

void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client) {
    client.robbery.step = std::clamp(payload.value("robbery", 0), (int)ROBBERY_STEP_NONE, (int)ROBBERY_STEP_DONE);
    client.robbery.hit = std::clamp(payload.value("sakonHit", 0), (int)SAKON_HIT_NONE, (int)SAKON_HIT_DEAD);
    client.robbery.timeMs = RemoteMotion::Now();
}
} // namespace RobberySync
