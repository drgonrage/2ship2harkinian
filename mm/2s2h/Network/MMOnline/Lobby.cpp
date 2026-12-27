#include "Lobby.h"
#include "MMOnline.h"
#include "Chat.h"

#include <algorithm>
#include <vector>

#include <imgui.h>
#include <libultraship/libultraship.h>

#include "2s2h/BenGui/UIWidgets.hpp"
#include "2s2h/SaveManager/SaveManager.h"

extern "C" {
#include "overlays/gamestates/ovl_file_choose/z_file_select.h"
extern PlayState* gPlayState;
extern FileSelectState* gFileSelectState;
}

namespace Lobby {
namespace {

enum class Phase {
    Closed,
    Waiting,
    // The host pressed the button. Everybody goes at sStartMs.
    Starting,
    // This file goes into the cutscene now.
    Passed,
};

struct Entry {
    uint32_t clientId;
    std::string status;
};

// The start button asks again for this long when somebody is not ready.
constexpr int64_t CONFIRM_MS = 4000;

Phase sPhase = Phase::Closed;
std::vector<Entry> sPlayers;
uint32_t sHostId = 0;
bool sIsReady = false;
bool sWantsToLeave = false;
int64_t sStartMs = 0;
int64_t sConfirmUntilMs = 0;
// The server got LOBBY_JOIN on this connection.
bool sHasJoined = false;
bool sHasList = false;
// For the log: the cutscene that comes after the lobby did not run yet.
bool sWaitsForCutscene = false;

bool HasConnection() {
    const MMOnline& online = *MMOnline::Instance;
    return online.isConnected && online.isAccepted;
}

bool IsHost() {
    return sHostId != 0 && sHostId == MMOnline::Instance->ownClientId;
}

bool CanAct() {
    return sPhase == Phase::Waiting && HasConnection() && sHasList;
}

// The ones that the host would leave behind or surprise.
int CountNotReady() {
    return (int)std::count_if(sPlayers.begin(), sPlayers.end(), [](const Entry& entry) {
        return entry.clientId != sHostId && (entry.status == "waiting" || entry.status == "choosing");
    });
}

bool IsConfirming() {
    return RemoteMotion::Now() < sConfirmUntilMs;
}

void Close() {
    sPhase = Phase::Closed;
    sPlayers.clear();
    sHostId = 0;
    sIsReady = sWantsToLeave = sHasJoined = sHasList = false;
    sConfirmUntilMs = 0;
}

void Leave() {
    if (HasConnection() && sHasJoined) {
        MMOnline::Instance->SendJsonToRemote({ { "type", "LOBBY_LEAVE" } });
    }
    MMO_DEBUG_LOG("[MMOnline] Lobby: left");
    Close();
}

// The main button: Start Game for the host, Ready for the others.
void Act() {
    if (!CanAct()) {
        return;
    }
    if (!IsHost()) {
        sIsReady = !sIsReady;
        MMOnline::Instance->SendJsonToRemote({ { "type", "LOBBY_READY" }, { "ready", sIsReady } });
        MMO_DEBUG_LOG("[MMOnline] Lobby: {}", sIsReady ? "ready" : "not ready");
        return;
    }
    const bool isAnyway = CountNotReady() > 0;
    if (isAnyway && !IsConfirming()) {
        sConfirmUntilMs = RemoteMotion::Now() + CONFIRM_MS;
        MMO_DEBUG_LOG("[MMOnline] Lobby: asks before a start without everybody");
        return;
    }
    sConfirmUntilMs = 0;
    MMOnline::Instance->SendJsonToRemote({ { "type", "LOBBY_START" }, { "anyway", isAnyway } });
    MMO_DEBUG_LOG("[MMOnline] Lobby: pressed start");
}

// Tells the server about this player, again after a lost connection.
void Join() {
    if (sPhase != Phase::Waiting || !HasConnection() || sHasJoined) {
        return;
    }
    sHasJoined = true;
    MMOnline::Instance->SendJsonToRemote({ { "type", "LOBBY_JOIN" }, { "ready", sIsReady } });
    MMO_DEBUG_LOG("[MMOnline] Lobby: joined");
}

void DrawStatus(const Entry& entry) {
    const bool isHost = entry.clientId == sHostId;
    const char* text = "Choosing a file";
    ImVec4 color(0.6f, 0.6f, 0.6f, 1.0f);
    if (entry.status == "away") {
        text = "No signal";
        color = ImVec4(1.0f, 0.5f, 0.45f, 1.0f);
    } else if (entry.status == "playing") {
        text = "Playing";
    } else if (isHost) {
        text = "Host";
        color = ImVec4(0.6f, 0.8f, 1.0f, 1.0f);
    } else if (entry.status == "ready") {
        text = "Ready";
        color = ImVec4(0.5f, 0.9f, 0.5f, 1.0f);
    } else if (entry.status == "waiting") {
        text = "Not ready";
        color = ImVec4(1.0f, 0.85f, 0.4f, 1.0f);
    }
    ImGui::TextColored(color, "%s", text);
}

void DrawPlayers(float scale) {
    const MMOnline& online = *MMOnline::Instance;
    // A long list scrolls, so the buttons stay on the screen.
    constexpr size_t MOST_ROWS = 10;
    ImGuiTableFlags flags = ImGuiTableFlags_None;
    ImVec2 size(0.0f, 0.0f);
    if (sPlayers.size() > MOST_ROWS) {
        flags |= ImGuiTableFlags_ScrollY;
        size.y = ImGui::GetTextLineHeightWithSpacing() * (float)MOST_ROWS;
    }
    if (!ImGui::BeginTable("##Lobby", 2, flags, size)) {
        return;
    }
    ImGui::TableSetupColumn("Player", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 130.0f * scale);
    for (const Entry& entry : sPlayers) {
        const auto client = online.clients.find(entry.clientId);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(client != online.clients.end() ? client->second.name.c_str() : "...");
        if (entry.clientId == online.ownClientId) {
            ImGui::SameLine();
            ImGui::TextDisabled("(you)");
        }
        ImGui::TableNextColumn();
        DrawStatus(entry);
    }
    ImGui::EndTable();
}

std::string Hint() {
    if (sPhase != Phase::Waiting) {
        return "The game starts...";
    }
    if (!HasConnection()) {
        return "No connection to the server. Trying to reconnect...";
    }
    if (!sHasList) {
        return "Joining...";
    }
    const int notReady = CountNotReady();
    if (IsHost()) {
        if (notReady == 0) {
            return sPlayers.size() == 1 ? "Wait for others, or start alone." : "Everybody is ready.";
        }
        const std::string who = notReady == 1 ? "One player is" : std::to_string(notReady) + " players are";
        return who + (IsConfirming() ? " not ready. Start anyway?" : " not ready yet.");
    }
    return sIsReady ? "Waiting for the host to start the game." : "Press Ready when you want to start.";
}

void DrawButtons(float scale) {
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float width = ImGui::GetContentRegionAvail().x;
    const ImVec2 mainSize(width * 0.62f - gap, 40.0f * scale);
    const ImVec2 backSize(width * 0.38f, 40.0f * scale);

    std::string label = sIsReady ? "Not Ready (A)" : "Ready (A)";
    UIWidgets::Colors color = sIsReady ? UIWidgets::Colors::Gray : UIWidgets::Colors::Green;
    if (IsHost()) {
        const bool isAnyway = CountNotReady() > 0;
        label = isAnyway && IsConfirming() ? "Start Anyway (A)" : "Start Game (A)";
        color = isAnyway ? UIWidgets::Colors::Orange : UIWidgets::Colors::Green;
    }
    auto mainOptions = UIWidgets::ButtonOptions().Size(mainSize).Color(color);
    mainOptions.disabled = !CanAct();
    if (UIWidgets::Button((label + "###LobbyMain").c_str(), mainOptions)) {
        Act();
    }
    ImGui::SameLine();
    auto backOptions = UIWidgets::ButtonOptions().Size(backSize);
    backOptions.disabled = sPhase != Phase::Waiting;
    if (UIWidgets::Button("Back (B)###LobbyBack", backOptions)) {
        sWantsToLeave = true;
    }
}

} // namespace

bool IsOpen() {
    return sPhase == Phase::Waiting || sPhase == Phase::Starting;
}

void LetThrough() {
    Close();
    sPhase = Phase::Passed;
}

bool HandlePacket(const std::string& type, const nlohmann::json& payload) {
    if (type == "LOBBY") {
        if (sPhase != Phase::Waiting) {
            return true;
        }
        std::vector<Entry> players;
        for (const auto& entry : payload.at("players")) {
            players.push_back({ entry.at("clientId").get<uint32_t>(), entry.at("status").get<std::string>() });
        }
        const uint32_t host = payload.value("host", 0u);
        if (host != sHostId || players.size() != sPlayers.size()) {
            // The question was about other players.
            sConfirmUntilMs = 0;
        }
        sPlayers = std::move(players);
        sHostId = host;
        sHasList = true;
        MMO_DEBUG_LOG("[MMOnline] Lobby: host {}, players {}", sHostId, payload["players"].dump());
        return true;
    }
    if (type == "LOBBY_START") {
        if (sPhase == Phase::Waiting) {
            const int64_t delayMs = std::clamp<int64_t>(payload.value("delayMs", int64_t{ 0 }), 0, 5000);
            sStartMs = RemoteMotion::Now() + delayMs;
            sPhase = Phase::Starting;
            const bool isLate = payload.value("late", false);
            if (isLate) {
                Chat::Add("", "The others have started already, so your game starts now.");
            }
            MMO_DEBUG_LOG("[MMOnline] Lobby: starts in {} ms{}", delayMs, isLate ? ", late" : "");
        }
        return true;
    }
    return false;
}

void Tick() {
    if (!HasConnection()) {
        sHasJoined = sHasList = false;
    }
    if (IsOpen() && (gFileSelectState == nullptr || gFileSelectState->menuMode != FS_MENU_MODE_SELECT ||
                     gFileSelectState->selectMode != SM_LOAD_GAME)) {
        // A reset of the game.
        Leave();
    }
    if (sWaitsForCutscene && gPlayState != nullptr && gPlayState->csCtx.state != CS_STATE_IDLE) {
        sWaitsForCutscene = false;
        MMO_DEBUG_LOG("[MMOnline] Lobby: the cutscene runs in scene {}", (int)gPlayState->sceneId);
    }
}

void Window::Draw() {
    if (MMOnline::Instance == nullptr || !IsOpen()) {
        return;
    }
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float scale = std::max(1.0f, viewport->Size.y / 720.0f);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f, viewport->Pos.y + viewport->Size.y * 0.45f), ImGuiCond_Always,
        ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(480.0f * scale, viewport->Size.x * 0.9f), 0.0f));
    ImGui::SetNextWindowBgAlpha(0.9f);
    // For the mouse. The controller goes through the game (MMOnline_UpdateLobby).
    if (ImGui::Begin("MM Online Lobby", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav)) {
        ImGui::SetWindowFontScale(scale);
        const MMOnline& online = *MMOnline::Instance;
        const auto self = online.clients.find(online.ownClientId);
        ImGui::Text("Lobby: %s", self != online.clients.end() ? self->second.room.c_str() : "...");
        ImGui::Separator();
        DrawPlayers(scale);
        ImGui::Separator();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(Hint().c_str());
        ImGui::PopTextWrapPos();
        DrawButtons(scale);
        if (online.serverHasChat && CVarGetInteger(MMOnlineCVar::Chat, 1) != 0) {
            ImGui::TextDisabled("Y opens the chat.");
        }
    }
    ImGui::End();
}

} // namespace Lobby

