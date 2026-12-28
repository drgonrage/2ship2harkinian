#include "MMOnline.h"
#include "RobberySync.h"

#include <algorithm>

extern "C" {
#include "macros.h"
#include "functions.h"
#include "variables.h"
}

namespace {
// The news of a player whose connection hangs do not count any more.
constexpr int64_t STALE_MS = 3000;
// So long the Sakon of this game shows a hit by himself. The other games have it by then.
constexpr int64_t HIT_MS = 1000;
constexpr int64_t BAG_MS = 200;
// So long the others hear that the chase is over.
constexpr int64_t ESCAPE_MS = 3000;

int sHit = SAKON_HIT_NONE;
int64_t sHitMs = 0;
int64_t sEscapedMs = 0;

// Calls it for each other player in the scene with fresh news.
template <typename Function> void ForOthers(Function function) {
    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected || gPlayState == nullptr) {
        return;
    }
    for (const auto& [id, client] : online->clients) {
        if (!client.self && client.online && client.isSaveLoaded && client.sceneNum == gPlayState->sceneId &&
            RemoteMotion::Now() - client.robbery.timeMs < STALE_MS) {
            function(client.robbery);
        }
    }
}
} // namespace

extern "C" SakonHit MMOnline_ShareSakonHit(SakonHit hit) {
    // With two hits at the same moment he is dead for everybody.
    int most = std::max(sHit, (int)hit);
    ForOthers([&](const MMOnlineRobberyState& other) { most = std::max(most, other.hit); });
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

extern "C" s32 MMOnline_ShareSakonsEscape(s32 hasEscaped) {
    if (hasEscaped) {
        sEscapedMs = RemoteMotion::Now();
        return true;
    }
    // The game that moved him is with the lady now. Here he can have missed the last corner, and would run on
    // through the wall.
    bool isOver = false;
    ForOthers([&](const MMOnlineRobberyState& other) { isOver = isOver || other.hasEscaped; });
    return isOver;
}

namespace RobberySync {
// Not sEscapedMs: the scene loads again right after that.
void OnSceneInit() {
    sHit = SAKON_HIT_NONE;
}

bool RunsHere(const Actor* actor) {
    return actor->id == ACTOR_EN_SUTTARI && sHit != SAKON_HIT_NONE && RemoteMotion::Now() - sHitMs < HIT_MS;
}

void AddToPayload(nlohmann::json& payload) {
    if (sHit != SAKON_HIT_NONE) {
        payload["sakonHit"] = sHit;
    }
    if (sEscapedMs != 0 && RemoteMotion::Now() - sEscapedMs < ESCAPE_MS) {
        payload["sakonEscaped"] = true;
    }
}

void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client) {
    client.robbery.hit = std::clamp(payload.value("sakonHit", 0), (int)SAKON_HIT_NONE, (int)SAKON_HIT_DEAD);
    client.robbery.hasEscaped = payload.value("sakonEscaped", false);
    client.robbery.timeMs = RemoteMotion::Now();
}
} // namespace RobberySync
