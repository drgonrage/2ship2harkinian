#ifndef MM_ONLINE_PING_MENU_H
#define MM_ONLINE_PING_MENU_H
#ifdef __cplusplus

#include <ship/window/gui/GuiWindow.h>

// The players of the room and their pings. A key opens and closes it, P unless the player picks
// another one.
namespace PingMenu {

class Window : public Ship::GuiWindow {
  public:
    using GuiWindow::GuiWindow;

    void InitElement() override {};
    void DrawElement() override {};
    void Draw() override;
    void UpdateElement() override {};
};

// The pings are measured more often while it is open.
bool IsOpen();

// The setting for the key, in the menu.
void DrawKeyPicker();

} // namespace PingMenu

#endif // __cplusplus
#endif // MM_ONLINE_PING_MENU_H
