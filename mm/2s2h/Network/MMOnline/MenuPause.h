#ifndef MM_ONLINE_MENU_PAUSE_H
#define MM_ONLINE_MENU_PAUSE_H

#include "z64.h"

// The pause menu online. The world goes on behind it, because the others play on. It only
// stops when every player of the room is in a menu, and the server says when that is.

#ifdef __cplusplus
extern "C" {
#endif

// Decides once in a frame whether the world runs, after the menu had its chance to open.
void MMOnline_UpdateMenuPause(PlayState* play);
// True while this player is in the menu and the world goes on.
s32 MMOnline_RunsBehindMenu(void);
// The menu runs at 30 frames a second and the world at 20, so the world skips every third frame
// behind the menu. True in such a frame.
s32 MMOnline_SkipsWorldFrame(void);
// True while the world stands still for the menu.
s32 MMOnline_IsWorldStopped(PlayState* play);
// For what counts frames of the world: it neither stands still nor skips this frame.
s32 MMOnline_IsWorldFrame(PlayState* play);
// Around the update of the world behind the menu. The buttons are for the menu, so the player lets
// go of them. Afterwards it is known whether something happened that the player has to see.
void MMOnline_BeginBehindMenu(PlayState* play);
void MMOnline_EndBehindMenu(PlayState* play);
// The same for the camera, which has nothing to look for.
void MMOnline_HoldInput(PlayState* play);
void MMOnline_ReleaseInput(PlayState* play);
// The player was hit, or a conversation, a cutscene or another scene begins: the menu has to go.
s32 MMOnline_WantsMenuClosed(void);
// The text on the screen is from the world, not from the menu.
s32 MMOnline_HasTextBehindMenu(void);

#ifdef __cplusplus
}

#include <nlohmann/json.hpp>
#include <string>

namespace MenuPause {
bool IsInMenu();
// Only the pause menu and the Bombers' Notebook, not the game over screen or the map of the Song of Soaring.
bool IsPauseMenuOpen();
void OnDisconnect();
bool HandlePacket(const std::string& type, const nlohmann::json& payload);
} // namespace MenuPause
#endif

#endif // MM_ONLINE_MENU_PAUSE_H
