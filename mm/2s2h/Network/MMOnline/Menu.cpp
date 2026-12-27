#include "2s2h/BenGui/BenMenu.h"
#include "2s2h/Network/MMOnline/MMOnline.h"
#include "2s2h/Network/MMOnline/PingMenu.h"

#include <libultraship/bridge/consolevariablebridge.h>

namespace BenGui {

void BenMenu::AddNetwork() {
    AddMenuEntry("Network", "gSettings.Menu.NetworkSidebarSection");

    WidgetPath path = { "Network", "MM Online", SECTION_COLUMN_1 };
    AddSidebarEntry("Network", "MM Online", 1);

    AddWidget(path, "About MM Online", WIDGET_SEPARATOR_TEXT);
    AddWidget(path,
              "MM Online lets you play with other people. It is a work in progress.\n"
              "It needs an MM Online server. See server/README.md in the project.\n"
              "In Host, enter the tls:// address that the server shows when it starts.\n"
              "If player saves are enabled, type /login or /register in chat. Steam signs in automatically.",
              WIDGET_TEXT);

    AddWidget(path, "Connection", WIDGET_SEPARATOR_TEXT);
    AddWidget(path, "Enable MM Online", WIDGET_CVAR_CHECKBOX)
        .CVar(MMOnlineCVar::Enabled)
        .Options(UIWidgets::CheckboxOptions().Tooltip("Connect to the MM Online server with the host and port below."));

    AddWidget(path, "Host & Port", WIDGET_CUSTOM).CustomFunction([](WidgetInfo& info) {
        ImGui::Text("%s", info.name.c_str());
        UIWidgets::CVarInputString("##MMOnlineHost", MMOnlineCVar::Host,
                                   UIWidgets::InputOptions()
                                       .PlaceholderText("127.0.0.1")
                                       .DefaultValue("127.0.0.1")
                                       .Size(ImVec2(ImGui::GetFontSize() * 15, 0))
                                       .LabelPosition(UIWidgets::LabelPosition::None));
        ImGui::SameLine();
        ImGui::Text(":");
        ImGui::SameLine();
        UIWidgets::CVarInputInt("##MMOnlinePort", MMOnlineCVar::Port,
                                UIWidgets::InputOptions()
                                    .PlaceholderText("21051")
                                    .DefaultValue("21051")
                                    .Size(ImVec2(ImGui::GetFontSize() * 5, 0))
                                    .LabelPosition(UIWidgets::LabelPosition::None));
    });

    AddWidget(path, "Player", WIDGET_SEPARATOR_TEXT);
    AddWidget(path, "Name", WIDGET_CUSTOM).CustomFunction([](WidgetInfo& info) {
        ImGui::Text("%s", info.name.c_str());
        UIWidgets::CVarInputString("##MMOnlineName", MMOnlineCVar::Name,
                                   UIWidgets::InputOptions()
                                       .PlaceholderText("Link")
                                       .DefaultValue("Link")
                                       .Size(ImVec2(ImGui::GetFontSize() * 15, 0))
                                       .LabelPosition(UIWidgets::LabelPosition::None));
    });

    AddWidget(path, "Room", WIDGET_CUSTOM).CustomFunction([](WidgetInfo& info) {
        ImGui::Text("%s", info.name.c_str());
        UIWidgets::CVarInputString("##MMOnlineRoom", MMOnlineCVar::Room,
                                   UIWidgets::InputOptions()
                                       .PlaceholderText("default")
                                       .DefaultValue("default")
                                       .Size(ImVec2(ImGui::GetFontSize() * 15, 0))
                                       .LabelPosition(UIWidgets::LabelPosition::None));
    });

    AddWidget(path, "Show Other Players", WIDGET_CVAR_CHECKBOX)
        .CVar(MMOnlineCVar::ShowOtherPlayers)
        .Options(
            UIWidgets::CheckboxOptions().Tooltip("Spawn a puppet for each player in your scene.").DefaultValue(true));

    AddWidget(path, "Share World", WIDGET_CVAR_CHECKBOX)
        .CVar(MMOnlineCVar::FlagSync)
        .Options(UIWidgets::CheckboxOptions()
                     .Tooltip("Share switches, unlocked doors, small keys, chests, lit torches, owl statues, the "
                              "map, the items that come only once, such as masks and songs, and the powers of the "
                              "Great Fairies with the other players. What you buy is only for you. The server keeps "
                              "them for the room, and the room has its own "
                              "save slots: online, the file select shows the room's slots, and your offline saves "
                              "stay as they are.\n"
                              "What the Song of Time resets is also reset on the server.\n"
                              "This is off in a randomizer save.")
                     .DefaultValue(true));

    AddWidget(path, "Sync Quests", WIDGET_CVAR_CHECKBOX)
        .CVar(MMOnlineCVar::QuestSync)
        .Options(UIWidgets::CheckboxOptions()
                     .Tooltip("Share the Moon's Tear, the deeds, the room key, the letters and the pendant with the "
                              "other players. When one player hands an item to a character, it is gone for "
                              "everybody, everybody gets what comes back, and the character remembers it.\n"
                              "Works without Share World too. This is off in a randomizer save.")
                     .DefaultValue(true));

    AddWidget(path, "Sync Story", WIDGET_CVAR_CHECKBOX)
        .CVar(MMOnlineCVar::StorySync)
        .Options(UIWidgets::CheckboxOptions()
                     .Tooltip("Share the progress of the story with the other players: the cleared temples, the side "
                              "quests and what the characters remember. The server keeps the story of the room in "
                              "the room's own save slots, apart from your offline saves.\n"
                              "The codes of the Bombers, the lottery and the Oceanside Spider House are the same for "
                              "everybody.\n"
                              "Each player keeps their own scarecrow song, the first views of places and the games "
                              "in progress. The Song of Time resets the story for everybody.\n"
                              "Owl statues and the map go with Share World. This is off in a randomizer save.")
                     .DefaultValue(true));

    AddWidget(path, "Text Chat", WIDGET_CVAR_CHECKBOX)
        .CVar(MMOnlineCVar::Chat)
        .Options(UIWidgets::CheckboxOptions()
                     .Tooltip("Press Y to write to the players in your room, Enter to send and Esc to "
                              "cancel. The game goes on, but its controls do nothing while you type.\n"
                              "Write /help for the commands.\n"
                              "Turn this off if you have Y on a button of the game.")
                     .DefaultValue(true));

    AddWidget(path, "Show Players and Pings", WIDGET_CUSTOM).CustomFunction([](WidgetInfo& info) {
        PingMenu::DrawKeyPicker();
    });

    AddWidget(path, "Debug Logs", WIDGET_CVAR_CHECKBOX)
        .CVar(MMOnlineCVar::Debug)
        .Options(UIWidgets::CheckboxOptions()
                     .Tooltip("Print puppet spawn, removal and scene change logs to the console.")
                     .DefaultValue(false));
}

} // namespace BenGui
