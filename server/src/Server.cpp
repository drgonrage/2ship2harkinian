#include "Server.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

namespace {
constexpr const char* ALLOWED_VERSION = "MMO000010";
constexpr int IDLE_TIMEOUT_SECONDS = 20;
constexpr int POLL_TIMEOUT_US = 20000;
constexpr int RECV_CHUNK = 8192;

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

} // namespace

namespace MMOnline {

Server::Server(int port, std::string statePath, bool oneRoom)
    : m_port(port), m_statePath(std::move(statePath)), m_oneRoom(oneRoom) {
}

Server::~Server() {
    if (m_listenSocket != INVALID_SOCKET) {
        soxCloseSocket(m_listenSocket);
    }
    soxCleanup();
}

int Server::Run() {
    soxInitialize();

    m_listenSocket = soxCreateTcpSocket();
    if (m_listenSocket == INVALID_SOCKET) {
        printf("MMOnlineServer: could not create listen socket\n");
        return 1;
    }

    soxUnblockSocket(m_listenSocket);

    if (!soxTcpListen(m_listenSocket, m_port)) {
        printf("MMOnlineServer: could not listen on port %d\n", m_port);
        return 1;
    }

    printf("MMOnlineServer listening on port %d\n", m_port);
    printf("MMOnlineServer state file: %s\n", m_statePath.c_str());
    fflush(stdout);

    LoadState();

    m_running = true;

    while (m_running && !StopRequested()) {
        AcceptClients();
        PollClients();
        ReapClients();
        TickClocks();

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Stopped by a signal (the Steam helper, Ctrl+C): keep the last changes.
    SaveState();
    printf("MMOnlineServer: stopped, state saved\n");
    fflush(stdout);
    return 0;
}

void Server::AcceptClients() {
    for (;;) {
        SoxHandle socket = soxTcpAccept(m_listenSocket);
        if (socket == INVALID_SOCKET) {
            return;
        }

        soxUnblockSocket(socket);
        soxDisableNagle(socket);
        soxEnableKeepAlive(socket);

        auto client = std::make_unique<Client>();
        client->socket = socket;
        client->connectedAt = time(nullptr);
        client->lastReceivedAt = client->connectedAt;

        // Buffer the client until the handshake assigns an id. The high
        // range cannot collide with the ids handed out after a handshake.
        client->id = m_nextPendingId++;

        printf("MMOnlineServer: connection from client, waiting for handshake\n");
        fflush(stdout);

        m_clients[client->id] = std::move(client);
    }
}

void Server::PollClients() {
    fd_set readSet;
    fd_set writeSet;
    FD_ZERO(&readSet);
    FD_ZERO(&writeSet);

    SoxHandle maxSocket = m_listenSocket;

    for (auto& [id, client] : m_clients) {
        if (!client->Connected()) {
            continue;
        }
        FD_SET(client->socket, &readSet);
        if (!client->sendBuffer.empty()) {
            FD_SET(client->socket, &writeSet);
        }
        if (client->socket > maxSocket) {
            maxSocket = client->socket;
        }
    }

    struct timeval timeout;
    timeout.tv_sec = 0;
    timeout.tv_usec = POLL_TIMEOUT_US;

    int ready = select((int)maxSocket + 1, &readSet, &writeSet, nullptr, &timeout);
    if (ready <= 0) {
        return;
    }

    std::vector<Client*> toRead;
    std::vector<Client*> toWrite;

    for (auto& [id, client] : m_clients) {
        if (!client->Connected()) {
            continue;
        }
        if (FD_ISSET(client->socket, &readSet)) {
            toRead.push_back(client.get());
        }
        if (FD_ISSET(client->socket, &writeSet)) {
            toWrite.push_back(client.get());
        }
    }

    for (Client* client : toRead) {
        ReadClient(*client);
    }

    for (Client* client : toWrite) {
        FlushClient(*client);
    }
}

void Server::ReadClient(Client& client) {
    for (;;) {
        char chunk[RECV_CHUNK];
        int got = soxTcpRead(client.socket, chunk, sizeof(chunk));

        if (got > 0) {
            client.recvBuffer.append(chunk, (size_t)got);
            client.lastReceivedAt = time(nullptr);
            ProcessFrames(client);
            continue;
        }

        if (got == 0) {
            Disconnect(client, "peer closed");
            return;
        }

        int err = soxLastError();
        if (err == EWOULDBLOCK) {
            return;
        }
#if !defined(_WIN32) && !defined(WIN32)
        if (err == EINTR) {
            continue;
        }
#endif
        Disconnect(client, "read error " + std::to_string(err));
        return;
    }
}

void Server::ProcessFrames(Client& client) {
    for (;;) {
        std::string text;
        std::string error;
        FrameCodec::Result result = client.codec.TakeFrame(client.recvBuffer, text, error);
        if (result == FrameCodec::Result::Incomplete) {
            return;
        }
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
        } catch (const std::exception& e) {
            printf("MMOnlineServer: bad packet: %s\n", e.what());
            fflush(stdout);
        }

        if (!client.Connected()) {
            return;
        }
    }
}

void Server::HandlePacket(Client& client, nlohmann::json& payload) {
    if (!payload.contains("type")) {
        return;
    }

    std::string type = payload["type"].get<std::string>();

    if (type == "HANDSHAKE") {
        if (client.handshaken) {
            return;
        }

        std::string version = payload.contains("state") ? payload["state"].value("version", std::string(""))
                                                       : std::string("");

        if (version != ALLOWED_VERSION) {
            Send(client, nlohmann::json{ { "type", "SERVER_MESSAGE" },
                                         { "message", "Version " + std::string(ALLOWED_VERSION) + " is required" } });
            FlushClient(client);
            Disconnect(client, "version mismatch");
            return;
        }

        uint32_t requested = payload.value("clientId", 0u);
        uint32_t newId = 0;

        if (requested != 0) {
            auto existing = m_clients.find(requested);
            if (existing == m_clients.end()) {
                newId = requested;
            } else if (!existing->second->Connected() || !existing->second->handshaken) {
                // The old connection for this id is dead or half open. Take
                // the id back so a reconnect does not create a duplicate.
                printf("MMOnlineServer: replacing stale client id %u\n", requested);
                fflush(stdout);
                m_clients.erase(existing);
                newId = requested;
            }
        }

        if (newId == 0) {
            newId = m_nextClientId++;
            while (newId == 0 || m_clients.find(newId) != m_clients.end()) {
                newId = m_nextClientId++;
            }
        }

        // Move the object to the new key. The object itself does not move.
        std::unique_ptr<Client> owner = std::move(m_clients[client.id]);
        m_clients.erase(client.id);

        owner->id = newId;
        owner->handshaken = true;
        owner->room = payload.value("room", std::string("default"));
        owner->state = payload.contains("state") ? payload["state"] : nlohmann::json::object();

        // --one-room: the room owner (the game of the host) picks the room, and the
        // others play in it, whatever room they have set. A player who picks another
        // room in the game (roomChosen) gets that room.
        bool roomOwner = payload.value("roomOwner", false);
        bool movedEveryone = false;
        if (m_oneRoom) {
            if (roomOwner) {
                movedEveryone = !m_ownerRoom.empty() && m_ownerRoom != owner->room;
                m_ownerRoom = owner->room;
            } else if (!payload.value("roomChosen", false)) {
                owner->followsOwner = true;
                if (!m_ownerRoom.empty()) {
                    owner->room = m_ownerRoom;
                }
            }
        }

        m_clients[newId] = std::move(owner);

        Client& joined = *m_clients[newId];
        printf("MMOnlineServer: client %u joined room '%s' as %s%s\n", joined.id, joined.room.c_str(),
               joined.state.value("name", std::string("Player")).c_str(),
               !m_oneRoom ? "" : roomOwner ? " (the room owner)" : joined.followsOwner ? " (the room of the owner)" : " (picked by the player)");
        fflush(stdout);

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

        SendRoomInfo(joined);
        BroadcastState(joined.room);
        // Give the new client the clock at once, so it does not run on its own
        // clock until the next NPC update.
        SendWorldTime(joined);
        return;
    }

    if (!client.handshaken) {
        Disconnect(client, "packet before handshake");
        return;
    }

    if (type == "UPDATE_CLIENT_STATE") {
        int oldScene = JsonInt(client.state, "sceneNum", -1);
        if (payload.contains("state")) {
            client.state = payload["state"];
        }
        if (JsonInt(client.state, "sceneNum", -1) != oldScene) {
            ForgetEmptyScene(client.room, oldScene);
        }

        nlohmann::json out;
        out["type"] = "UPDATE_CLIENT_STATE";
        out["clientId"] = client.id;
        out["state"] = client.state;
        // Send it to the sender too, so its own entry is not stale.
        BroadcastToRoom(client.room, out, 0);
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

        uint32_t targetId = payload.value("targetClientId", 0u);
        auto it = m_clients.find(targetId);
        if (it == m_clients.end() || !it->second->Connected() || !it->second->handshaken) {
            return;
        }

        nlohmann::json out = payload;
        out["clientId"] = client.id;
        Send(*it->second, out);
        return;
    }

    if (type == "NPC_UPDATE") {
        // Actor positions only matter to the other players in the room.
        nlohmann::json out = payload;
        out["clientId"] = client.id;
        BroadcastToRoom(client.room, out, client.id);
        return;
    }

    if (type == "TIME_STATE") {
        // Pause state and the day of the room clock. The clock itself is
        // advanced on the server.
        client.paused = payload.contains("paused") ? JsonFlag(payload["paused"], true) : true;
        if (payload.contains("isSaveLoaded")) {
            client.state["isSaveLoaded"] = JsonFlag(payload["isSaveLoaded"], false);
        }

        bool loaded = client.state.contains("isSaveLoaded") ? JsonFlag(client.state["isSaveLoaded"], false) : false;
        RoomClock& clock = m_roomClocks[client.room];

        int sceneNum = JsonInt(payload, "sceneNum", -1);
        int time = JsonInt(payload, "time", -1);
        int day = JsonInt(payload, "day", -1);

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
            printf("MMOnlineServer: room '%s' clock started at 0x%04X day %u, client %u reached Clock Town\n",
                   client.room.c_str(), clock.time, (unsigned)clock.day, client.id);
            fflush(stdout);
            BroadcastWorldTime(client.room);
            SaveState();
        }

        if (!clock.valid) {
            return;
        }

        // The moon has fallen and this client is in the new cycle. A client
        // that still has to see the moon fall reports day 3 or later.
        if (clock.day > LAST_DAY && loaded && (day == 1 || day == 2)) {
            StartNewCycle(clock);
            StartNewWorldCycle(client.room, true);
            printf("MMOnlineServer: room '%s' new cycle after the moon crash, client %u\n", client.room.c_str(),
                   client.id);
            fflush(stdout);
            BroadcastWorldTime(client.room);
            SaveState();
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
        HandleTimeVote(client.room, client.id, kind, agree);
        return;
    }

    if (type == "ENEMY_UPDATE" || type == "ENEMY_DEATH" || type == "ENEMY_HIT") {
        // Enemy data only matters to the other players in the room.
        nlohmann::json out = payload;
        out["clientId"] = client.id;
        BroadcastToRoom(client.room, out, client.id);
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
        return;
    }

    if (HandleWorldPacket(client, type, payload)) {
        return;
    }

    Send(client, nlohmann::json{ { "type", "SERVER_MESSAGE" }, { "message", "Unknown packet type " + type } });
}

void Server::Send(Client& client, nlohmann::json payload) {
    if (!client.Connected()) {
        return;
    }

    // Plain until the handshake is accepted, so a client of another version
    // can read the version error.
    client.codec.AppendFrame(client.sendBuffer, payload.dump(), client.handshaken);
}

void Server::FlushClient(Client& client) {
    if (!client.Connected()) {
        return;
    }

    while (!client.sendBuffer.empty()) {
        int wrote = soxTcpWrite(client.socket, client.sendBuffer.data(), client.sendBuffer.size());
        if (wrote > 0) {
            client.sendBuffer.erase(0, (size_t)wrote);
            continue;
        }

        int err = soxLastError();
        if (err == EWOULDBLOCK) {
            return;
        }
#if !defined(_WIN32) && !defined(WIN32)
        if (err == EINTR) {
            continue;
        }
#endif
        Disconnect(client, "write error " + std::to_string(err));
        return;
    }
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
            entry["online"] = true;
            array.push_back(entry);
        }

