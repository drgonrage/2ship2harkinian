#include "Chat.h"
#include "MMOnline.h"

#include <algorithm>
#include <cstring>
#include <cctype>
#include <deque>

#include <imgui.h>
#include <imgui_internal.h>
#include <libultraship/libultraship.h>

namespace Chat {
namespace {

// The server cuts a longer text at the same place.
constexpr int MAX_CHARACTERS = 200;
constexpr size_t MAX_LINES = 50;
constexpr size_t SHOWN_LINES = 10;
constexpr size_t SHOWN_LINES_TYPING = 12;
constexpr double SHOWN_SECONDS = 12.0;
constexpr double FADE_SECONDS = 2.0;
// Any number that no other window uses for its block.
constexpr int32_t INPUT_BLOCK_ID = 0x4D4D4348;

struct Line {
    std::string name;
    std::string text;
    bool isOwn;
    double at;
};

std::deque<Line> sLines;
// UTF-8 has up to 4 bytes for each character.
char sText[MAX_CHARACTERS * 4 + 1];
bool sIsTyping = false;
bool sPassword = false;
bool sRegister = false;
std::string sSession;
bool sBlocksInput = false;
// The text field gets the keyboard one or two frames after it was opened.
bool sHadFocus = false;
bool sMoveCursor = false;

int CountCharacters(const char* text) {
    int count = 0;
    for (; *text != '\0'; text++) {
        count += (*text & 0xC0) != 0x80;
    }
    return count;
}

int OnTextEvent(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackEdit) {
        // A paste can be longer. Whole characters go, from the end.
        while (CountCharacters(data->Buf) > MAX_CHARACTERS) {
            int last = data->BufTextLen - 1;
            while (last > 0 && (data->Buf[last] & 0xC0) == 0x80) {
                last--;
            }
            data->DeleteChars(last, data->BufTextLen - last);
        }
    } else if (sMoveCursor) {
        // ImGui selects the text of a field that gets the keyboard, so the next letter
        // would replace the slash.
        sMoveCursor = false;
        data->CursorPos = data->SelectionStart = data->SelectionEnd = data->BufTextLen;
    }
    return 0;
}

void Open(const char* text) {
    sIsTyping = true;
    sHadFocus = false;
    sMoveCursor = true;
    snprintf(sText, sizeof(sText), "%s", text);
    MMO_DEBUG_LOG("[MMOnline] Chat: open");
}

void Close() {
    sIsTyping = false;
    sPassword = false;
    sSession.clear();
    std::fill(std::begin(sText), std::end(sText), 0);
}

bool CanOpen() {
    auto gui = Ship::Context::GetRawInstance()->GetWindow()->GetGui();
    // Another text field has the keyboard, or had it until this frame.
    return !gui->GetMenuOrMenubarVisible() && ImGui::GetTopMostPopupModal() == nullptr && ImGui::GetActiveID() == 0 &&
           GImGui->ActiveIdPreviousFrame == 0;
}

// The keys of the chat do nothing else: Escape opens the menu, Tab changes the textures
// and Ctrl+R resets the game.
void TakeKeys(ImGuiID id) {
    for (ImGuiKey key : { ImGuiKey_Escape, ImGuiKey_Tab, ImGuiKey_R }) {
        // Until the key is up again, so the press that closes the chat does not count later.
        ImGui::SetKeyOwner(key, id, ImGuiInputFlags_LockUntilRelease);
    }
    Ship::Context::GetRawInstance()->GetWindow()->SetLastScancode(-1);
}

void UpdateInputBlock() {
    auto deck = Ship::Context::GetRawInstance()->GetControlDeck();
    if (sIsTyping) {
        sBlocksInput = true;
        deck->BlockGameInput(INPUT_BLOCK_ID);
    } else if (sBlocksInput && !ImGui::IsKeyDown(ImGuiKey_Enter) && !ImGui::IsKeyDown(ImGuiKey_KeypadEnter) &&
               !ImGui::GetKeyData(ImGuiKey_Escape)->Down) {
        // Not while the key that closed the chat is still down: a player can have it on
        // a button of the game. IsKeyDown does not see an Escape that the chat holds.
        sBlocksInput = false;
        deck->UnblockGameInput(INPUT_BLOCK_ID);
        MMO_DEBUG_LOG("[MMOnline] Chat: the controls work again");
    }
}

void Send() {
    auto& online = *MMOnline::Instance;
    if (sPassword) {
        if (online.isConnected && online.serverHasLogin && online.sessionKey == sSession && !online.profileLinked) {
            if (strlen(sText) < 12 || strlen(sText) > 128)
                Add("", "Use a password of 12 to 128 bytes.");
            else
                online.SignIn(sRegister, sText);
        }
        Close();
        return;
    }
    std::string text = sText;
    Close();
    size_t first = text.find_first_not_of(" \t\n\r");
    if (first == std::string::npos) {
        return;
    }
    auto command = text.substr(first);
    std::transform(command.begin(), command.end(), command.begin(), [](unsigned char c) { return std::tolower(c); });
    // Never send a password typed on a command line, even to an older server.
    if (command.starts_with("/login") || command.starts_with("/register")) {
        if (command != "/login" && command != "/register")
            Add("", "Enter /login or /register alone. Use the private prompt for the password.");
        else if (!online.isConnected || !online.serverHasLogin)
            Add("", "This server has no login with a password. Steam signs in automatically.");
        else if (online.profileLinked)
            Add("", "A player save is already linked.");
        else {
            sRegister = command == "/register";
            sSession = online.sessionKey;
            sPassword = true;
            Open("");
        }
        return;
    }
    if (!MMOnline::Instance->SendPacket_Chat(text.substr(first))) {
        Add("", "There is no connection. The message was not sent.");
    }
}

void DrawField(ImGuiID keyOwner) {
    if (sPassword)
        ImGui::TextUnformatted(sRegister ? "Create password (12 to 128 bytes)" : "Password for your player save");
    if (sPassword && !MMOnline::Instance->IsSecure())
        ImGui::TextUnformatted("No encryption here: use a password that you use nowhere else.");
    if (!sHadFocus) {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1.0f);
    bool isEntered = ImGui::InputTextWithHint(
        sPassword ? "##MMOnlinePassword" : "##MMOnlineChat", "Enter sends, Esc cancels", sText, sizeof(sText),
        (sPassword ? ImGuiInputTextFlags_Password | ImGuiInputTextFlags_NoUndoRedo : 0) |
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackEdit |
            ImGuiInputTextFlags_CallbackAlways,
        OnTextEvent);
    sHadFocus = sHadFocus || ImGui::IsItemActive();

    if (isEntered) {
        Send();
    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, keyOwner)) {
        MMO_DEBUG_LOG("[MMOnline] Chat: cancelled");
        Close();
        ImGui::ClearActiveID();
    } else if (sHadFocus && !ImGui::IsItemActive()) {
        // A click on something else.
        MMO_DEBUG_LOG("[MMOnline] Chat: lost the keyboard");
        Close();
    }
}

