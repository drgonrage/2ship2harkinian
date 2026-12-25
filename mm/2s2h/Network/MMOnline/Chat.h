#ifndef MM_ONLINE_CHAT_H
#define MM_ONLINE_CHAT_H
#ifdef __cplusplus

#include <string>

#include <ship/window/gui/GuiWindow.h>

// The text chat of the room. Y opens it, or a slash for a command. The server cleans
// the texts, limits them and answers the commands (server/src/Chat.cpp).
namespace Chat {

// The last lines, and the text field while the player types.
class Window : public Ship::GuiWindow {
  public:
    using GuiWindow::GuiWindow;

    void InitElement() override {};
    void DrawElement() override {};
    void Draw() override;
    void UpdateElement() override {};
};

// A line of a player, or one without a name from the server or this game.
void Add(const std::string& name, const std::string& text, bool isOwn = false);

} // namespace Chat

#endif // __cplusplus
#endif // MM_ONLINE_CHAT_H
