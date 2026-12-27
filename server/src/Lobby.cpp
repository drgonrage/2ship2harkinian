// The lobby: the players who picked a new file wait here, and go into the opening cutscene
// together when the host starts the game.
#include "Server.hpp"

#include <algorithm>
#include <chrono>

namespace MMOnline {

namespace {

// Everybody starts this long after the host pressed the button. It has to be longer than the
// way to the slowest player.
constexpr uint64_t START_DELAY_MS = 1000;
// The games load the scene after the start, and only then report that they play.
constexpr uint64_t LOADING_MS = 10000;

uint64_t SteadyMs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

bool Server::IsPlaying(const Client& client) {
    auto loaded = client.state.find("isSaveLoaded");
    if (loaded != client.state.end() && loaded->is_boolean() && loaded->get<bool>()) {
        return true;
    }
    return client.lobbyStartMs != 0 && SteadyMs() < client.lobbyStartMs + LOADING_MS;
}

uint32_t Server::LobbyHostId(const std::string& room) const {
    // The room owner, or else the one who is in the room the longest. PlayersIn sorts by id.
    uint32_t first = 0;
    for (const Client* player : PlayersIn(room)) {
        if (!player->inLobby || player->away) {
            continue;
        }
        if (player->ownsRoom) {
            return player->id;
        }
        if (first == 0) {
            first = player->id;
        }
    }
    return first;
}

const char* Server::LobbyStatus(const Client& client) {
    if (client.away) {
        return "away";
    }
    if (client.inLobby) {
        return client.isReady ? "ready" : "waiting";
    }
    return IsPlaying(client) ? "playing" : "choosing";
}

void Server::BroadcastLobby(const std::string& room) {
    const auto players = PlayersIn(room);
    if (std::none_of(players.begin(), players.end(), [](const Client* player) { return player->inLobby; })) {
        return;
    }
    nlohmann::json list = nlohmann::json::array();
    for (const Client* player : players) {
        list.push_back({ { "clientId", player->id }, { "status", LobbyStatus(*player) } });
    }
    const std::string text =
        nlohmann::json{ { "type", "LOBBY" }, { "host", LobbyHostId(room) }, { "players", list } }.dump();
    for (auto& [id, client] : m_clients) {
        if (client->Connected() && client->handshaken && client->room == room && client->inLobby) {
            QueueFrame(*client, text);
        }
    }
}

void Server::SendLobbyStart(Client& client, uint64_t startMs, bool isLate) {
    const uint64_t now = SteadyMs();
    // The packet is on its way for half of the ping, so everybody starts at the same moment.
    const int64_t left = (int64_t)startMs - (int64_t)now - std::max(client.pingMs, 0) / 2;
    client.inLobby = false;
    client.isReady = false;
    client.lobbyStartMs = std::max(startMs, now);
    Send(client, { { "type", "LOBBY_START" }, { "delayMs", std::max<int64_t>(left, 0) }, { "late", isLate } });
}

bool Server::HandleLobbyPacket(Client& client, const std::string& type, const nlohmann::json& payload) {
    if (type == "LOBBY_JOIN") {
        // It is on the file select, also when its last TIME_STATE is from the game before.
        client.state["isSaveLoaded"] = false;
        client.lobbyStartMs = 0;
        // The others play already: nobody is there to press the button for this player.
        uint64_t startMs = 0;
        bool isRunning = false;
        for (const Client* player : PlayersIn(client.room)) {
            if (player != &client && IsPlaying(*player)) {
                isRunning = true;
                startMs = std::max(startMs, player->lobbyStartMs);
            }
        }
        if (isRunning) {
            Log("MMOnlineServer: client %u goes into the running game of room '%s'\n", client.id,
                client.room.c_str());
            SendLobbyStart(client, startMs, startMs < SteadyMs());
        } else {
            client.inLobby = true;
            client.isReady = payload.contains("ready") && payload["ready"] == true;
        }
    } else if (type == "LOBBY_READY") {
        if (!client.inLobby) {
            return true;
        }
        client.isReady = payload.contains("ready") && payload["ready"] == true;
    } else if (type == "LOBBY_LEAVE") {
        if (!client.inLobby) {
            return true;
        }
        client.inLobby = client.isReady = false;
    } else if (type == "LOBBY_START") {
        if (!client.inLobby || client.id != LobbyHostId(client.room)) {
            return true;
        }
        const auto players = PlayersIn(client.room);
        const bool isEverybodyReady = std::all_of(players.begin(), players.end(), [&](const Client* player) {
            return player == &client || player->away || player->isReady || (!player->inLobby && IsPlaying(*player));
        });
        // Somebody can join while the host presses the button. The host sees them first then.
        if (isEverybodyReady || (payload.contains("anyway") && payload["anyway"] == true)) {
            const uint64_t startMs = SteadyMs() + START_DELAY_MS;
            int count = 0;
            for (auto& [id, other] : m_clients) {
                if (other->Connected() && other->handshaken && other->room == client.room && other->inLobby) {
                    SendLobbyStart(*other, startMs, false);
                    count++;
                }
            }
            Log("MMOnlineServer: client %u started the game of room '%s' for %d players\n", client.id,
                client.room.c_str(), count);
            return true;
        }
    } else {
        return false;
    }
    BroadcastLobby(client.room);
    return true;
}

} // namespace MMOnline
