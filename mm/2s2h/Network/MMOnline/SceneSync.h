#ifndef MMONLINE_SCENE_SYNC_H
#define MMONLINE_SCENE_SYNC_H

// Shared scenes: every game plays the scene itself, but only one player turns its texts and answers its
// questions. The other games go on when that player does. See "Shared scenes" in server/README.md.

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TextTurn {
    TEXT_TURN_OWN,  // the buttons of this player count
    TEXT_TURN_WAIT, // another player turns this text, and has not done it yet
    TEXT_TURN_OVER, // another player has turned it
} TextTurn;

// For z_message.c, whenever it or an actor asks for a press of A.
TextTurn MMOnline_GetTextTurn(PlayState* play);
// This player has turned the page or the text.
void MMOnline_OnTextTurned(PlayState* play);
// Whether somebody has turned the page that is still being written here.
s32 MMOnline_IsTextBehind(PlayState* play);
// Whether another player answers this question. The cursor is then where theirs is.
s32 MMOnline_FollowsChoice(PlayState* play);
// Whether another player turns the text that is open here. Unlike MMOnline_GetTextTurn it changes nothing.
s32 MMOnline_IsTextOfOthers(PlayState* play);
// An actor calls this in each frame of a shared scene that comes before its first text.
void MMOnline_EnterSharedScene(PlayState* play);
// Another player's game has finished the reunion of Anju and Kafei, before it has started here. With the option that
// skips it there is no cutscene to join, so it still has to play.
s32 MMOnline_MissedReunion(PlayState* play);

#ifdef __cplusplus
}

#include <cstdint>
#include <vector>
#include <nlohmann/json.hpp>

struct MMOnlineClientState;

// One page or one whole text that a player has turned.
struct MMOnlineTextStep {
    u16 textId = 0;
    int count = 0;    // the how manieth time this text is open since the scene loaded
    int position = 0; // see PositionNow
    int choice = 0;
    int64_t timeMs = 0;
};

// The character that a player talks to.
struct MMOnlineTalk {
    int actorId = -1; // -1: nobody
    int homeX = 0;
    int homeZ = 0;
};

struct MMOnlineSharedSceneState {
    int64_t timeMs = 0;
    bool isActive = false; // in a scene of SCENES
    MMOnlineTalk talk;
    u16 textId = 0; // 0: none is open
    int count = 0;
    int choice = 0;
    std::vector<MMOnlineTextStep> steps;
};

namespace SceneSync {
void Register();
// A quest flag that another player has just set.
void OnEventOfOthers(int event);
void OnSceneInit();
// True while this game plays the scene that belongs to this actor, which then must not follow another game.
bool RunsHere(const Actor* actor);
// True while this actor starts a scene in another game, before its first text. The clocks of two games are
// not quite the same, so the one here starts it by itself a moment later, or has done so already.
bool StartsHere(const Actor* actor);
// Who turns the shared text that is open here, or 0 without one.
uint32_t LeaderId();
// Shares a text that is in no scene, for tests.
void ShareForTest(u16 textId);
// From now on every player turns their own texts here.
void StopSharingForTest();
void AddToPayload(nlohmann::json& payload);
void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client);
} // namespace SceneSync
#endif

#endif
