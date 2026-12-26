// The text chat of a room, and the commands that start with a slash.

#include "Server.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>

namespace {
constexpr size_t MAX_CHAT_CHARACTERS = 200;
constexpr size_t MAX_NAME_CHARACTERS = 32;
// A player can send this many messages at once, and then one more each second.
constexpr double CHAT_BURST = 5.0;

constexpr uint8_t LAST_DAY = 3;
constexpr int MINUTES_PER_DAY = 24 * 60;

// Who can use a command. Each one can also use those before it.
enum Rank { EVERYBODY, ADMIN, HOST, TERMINAL };

struct Command {
    const char* name;
    const char* arguments;
    const char* help;
    Rank rank;
};

constexpr Command COMMANDS[] = {
    { "help", "", "shows the commands", EVERYBODY },
    { "players", "", "shows who is in the room", EVERYBODY },
    { "time", "", "shows the clock of the room", EVERYBODY },
    { "settime", " [day] <hour:minute>",
      "sets the clock of the room, for example 14:30 or 2 14:30. A day goes from 6:00 to 6:00, so 2:00 is late in its "
      "night",
      ADMIN },
    { "speed", " <normal|slow>", "sets the speed of the clock. slow is that of the Inverted Song of Time", ADMIN },
    { "say", " <text>", "writes to the chat of the room as the server", ADMIN },
    { "admin", " <player>", "lets a player use the commands above", HOST },
    { "unadmin", " <player>", "takes that back", HOST },
    { "rooms", "", "shows the rooms", TERMINAL },
    { "room", " <name>", "picks the room for the other commands", TERMINAL },
};

uint64_t SteadyMs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// The next character of a UTF-8 text. Moves `at` past it. False for bytes that are not
// UTF-8, which a terminal can send.
bool NextCharacter(const std::string& text, size_t& at, uint32_t& character) {
    unsigned char first = (unsigned char)text[at++];
    if (first < 0x80) {
        character = first;
        return true;
    }
    int more = first >= 0xF0 && first < 0xF5   ? 3
               : first >= 0xE0 && first < 0xF0 ? 2
               : first >= 0xC2 && first < 0xE0 ? 1
                                               : 0;
    if (more == 0) {
        return false;
    }
    character = first & (0x3F >> more);
    size_t next = at;
    for (int i = 0; i < more; i++, next++) {
        if (next >= text.size() || ((unsigned char)text[next] & 0xC0) != 0x80) {
            return false;
        }
        character = (character << 6) | ((unsigned char)text[next] & 0x3F);
    }
    constexpr uint32_t SMALLEST[] = { 0, 0x80, 0x800, 0x10000 };
    if (character < SMALLEST[more] || character > 0x10FFFF || (character >= 0xD800 && character <= 0xDFFF)) {
        return false;
    }
    at = next;
    return true;
}

// Characters that move the cursor of a terminal, or change the order of the text
// around them, so that a message looks like one from somebody else.
bool IsControl(uint32_t character) {
    return character < 0x20 || (character >= 0x7F && character < 0xA0) || character == 0x200B || character == 0x200E ||
           character == 0x200F || (character >= 0x2028 && character <= 0x202E) ||
           (character >= 0x2066 && character <= 0x2069) || character == 0xFEFF;
}

// "14:30" to the time of the game. False when it is not a time.
bool ParseTime(const std::string& text, uint16_t& time) {
    size_t colon = text.find(':');
    if (colon == std::string::npos || colon < 1 || colon > 2 || text.size() != colon + 3 ||
        text.find_first_not_of("0123456789:") != std::string::npos || text.find(':', colon + 1) != std::string::npos) {
        return false;
    }
    int hour = std::stoi(text.substr(0, colon));
    int minute = std::stoi(text.substr(colon + 1));
    if (hour > 23 || minute > 59) {
        return false;
    }
    // Rounded up, so that the clock shows this minute and not the one before.
    time = (uint16_t)(((hour * 60 + minute) * 0x10000 + MINUTES_PER_DAY - 1) / MINUTES_PER_DAY);
    return true;
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; });
    return text;
}

std::vector<std::string> SplitWords(const std::string& text) {
    std::vector<std::string> words;
    size_t at = 0;
    while ((at = text.find_first_not_of(' ', at)) != std::string::npos) {
        size_t end = std::min(text.find(' ', at), text.size());
        words.push_back(text.substr(at, end - at));
        at = end;
    }
    return words;
}
} // namespace

