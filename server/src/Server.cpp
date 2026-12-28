#include "Server.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>
#include <vector>

namespace {
constexpr const char* ALLOWED_VERSION = "MMO000010";
constexpr int IDLE_TIMEOUT_SECONDS = 20;
// A client sends TIME_STATE every second, also in menus and cutscenes.
constexpr uint64_t AWAY_TIMEOUT_MS = 4000;
// After a network stall the updates of that time arrive first. The client stays away
// until they are through, so nobody follows its old enemies. It also learns by then
// that it was away, and says itself that the others go first (FollowAfterSilence).
constexpr uint64_t BACK_DELAY_MS = 500;
constexpr uint64_t REFUSED_CLOSE_MS = 1000;
// Everybody agreed to a song of time, but somebody is busy again. The song waits this long for them.
constexpr uint64_t BUSY_WAIT_MS = 4000;
// A dance with Pierre that somebody asks for this soon after another one is the same dance.
constexpr uint64_t DANCE_AGAIN_MS = 2000;
constexpr int POLL_TIMEOUT_US = 20000;
constexpr int RECV_CHUNK = 8192;
constexpr int MAX_READS_PER_POLL = 8;
constexpr int MAX_FRAMES_PER_POLL = 32;
constexpr size_t MAX_WRITE_PER_POLL = 128 * 1024;
constexpr size_t MAX_QUEUED_BYTES = FrameCodec::MAX_FRAME + 4;

bool RetrySocketOperation(int error) {
#ifdef _WIN32
    return error == WSAEWOULDBLOCK || error == WSAEINTR;
#else
    return error == EWOULDBLOCK || error == EAGAIN || error == EINTR;
#endif
}

// The game moves the clock by 3 units per logic frame, and it runs 20 logic
// frames a second. The Inverted Song of Time subtracts 2 from the speed.
constexpr int64_t NORMAL_TIME_SPEED = 3;
constexpr int64_t FRAMES_PER_SECOND = 20;

// A new enemy goes to the clients within this distance of the client that
// spawned it.
constexpr double ENEMY_SPAWN_RADIUS = 4000.0;

// The scene id of South Clock Town. The player first enters Clock Town here,
// at the gate by the Happy Mask Salesman. The room clock starts at that
// point, so the intro does not use up the first day.
constexpr int SCENE_SOUTH_CLOCK_TOWN = 0x6F;

// Morning of day 1 in the game clock: CLOCK_TIME(6, 0).
constexpr uint16_t DAY1_MORNING_TIME = 0x4000;
// Evening of the same day in the game clock: CLOCK_TIME(18, 0).
constexpr uint16_t NIGHT_TIME = 0xC000;
// The day after the last one only means that the moon falls.
constexpr uint8_t LAST_DAY = 3;

const char* TimeVoteCancelType(MMOnline::TimeVoteKind kind) {
    switch (kind) {
        case MMOnline::TimeVoteKind::SongOfDoubleTime:
            return "SDT_CANCEL";
        case MMOnline::TimeVoteKind::InvertedSongOfTime:
            return "IST_CANCEL";
        case MMOnline::TimeVoteKind::ScarecrowDance:
            return "KAKASI_CANCEL";
        default:
            return "SOT_CANCEL";
    }
}

const char* TimeVotePromptType(MMOnline::TimeVoteKind kind) {
    switch (kind) {
        case MMOnline::TimeVoteKind::SongOfDoubleTime:
            return "SDT_PROMPT";
        case MMOnline::TimeVoteKind::InvertedSongOfTime:
            return "IST_PROMPT";
        case MMOnline::TimeVoteKind::ScarecrowDance:
            return "KAKASI_PROMPT";
        default:
            return "SOT_PROMPT";
    }
}

// Accepts a bool or a number for a flag. A wrong type must not abort the
// server.
bool JsonFlag(const nlohmann::json& value, bool fallback) {
    if (value.is_boolean()) {
        return value.get<bool>();
    }
    if (value.is_number()) {
        return value.get<int>() != 0;
    }
    return fallback;
}

// Why a player cannot be asked about a song of time, from a packet of its game. Empty: they can.
std::string BusyReason(const nlohmann::json& payload) {
    auto it = payload.find("busy");
    return it != payload.end() && it->is_string() ? MMOnline::CleanText(it->get<std::string>(), 16) : std::string();
}

// A whole number field. A wrong type counts as the fallback.
int JsonInt(const nlohmann::json& object, const char* key, int fallback) {
    if (!object.is_object()) {
        return fallback;
    }

    auto it = object.find(key);
    if (it == object.end() || !it->is_number()) {
        return fallback;
    }

    return (int)it->get<double>();
}

// A position field as [x, y, z].
bool JsonVector(const nlohmann::json& object, const char* key, double& x, double& y, double& z) {
    if (!object.is_object()) {
        return false;
    }

    auto it = object.find(key);
    if (it == object.end() || !it->is_array() || it->size() < 3) {
        return false;
    }

    for (size_t i = 0; i < 3; i++) {
        if (!(*it)[i].is_number()) {
            return false;
        }
    }

    x = (*it)[0].get<double>();
    y = (*it)[1].get<double>();
    z = (*it)[2].get<double>();

    return true;
}

// 32 hex digits. Nobody can guess one from the others.
std::string RandomId() {
    std::random_device device;
    char text[33];
    snprintf(text, sizeof(text), "%08x%08x%08x%08x", device(), device(), device(), device());
    return text;
}

uint64_t SteadyMs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void StartNewCycle(MMOnline::RoomClock& clock) {
    clock.valid = true;
    clock.time = DAY1_MORNING_TIME;
    clock.day = 1;
    clock.timeSpeedOffset = 0;
    clock.paused = false;
    clock.lastTickMs = SteadyMs();
    clock.lastSendMs = 0;
    clock.unitRemainder = 0;
}

// Only the detached snapshot and its destination are used by the writer.
bool WriteStateFile(const std::string& path, const nlohmann::json& snapshot) {
    if (path.empty() || snapshot.empty()) {
        return true;
    }

    const std::string temp = path + ".tmp";
    try {
        std::ofstream file;
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.open(temp, std::ios::trunc);
        file << snapshot.dump(2) << "\n";
        file.close();
        std::filesystem::rename(temp, path);
        return true;
    } catch (const std::exception& e) {
        MMOnline::Log("MMOnlineServer: could not save %s: %s\n", path.c_str(), e.what());
        return false;
    }
}

} // namespace