        nlohmann::json out;
        out["type"] = "ALL_CLIENT_STATE";
        out["state"] = array;
        Send(*viewer, out);
        FlushClient(*viewer);
    }
}

void Server::BroadcastToRoom(const std::string& room, nlohmann::json payload, uint32_t exceptId) {
    for (auto& [id, client] : m_clients) {
        if (id == exceptId || !client->Connected() || !client->handshaken || client->room != room) {
            continue;
        }
        Send(*client, payload);
        FlushClient(*client);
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

    // Keep the file fresh. The clock moves slowly, so every two seconds is
    // enough.
    if (now - m_lastSaveMs >= 2000) {
        m_lastSaveMs = now;
        SaveState();
    }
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

        std::string tempPath = m_statePath + ".tmp";
        {
            std::ofstream outFile(tempPath, std::ios::trunc);
            if (outFile) {
                outFile << out.dump(2) << "\n";
            }
        }
        std::filesystem::rename(tempPath, m_statePath, ec);

        file.open(m_statePath);
        if (!file) {
            return;
        }
    }

    nlohmann::json in;
    try {
        file >> in;
    } catch (const std::exception& e) {
        printf("MMOnlineServer: bad state file %s: %s\n", m_statePath.c_str(), e.what());
        fflush(stdout);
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

        printf("MMOnlineServer: room '%s' clock restored at 0x%04X day %u\n", room.c_str(), clock.time,
               (unsigned)clock.day);
        fflush(stdout);
    }
}

