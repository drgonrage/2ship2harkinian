#include "MenuPause.h"
#include "MMOnline.h"

#include <algorithm>
#include <chrono>
#include <optional>

extern "C" {
#include "variables.h"
#include "functions.h"
#include "macros.h"
extern PlayState* gPlayState;
}

namespace {

// What the server said last: every player of the room is in a menu. Nothing from an older server.
std::optional<bool> sRoomPaused;

// It is the pause menu, not the game over screen or the map of the Song of Soaring.
bool sIsPauseMenu = false;
bool sRuns = false;
bool sWantsClosed = false;
bool sHasText = false;
// Frames of the menu since the world goes on behind it, and those of them with a step of the world.
u32 sMenuFrames = 0;
u32 sWorldFrames = 0;
bool sSkips = false;
std::chrono::steady_clock::time_point sRunsSince;

// How it was before the world went on.
bool sWasInCsMode = false;
bool sWasGrabbed = false;
s16 sHealth = 0;
u8 sMsgMode = 0;
u16 sTextId = 0;

Input sHeldInput;
bool sIsHolding = false;

bool IsAlone() {
    const auto& clients = MMOnline::Instance->clients;
    return std::none_of(clients.begin(), clients.end(), [](const auto& entry) {
        return !entry.second.self && entry.first != MMOnline::Instance->ownClientId && entry.second.online &&
               entry.second.isSaveLoaded;
    });
}

bool IsGrabbed(PlayState* play) {
    return (GET_PLAYER(play)->stateFlags2 & PLAYER_STATE2_80) != 0;
}

void Remember(PlayState* play) {
    sWasInCsMode = Play_InCsMode(play);
    sWasGrabbed = IsGrabbed(play);
}

void SetRuns(bool runs) {
    if (runs != sRuns) {
        sRuns = runs;
        if (runs) {
            sMenuFrames = sWorldFrames = 0;
            sRunsSince = std::chrono::steady_clock::now();
            MMO_DEBUG_LOG("[MMOnline] Menu: the world goes on");
        } else {
            const auto ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - sRunsSince);
            MMO_DEBUG_LOG("[MMOnline] Menu: the world went on for {} ms, {} frames of the menu, {} of the world",
                          ms.count(), sMenuFrames, sWorldFrames);
        }
    }
    sSkips = false;
    if (runs) {
        sSkips = sMenuFrames % 3 == 2;
        sMenuFrames++;
        sWorldFrames += !sSkips;
    }
}

} // namespace

extern "C" void MMOnline_UpdateMenuPause(PlayState* play) {
    const PauseContext& pause = play->pauseCtx;
    if (pause.state == PAUSE_STATE_OFF) {
        SetRuns(false);
        sIsPauseMenu = sWantsClosed = sHasText = false;
        return;
    }
    if (pause.state <= PAUSE_STATE_SAVEPROMPT) {
        if (!sIsPauseMenu) {
            Remember(play);
        }
        sIsPauseMenu = true;
    } else if (pause.state < PAUSE_STATE_UNPAUSE_SETUP) {
        sIsPauseMenu = false;
    }

    const bool runs = sIsPauseMenu && pause.debugEditor == DEBUG_EDITOR_NONE && MMOnline::Instance != nullptr &&
                      MMOnline::Instance->isConnected && sRoomPaused == false && !IsAlone();
    SetRuns(runs);
}

extern "C" s32 MMOnline_RunsBehindMenu(void) {
    return sRuns;
}

extern "C" s32 MMOnline_SkipsWorldFrame(void) {
    // A scene that ends behind the menu does not update this anymore.
    return sSkips && MenuPause::IsInMenu();
}

extern "C" s32 MMOnline_IsWorldFrame(PlayState* play) {
    return !MMOnline_IsWorldStopped(play) && !MMOnline_SkipsWorldFrame();
}

extern "C" s32 MMOnline_IsWorldStopped(PlayState* play) {
    return IS_PAUSED(&play->pauseCtx) && !sRuns;
}

extern "C" void MMOnline_HoldInput(PlayState* play) {
    if (sRuns && !sIsHolding) {
        Input* input = CONTROLLER1(&play->state);
        sHeldInput = *input;
        *input = {};
        sIsHolding = true;
    }
}

extern "C" void MMOnline_ReleaseInput(PlayState* play) {
    if (sIsHolding) {
        *CONTROLLER1(&play->state) = sHeldInput;
        sIsHolding = false;
    }
}

extern "C" void MMOnline_BeginBehindMenu(PlayState* play) {
    if (!sRuns) {
        return;
    }
    MMOnline_HoldInput(play);
    sHealth = gSaveContext.save.saveInfo.playerData.health;
    sMsgMode = play->msgCtx.msgMode;
    sTextId = play->msgCtx.currentTextId;
}

extern "C" void MMOnline_EndBehindMenu(PlayState* play) {
    if (!sRuns) {
        return;
    }
    MMOnline_ReleaseInput(play);

    const MessageContext& msg = play->msgCtx;
    const bool isText = msg.msgMode != MSGMODE_NONE && (sMsgMode == MSGMODE_NONE || msg.currentTextId != sTextId);
    const char* reason = nullptr;
    if (gSaveContext.save.saveInfo.playerData.health < sHealth) {
        reason = "the player was hurt";
    } else if (!sWasGrabbed && IsGrabbed(play)) {
        reason = "the player was grabbed";
    } else if (isText) {
        reason = "a text starts";
    } else if (!sWasInCsMode && Play_InCsMode(play)) {
        reason = "a cutscene starts";
    } else if (play->transitionTrigger != TRANS_TRIGGER_OFF || play->transitionMode != TRANS_MODE_OFF) {
        reason = "the scene changes";
    } else if (play->gameOverCtx.state != GAMEOVER_INACTIVE) {
        reason = "the player died";
    }
    sHasText |= isText;
    if (reason != nullptr && !sWantsClosed) {
        sWantsClosed = true;
        MMO_DEBUG_LOG("[MMOnline] Menu: it closes, {}", reason);
    }
    Remember(play);
}

extern "C" s32 MMOnline_WantsMenuClosed(void) {
    return sWantsClosed;
}

extern "C" s32 MMOnline_HasTextBehindMenu(void) {
    return sHasText;
}

namespace MenuPause {

bool IsInMenu() {
    return gPlayState != nullptr && (IS_PAUSED(&gPlayState->pauseCtx) || gPlayState->pauseCtx.bombersNotebookOpen);
}

bool IsPauseMenuOpen() {
    return IsInMenu() && (sIsPauseMenu || gPlayState->pauseCtx.bombersNotebookOpen);
}

void OnDisconnect() {
    sRoomPaused.reset();
}

bool HandlePacket(const std::string& type, const nlohmann::json& payload) {
    if (type != "ROOM_PAUSED") {
        return false;
    }
    const auto paused = payload.find("paused");
    if (paused != payload.end() && paused->is_boolean()) {
        sRoomPaused = paused->get<bool>();
    }
    return true;
}

} // namespace MenuPause