namespace MMOnline {

Server::Server(int port, std::string statePath, bool oneRoom, std::string ownerKey, int voteSeconds, bool tls,
               bool profiles)
    : m_useTls(tls), m_profiles(profiles), m_port(port), m_statePath(std::move(statePath)), m_oneRoom(oneRoom),
      m_ownerKey(std::move(ownerKey)), m_voteMs((uint64_t)std::max(1, voteSeconds) * 1000) {
}

Server::~Server() {
    for (auto& [id, client] : m_clients) {
        if (client->Connected()) {
            soxCloseSocket(client->socket);
        }
    }
    if (m_listenSocket != INVALID_SOCKET) {
        soxCloseSocket(m_listenSocket);
    }
    soxCleanup();
}

int Server::Run() {
    soxInitialize();

    if (auto* key = std::getenv("MMO_STEAM_BRIDGE"))
        m_bridgeKey = key;
    if (auto* host = std::getenv("MMO_STEAM_HOST"))
        m_steamHost = host;
    const auto* cert = std::getenv("MMO_TLS_CERT");
    const auto* key = std::getenv("MMO_TLS_KEY");
    if (!m_bridgeKey.empty()) {
        // Only the Steam helper on this machine connects, over loopback.
        if (cert || key) {
            Log("MMOnlineServer: a certificate cannot be used with Steam\n");
            return 1;
        }
    } else if (!m_useTls) {
#ifndef MMO_OPENSSL
        // The passwords are hashed with it.
        m_profiles = false;
#endif
    } else if (cert || key) {
        m_tls = TlsStream::ServerContext(cert, key);
        if (!m_tls) {
            Log("MMOnlineServer: TLS unavailable or invalid certificate/key\n");
            return 1;
        }
    } else if (!LoadOwnCertificate()) {
        return 1;
    }
    if (!m_bridgeKey.empty() && (!m_oneRoom || m_bridgeKey.size() < 32 || m_steamHost.empty() || m_ownerKey.empty()))
        return 1;
    if (m_profiles && (m_statePath.empty() || !LoadProfiles())) {
        Log("MMOnlineServer: could not open the folder of the player saves next to the state file\n");
        return 1;
    }
    m_listenSocket = m_bridgeKey.empty() ? soxCreateTcpSocket() : socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (m_listenSocket == INVALID_SOCKET) {
        Log("MMOnlineServer: could not create listen socket\n");
        return 1;
    }

    soxUnblockSocket(m_listenSocket);

    if (!soxTcpListen(m_listenSocket, m_port, !m_bridgeKey.empty())) {
        Log("MMOnlineServer: could not listen on port %d\n", m_port);
        return 1;
    }

    Log("MMOnlineServer listening on port %d\n", m_port);
    Log("MMOnlineServer state file: %s\n", m_statePath.c_str());
    Log("MMOnlineServer: TLS %s, player saves %s\n", m_tls ? "on" : "off", m_profiles ? "on" : "off");
    if (!m_tls && HasLogins())
        Log("MMOnlineServer: without TLS the passwords of the players are not encrypted on the way\n");
    if (!m_fingerprint.empty()) {
        Log("MMOnlineServer: enter this in Host in the game (Network -> MM Online):\n");
        Log("  tls://localhost#%s\n", m_fingerprint.c_str());
        Log("  On other computers, put the name or IP address of this one in place of localhost.\n");
    }

    LoadState();
    m_lastSaveMs = SteadyMs();

    m_running = true;
    m_terminal.Start();

    while (m_running && !StopRequested()) {
        AcceptClients();
        PollClients();
        PollProfiles();
        ReapClients();
        ReadTerminal();
        UpdateTimeVotes();
        UpdateMenuPause();
        TickClocks();

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    m_terminal.Stop();

    // The last snapshot includes changes made while the writer was busy.
    if (m_writer.valid()) {
        m_writer.get();
    }
    if (!WriteStateFile(m_statePath, StateSnapshot())) {
        Log("MMOnlineServer: stopped, state save failed\n");
        return 1;
    }
    Log("MMOnlineServer: stopped, state saved\n");
    return 0;
}

void Server::AcceptClients() {
    for (int i = 0; i < 16; ++i) {
        SoxHandle socket = soxTcpAccept(m_listenSocket);
        if (socket == INVALID_SOCKET) {
            return;
        }

        // Winsock limits the number of entries, POSIX limits the descriptor value.
#ifdef _WIN32
        if (m_clients.size() >= FD_SETSIZE) {
#else
        if (socket >= FD_SETSIZE) {
#endif
            soxCloseSocket(socket);
            continue;
        }

        if (!soxUnblockSocket(socket)) {
            soxCloseSocket(socket);
            continue;
        }
        soxDisableNagle(socket);
        soxEnableKeepAlive(socket);

        auto client = std::make_unique<Client>();
        client->socket = socket;
        if (m_tls) {
            client->tls = std::make_unique<TlsStream>();
            if (!client->tls->Start(socket, m_tls)) {
                soxCloseSocket(socket);
                continue;
            }
            client->negotiating = true;
        }
        client->connectedAt = time(nullptr);
        client->lastReceivedAt = client->connectedAt;
        client->lastReceivedMs = SteadyMs();

        // Buffer the client until the handshake assigns an id. The high
        // range cannot collide with the ids handed out after a handshake.
        do {
            client->id = m_nextPendingId++;
            if (m_nextPendingId == 0) {
                m_nextPendingId = FIRST_PENDING_ID;
            }
        } while (m_clients.contains(client->id));

        Log("MMOnlineServer: connection from client, waiting for handshake\n");

        m_clients[client->id] = std::move(client);
    }
}

void Server::PollClients() {
    fd_set readSet;
    fd_set writeSet;
    FD_ZERO(&readSet);
    FD_ZERO(&writeSet);

    SoxHandle maxSocket = m_listenSocket;
    bool buffered = false;

    for (auto& [id, client] : m_clients) {
        if (!client->Connected()) {
            continue;
        }
        if (client->tls && client->tls->Pending())
            client->framesPending = true;
        buffered |= client->framesPending;
        FD_SET(client->socket, &readSet);
        if (!client->sendBuffer.empty() || (client->tls && client->tls->WantsWrite())) {
            FD_SET(client->socket, &writeSet);
        }
        if (client->socket > maxSocket) {
            maxSocket = client->socket;
        }
    }

    struct timeval timeout;
    timeout.tv_sec = 0;
    timeout.tv_usec = buffered ? 0 : POLL_TIMEOUT_US;

    int ready = select((int)maxSocket + 1, &readSet, &writeSet, nullptr, &timeout);
    if (ready < 0 || (ready == 0 && !buffered)) {
        return;
    }

    // A handshake can replace a disconnected client while this batch is being
    // processed. Only service the connection that was actually polled.
    std::vector<std::pair<uint32_t, SoxHandle>> toRead;
    for (auto& [id, client] : m_clients) {
        if (!client->Connected()) {
            continue;
        }
        if (client->negotiating) {
            if (!FD_ISSET(client->socket, &readSet) && !FD_ISSET(client->socket, &writeSet))
                continue;
            if (RefusePlaintext(*client))
                continue;
            int result = client->tls->Handshake();
            if (!result)
                Disconnect(*client, "TLS handshake failed");
            if (result <= 0)
                continue;
            client->negotiating = false;
            client->framesPending = true;
        }
        if (client->framesPending || FD_ISSET(client->socket, &readSet)) {
            toRead.emplace_back(id, client->socket);
        }
        if (FD_ISSET(client->socket, &writeSet)) {
            FlushClient(*client);
        }
    }
    for (auto [id, socket] : toRead) {
        auto it = m_clients.find(id);
        if (it != m_clients.end() && it->second->socket == socket && !it->second->outputFull) {
            ReadClient(*it->second);
        }
    }
}

// A game without tls:// in its address. Its first bytes are the length of a frame, not
// a TLS handshake record. Tell it what is wrong, and take nothing from it.
bool Server::RefusePlaintext(Client& client) {
    char head[2];
    if (client.checkedTls || recv(client.socket, head, sizeof(head), MSG_PEEK) != sizeof(head))
        return false;
    client.checkedTls = true;
    if (head[0] == 0x16 && head[1] == 0x03)
        return false;
    client.tls.reset();
    client.negotiating = false;
    Send(client, { { "type", "SERVER_MESSAGE" },
                   { "message", "It needs TLS. In Host, enter the tls:// address that the server shows" } });
    client.closeAtMs = SteadyMs() + REFUSED_CLOSE_MS;
    Log("MMOnlineServer: refused a client: it connected without TLS\n");
    return true;
}

void Server::ReadClient(Client& client) {
    client.framesPending = false;
    int reads = 0;
    int frames = 0;
    while (frames < MAX_FRAMES_PER_POLL) {
        std::string text;
        std::string error;
        FrameCodec::Result result = client.codec.TakeFrame(client.recvBuffer, text, error);
        if (result == FrameCodec::Result::Incomplete) {
            if (++reads > MAX_READS_PER_POLL) {
                return;
            }
            char chunk[RECV_CHUNK];
            int got = client.tls ? client.tls->Read(chunk, sizeof(chunk)) : soxTcpRead(client.socket, chunk, sizeof(chunk));
            if (got > 0) {
                client.recvBuffer.append(chunk, (size_t)got);
                client.lastReceivedAt = time(nullptr);
                client.lastReceivedMs = SteadyMs();
                if (client.away && client.backAtMs == 0) {
                    client.backAtMs = client.lastReceivedMs + BACK_DELAY_MS;
                }
                continue;
            }
            if (got == 0) {
                Disconnect(client, "peer closed");
                return;
            }
            int err = soxLastError();
            if (!RetrySocketOperation(err)) {
                Disconnect(client, "read error " + std::to_string(err));
            }
            return;
        }
        ++frames;
        if (result == FrameCodec::Result::Error) {
            Disconnect(client, error);
            return;
        }

        nlohmann::json payload;
        try {
            payload = nlohmann::json::parse(text);
        } catch (const std::exception&) {
            continue;
        }

        // A malformed packet must not stop the server.
        try {
            HandlePacket(client, payload);
        } catch (const std::exception& e) { Log("MMOnlineServer: bad packet: %s\n", e.what()); }

        if (!client.Connected() || client.outputFull) {
            return;
        }
    }
    // A complete frame may still be in memory even if no more TCP bytes arrive.
    client.framesPending = !client.recvBuffer.empty();
}

void Server::HandlePacket(Client& client, nlohmann::json& payload) {
    if (client.closeAtMs != 0 || !payload.contains("type")) {
        return;
    }

    std::string type = payload["type"].get<std::string>();

    // Only the local Steam bridge may attest the identity on a fresh stream.
    if (type == "STEAM_IDENTITY") {
        auto peer = payload.value("id", std::string());
        if (client.handshaken || !client.steamId.empty() || m_bridgeKey.empty() ||
            payload.value("key", std::string()) != m_bridgeKey || peer.empty() || peer.size() > 20 ||
            peer.find_first_not_of("0123456789") != std::string::npos || peer == m_steamHost || peer == "0") {
            Disconnect(client, "invalid Steam identity");
            return;
        }
        client.steamId = peer;
        return;
    }
    if (type == "PROFILE_AUTH" || type == "PROFILE_SAVE" || type == "PROFILE" || type == "PROFILE_SAVED") {
        if (m_profiles && client.handshaken)
            HandleProfile(client, type, payload);
        return;
    }
    if (type == "HANDSHAKE") {
        if (client.handshaken) {
            return;
        }

        std::string version = payload.contains("state") ? payload["state"].value("version", std::string(""))
                                                       : std::string("");

        if (version != ALLOWED_VERSION) {
            Send(client, nlohmann::json{ { "type", "SERVER_MESSAGE" },
                                         { "message", "Version " + std::string(ALLOWED_VERSION) + " is required" } });
            client.closeAtMs = SteadyMs() + REFUSED_CLOSE_MS;
            Log("MMOnlineServer: refused a client: it has version '%s', %s is required\n",
                CleanText(version, 32).c_str(), ALLOWED_VERSION);
            return;
        }

        // Read the fields that can throw before changing ownership of the connection.
        uint32_t requested = payload.value("clientId", 0u);
        bool roomChosen = payload.value("roomChosen", false);
        client.room = payload.value("room", std::string("default"));
        // The terminal shows it. A name without such characters stays as it is.
        client.room = CleanText(client.room, client.room.size());
        client.state = payload.at("state");
        std::string name = NameOf(client);
        std::string session = payload.value("session", std::string());
        const bool claimsRoom = m_oneRoom && payload.value("roomOwner", false);

        if (!m_bridgeKey.empty()) {
            if (client.steamId.empty() && claimsRoom && IsRoomOwner(client, payload))
                client.steamId = m_steamHost;
            if (client.steamId.empty() || (claimsRoom && client.steamId != m_steamHost)) {
                Disconnect(client, "Steam relay required");
                return;
            }
        }
        client.profileName = name;
        // The high range belongs to pending connections, including this one.
        uint32_t newId = 0;
        if (requested && requested < FIRST_PENDING_ID) {
            auto existing = m_clients.find(requested);
            if (existing == m_clients.end() || !existing->second->Connected()) {
                newId = requested;
            } else if (!session.empty() && existing->second->handshaken && existing->second->session == session && existing->second->steamId == client.steamId) {
                // The same player is back before the server noticed that the old
                // connection is dead. Without this it would stay as a ghost.
                Disconnect(*existing->second, "the player connected again");
                newId = requested;
                client.session = session;
            }
        }
        if (client.session.empty() && m_admins.contains(session)) {
            // An admin whose old connection is gone already.
            client.session = session;
        }
        if (!newId) {
            do {
                newId = m_nextClientId++;
                if (m_nextClientId == FIRST_PENDING_ID) {
                    m_nextClientId = 1;
                }
            } while (m_clients.contains(newId));
        }

        // --one-room: the room owner (the game of the host) picks the room, and the
        // others play in it, whatever room they have set. A player who picks another
        // room in the game (roomChosen) gets that room.
        // The owner check comes after the old connection of the same player is gone.
        bool roomOwner = claimsRoom && IsRoomOwner(client, payload);
        client.ownsRoom = roomOwner;
        if (claimsRoom && !roomOwner) {
            Log("MMOnlineServer: %s is not the room owner, its claim is ignored\n", name.c_str());
        }
        bool movedEveryone = false;
        if (m_oneRoom) {
            if (roomOwner) {
                movedEveryone = !m_ownerRoom.empty() && m_ownerRoom != client.room;
                for (auto& [key, admin] : m_admins) {
                    // They go along with the host.
                    if (movedEveryone && admin.room == m_ownerRoom) {
                        admin.room = client.room;
                    }
                }
                m_ownerRoom = client.room;
            } else if (!roomChosen) {
                client.followsOwner = true;
                if (!m_ownerRoom.empty()) {
                    client.room = m_ownerRoom;
                }
            }
        }

        auto node = m_clients.extract(client.id);
        m_clients.erase(newId); // only a disconnected client can still own this id
        node.key() = newId;
        m_clients.insert(std::move(node));
        client.id = newId;
        client.handshaken = true;
        if (client.session.empty()) {
            client.session = RandomId();
        }
        const char* role = "";
        if (m_oneRoom) {
            role = roomOwner ? " (the room owner)"
                             : client.followsOwner ? " (the room of the owner)" : " (picked by the player)";
        }
        Log("MMOnlineServer: client %u joined room '%s' as %s%s\n", client.id, client.room.c_str(), name.c_str(), role);

        // A client that follows the owner but is in another room (it joined before the
        // owner, or the owner changed the room) is dropped. Its game connects again by
        // itself and comes into the room of the owner.
        if (m_oneRoom && roomOwner) {
            for (auto& [id, other] : m_clients) {
                if (id != newId && other->handshaken && other->Connected() && other->followsOwner &&
                    other->room != m_ownerRoom) {
                    Disconnect(*other, movedEveryone ? "the host changed the room" : "not in the room of the host");
                }
            }
        }

        SendRoomInfo(client);
        if (m_profiles) {
            auto resume = m_resume.find(session);
            const bool active = resume != m_resume.end() && resume->second.expires > SteadyMs() &&
                                resume->second.room == client.room;
            if (!client.steamId.empty()) {
                const auto account = "steam:" + client.steamId;
                const bool back = active && resume->second.account == account;
                if (back)
                    m_resume.erase(resume);
                OpenProfile(client, account, back);
            } else if (active && resume->second.name == client.profileName) {
                auto account = resume->second.account;
                m_resume.erase(resume);
                OpenProfile(client, account, true);
            } else {
                SendNotice(client, "Use /login or /register for your private player save.");
            }
        }
        BroadcastState(client.room);
        // Give the new client the clock at once, so it does not run on its own
        // clock until the next NPC update.
        SendWorldTime(client);
        return;
    }

    if (!client.handshaken) {
        Disconnect(client, "packet before handshake");
        return;
    }

    if (type == "UPDATE_CLIENT_STATE") {
        int oldScene = JsonInt(client.state, "sceneNum", -1);
        if (payload.contains("state") && payload["state"].is_object()) {
            client.state = payload["state"];
        }
        if (JsonInt(client.state, "sceneNum", -1) != oldScene) {
            ForgetEmptyScene(client.room, oldScene);
        }

        BroadcastClientState(client);
        BroadcastLobby(client.room);
        return;
    }

    if (type == "PLAYER_UPDATE") {
        // Cache the slow fields so new joiners start in the right scene.
        int oldScene = JsonInt(client.state, "sceneNum", -1);
        client.state["sceneNum"] = payload.value("sceneNum", -1);
        if (JsonInt(client.state, "sceneNum", -1) != oldScene) {
            ForgetEmptyScene(client.room, oldScene);
        }
        client.state["roomNum"] = payload.value("roomNum", -1);
        client.state["entranceIndex"] = payload.value("entranceIndex", 0);
        client.state["form"] = payload.value("form", 0);
        // The position of the player. Enemy spawns go to the clients near it.
        if (payload.contains("pos")) {
            client.state["pos"] = payload["pos"];
        }

        // One update for everybody who can see the player.
        if (!payload.contains("targetClientId")) {
            payload["clientId"] = client.id;
            const int scene = JsonInt(payload, "sceneNum", -1);
            std::string text;
            for (auto& [id, viewer] : m_clients) {
                if (id == client.id || !viewer->Connected() || !viewer->handshaken || viewer->away ||
                    viewer->room != client.room || JsonInt(viewer->state, "sceneNum", -1) != scene ||
                    !viewer->state.contains("isSaveLoaded") || !JsonFlag(viewer->state["isSaveLoaded"], false)) {
                    continue;
                }
                if (text.empty()) {
                    text = payload.dump();
                }
                QueueFrame(*viewer, text);
            }
            return;
        }

        // An older game sends one for each player.
        uint32_t targetId = payload.value("targetClientId", 0u);
        auto it = m_clients.find(targetId);
        if (it == m_clients.end() || !it->second->Connected() || !it->second->handshaken ||
            it->second->room != client.room || targetId == client.id) {
            return;
        }

        payload["clientId"] = client.id;
        Send(*it->second, payload);
        return;
    }

    if (type == "ENEMY_HIT" || type == "ENEMY_DEATH") {
        // A viewer may have crossed a door since its last location report.
        // Let the game check its current location for these one-time events.
        payload["clientId"] = client.id;
        BroadcastToRoom(client.room, payload, client.id);
        return;
    }

    if (type == "NPC_UPDATE" || type == "ENEMY_UPDATE") {
        // NPCs and carried actors sync across doors within a scene.
        // Other enemies only exist in the current in-game room.
        const bool sceneWide = type == "NPC_UPDATE" || payload.value("carried", false);
        const int scene = JsonInt(payload, "sceneNum", -1);
        const int room = JsonInt(payload, "roomNum", -1);
        if (scene < 0) {
            return;
        }
        payload["clientId"] = client.id;
        std::string text;
        for (auto& [id, viewer] : m_clients) {
            if (id == client.id || !viewer->Connected() || !viewer->handshaken || viewer->room != client.room ||
                JsonInt(viewer->state, "sceneNum", -1) != scene ||
                (!sceneWide && JsonInt(viewer->state, "roomNum", -1) != room)) {
                continue;
            }
            if (text.empty()) {
                text = payload.dump();
            }
            QueueFrame(*viewer, text);
        }
        return;
    }

    if (type == "CHAT") {
        HandleChat(client, payload);
        return;
    }

    if (type == "TIME_STATE") {
        // Pause state and the day of the room clock. The clock itself is
        // advanced on the server.
        client.paused = payload.contains("paused") ? JsonFlag(payload["paused"], true) : true;
        // An older game does not say it, but its world does stop.
        client.inMenu = payload.contains("menu") ? JsonFlag(payload["menu"], false) : client.paused;
        client.busy = BusyReason(payload);
        if (payload.contains("isSaveLoaded")) {
            const bool wasPlaying = IsPlaying(client);
            client.state["isSaveLoaded"] = JsonFlag(payload["isSaveLoaded"], false);
            if (IsPlaying(client) != wasPlaying) {
                BroadcastLobby(client.room);
            }
        }

        bool loaded = client.state.contains("isSaveLoaded") ? JsonFlag(client.state["isSaveLoaded"], false) : false;
        RoomClock& clock = m_roomClocks[client.room];

        int sceneNum = JsonInt(payload, "sceneNum", -1);
        int time = JsonInt(payload, "time", -1);
        int day = JsonInt(payload, "day", -1);
        client.gameDay = loaded ? day : -1;
        client.gameTime = time & 0xFFFF;

        // The clock starts only when a client first reaches South Clock
        // Town. Until then every client keeps its own clock, so the intro
        // does not use up the first day. A new save comes out of the clock
        // tower on day 0 at 5:59, one minute before the first dawn: the
        // clock waits for a real day, and is not given up on before it.
        // The server is the only source of the time: the client only says
        // when to start. The room starts at the dawn of the first day, and
        // the clients follow it.
        if (loaded && sceneNum == SCENE_SOUTH_CLOCK_TOWN && !clock.valid && time >= 0 && day >= 1 && day <= LAST_DAY) {
            StartNewCycle(clock);
            clock.visited = true;
            clock.sourceId = 0;
            Log("MMOnlineServer: room '%s' clock started at 0x%04X day %u, client %u reached Clock Town\n",
                client.room.c_str(), clock.time, (unsigned)clock.day, client.id);
            BroadcastWorldTime(client.room);
            m_saveRequested = true;
        }

        if (!clock.valid) {
            return;
        }

        // The moon has fallen and this client is in the new cycle. A client
        // that still has to see the moon fall reports day 3 or later.
        if (clock.day > LAST_DAY && loaded && (day == 1 || day == 2)) {
            StartNewCycle(clock);
            StartNewWorldCycle(client.room, true);
            Log("MMOnlineServer: room '%s' new cycle after the moon crash, client %u\n", client.room.c_str(),
                client.id);
            BroadcastWorldTime(client.room);
            m_saveRequested = true;
            return;
        }

        // The server owns the day. A client that reports a different day is
        // desynced, so send it the server clock to fix it.
        if (day > 0 && day != (int)clock.day) {
            SendWorldTime(client);
        }
        return;
    }

    if (type == "SOT_REQUEST" || type == "SDT_REQUEST" || type == "IST_REQUEST") {
        TimeVoteKind kind = TimeVoteKind::SongOfTime;
        if (type == "SDT_REQUEST") {
            kind = TimeVoteKind::SongOfDoubleTime;
        } else if (type == "IST_REQUEST") {
            kind = TimeVoteKind::InvertedSongOfTime;
        }
        StartTimeVote(client.room, client.id, kind);
        return;
    }

    // Pierre's dance: the client that talks to him says where he stands. The other
    // clients answer by themselves, by the distance of their player.
    if (type == "KAKASI_REQUEST") {
        nlohmann::json extra = nlohmann::json::object();
        for (const char* key : { "sceneNum", "pos" }) {
            if (payload.contains(key)) {
                extra[key] = payload[key];
            }
        }
        StartTimeVote(client.room, client.id, TimeVoteKind::ScarecrowDance, extra);
        return;
    }

    // The third night: Pierre digs away and the time stays. The players near him
    // see it.
    if (type == "KAKASI_DIG") {
        nlohmann::json out = payload;
        out["clientId"] = client.id;
        BroadcastToRoom(client.room, out, client.id);
        return;
    }

    if (type == "SOT_VOTE" || type == "SDT_VOTE" || type == "IST_VOTE" || type == "KAKASI_VOTE") {
        bool agree = payload.contains("agree") ? JsonFlag(payload["agree"], false) : false;
        TimeVoteKind kind = TimeVoteKind::SongOfTime;
        if (type == "SDT_VOTE") {
            kind = TimeVoteKind::SongOfDoubleTime;
        } else if (type == "IST_VOTE") {
            kind = TimeVoteKind::InvertedSongOfTime;
        } else if (type == "KAKASI_VOTE") {
            kind = TimeVoteKind::ScarecrowDance;
        }
        HandleTimeVote(client.room, client.id, kind, agree, BusyReason(payload));
        return;
    }

    if (type == "ENEMY_SPAWN") {
        // The server owns the spawn. It keeps the spawn point and gives it to
        // the clients that are in the same scene and near the spawn.
        nlohmann::json out = payload;
        out["clientId"] = client.id;

        int sceneNum = JsonInt(payload, "sceneNum", -1);
        double spawnX = 0.0;
        double spawnY = 0.0;
        double spawnZ = 0.0;
        bool haveSpawnPos = JsonVector(payload, "pos", spawnX, spawnY, spawnZ) ||
                            JsonVector(payload, "home", spawnX, spawnY, spawnZ);

        for (auto& [viewerId, viewer] : m_clients) {
            if (viewer->id == client.id || !viewer->Connected() || !viewer->handshaken) {
                continue;
            }
            if (viewer->room != client.room) {
                continue;
            }
            if (JsonInt(viewer->state, "sceneNum", -1) != sceneNum) {
                continue;
            }
            if (JsonInt(viewer->state, "roomNum", -1) != JsonInt(payload, "roomNum", -2)) {
                continue;
            }

            if (haveSpawnPos) {
                double x = 0.0;
                double y = 0.0;
                double z = 0.0;
                if (!JsonVector(viewer->state, "pos", x, y, z)) {
                    continue;
                }

                double dx = x - spawnX;
                double dy = y - spawnY;
                double dz = z - spawnZ;
                if ((dx * dx) + (dy * dy) + (dz * dz) > ENEMY_SPAWN_RADIUS * ENEMY_SPAWN_RADIUS) {
                    continue;
                }
            }

            Send(*viewer, out);
        }
        return;
    }

    if (type == "HEARTBEAT") {
        if (!payload.contains("sentMs") || !payload["sentMs"].is_number_integer())
            return;
        nlohmann::json reply = { { "type", "HEARTBEAT" }, { "sentMs", payload["sentMs"] } };
        // An older game does not send it, and gets no pings.
        if (payload.contains("pingMs") && payload["pingMs"].is_number_integer()) {
            client.pingMs = (int)std::clamp<int64_t>(payload["pingMs"].get<int64_t>(), -1, 60000);
            reply["pings"] = nlohmann::json::object();
            reply["admins"] = nlohmann::json::array();
            for (const Client* player : PlayersIn(client.room)) {
                if (player->pingMs >= 0)
                    reply["pings"][std::to_string(player->id)] = player->pingMs;
                if (IsHost(*player) || IsAdmin(*player))
                    reply["admins"].push_back(player->id);
            }
        }
        Send(client, reply);
        return;
    }

    if (HandleLobbyPacket(client, type, payload) || HandleWorldPacket(client, type, payload)) {
        return;
    }

    Send(client, nlohmann::json{ { "type", "SERVER_MESSAGE" }, { "message", "Unknown packet type " + type } });
}

void Server::Send(Client& client, const nlohmann::json& payload) {
    // Keep private tokens and profile data out of the shared deflate dictionary.
    if (payload["type"] == "ROOM_INFO" || payload["type"] == "PROFILE" || payload["type"] == "PROFILE_SAVED") {
        if (client.Connected() && !client.outputFull) {
            client.codec.AppendFrame(client.sendBuffer, payload.dump(), false);
            client.outputFull = client.sendBuffer.size() - client.sendOffset > MAX_QUEUED_BYTES;
        }
        return;
    }
    QueueFrame(client, payload.dump());
}

void Server::QueueFrame(Client& client, const std::string& text) {
    if (!client.Connected() || client.outputFull) {
        return;
    }

    // Deflate frames depend on earlier frames. Dropping bytes in the middle
    // would corrupt the stream. Reap the slow client outside the broadcast.
    client.codec.AppendFrame(client.sendBuffer, text, client.handshaken);
    if (client.sendBuffer.size() - client.sendOffset > MAX_QUEUED_BYTES) {
        client.outputFull = true;
    }
}

void Server::FlushClient(Client& client) {
    if (!client.Connected() || client.outputFull || client.sendBuffer.empty()) {
        return;
    }

    size_t size = std::min(MAX_WRITE_PER_POLL, client.sendBuffer.size() - client.sendOffset);
    int wrote = client.tls ? client.tls->Write(client.sendBuffer.data() + client.sendOffset, size) : soxTcpWrite(client.socket, client.sendBuffer.data() + client.sendOffset, size);
    if (wrote > 0) {
        client.sendOffset += (size_t)wrote;
        if (client.sendOffset == client.sendBuffer.size() || client.sendOffset >= MAX_WRITE_PER_POLL) {
            client.sendBuffer.erase(0, client.sendOffset);
            client.sendOffset = 0;
        }
        return;
    }

    int err = soxLastError();
    if (wrote == 0 || !RetrySocketOperation(err)) {
        Disconnect(client, "write error " + std::to_string(err));
    }
}

bool Server::IsRoomOwner(const Client& client, const nlohmann::json& handshake) const {
    if (!m_ownerKey.empty()) {
        return handshake.value("roomKey", std::string()) == m_ownerKey;
    }
    // Started by hand without a key: nobody can take the room from an owner who is here.
    return std::none_of(m_clients.begin(), m_clients.end(), [&](const auto& entry) {
        return entry.second.get() != &client && entry.second->Connected() && entry.second->ownsRoom;
    });
}

void Server::BroadcastState(const std::string& room) {
    std::vector<Client*> viewers;

    for (auto& [id, client] : m_clients) {
        if (client->Connected() && client->handshaken && client->room == room) {
            viewers.push_back(client.get());
        }
    }

    for (Client* viewer : viewers) {
        nlohmann::json array = nlohmann::json::array();

        for (Client* other : viewers) {
            nlohmann::json entry = other->state;
            entry["clientId"] = other->id;
            entry["self"] = (other->id == viewer->id);
            entry["room"] = other->room;
            entry["online"] = !other->away;
            array.push_back(entry);
        }

        nlohmann::json out;
        out["type"] = "ALL_CLIENT_STATE";
        out["state"] = array;
        Send(*viewer, out);
    }
    BroadcastLobby(room);
}

void Server::BroadcastClientState(const Client& client) {
    nlohmann::json out;
    out["type"] = "UPDATE_CLIENT_STATE";
    out["clientId"] = client.id;
    out["state"] = client.state;
    out["state"]["online"] = !client.away;
    // Send it to the sender too, so its own entry is not stale.
    BroadcastToRoom(client.room, out, 0);
}

void Server::SetAway(Client& client, bool away) {
    client.away = away;
    client.backAtMs = 0;
    Log("MMOnlineServer: client %u is %s\n", client.id, away ? "silent" : "back");
    BroadcastClientState(client);
    BroadcastLobby(client.room);
}

void Server::BroadcastToRoom(const std::string& room, const nlohmann::json& payload, uint32_t exceptId) {
    const std::string text = payload.dump();
    for (auto& [id, client] : m_clients) {
        if (id == exceptId || !client->Connected() || !client->handshaken || client->room != room) {
            continue;
        }
        QueueFrame(*client, text);
    }
}

uint32_t Server::LowestClientIdInRoom(const std::string& room) const {
    uint32_t lowest = 0;

    for (auto& [id, client] : m_clients) {
        if (!client->Connected() || !client->handshaken || client->room != room) {
            continue;
        }
        if (lowest == 0 || id < lowest) {
            lowest = id;
        }
    }

    return lowest;
}

void Server::UpdateMenuPause() {
    std::unordered_map<std::string, bool> rooms;
    for (auto& [id, client] : m_clients) {
        if (!client->Connected() || !client->handshaken) {
            continue;
        }
        const bool isPlaying = IsPlaying(*client);
        auto [room, isNew] = rooms.try_emplace(client->room, true);
        room->second = room->second && (!isPlaying || client->inMenu);
    }
    for (auto& [id, client] : m_clients) {
        if (!client->Connected() || !client->handshaken) {
            continue;
        }
        const bool isPaused = rooms[client->room];
        if (client->toldMenuPause != isPaused) {
            client->toldMenuPause = isPaused;
            Send(*client, { { "type", "ROOM_PAUSED" }, { "paused", isPaused } });
        }
    }
}

void Server::TickClocks() {
    uint64_t now = SteadyMs();

    for (auto& [room, clock] : m_roomClocks) {
        if (!clock.valid) {
            continue;
        }

        if (clock.lastTickMs == 0) {
            clock.lastTickMs = now;
            continue;
        }

        uint64_t elapsed = now - clock.lastTickMs;
        clock.lastTickMs = now;

        // The third day is over. The clock waits until the first client is
        // back from the moon crash cutscene.
        if (clock.day > LAST_DAY) {
            if (now - clock.lastSendMs >= 250) {
                clock.lastSendMs = now;
                BroadcastWorldTime(room);
            }
            continue;
        }

        if (RoomAllPaused(room)) {
            if (!clock.paused) {
                clock.paused = true;
                // Send the frozen value once, so every client stops together.
                BroadcastWorldTime(room);
            }
            continue;
        }

        clock.paused = false;
        uint64_t unitsPerSecond =
            (uint64_t)((NORMAL_TIME_SPEED + clock.timeSpeedOffset) * FRAMES_PER_SECOND);
        clock.unitRemainder += elapsed * unitsPerSecond;
        uint32_t advance = (uint32_t)(clock.unitRemainder / 1000);
        clock.unitRemainder %= 1000;
        uint16_t oldTime = clock.time;
        clock.time = (uint16_t)(clock.time + advance);

        // The day changes at dawn (6:00). The server owns the day, so it
        // advances here instead of taking it from a client.
        bool crossedDawn = false;
        if (oldTime < DAY1_MORNING_TIME && clock.time >= DAY1_MORNING_TIME) {
            crossedDawn = true;
        } else if (oldTime > clock.time && clock.time >= DAY1_MORNING_TIME) {
            crossedDawn = true;
        }
        if (crossedDawn && clock.day <= LAST_DAY) {
            clock.day++;
            StartNewWorldDay(room);
        }

        if (now - clock.lastSendMs >= 250) {
            clock.lastSendMs = now;
            BroadcastWorldTime(room);
        }
    }

    ScheduleSave(now);
}

void Server::ScheduleSave(uint64_t now) {
    // Keep one writer. Coalesce bursts of item changes into the next snapshot.
    if (m_statePath.empty() || now - m_lastSaveMs < (m_saveRequested ? 50u : 2000u)) {
        return;
    }
    if (m_writer.valid()) {
        if (m_writer.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
            return;
        }
        m_writer.get();
    }
    m_lastSaveMs = now;
    m_saveRequested = false;
    try {
        m_writer = std::async(std::launch::async, WriteStateFile, m_statePath, StateSnapshot());
    } catch (const std::system_error& e) { Log("MMOnlineServer: could not start save writer: %s\n", e.what()); }
}

void Server::LoadState() {
    if (m_statePath.empty()) {
        return;
    }

    std::ifstream file(m_statePath);
    if (!file) {
        // Create the file with default values when it is missing. This keeps
        // the clients from getting a black screen on a fresh server.
        nlohmann::json rooms = nlohmann::json::object();
        nlohmann::json entry = nlohmann::json::object();
        entry["visited"] = false;
        entry["time"] = 0x4000;
        entry["day"] = 1;
        entry["timeSpeedOffset"] = 0;
        rooms["default"] = entry;
        nlohmann::json out{ { "version", 1 }, { "rooms", rooms } };

        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(m_statePath).parent_path(), ec);

        if (!WriteStateFile(m_statePath, out)) {
            return;
        }
        file.open(m_statePath);
        if (!file) {
            return;
        }
    }

    nlohmann::json in;
    try {
        file >> in;
    } catch (const std::exception& e) {
        Log("MMOnlineServer: bad state file %s: %s\n", m_statePath.c_str(), e.what());
        return;
    }

    if (!in.is_object() || !in.contains("rooms") || !in["rooms"].is_object()) {
        return;
    }

    uint64_t now = SteadyMs();

    for (auto& [room, entry] : in["rooms"].items()) {
        if (!entry.is_object()) {
            continue;
        }

        if (entry.contains("world") && entry["world"].is_object()) {
            RoomWorld& world = m_worlds[room];
            world.cycle = JsonInt(entry["world"], "cycle", 1);
            for (auto [key, target] : { std::pair{ "scenes", &world.scenes }, std::pair{ "items", &world.items },
                                        std::pair{ "saved", &world.saved }, std::pair{ "trades", &world.trades },
                                        std::pair{ "codes", &world.codes } }) {
                if (entry["world"].contains(key) && entry["world"][key].is_object()) {
                    *target = entry["world"][key];
                }
            }
            world.saveId = entry["world"].value("saveId", std::string());
            world.labEggs = JsonInt(entry["world"], "labEggs", -1);
            if (entry["world"].contains("koumeSavers") && entry["world"]["koumeSavers"].is_array()) {
                for (const auto& saver : entry["world"]["koumeSavers"]) {
                    if (saver.is_object()) {
                        world.koumeSavers.push_back(saver);
                    }
                }
            }
            world.keepFrom = JsonInt(entry["world"], "keepFrom", world.cycle);
            if (entry["world"].contains("received") && entry["world"]["received"].is_array()) {
                for (const auto& last : entry["world"]["received"]) {
                    if (last.is_array() && last.size() == 2 && last[0].is_string() && last[1].is_number_unsigned()) {
                        world.received.emplace_back(last[0].get<std::string>(), last[1].get<uint64_t>());
                    }
                }
            }
        }

        RoomClock& clock = m_roomClocks[room];
        if (entry.contains("visited") && entry["visited"].is_boolean()) {
            clock.visited = entry["visited"].get<bool>();
        }
        if (!entry.contains("time") || !entry.contains("day") ||
            !entry["time"].is_number() || !entry["day"].is_number()) {
            // The clock has not started yet. Keep firstEntry as loaded.
            continue;
        }

        clock.valid = true;
        clock.time = (uint16_t)entry["time"].get<int>();
        clock.day = (uint8_t)entry["day"].get<int>();
        if (entry.contains("timeSpeedOffset") && entry["timeSpeedOffset"].is_number()) {
            clock.timeSpeedOffset = (int8_t)entry["timeSpeedOffset"].get<int>();
        }
        if (clock.day > LAST_DAY) {
            // The server stopped during the moon crash.
            StartNewCycle(clock);
            StartNewWorldCycle(room, true);
        }
        clock.paused = true;
        clock.lastTickMs = now;
        clock.lastSendMs = 0;
        clock.unitRemainder = 0;

        Log("MMOnlineServer: room '%s' clock restored at 0x%04X day %u\n", room.c_str(), clock.time,
            (unsigned)clock.day);
    }
}

nlohmann::json Server::StateSnapshot() const {
    nlohmann::json rooms = nlohmann::json::object();

    for (auto& [room, clock] : m_roomClocks) {
        nlohmann::json entry = nlohmann::json::object();
        entry["visited"] = clock.visited;
        if (clock.valid) {
            entry["time"] = clock.time;
            entry["day"] = clock.day;
            entry["timeSpeedOffset"] = clock.timeSpeedOffset;
        }
        // Save the entry when the clock has started or the town was visited.
        if (clock.valid || clock.visited) {
            rooms[room] = entry;
        }
    }

    for (auto& [room, world] : m_worlds) {
        if (!world.scenes.empty() || !world.items.empty() || !world.saved.empty() || !world.trades.empty() ||
            !world.codes.empty() || !world.saveId.empty() || world.cycle > 1 || world.labEggs >= 0 ||
            !world.koumeSavers.empty()) {
            rooms[room]["world"] = { { "scenes", world.scenes },    { "items", world.items },
                                     { "saved", world.saved },      { "trades", world.trades },
                                     { "codes", world.codes },      { "cycle", world.cycle },
                                     { "saveId", world.saveId },    { "labEggs", world.labEggs },
                                     { "keepFrom", world.keepFrom } };
            if (!world.koumeSavers.empty()) {
                rooms[room]["world"]["koumeSavers"] = world.koumeSavers;
            }
            // Next to the world that it belongs to: after a restart both are as old.
            nlohmann::json received = nlohmann::json::array();
            for (const auto& [sender, seq] : world.received) {
                received.push_back(nlohmann::json::array({ sender, seq }));
            }
            rooms[room]["world"]["received"] = std::move(received);
        }
    }

    if (rooms.empty()) {
        return {};
    }

    nlohmann::json out = { { "version", 1 } };
    out["rooms"] = std::move(rooms);
    return out;
}

void Server::StartTimeVote(const std::string& room, uint32_t requesterId, TimeVoteKind kind,
                           const nlohmann::json& extra) {
    // A song of time in the middle of a ride, a game or a cutscene breaks it. Then nobody is asked, and
    // only the player of the song hears why. An open vote of somebody else goes on.
    if (kind != TimeVoteKind::ScarecrowDance) {
        nlohmann::json busy = BusyPlayers(room, requesterId);
        auto requester = m_clients.find(requesterId);
        if (!busy.empty() && requester != m_clients.end()) {
            Log("MMOnlineServer: room '%s' no vote, %zu busy\n", room.c_str(), busy.size());
            Send(*requester->second, nlohmann::json{ { "type", TimeVoteCancelType(kind) },
                                                     { "reason", "busy" },
                                                     { "requesterId", requesterId },
                                                     { "busy", busy } });
            return;
        }
    }

    // Two players can ask Pierre almost at once. Both want the same dance, so the second one joins it: a
    // vote of its own would cancel the first, and the clock could move twice.
    if (kind == TimeVoteKind::ScarecrowDance) {
        auto last = m_lastDanceMs.find(room);
        if (last != m_lastDanceMs.end() && SteadyMs() - last->second < DANCE_AGAIN_MS) {
            // The dance was on its way to this player when it asked.
            return;
        }
        auto open = m_timeVotes.find(room);
        if (open != m_timeVotes.end() && open->second.active && open->second.kind == kind) {
            const nlohmann::json& asked = open->second.prompt;
            bool isSameScene = extra.contains("sceneNum") && asked.contains("sceneNum") &&
                               extra["sceneNum"] == asked["sceneNum"];
            HandleTimeVote(room, requesterId, kind, isSameScene);
            return;
        }
    }

    auto& vote = m_timeVotes[room];
    bool hadPending = vote.active;
    std::string cancelType = TimeVoteCancelType(vote.kind);

    vote = TimeVote{};
    vote.active = true;
    vote.kind = kind;
    vote.requesterId = requesterId;

    // A new request replaces the open vote of the room.
    if (hadPending) {
        BroadcastToRoom(room, nlohmann::json{ { "type", cancelType } }, 0);
    }

    vote.prompt = nlohmann::json{ { "type", TimeVotePromptType(kind) }, { "requesterId", requesterId } };
    vote.prompt.update(extra);
    vote.deadlineMs = SteadyMs() + m_voteMs;
    AskVoters(room, vote);

    // The player who talks to Pierre already said yes. Alone in the room, the
    // dance starts at once.
    if (kind == TimeVoteKind::ScarecrowDance) {
        vote.votes[requesterId] = true;
        CheckTimeVote(room);
    }
}

void Server::AskVoters(const std::string& room, TimeVote& vote) {
    for (auto& [id, client] : m_clients) {
        if (id == vote.requesterId || !client->Connected() || !client->handshaken || client->room != room) {
            continue;
        }
        if (!client->state.contains("isSaveLoaded") || !JsonFlag(client->state["isSaveLoaded"], false)) {
            // Its game may have lost the question with the save.
            vote.asked.erase(id);
            continue;
        }
        // Somebody who joined in the meantime and is busy is asked when they are free.
        if (vote.kind != TimeVoteKind::ScarecrowDance && !client->busy.empty()) {
            continue;
        }
        if (!vote.votes.contains(id) && vote.asked.insert(id).second) {
            Send(*client, vote.prompt);
            // Somebody who was asked late gets time to answer too.
            vote.deadlineMs = std::max(vote.deadlineMs, SteadyMs() + m_voteMs / 2);
        }
    }
}

void Server::UpdateTimeVotes() {
    std::vector<std::string> late;
    std::vector<std::string> held;
    for (auto& [room, vote] : m_timeVotes) {
        if (!vote.active) {
            continue;
        }
        if (SteadyMs() >= vote.deadlineMs) {
            late.push_back(room);
        } else {
            AskVoters(room, vote);
            if (vote.heldSinceMs != 0) {
                held.push_back(room);
            }
        }
    }
    for (const std::string& room : held) {
        CheckTimeVote(room);
    }
    for (const std::string& room : late) {
        Log("MMOnlineServer: room '%s' vote ended, not everybody answered\n", room.c_str());
        CancelTimeVote(room, "timeout");
    }
}

nlohmann::json Server::BusyPlayers(const std::string& room, uint32_t exceptId) const {
    nlohmann::json players = nlohmann::json::array();
    for (auto& [id, client] : m_clients) {
        if (id == exceptId || client->busy.empty() || !client->Connected() || !client->handshaken ||
            client->room != room || !client->state.contains("isSaveLoaded") ||
            !JsonFlag(client->state["isSaveLoaded"], false)) {
            continue;
        }
        players.push_back({ { "id", id }, { "name", ShownName(*client) }, { "reason", client->busy } });
    }
    return players;
}

void Server::HandleTimeVote(const std::string& room, uint32_t clientId, TimeVoteKind kind, bool agree,
                            const std::string& busy) {
    auto it = m_timeVotes.find(room);
    if (it == m_timeVotes.end() || !it->second.active) {
        return;
    }
    // A late answer to a vote that another one replaced.
    if (it->second.kind != kind) {
        return;
    }

    it->second.votes[clientId] = agree;

    if (!agree) {
        auto client = m_clients.find(clientId);
        if (!busy.empty() && client != m_clients.end()) {
            // It became busy just before the question came.
            client->second->busy = busy;
            CancelTimeVote(room, "busy", { { "busy", BusyPlayers(room, it->second.requesterId) } });
        } else {
            CancelTimeVote(room);
        }
        return;
    }

    CheckTimeVote(room);
}

void Server::CheckTimeVote(const std::string& room) {
    auto it = m_timeVotes.find(room);
    if (it == m_timeVotes.end() || !it->second.active) {
        return;
    }

    if (!AllLoadedClientsAgree(room, it->second)) {
        it->second.heldSinceMs = 0;
        return;
    }

    // Somebody got on a horse, or into a cutscene, after the yes. Give them a moment.
    if (it->second.kind != TimeVoteKind::ScarecrowDance) {
        nlohmann::json busy = BusyPlayers(room);
        if (!busy.empty()) {
            const uint64_t now = SteadyMs();
            if (it->second.heldSinceMs == 0) {
                it->second.heldSinceMs = now;
            } else if (now - it->second.heldSinceMs >= BUSY_WAIT_MS) {
                // Everybody said yes, so everybody hears why nothing happens.
                CancelTimeVote(room, "busy", { { "busy", busy }, { "agreed", true } });
            }
            return;
        }
    }

    uint32_t requesterId = it->second.requesterId;
    TimeVoteKind kind = it->second.kind;
    m_timeVotes.erase(it);

    switch (kind) {
        case TimeVoteKind::SongOfDoubleTime:
            ApplySongOfDoubleTime(room, requesterId);
            break;
        case TimeVoteKind::InvertedSongOfTime:
            ApplyInvertedSongOfTime(room, requesterId);
            break;
        case TimeVoteKind::ScarecrowDance:
            m_lastDanceMs[room] = SteadyMs();
            ApplySongOfDoubleTime(room, requesterId, "KAKASI_APPLY");
            break;
        default:
            ResetRoomClockToDayOne(room, requesterId);
            break;
    }
}

bool Server::AllLoadedClientsAgree(const std::string& room, const TimeVote& vote) const {
    auto requesterVote = vote.votes.find(vote.requesterId);
    if (requesterVote == vote.votes.end() || !requesterVote->second) {
        return false;
    }

    // Every loaded client in the room must agree. The requester always
    // counts, even when its server state is old.
    for (auto& [id, client] : m_clients) {
        if (!client->Connected() || !client->handshaken || client->room != room) {
            continue;
        }
        bool loaded = client->state.contains("isSaveLoaded") && JsonFlag(client->state["isSaveLoaded"], false);
        if (id != vote.requesterId && !loaded) {
            continue;
        }
        auto clientVote = vote.votes.find(id);
        if (clientVote == vote.votes.end() || !clientVote->second) {
            return false;
        }
    }

    return true;
}

void Server::CancelTimeVote(const std::string& room, const char* reason, const nlohmann::json& extra) {
    auto it = m_timeVotes.find(room);
    if (it == m_timeVotes.end() || !it->second.active) {
        return;
    }

    nlohmann::json out{ { "type", TimeVoteCancelType(it->second.kind) }, { "requesterId", it->second.requesterId } };
    out.update(extra);
    if (reason[0] != '\0') {
        out["reason"] = reason;
    }
    m_timeVotes.erase(it);
    BroadcastToRoom(room, out, 0);
}

void Server::ResetRoomClockToDayOne(const std::string& room, uint32_t requesterId) {
    RoomClock& clock = m_roomClocks[room];
    StartNewCycle(clock);
    clock.sourceId = requesterId;

    Log("MMOnlineServer: room '%s' clock reset to day 1 morning by client %u\n", room.c_str(), requesterId);

    // The song first. The clients then play its cutscene before they follow the
    // new clock.
    BroadcastToRoom(room, nlohmann::json{ { "type", "SOT_RESET" }, { "clientId", requesterId } }, 0);
    StartNewWorldCycle(room, false);
    BroadcastWorldTime(room);
    m_saveRequested = true;
}

void Server::ApplySongOfDoubleTime(const std::string& room, uint32_t requesterId, const char* applyType) {
    RoomClock& clock = m_roomClocks[room];

    if (!clock.valid) {
        // The room clock has not started yet. It starts at the server's own
        // dawn of the first day: a client never sets the time.
        StartNewCycle(clock);
    }

    // Daytime goes to night of the same day. Night goes to dawn of the next
    // day.
    bool night = (clock.time >= NIGHT_TIME) || (clock.time < DAY1_MORNING_TIME);
    if (night) {
        if (clock.day <= LAST_DAY) {
            clock.day++;
            StartNewWorldDay(room);
        }
        clock.time = DAY1_MORNING_TIME;
    } else {
        clock.time = NIGHT_TIME;
    }

    clock.sourceId = requesterId;
    clock.paused = false;
    clock.lastTickMs = SteadyMs();
    clock.lastSendMs = 0;
    clock.unitRemainder = 0;

    Log("MMOnlineServer: room '%s' clock forwarded to 0x%04X day %u by client %u\n", room.c_str(), clock.time,
        (unsigned)clock.day, requesterId);

    BroadcastToRoom(
        room, nlohmann::json{ { "type", applyType }, { "clientId", requesterId }, { "time", (int)clock.time } }, 0);
    BroadcastWorldTime(room);
    m_saveRequested = true;
}

void Server::SetRoomClock(const std::string& room, uint8_t day, uint16_t time, int8_t timeSpeedOffset,
                          const std::string& who) {
    RoomClock& clock = m_roomClocks[room];
    const bool isNewSpeed = clock.timeSpeedOffset != timeSpeedOffset;
    if (clock.day != day) {
        // Back to an earlier day too: the game of the Bombers belongs to one day.
        StartNewWorldDay(room);
    }
    clock.day = day;
    clock.time = time;
    clock.timeSpeedOffset = timeSpeedOffset;
    clock.sourceId = 0;
    clock.lastTickMs = SteadyMs();
    clock.lastSendMs = clock.lastTickMs;
    clock.unitRemainder = 0;

    Log("MMOnlineServer: room '%s' clock set to 0x%04X day %u, speed offset %d, by %s\n", room.c_str(), clock.time,
        (unsigned)clock.day, (int)clock.timeSpeedOffset, who.c_str());

    // Also while everybody is paused, when TickClocks sends nothing.
    BroadcastWorldTime(room);
    SendRoomNotice(room, who + " changed the clock: " + FormatClock(day, time) +
                             (timeSpeedOffset != 0 ? ", slow."
                              : isNewSpeed         ? ", normal speed."
                                                   : "."));
    m_saveRequested = true;
}

void Server::ApplyInvertedSongOfTime(const std::string& room, uint32_t requesterId) {
    RoomClock& clock = m_roomClocks[room];

    if (!clock.valid) {
        // The room clock has not started yet. It starts at the server's own
        // dawn of the first day: a client never sets the time.
        StartNewCycle(clock);
    }

    // Toggle between normal speed and one third speed, like the base game.
    clock.timeSpeedOffset = (clock.timeSpeedOffset == 0) ? -2 : 0;
    clock.sourceId = requesterId;
    clock.paused = false;
    clock.lastTickMs = SteadyMs();
    clock.lastSendMs = 0;
    clock.unitRemainder = 0;

    Log("MMOnlineServer: room '%s' clock speed offset set to %d by client %u\n", room.c_str(),
        (int)clock.timeSpeedOffset, requesterId);

    BroadcastWorldTime(room);
    BroadcastToRoom(room, nlohmann::json{ { "type", "IST_APPLY" }, { "clientId", requesterId } }, 0);
    m_saveRequested = true;
}

bool Server::RoomAllPaused(const std::string& room) const {
    for (auto& [id, client] : m_clients) {
        if (!client->Connected() || !client->handshaken || client->room != room) {
            continue;
        }

        auto loadedIt = client->state.find("isSaveLoaded");
        if (loadedIt == client->state.end() || !JsonFlag(*loadedIt, false)) {
            continue;
        }

        if (!client->paused) {
            return false;
        }
    }

    // All loaded clients are paused, or no client has a save loaded.
    return true;
}

void Server::SendWorldTime(Client& client) {
    auto it = m_roomClocks.find(client.room);
    if (it == m_roomClocks.end() || !it->second.valid) {
        return;
    }

    Send(client, nlohmann::json{ { "type", "WORLD_TIME" },
                                 { "time", it->second.time },
                                 { "day", it->second.day },
                                 { "timeSpeedOffset", it->second.timeSpeedOffset },
                                 { "sourceClientId", it->second.sourceId } });
}

void Server::BroadcastWorldTime(const std::string& room) {
    auto it = m_roomClocks.find(room);
    if (it == m_roomClocks.end() || !it->second.valid) {
        return;
    }

    nlohmann::json out{ { "type", "WORLD_TIME" },
                        { "time", it->second.time },
                        { "day", it->second.day },
                        { "timeSpeedOffset", it->second.timeSpeedOffset },
                        { "sourceClientId", it->second.sourceId } };

    // No exception: the reporter follows the server value too.
    BroadcastToRoom(room, out, 0);
}

void Server::Disconnect(Client& client, const std::string& reason) {
    if (client.socket != INVALID_SOCKET) {
        soxCloseSocket(client.socket);
        client.socket = INVALID_SOCKET;
    }

    if (!client.handshaken) {
        return;
    }

    Log("MMOnlineServer: client %u left (%s)\n", client.id, reason.c_str());

    std::string room = client.room;
    if (!client.account.empty() && m_resume.size() < 1024)
        m_resume[client.session] = { room, client.profileName, client.account, SteadyMs() + 120000 };
    client.handshaken = false;

    auto voteIt = m_timeVotes.find(room);
    if (voteIt != m_timeVotes.end() && voteIt->second.active) {
        if (voteIt->second.requesterId == client.id) {
            CancelTimeVote(room);
        } else {
            // A player who comes back, or a new one with this id, is asked again.
            voteIt->second.votes.erase(client.id);
            voteIt->second.asked.erase(client.id);
            CheckTimeVote(room);
        }
    }

    ForgetEmptyScene(room, JsonInt(client.state, "sceneNum", -1));
    BroadcastState(room);
}

void Server::ReapClients() {
    time_t now = time(nullptr);
    uint64_t nowMs = SteadyMs();

    for (auto it = m_clients.begin(); it != m_clients.end();) {
        Client& client = *it->second;

        if (client.Connected() && client.outputFull) {
            Disconnect(client, "outgoing queue full");
        }

        if (client.Connected() && client.closeAtMs != 0 && nowMs >= client.closeAtMs) {
            Disconnect(client, "refused");
        }

        if (client.Connected() && client.handshaken && !client.away &&
            nowMs - client.lastReceivedMs > AWAY_TIMEOUT_MS) {
            SetAway(client, true);
        } else if (client.Connected() && client.away && client.backAtMs != 0 && nowMs >= client.backAtMs) {
            SetAway(client, false);
        }

        if (client.Connected() && client.handshaken && now - client.lastReceivedAt > IDLE_TIMEOUT_SECONDS) {
            Disconnect(client, "idle timeout");
        }

        if (client.Connected() && !client.handshaken && now - client.connectedAt > 10) {
            Log("MMOnlineServer: dropping connection (handshake timeout)\n");
            Disconnect(client, "handshake timeout");
        }

        if (!client.Connected()) {
            it = m_clients.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace MMOnline
