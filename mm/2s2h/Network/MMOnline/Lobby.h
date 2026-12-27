#ifndef MM_ONLINE_LOBBY_H
#define MM_ONLINE_LOBBY_H

#include "z64.h"

// The lobby before the opening cutscene. A player who picks a new file waits here for the
// others. The host starts the game, and everybody goes into the cutscene together. The
// server knows who waits, who is ready and who the host is (server/src/Lobby.cpp).

#ifdef __cplusplus
extern "C" {
#endif

// The file select opens it with a file that starts with the opening cutscene. False when
// there is nobody to wait for: offline, or the lobby let this file through.
s32 MMOnline_OpenLobby(void);
// Every frame before the file is loaded. True while the player waits.
s32 MMOnline_UpdateLobby(GameState* gameState);

#ifdef __cplusplus
}

#include <nlohmann/json.hpp>
#include <string>

#include <ship/window/gui/GuiWindow.h>

namespace Lobby {

class Window : public Ship::GuiWindow {
  public:
    using GuiWindow::GuiWindow;

    void InitElement() override {};
    void DrawElement() override {};
    void Draw() override;
    void UpdateElement() override {};
};

bool IsOpen();
// The next file goes into the game without the lobby. For a player who has played before, and
// whose file was made again on this machine.
void LetThrough();
// Every frame, also outside of the file select.
void Tick();
// Returns false for a packet that is not about the lobby.
bool HandlePacket(const std::string& type, const nlohmann::json& payload);

} // namespace Lobby

#endif // __cplusplus
#endif // MM_ONLINE_LOBBY_H