extern "C" s32 MMOnline_OpenLobby(void) {
    using namespace Lobby;
    if (sPhase == Phase::Passed) {
        sPhase = Phase::Closed;
        sWaitsForCutscene = true;
        return false;
    }
    if (MMOnline::Instance == nullptr || !HasConnection() || !MMOnline::Instance->serverHasLobby) {
        return false;
    }
    Close();
    sPhase = Phase::Waiting;
    Join();
    return true;
}

extern "C" s32 MMOnline_UpdateLobby(GameState* gameState) {
    using namespace Lobby;
    if (!IsOpen()) {
        return false;
    }
    MMOnline& online = *MMOnline::Instance;

    if (sPhase == Phase::Waiting) {
        const u16 pressed = CONTROLLER1(gameState)->press.button;
        if (pressed & (BTN_A | BTN_START)) {
            Act();
        } else if (pressed & BTN_B) {
            sWantsToLeave = true;
        }
        // The file belongs to another room now, or to the offline saves.
        const bool isOtherFolder =
            (HasConnection() || !online.isEnabled) && online.WantedSaveFolder() != SaveManager_GetRoomSaves();
        if (sWantsToLeave || isOtherFolder) {
            Leave();
            // The macros have a variable "state" of their own.
            STOP_GAMESTATE(gameState);
            SET_NEXT_GAMESTATE(gameState, FileSelect_Init, sizeof(FileSelectState));
            return true;
        }
        if (!online.isEnabled || (HasConnection() && !online.serverHasLobby)) {
            // Nobody can start the game for this player any more.
            sStartMs = 0;
            sPhase = Phase::Starting;
        } else {
            Join();
        }
    }
    if (sPhase == Phase::Starting && RemoteMotion::Now() >= sStartMs) {
        MMO_DEBUG_LOG("[MMOnline] Lobby: goes into the game");
        Close();
        sPhase = Phase::Passed;
        return false;
    }
    return true;
}
