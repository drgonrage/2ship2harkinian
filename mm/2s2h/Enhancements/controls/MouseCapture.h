#ifndef MOUSE_CAPTURE_H
#define MOUSE_CAPTURE_H

#include <fast/FastMouseStateManager.h>

// The mouse belongs to the game while Mouse Look is on and the menu is closed. F2, the key
// that captures the mouse in libultraship, turns Mouse Look on and off instead.
class MouseLookStateManager : public Fast::FastMouseStateManager {
  public:
    void ToggleMouseCaptureOverride() override;
};

namespace MouseCapture {
// Mouse Look had two more options. Once, for the settings of an older version.
void MigrateSettings();
// Every frame: the menu can also close with its button, and the game can start with Mouse Look on.
void Update();
} // namespace MouseCapture

#endif // MOUSE_CAPTURE_H