void DrawLine(const Line& line, float alpha) {
    ImGui::PushTextWrapPos(0.0f);
    if (line.name.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.45f, alpha));
        ImGui::TextUnformatted(line.text.c_str());
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text,
                              line.isOwn ? ImVec4(0.6f, 0.9f, 0.6f, alpha) : ImVec4(0.6f, 0.8f, 1.0f, alpha));
        ImGui::TextUnformatted((line.name + ":").c_str());
        ImGui::PopStyleColor();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, alpha));
        ImGui::SameLine();
        ImGui::TextUnformatted(line.text.c_str());
    }
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
}

} // namespace

void Add(const std::string& name, const std::string& text, bool isOwn) {
    sLines.push_back({ name, text, isOwn, ImGui::GetTime() });
    if (sLines.size() > MAX_LINES) {
        sLines.pop_front();
    }
}

void Window::Draw() {
    bool isOn =
        MMOnline::Instance != nullptr && MMOnline::Instance->isEnabled && CVarGetInteger(MMOnlineCVar::Chat, 1) != 0;
    if (!isOn || (sPassword && (!MMOnline::Instance->isConnected || sSession != MMOnline::Instance->sessionKey))) {
        Close();
        UpdateInputBlock();
        return;
    }

    if (sIsTyping && Ship::Context::GetRawInstance()->GetWindow()->GetGui()->GetMenuOrMenubarVisible()) {
        // Opened with the controller.
        Close();
    } else if (!sIsTyping && !sBlocksInput && CanOpen()) {
        // Read as text, not as keys: the slash is on another key for each keyboard, and the
        // letter that opens the chat must not end up in it.
        ImVector<ImWchar>& typed = ImGui::GetIO().InputQueueCharacters;
        bool isSlash = typed.contains((ImWchar)'/');
        if (isSlash || typed.contains((ImWchar)'y') || typed.contains((ImWchar)'Y')) {
            if (!MMOnline::Instance->isAccepted) {
                Add("", "There is no connection to the server.");
            } else if (!MMOnline::Instance->serverHasChat) {
                Add("", "This server is too old for the chat.");
            } else {
                typed.resize(0);
                Open(isSlash ? "/" : "");
            }
        }
    }

    const double now = ImGui::GetTime();
    const size_t most = sIsTyping ? SHOWN_LINES_TYPING : SHOWN_LINES;
    size_t first = sLines.size();
    while (first > 0 && sLines.size() - first < most && (sIsTyping || now - sLines[first - 1].at < SHOWN_SECONDS)) {
        first--;
    }

    if (sIsTyping || first < sLines.size()) {
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        const float scale = std::max(1.0f, viewport->Size.y / 720.0f);
        // The bottom left corner. New lines push the older ones up.
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::SetNextWindowPos(
            ImVec2(viewport->Pos.x + 20.0f * scale, viewport->Pos.y + viewport->Size.y - 20.0f * scale),
            ImGuiCond_Always, ImVec2(0.0f, 1.0f));
        ImGui::SetNextWindowSize(ImVec2(std::min(420.0f * scale, viewport->Size.x * 0.6f), 0.0f));
        ImGui::SetNextWindowBgAlpha(sIsTyping ? 0.7f : 0.35f);
        ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_AlwaysAutoResize;
        if (!sIsTyping) {
            flags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav;
        }
        if (ImGui::Begin("MM Online Chat", nullptr, flags)) {
            ImGui::SetWindowFontScale(scale);
            for (size_t i = first; i < sLines.size(); i++) {
                double left = SHOWN_SECONDS - (now - sLines[i].at);
                DrawLine(sLines[i], sIsTyping ? 1.0f : (float)std::clamp(left / FADE_SECONDS, 0.0, 1.0));
            }
            if (sIsTyping) {
                ImGuiID keyOwner = ImGui::GetID("keys");
                TakeKeys(keyOwner);
                DrawField(keyOwner);
            }
        }
        ImGui::End();
    }
    UpdateInputBlock();
}

} // namespace Chat