void Server::SaveState() {
    if (m_statePath.empty()) {
        return;
    }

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
            !world.codes.empty() || !world.saveId.empty() || world.cycle > 1 || world.labEggs >= 0) {
            rooms[room]["world"] = { { "scenes", world.scenes }, { "items", world.items }, { "saved", world.saved },
                                     { "trades", world.trades }, { "codes", world.codes }, { "cycle", world.cycle },
                                     { "saveId", world.saveId }, { "labEggs", world.labEggs } };
        }
    }

    if (rooms.empty()) {
        // Nothing has started yet. Do not write an empty file.
        return;
    }

    nlohmann::json out{ { "version", 1 }, { "rooms", rooms } };

    // Write a temporary file first, so a crash cannot leave a half file.
    std::string tempPath = m_statePath + ".tmp";

    {
        std::ofstream file(tempPath, std::ios::trunc);
        if (!file) {
            printf("MMOnlineServer: could not write %s\n", tempPath.c_str());
            fflush(stdout);
            return;
        }
        file << out.dump(2) << "\n";
    }

    std::error_code ec;
    std::filesystem::rename(tempPath, m_statePath, ec);
    if (ec) {
        printf("MMOnlineServer: could not replace %s: %s\n", m_statePath.c_str(), ec.message().c_str());
        fflush(stdout);
    }
}

