#include "PingMenu.h"
#include "MMOnline.h"

#include <algorithm>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <libultraship/libultraship.h>

#include "2s2h/BenGui/UIWidgets.hpp"
#include "2s2h/NameTag/NameTag.h"

namespace PingMenu {
namespace {

bool sIsOpen = false;

constexpr ImGuiKey DEFAULT_KEY = ImGuiKey_P;

// The keys that a player can pick. Ctrl, Shift, Alt and Super only change what other keys
// do, Escape and F1 open the menus, and Y and the slash open the chat.
bool CanUseKey(ImGuiKey key) {
    return key >= ImGuiKey_NamedKey_BEGIN && key < ImGuiKey_GamepadStart &&
           !(key >= ImGuiKey_LeftCtrl && key <= ImGuiKey_RightSuper) && key != ImGuiKey_Escape && key != ImGuiKey_F1 &&
           key != ImGuiKey_Y && key != ImGuiKey_Slash;
}

// Saved by name, because the numbers can change with a new version of ImGui.
ImGuiKey GetKey() {
    const std::string name = CVarGetString(MMOnlineCVar::PingKey, "");
    for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_GamepadStart; key++) {
        if (CanUseKey((ImGuiKey)key) && name == ImGui::GetKeyName((ImGuiKey)key)) {
            return (ImGuiKey)key;
        }
    }
    return DEFAULT_KEY;
}

bool IsKeyPressed() {
    const ImGuiIO& io = ImGui::GetIO();
    // Not for Alt+Tab, in the menu, or while a text field such as the chat has the keyboard.
    return ImGui::IsKeyPressed(GetKey(), false) && !io.KeyAlt && !io.KeyCtrl && !io.KeySuper && !io.WantTextInput &&
           ImGui::GetActiveID() == 0 &&
           !Ship::Context::GetRawInstance()->GetWindow()->GetGui()->GetMenuOrMenubarVisible();
}

void DrawPing(const MMOnlineClientState& client, int pingMs) {
    ImVec4 color(0.6f, 0.6f, 0.6f, 1.0f);
    std::string text = "...";
    if (!client.online) {
        text = "no signal";
    } else if (pingMs >= 0) {
        text = std::to_string(pingMs) + " ms";
        color = pingMs < 80    ? ImVec4(0.5f, 0.9f, 0.5f, 1.0f)
                : pingMs < 160 ? ImVec4(1.0f, 0.85f, 0.4f, 1.0f)
                               : ImVec4(1.0f, 0.5f, 0.45f, 1.0f);
    }
    // To the right, so the digits do not jump.
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::max(0.0f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(text.c_str()).x));
    ImGui::TextColored(color, "%s", text.c_str());
}

// The same as on the name tags.
void DrawIcon(NameTagIcon icon) {
    const float size = ImGui::GetTextLineHeight();
    const ImVec2 corner = ImGui::GetCursorScreenPos();
    std::vector<ImVec2> points;
    for (const auto& [x, y] : NameTag_GetIconShape(icon)) {
        points.emplace_back(corner.x + x * size, corner.y + y * size);
    }
    ImGui::GetWindowDrawList()->AddConcavePolyFilled(points.data(), (int)points.size(), IM_COL32(255, 215, 60, 255));
    ImGui::Dummy(ImVec2(size, size));
}

void DrawPlayers(const MMOnline& online, float scale) {
    const auto self = online.clients.find(online.ownClientId);
    const std::string room = self != online.clients.end() ? self->second.room : "";
    ImGui::Text("Room: %s (%zu %s)", room.c_str(), online.clients.size(),
                online.clients.size() == 1 ? "player" : "players");
    ImGui::Separator();

    if (!ImGui::BeginTable("##Pings", 2)) {
        return;
    }
    ImGui::TableSetupColumn("Player", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Ping", ImGuiTableColumnFlags_WidthFixed, 90.0f * scale);
    for (const auto& [id, client] : online.clients) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const uint8_t icons = online.NameTagIcons(id);
        for (NameTagIcon icon : { NAME_TAG_ICON_CROWN, NAME_TAG_ICON_STAR }) {
            if (icons & icon) {
                DrawIcon(icon);
                ImGui::SameLine();
            }
        }
        ImGui::TextUnformatted(client.name.c_str());
        if (id == online.ownClientId) {
            ImGui::SameLine();
            ImGui::TextDisabled("(you)");
        }
        ImGui::TableNextColumn();
        const auto ping = online.roomPings.find(id);
        DrawPing(client, id == online.ownClientId ? online.pingMs : ping != online.roomPings.end() ? ping->second : -1);
    }
    ImGui::EndTable();
}

} // namespace

bool IsOpen() {
    return sIsOpen;
}

const char* KeyName() {
    return ImGui::GetKeyName(GetKey());
}

void DrawKeyPicker() {
    static bool sIsPicking = false;
    static int sLastFrame = 0;
    // The menu was closed, or showed another page, before a key came.
    if (ImGui::GetFrameCount() != sLastFrame + 1) {
        sIsPicking = false;
    }
    sLastFrame = ImGui::GetFrameCount();

    for (int key = ImGuiKey_NamedKey_BEGIN; sIsPicking && key < ImGuiKey_GamepadStart; key++) {
        if (CanUseKey((ImGuiKey)key) && ImGui::IsKeyPressed((ImGuiKey)key, false)) {
            CVarSetString(MMOnlineCVar::PingKey, ImGui::GetKeyName((ImGuiKey)key));
            CVarSave();
            sIsPicking = false;
        }
    }

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Show Players and Pings");
    ImGui::SameLine();
    const std::string label = std::string(sIsPicking ? "Press a key..." : KeyName()) + "##MMOnlinePingKey";
    if (UIWidgets::Button(label.c_str(),
                          UIWidgets::ButtonOptions()
                              .Size(UIWidgets::Sizes::Inline)
                              .Tooltip("The key that shows and hides the players in your room and their pings. Click, "
                                       "then press the new key.\n"
                                       "Pick one that no button of the game uses. Esc, F1, Y, the slash, Ctrl, Shift "
                                       "and Alt do not work."))) {
        sIsPicking = !sIsPicking;
    }
}

void Window::Draw() {
    if (MMOnline::Instance == nullptr || !MMOnline::Instance->isEnabled) {
        sIsOpen = false;
        return;
    }
    if (IsKeyPressed()) {
        sIsOpen = !sIsOpen;
        MMO_DEBUG_LOG("[MMOnline] Ping menu: {}", sIsOpen ? "open" : "closed");
    }
    if (!sIsOpen) {
        return;
    }

    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float scale = std::max(1.0f, viewport->Size.y / 720.0f);
    ImGui::SetNextWindowViewport(viewport->ID);
    // Below the buttons of the HUD.
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f, viewport->Pos.y + viewport->Size.y * 0.24f), ImGuiCond_Always,
        ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(std::min(380.0f * scale, viewport->Size.x * 0.8f), 0.0f));
    ImGui::SetNextWindowBgAlpha(0.7f);
    // Only to look at: the game keeps the mouse, the keyboard and the controller.
    if (ImGui::Begin("MM Online Pings", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav)) {
        ImGui::SetWindowFontScale(scale);
        if (MMOnline::Instance->isConnected && MMOnline::Instance->isAccepted) {
            DrawPlayers(*MMOnline::Instance, scale);
        } else {
            ImGui::TextUnformatted("Not connected to the server.");
        }
    }
    ImGui::End();
}

} // namespace PingMenu
