#include "Mouse.h"
#include "MouseCapture.h"
#include "2s2h/GameInteractor/GameInteractor.h"
#include "2s2h/Network/MMOnline/Lobby.h"
#include "z64player.h"
#include "global.h"
#include <ship/Context.h>
#include <ship/window/Window.h>
#include "2s2h/ShipInit.hpp"

static Ship::Coords mouseCoord = {};
static Ship::Coords mouseCoordRel = {};

#define CVAR_MOUSE_LOOK_NAME "gSettings.MouseLook"
#define CVAR_MOUSE_LOOK_VALUE CVarGetInteger(CVAR_MOUSE_LOOK_NAME, 0)
#define MOUSE_LOOK_ENABLED (CVAR_MOUSE_LOOK_VALUE && GetWindow()->IsMouseCaptured())

std::shared_ptr<Ship::Window> GetWindow() {
    return Ship::Context::GetRawInstance()->GetWindow();
}

void MouseLookStateManager::ToggleMouseCaptureOverride() {
    CVarSetInteger(CVAR_MOUSE_LOOK_NAME, !CVAR_MOUSE_LOOK_VALUE);
    CVarSave();
    ShipInit::Init(CVAR_MOUSE_LOOK_NAME);
    MouseCapture::Update();
}

void MouseCapture::MigrateSettings() {
    constexpr const char* ENABLE_MOUSE = "gSettings.EnableMouse";
    constexpr const char* AUTO_CAPTURE = "gSettings.AutoCaptureMouse";
    const int wasEnabled = CVarGetInteger(ENABLE_MOUSE, -1);
    if (wasEnabled == -1 && CVarGetInteger(AUTO_CAPTURE, -1) == -1) {
        return;
    }
    // Mouse Look did nothing without the mouse controls.
    if (wasEnabled != 1) {
        CVarSetInteger(CVAR_MOUSE_LOOK_NAME, 0);
    }
    CVarClear(ENABLE_MOUSE);
    CVarClear(AUTO_CAPTURE);
    CVarSave();
}

void MouseCapture::Update() {
    auto window = GetWindow();
    // The lobby has buttons to click.
    const bool isOn = CVAR_MOUSE_LOOK_VALUE != 0 && !Lobby::IsOpen();
    // libultraship captures the mouse itself when Escape closes the menu.
    window->SetAutoCaptureMouse(isOn);
    // Only on a change: some desktops refuse it, and it would fail again in every frame.
    static bool wasWanted = false;
    const bool isWanted = isOn && !window->GetGui()->GetMenuOrMenubarVisible();
    if (isWanted != wasWanted) {
        wasWanted = isWanted;
        window->GetMouseStateManager()->UpdateMouseCapture();
    }
}