void Server::StartTimeVote(const std::string& room, uint32_t requesterId, TimeVoteKind kind,
                           const nlohmann::json& extra) {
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

    nlohmann::json prompt{ { "type", TimeVotePromptType(kind) }, { "requesterId", requesterId } };
    prompt.update(extra);
    for (auto& [id, other] : m_clients) {
        if (id == requesterId || !other->Connected() || !other->handshaken || other->room != room) {
            continue;
        }
        if (!other->state.contains("isSaveLoaded") || !JsonFlag(other->state["isSaveLoaded"], false)) {
            continue;
        }
        Send(*other, prompt);
        FlushClient(*other);
    }

    // The player who talks to Pierre already said yes. Alone in the room, the
    // dance starts at once.
    if (kind == TimeVoteKind::ScarecrowDance) {
        vote.votes[requesterId] = true;
        CheckTimeVote(room);
    }
}

void Server::HandleTimeVote(const std::string& room, uint32_t clientId, TimeVoteKind kind, bool agree) {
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
        CancelTimeVote(room);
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
        return;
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

void Server::CancelTimeVote(const std::string& room) {
    auto it = m_timeVotes.find(room);
    if (it == m_timeVotes.end() || !it->second.active) {
        return;
    }

    std::string cancelType = TimeVoteCancelType(it->second.kind);
    m_timeVotes.erase(it);
    BroadcastToRoom(room, nlohmann::json{ { "type", cancelType } }, 0);
}

void Server::ResetRoomClockToDayOne(const std::string& room, uint32_t requesterId) {
    RoomClock& clock = m_roomClocks[room];
    StartNewCycle(clock);
    clock.sourceId = requesterId;

    printf("MMOnlineServer: room '%s' clock reset to day 1 morning by client %u\n", room.c_str(), requesterId);
    fflush(stdout);

    // The song first. The clients then play its cutscene before they follow the
    // new clock.
    BroadcastToRoom(room, nlohmann::json{ { "type", "SOT_RESET" }, { "clientId", requesterId } }, 0);
    StartNewWorldCycle(room, false);
    BroadcastWorldTime(room);
    SaveState();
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

    printf("MMOnlineServer: room '%s' clock forwarded to 0x%04X day %u by client %u\n", room.c_str(), clock.time,
           (unsigned)clock.day, requesterId);
    fflush(stdout);

    BroadcastToRoom(
        room, nlohmann::json{ { "type", applyType }, { "clientId", requesterId }, { "time", (int)clock.time } }, 0);
    BroadcastWorldTime(room);
    SaveState();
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

    printf("MMOnlineServer: room '%s' clock speed offset set to %d by client %u\n", room.c_str(),
           (int)clock.timeSpeedOffset, requesterId);
    fflush(stdout);

    BroadcastWorldTime(room);
    BroadcastToRoom(room, nlohmann::json{ { "type", "IST_APPLY" }, { "clientId", requesterId } }, 0);
    SaveState();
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

    printf("MMOnlineServer: client %u left (%s)\n", client.id, reason.c_str());
    fflush(stdout);

    std::string room = client.room;
    client.handshaken = false;

    auto voteIt = m_timeVotes.find(room);
    if (voteIt != m_timeVotes.end() && voteIt->second.active) {
        if (voteIt->second.requesterId == client.id) {
            CancelTimeVote(room);
        } else {
            CheckTimeVote(room);
        }
    }

    ForgetEmptyScene(room, JsonInt(client.state, "sceneNum", -1));
    BroadcastState(room);
}

void Server::ReapClients() {
    time_t now = time(nullptr);

    for (auto it = m_clients.begin(); it != m_clients.end();) {
        Client& client = *it->second;

        if (client.Connected() && client.handshaken && now - client.lastReceivedAt > IDLE_TIMEOUT_SECONDS) {
            Disconnect(client, "idle timeout");
        }

        if (client.Connected() && !client.handshaken && now - client.connectedAt > 10) {
            printf("MMOnlineServer: dropping connection (handshake timeout)\n");
            fflush(stdout);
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