namespace MMOnline {

std::string FormatClock(int day, int time) {
    int minutes = time * MINUTES_PER_DAY / 0x10000;
    char text[32];
    snprintf(text, sizeof(text), "day %d, %d:%02d", day, minutes / 60, minutes % 60);
    return text;
}

std::string CleanText(const std::string& text, size_t maxCharacters) {
    std::string clean;
    size_t count = 0;
    for (size_t at = 0; at < text.size() && count < maxCharacters;) {
        size_t start = at;
        uint32_t character = 0;
        if (!NextCharacter(text, at, character)) {
            continue;
        }
        if (character == '\t' || character == '\n') {
            character = ' ';
            clean += ' ';
        } else if (IsControl(character)) {
            continue;
        } else {
            clean.append(text, start, at - start);
        }
        // Spaces in front do not count.
        if (character == ' ' && clean.size() == 1) {
            clean.clear();
            continue;
        }
        ++count;
    }
    clean.erase(clean.find_last_not_of(' ') + 1);
    return clean;
}

std::string Server::NameOf(const Client& client) {
    auto name = client.state.find("name");
    std::string clean =
        name != client.state.end() && name->is_string() ? CleanText(name->get<std::string>(), MAX_NAME_CHARACTERS) : "";
    return clean.empty() ? "Player" : clean;
}

std::string Server::ShownName(const Client& client) const {
    const std::string name = NameOf(client);
    for (const Client* other : PlayersIn(client.room)) {
        if (other != &client && Lower(NameOf(*other)) == Lower(name)) {
            return name + " #" + std::to_string(client.id);
        }
    }
    return name;
}

bool Server::IsHost(const Client& client) const {
    // Without a key anybody could say that they own the room.
    return client.ownsRoom && !m_ownerKey.empty();
}

bool Server::IsAdmin(const Client& client) const {
    auto admin = m_admins.find(client.session);
    return admin != m_admins.end() && admin->second.room == client.room;
}

void Server::HandleChat(Client& client, const nlohmann::json& payload) {
    auto sent = payload.find("text");
    if (sent == payload.end() || !sent->is_string()) {
        return;
    }
    std::string text = CleanText(sent->get_ref<const std::string&>(), MAX_CHAT_CHARACTERS);
    if (text.empty()) {
        return;
    }

    uint64_t now = SteadyMs();
    client.chatLeft = std::min(CHAT_BURST, client.chatLeft + (double)(now - client.chatMs) / 1000.0);
    client.chatMs = now;
    if (client.chatLeft < 1.0) {
        // Once, and not for each message of a flood.
        if (!client.chatWarned) {
            client.chatWarned = true;
            SendNotice(client, "You write too fast. This message was not sent.");
        }
        return;
    }
    client.chatLeft -= 1.0;
    client.chatWarned = false;

    if (text[0] == '/') {
        // Only for the player who typed it, also when there is no such command.
        for (const std::string& line : RunCommand(text, &client)) {
            SendNotice(client, line);
        }
        return;
    }
    // The sender gets it too, and sees by that that it arrived.
    BroadcastToRoom(client.room, nlohmann::json{ { "type", "CHAT" },
                                                 { "clientId", client.id },
                                                 { "name", ShownName(client) },
                                                 { "text", text } });
}

void Server::SendNotice(Client& client, const std::string& text) {
    Send(client, nlohmann::json{ { "type", "CHAT" }, { "clientId", 0 }, { "system", true }, { "text", text } });
}

void Server::SendRoomNotice(const std::string& room, const std::string& text) {
    BroadcastToRoom(room,
                    nlohmann::json{ { "type", "CHAT" }, { "clientId", 0 }, { "system", true }, { "text", text } });
}

std::string Server::ChangeAdmin(const std::string& room, const std::string& wanted, bool isAdmin) {
    if (wanted.empty()) {
        return "Write the name of the player too. /players shows them.";
    }
    // A number is always the player with that number, also when somebody has it as a name.
    const bool isNumber =
        wanted.size() > 1 && wanted[0] == '#' && wanted.find_first_not_of("0123456789", 1) == std::string::npos;
    std::vector<const Client*> found;
    for (const Client* player : PlayersIn(room)) {
        if (isNumber ? "#" + std::to_string(player->id) == wanted : Lower(NameOf(*player)) == Lower(wanted)) {
            found.push_back(player);
        }
    }
    if (found.size() > 1) {
        std::string numbers;
        for (const Client* player : found) {
            numbers += " #" + std::to_string(player->id);
        }
        return "More than one player has that name. The chat shows their numbers, use one of those:" + numbers + ".";
    }
    if (found.empty()) {
        // An admin who lost the connection would still be one when it is back.
        for (auto admin = m_admins.begin(); !isAdmin && admin != m_admins.end(); ++admin) {
            if (admin->second.room == room && Lower(admin->second.name) == Lower(wanted)) {
                const std::string name = admin->second.name;
                m_admins.erase(admin);
                return name + " is not an admin any more.";
            }
        }
        return "There is no player '" + wanted + "' in the room. /players shows them.";
    }

    Client& player = *m_clients.at(found[0]->id);
    const std::string name = ShownName(player);
    if (IsHost(player)) {
        return name + " is the host, who can always use the commands.";
    }
    if (IsAdmin(player) == isAdmin) {
        return name + (isAdmin ? " is an admin already." : " is not an admin.");
    }
    if (isAdmin) {
        m_admins[player.session] = { room, NameOf(player) };
        SendNotice(player, "You are an admin now. /help shows your commands.");
    } else {
        m_admins.erase(player.session);
        SendNotice(player, "You are not an admin any more.");
    }
    Log("MMOnlineServer: client %u (%s) is %s of the room '%s'\n", player.id, name.c_str(),
        isAdmin ? "now an admin" : "no longer an admin", room.c_str());
    return name + (isAdmin ? " is an admin now." : " is not an admin any more.");
}

void Server::ReadTerminal() {
    std::string line;
    while (m_terminal.TakeLine(line)) {
        line = CleanText(line, line.size());
        if (line.empty()) {
            continue;
        }
        for (const std::string& reply : RunCommand(line, nullptr)) {
            // MMSteamLink finds the replies in the log by this mark.
            Log("> %s\n", reply.c_str());
        }
    }
}

bool Server::FindTerminalRoom(std::string& room, std::string& problem) const {
    if (!m_terminalRoom.empty()) {
        room = m_terminalRoom;
        return true;
    }
    // Without a choice: the only room with players, or else the only one there is.
    std::set<std::string> withPlayers;
    for (auto& [id, client] : m_clients) {
        if (client->Connected() && client->handshaken) {
            withPlayers.insert(client->room);
        }
    }
    if (withPlayers.empty()) {
        for (auto& [name, clock] : m_roomClocks) {
            withPlayers.insert(name);
        }
    }
    if (withPlayers.size() == 1) {
        room = *withPlayers.begin();
        return true;
    }
    problem = withPlayers.empty() ? "There is no room yet. A room starts with its first player."
                                  : "There is more than one room. Pick one with /room <name>, /rooms shows them.";
    return false;
}

std::vector<std::string> Server::RunCommand(const std::string& line, const Client* client) {
    const std::string typed = line[0] == '/' ? line.substr(1) : line;
    const size_t space = std::min(typed.find(' '), typed.size());
    const std::string name = Lower(typed.substr(0, space));
    const std::string rest = CleanText(typed.substr(space), typed.size());

    const Command* command = std::find_if(std::begin(COMMANDS), std::end(COMMANDS),
                                          [&](const Command& entry) { return name == entry.name; });
    if (command == std::end(COMMANDS)) {
        return { "There is no command /" + name + ". /help shows the commands." };
    }
    const Rank rank = client == nullptr ? TERMINAL : IsHost(*client) ? HOST : IsAdmin(*client) ? ADMIN : EVERYBODY;
    if (rank < command->rank) {
        return { "/" + name +
                 (command->rank == TERMINAL ? " only works in the terminal of the server."
                  : command->rank == HOST   ? " is only for the host."
                                            : " is only for admins. The host can make you one.") };
    }

    std::vector<std::string> reply;
    if (name == "help") {
        if (client && client->tls && m_profiles && client->account.empty())
            reply.push_back("/register or /login - enter the command alone, then use the private password field.");
        for (const Command& entry : COMMANDS) {
            if (entry.rank <= rank) {
                reply.push_back("/" + std::string(entry.name) + entry.arguments + " - " + entry.help);
            }
        }
        return reply;
    }
    if (name == "rooms") {
        std::set<std::string> rooms;
        for (auto& [id, other] : m_clients) {
            if (other->Connected() && other->handshaken) {
                rooms.insert(other->room);
            }
        }
        for (auto& [known, clock] : m_roomClocks) {
            rooms.insert(known);
        }
        for (const std::string& known : rooms) {
            reply.push_back("'" + known + "': " + std::to_string(PlayersIn(known).size()) + " players, " +
                            DescribeClock(known));
        }
        return reply.empty() ? std::vector<std::string>{ "There is no room yet." } : reply;
    }
    if (name == "room" && !rest.empty()) {
        if (!m_roomClocks.contains(rest) && PlayersIn(rest).empty()) {
            return { "There is no room '" + rest + "'. /rooms shows them." };
        }
        m_terminalRoom = rest;
        return { "The commands are now for the room '" + rest + "'." };
    }

    std::string room;
    std::string problem;
    if (client != nullptr) {
        room = client->room;
    } else if (!FindTerminalRoom(room, problem)) {
        return { problem };
    }

    if (name == "room") {
        return { "The commands are for the room '" + room + "'." };
    }
    if (name == "players") {
        for (const Client* player : PlayersIn(room)) {
            reply.push_back(ShownName(*player) +
                            (IsHost(*player)    ? " (host)"
                             : IsAdmin(*player) ? " (admin)"
                                                : "") +
                            (player->away ? " (no answer)" : ""));
        }
        return reply.empty() ? std::vector<std::string>{ "Nobody is in the room '" + room + "'." } : reply;
    }
    if (name == "time") {
        reply.push_back("The clock of the room: " + DescribeClock(room));
        if (rank >= ADMIN) {
            // What the games show themselves, to see that everybody follows.
            for (const Client* player : PlayersIn(room)) {
                std::string shown = player->gameDay > 0    ? FormatClock(player->gameDay, player->gameTime)
                                    : player->gameDay == 0 ? "in the intro, with its own clock"
                                                           : "no save loaded";
                reply.push_back("  " + ShownName(*player) + ": " + shown);
            }
        }
        return reply;
    }
    if (name == "say") {
        if (rest.empty()) {
            return { "Write the text after /say." };
        }
        // As a notice, which a player with the name Server cannot copy.
        SendRoomNotice(room, (client != nullptr ? "Server (" + ShownName(*client) + "): " : "Server: ") +
                                 CleanText(rest, MAX_CHAT_CHARACTERS));
        if (client != nullptr) {
            return {};
        }
        return { "Sent to " + std::to_string(PlayersIn(room).size()) + " players." };
    }

    if (name == "admin" || name == "unadmin") {
        return { ChangeAdmin(room, rest, name == "admin") };
    }

    // The rest changes the clock.
    auto found = m_roomClocks.find(room);
    if (found == m_roomClocks.end() || !found->second.valid) {
        return { "The clock of the room '" + room + "' has not started. It starts in South Clock Town." };
    }
    RoomClock& clock = found->second;
    if (clock.day > LAST_DAY) {
        return { "The moon falls right now. Try again in the new cycle." };
    }
    uint8_t day = clock.day;
    uint16_t time = clock.time;
    int8_t speed = clock.timeSpeedOffset;
    if (name == "speed") {
        if (rest != "normal" && rest != "slow") {
            return { "Write /speed normal or /speed slow." };
        }
        speed = rest == "slow" ? -2 : 0;
    } else {
        std::vector<std::string> words = SplitWords(rest);
        bool hasDay = words.size() == 2 && words[0].size() == 1 && words[0][0] >= '1' && words[0][0] <= '0' + LAST_DAY;
        if ((words.size() != 1 && !hasDay) || !ParseTime(words.back(), time)) {
            return { "Write /settime 14:30, or /settime 2 14:30 with a day from 1 to 3." };
        }
        if (hasDay) {
            day = (uint8_t)(words[0][0] - '0');
        }
    }
    SetRoomClock(room, day, time, speed, client != nullptr ? ShownName(*client) : "The host");
    if (client != nullptr) {
        // The notice for the room says it already.
        return {};
    }
    return { "The clock of the room '" + room + "' is now " + DescribeClock(room) + "." };
}

std::string Server::DescribeClock(const std::string& room) const {
    auto clock = m_roomClocks.find(room);
    if (clock == m_roomClocks.end() || !clock->second.valid) {
        return "not started";
    }
    if (clock->second.day > LAST_DAY) {
        return "the moon falls";
    }
    return FormatClock(clock->second.day, clock->second.time) + (clock->second.timeSpeedOffset != 0 ? ", slow" : "") +
           (RoomAllPaused(room) ? ", stopped" : "");
}

std::vector<const Client*> Server::PlayersIn(const std::string& room) const {
    std::vector<const Client*> players;
    for (auto& [id, client] : m_clients) {
        if (client->Connected() && client->handshaken && client->room == room) {
            players.push_back(client.get());
        }
    }
    std::sort(players.begin(), players.end(), [](const Client* a, const Client* b) { return a->id < b->id; });
    return players;
}

} // namespace MMOnline