extern "C" {
void Mouse_UpdatePos() {
    mouseCoord = GetWindow()->GetMousePos();
}

void Mouse_UpdatePosRel() {
    mouseCoordRel = GetWindow()->GetMouseDelta();
}

void Mouse_UpdateAll() {
    Mouse_UpdatePos();
    Mouse_UpdatePosRel();
}

bool Mouse_IsLookEnabled() {
    return MOUSE_LOOK_ENABLED;
}

bool Mouse_HasMovement() {
    return MOUSE_LOOK_ENABLED && (mouseCoordRel.x != 0 || mouseCoordRel.y != 0);
}

void Mouse_HandleThirdPerson(f32* newCamX, f32* newCamY) {
    if (MOUSE_LOOK_ENABLED) {
        *newCamX -= mouseCoordRel.x * 40.0f;
        *newCamY -= mouseCoordRel.y * 40.0f;
    }
}

void Mouse_HandleFirstPerson(Player* player) {
    f32 xAxisMulti = CVarGetFloat("gEnhancements.Camera.FirstPerson.SensitivityX", 1.0f);
    f32 yAxisMulti = CVarGetFloat("gEnhancements.Camera.FirstPerson.SensitivityY", 1.0f);
    s8 invertXAxisMulti = ((CVarGetInteger("gEnhancements.Camera.FirstPerson.InvertX", 0) &&
                            !CVarGetInteger("gModes.MirroredWorld.State", 0)) ||
                           (!CVarGetInteger("gEnhancements.Camera.FirstPerson.InvertX", 0) &&
                            CVarGetInteger("gModes.MirroredWorld.State", 0)))
                              ? -1
                              : 1;
    s8 invertYAxisMulti = CVarGetInteger("gEnhancements.Camera.FirstPerson.InvertY", 1) ? -1 : 1;
    if (MOUSE_LOOK_ENABLED) {
        player->actor.focus.rot.y -= static_cast<int16_t>(mouseCoordRel.x * 6.0f * xAxisMulti * invertXAxisMulti);
        player->actor.focus.rot.x += static_cast<int16_t>(mouseCoordRel.y * 6.0f * yAxisMulti * invertYAxisMulti);
    }
}

void Mouse_RecenterCursor() {
    u32 width = GetWindow()->GetWidth();
    u32 height = GetWindow()->GetHeight();
    if (MOUSE_LOOK_ENABLED) {
        GetWindow()->SetMousePos({ static_cast<s32>(width / 2), static_cast<s32>(height / 2) });
    }
}

static s8 iterMouse = 0;
static s32 mouseQuickspinX[5] = {};
static s32 mouseQuickspinY[5] = {};
static u8 quickspinCount = 0;

void Mouse_UpdateQuickspinCount() {
    if (MOUSE_LOOK_ENABLED) {
        quickspinCount = (quickspinCount + 1) % 5;
        mouseQuickspinX[quickspinCount] = mouseCoord.x;
        mouseQuickspinY[quickspinCount] = mouseCoord.y;
    } else {
        quickspinCount = 0;
    }
}

bool Mouse_HandleQuickspin(bool* should, s8* iter2, s8* sp3C) {
    s8 temp1;
    s8 temp2;
    s32 i;
    if (!MOUSE_LOOK_ENABLED) {
        return *should = false;
    }

    for (i = 0; i < 4; i++, iter2++) {
        s32 relY = mouseQuickspinY[i + 1] - mouseQuickspinY[i];
        s32 relX = mouseQuickspinX[i + 1] - mouseQuickspinX[i];
        s16 aTan = Math_Atan2S((f32)relY, (f32)-relX);
        iterMouse = (u16)(aTan + 0x2000) >> 9;
        if ((*iter2 = iterMouse) < 0) {
            return *should = false;
        }
        *iter2 *= 2;
    }
    temp1 = sp3C[0] - sp3C[1];
    if (ABS(temp1) < 10) {
        return *should = false;
    }
    iter2 = &sp3C[1];
    for (i = 1; i < 3; i++, iter2++) {
        temp2 = *iter2 - *(iter2 + 1);
        if ((ABS(temp2) < 10) || (temp2 * temp1 < 0)) {
            return *should = false;
        }
    }

    return *should = true;
}

// Hook handlers

void Mouse_RegisterRecenterCursorOnShield() {
    COND_HOOK(OnPlayerHoldUpShield, CVAR_MOUSE_LOOK_VALUE, Mouse_RecenterCursor);
}

void Mouse_RegisterHandleFirstPerson() {
    COND_HOOK(OnPlayerFirstPersonControl, CVAR_MOUSE_LOOK_VALUE, Mouse_HandleFirstPerson);
}

void Mouse_RegisterUpdateQuickspinCount() {
    COND_HOOK(OnPlayerProcessStick, CVAR_MOUSE_LOOK_VALUE, Mouse_UpdateQuickspinCount);
}

void Mouse_RegisterHandleQuickspin() {
    REGISTER_VB_SHOULD(VB_SHOULD_QUICKSPIN, { Mouse_HandleQuickspin(should, va_arg(args, s8*), va_arg(args, s8*)); });
}

static RegisterShipInitFunc registerShieldRecenter(Mouse_RegisterRecenterCursorOnShield, { CVAR_MOUSE_LOOK_NAME });
static RegisterShipInitFunc registerFirstPerson(Mouse_RegisterHandleFirstPerson, { CVAR_MOUSE_LOOK_NAME });
static RegisterShipInitFunc registerQuickspinCount(Mouse_RegisterUpdateQuickspinCount, { CVAR_MOUSE_LOOK_NAME });
static RegisterShipInitFunc registerQuickspin(Mouse_RegisterHandleQuickspin, { CVAR_MOUSE_LOOK_NAME });
} // extern "C"