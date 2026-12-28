#ifndef MM_ONLINE_SERVER_H
#define MM_ONLINE_SERVER_H

#include <cstdint>
#include <ctime>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include "FrameCodec.h"
#include "Terminal.hpp"
#include "sox.hpp"
#include "TlsStream.h"

namespace MMOnline {

// Set by SIGINT and SIGTERM (main.cpp). The server saves its state and stops.
bool StopRequested();

struct Client {
    uint32_t id = 0;
    SoxHandle socket = INVALID_SOCKET;
    std::unique_ptr<TlsStream> tls;
    bool negotiating = false;
    bool checkedTls = false;
    std::string steamId;
    std::string account;
    std::string profileName;
    nlohmann::json profile;
    uint64_t nextLoginMs = 0;
    uint64_t nextSaveMs = 0;
    std::string recvBuffer;
    std::string sendBuffer;
    size_t sendOffset = 0;
    bool outputFull = false;
    bool framesPending = false;
    // The compression streams of this connection.
    FrameCodec codec;
    std::string room = "default";
    // --one-room: it plays in the room of the room owner, because its player did not
    // pick a room in this run. It goes along when the owner changes the room.
    bool followsOwner = false;
    bool ownsRoom = false;
    nlohmann::json state = nlohmann::json::object();
    time_t connectedAt = 0;
    time_t lastReceivedAt = 0;
    uint64_t lastReceivedMs = 0;
    // Nothing came for a while (AWAY_TIMEOUT_MS). The others see it as offline, so
    // another client runs the enemies and NPCs until it is back.
    bool away = false;
    // Packets come again: when the others are told (BACK_DELAY_MS).
    uint64_t backAtMs = 0;
    bool handshaken = false;
    // Only this client and the server know it. A client that connects again shows it
    // to take its id back from its old connection. Never put it in `state`, which
    // goes to the whole room.
    std::string session;
    // The handshake was refused. The connection stays open until then, so that the
    // reason arrives: closing it with unread data can discard what was sent.
    uint64_t closeAtMs = 0;
    // From the last TIME_STATE packet. A paused client must not stop the room
    // clock while another client still plays.
    bool paused = true;
    // It is in the pause menu, from the same packet.
    bool inMenu = false;
    // Why its player cannot be asked about a song of time now, from the same packet. Empty: free.
    std::string busy;
    // What it was told about the menus of the room last. Nothing yet: empty.
    std::optional<bool> toldMenuPause;
    // The clock that its game shows, from the same packet. Day -1 without a save.
    int gameDay = -1;
    int gameTime = 0;
    // What its game measured, from the last HEARTBEAT. -1 while unknown.
    int pingMs = -1;
    // The chat messages that it can send now. See HandleChat.
    double chatLeft = 0.0;
    uint64_t chatMs = 0;
    bool chatWarned = false;
    // It picked a new file and waits for the start. See Lobby.cpp.
    bool inLobby = false;
    bool isReady = false;
    // When its game goes into the opening cutscene, 0 without a start.
    uint64_t lobbyStartMs = 0;

    bool Connected() const {
        return socket != INVALID_SOCKET;
    }
};

// The clock of one room. The server owns it and every client follows it. The
// clock comes from the lowest client id in the room, so the value respects the
// pauses and cutscenes of a real game.
struct RoomClock {
    bool valid = false;
    uint16_t time = 0;
    uint8_t day = 0;
    uint32_t sourceId = 0;
    // The server advances the clock itself. The room clock only stops when
    // every loaded client in the room is paused.
    bool paused = true;
    uint64_t lastTickMs = 0;
    uint64_t lastSendMs = 0;
    uint64_t unitRemainder = 0;
    // True once a client has started the clock in South Clock Town. Only
    // kept in the state file; `valid` says if the clock runs.
    bool visited = false;
    // 0 is normal speed, -2 is the Inverted Song of Time speed (one third).
    int8_t timeSpeedOffset = 0;
};

// What the players of one room did in the world: the scene flags, the lit
// torches and the items that everybody gets. The server does not know the
// meaning of a flag. The clients say if it stays after the Song of Time.
struct RoomWorld {
    // scene id -> "word:bit" -> { on, keep, dungeon }. A flag without an entry
    // was not touched yet, and every client keeps its own value.
    nlohmann::json scenes = nlohmann::json::object();
    // key -> the last WORLD_ITEM packet of it.
    nlohmann::json items = nlohmann::json::object();
    // trade slot -> the item in it, ITEM_NONE (255) after it was handed over. A
    // new cycle empties the slots.
    nlohmann::json trades = nlohmann::json::object();
    // Like scenes, but only while somebody is in the scene.
    nlohmann::json temp = nlohmann::json::object();
    // scene id -> torch -> the time in ms when it goes out, -1 for never.
    std::unordered_map<std::string, std::unordered_map<std::string, int64_t>> torches;
    // The scenes and items at the last new cycle. A moon crash goes back to it,
    // like the save files of the clients.
    nlohmann::json saved = nlohmann::json::object();
    // Goes up with every new cycle. The clients send it back, so a late packet of
    // the old cycle cannot change the new one.
    int cycle = 1;
    // The oldest cycle whose late changes still count when they stay after the Song of
    // Time. A moon crash takes back what was done before it, so it moves this up.
    int keepFrom = 1;
    // The number of the last change of each game, by its random key. A game sends a
    // change again when the connection was lost before the answer. The last one that
    // sent something is at the end.
    std::vector<std::pair<std::string, uint64_t>> received;
    // The eggs in the tank of the Marine Research Lab: the eggs of every player go
    // into it. -1 while nobody has put one in this cycle.
    int labEggs = -1;
    // Who saved Koume, the newest last: name, profile, clientId, cycle, day, time and
    // gavePotion. That is false when only the event flag arrived, from an older game.
    nlohmann::json koumeSavers = nlohmann::json::array();
    // The codes that the game draws for each save: "lottery", "spiders" and
    // "bombers". Drawn once for the room, and the same for every player.
    nlohmann::json codes = nlohmann::json::object();
    // Names the save slots of the room on the clients (saves/online/<id>). A new
    // state file starts new saves.
    std::string saveId;
};

enum class TimeVoteKind {
    SongOfTime,
    SongOfDoubleTime,
    InvertedSongOfTime,
    // Pierre the scarecrow dances the night away. Nobody else gets a prompt: a
    // client agrees when its player stands near him, and refuses otherwise.
    ScarecrowDance,
};

// One open time vote of a room (a time song, or the dance of Pierre). The
// client that asked and every loaded client in the room must agree before the
// server changes the clock.
struct TimeVote {
    bool active = false;
    TimeVoteKind kind = TimeVoteKind::SongOfTime;
    uint32_t requesterId = 0;
    std::unordered_map<uint32_t, bool> votes;
    // What the others are asked, and who got it. A player who joins or loads a save
    // while the vote is open is asked too, because the vote waits for them.
    nlohmann::json prompt;
    std::unordered_set<uint32_t> asked;
    // Then the vote ends without a change.
    uint64_t deadlineMs = 0;
    // Since when everybody agrees, but somebody became busy after the yes. 0: not so.
    uint64_t heldSinceMs = 0;
};

// Without control characters, spaces around it and more than maxCharacters.
std::string CleanText(const std::string& text, size_t maxCharacters);
// "day 2, 14:30" for a time of the game.
std::string FormatClock(int day, int time);

class Server {
  public:
    // statePath is the JSON file that keeps the room clocks across a restart.
    // oneRoom: every client plays in the room of the room owner (see --one-room).
    // ownerKey: what the room owner has to show in its handshake (MMO_ROOM_KEY).
    // tls, profiles: on unless the host turned them off.
    Server(int port, std::string statePath, bool oneRoom = false, std::string ownerKey = "", int voteSeconds = 60,
           bool tls = true, bool profiles = true);
    ~Server();

    int Run();

  private:
    TlsStream::Context m_tls;
    // Of the certificate that the server made itself. The players enter it with the address.
    std::string m_fingerprint;
    bool m_useTls = true;
    std::string m_bridgeKey, m_steamHost;
    bool m_profiles = false;
    struct Resume {
        std::string room, name, account;
        uint64_t expires;
    };
    std::unordered_map<std::string, Resume> m_resume;
    std::future<bool> m_auth;
    std::string m_authSession, m_authAccount;
    uint32_t m_authClient = 0;
    uint64_t m_nextAuthMs = 0, m_nextResumeSweep = 0;
    std::string ProfilePath(const Client& client, const std::string& account) const;
    bool LoadOwnCertificate();
    bool RefusePlaintext(Client& client);
    // Accounts with a password. Steam knows the players by itself.
    bool HasLogins() const {
        return m_profiles && m_bridgeKey.empty();
    }
    bool LoadProfiles();
    void OpenProfile(Client& client, const std::string& account, bool resumed = false);
    void HandleProfile(Client& client, const std::string& type, const nlohmann::json& packet);
    void PollProfiles();
    void AcceptClients();
    void PollClients();
    void ReadClient(Client& client);
    void FlushClient(Client& client);
    void HandlePacket(Client& client, nlohmann::json& payload);
    void Disconnect(Client& client, const std::string& reason);
    void ReapClients();

    // The chat and the commands. See Chat.cpp.
    static std::string NameOf(const Client& client);
    void HandleChat(Client& client, const nlohmann::json& payload);
    // With the number of the client when somebody else in the room has that name.
    std::string ShownName(const Client& client) const;
    // The room owner, proven by the key of MMSteamLink.
    bool IsHost(const Client& client) const;
    bool IsAdmin(const Client& client) const;
    // wanted: a name, or # and a number. Returns the reply.
    std::string ChangeAdmin(const std::string& room, const std::string& wanted, bool isAdmin);
    void SendRoomNotice(const std::string& room, const std::string& text);
    // A line in the chat of one player that comes from nobody.
    void SendNotice(Client& client, const std::string& text);
    void ReadTerminal();
    // Runs a line such as "/time" and returns the reply. client is the player who typed
    // it, or null for the terminal.
    std::vector<std::string> RunCommand(const std::string& line, const Client* client);
    // The room that a command of the terminal is for. False with a problem to show.
    bool FindTerminalRoom(std::string& room, std::string& problem) const;
    std::string DescribeClock(const std::string& room) const;
    std::vector<const Client*> PlayersIn(const std::string& room) const;

    // The lobby before the opening cutscene. See Lobby.cpp.
    // Returns false for another type.
    bool HandleLobbyPacket(Client& client, const std::string& type, const nlohmann::json& payload);
    // Tells the players in the lobby who is in the room and who can start. Nothing without one.
    void BroadcastLobby(const std::string& room);
    // The one with the start button, 0 while nobody waits.
    uint32_t LobbyHostId(const std::string& room) const;
    static const char* LobbyStatus(const Client& client);
    // In a game, or on the way into one from the lobby.
    static bool IsPlaying(const Client& client);
    void SendLobbyStart(Client& client, uint64_t startMs, bool isLate);

    void Send(Client& client, const nlohmann::json& payload);
    void QueueFrame(Client& client, const std::string& text);
    void BroadcastState(const std::string& room);
    // Sends the slow state of one client to its room, itself included.
    void BroadcastClientState(const Client& client);
    void SetAway(Client& client, bool away);
    void BroadcastToRoom(const std::string& room, const nlohmann::json& payload, uint32_t exceptId = 0);

    // Smallest handshaken client id in the room. Its clock wins.
    uint32_t LowestClientIdInRoom(const std::string& room) const;
    // Sends the room clock to one client. Does nothing without a clock.
    void SendWorldTime(Client& client);
    void BroadcastWorldTime(const std::string& room);
    // Advances every room clock by the game rate. Stops a clock only when all
    // loaded clients in that room are paused.
    // The world of a room stops when every player in it is in a menu. Tells the players on every change.
    void UpdateMenuPause();
    void TickClocks();
    bool RoomAllPaused(const std::string& room) const;
    // Time vote (Song of Time or Song of Double Time). The clock changes when
    // every loaded client in the room agrees.
    // extra goes into the prompt, for example where Pierre stands.
    void StartTimeVote(const std::string& room, uint32_t requesterId, TimeVoteKind kind,
                       const nlohmann::json& extra = nlohmann::json::object());
    // busy: why the player cannot be asked. Such a no ends the vote as "busy".
    void HandleTimeVote(const std::string& room, uint32_t clientId, TimeVoteKind kind, bool agree,
                        const std::string& busy = "");
    // The players with a loaded save who cannot take part in a song of time now: id, name and reason.
    nlohmann::json BusyPlayers(const std::string& room, uint32_t exceptId = 0) const;
    void CheckTimeVote(const std::string& room);
    // reason: goes to the clients, for example "timeout". Empty after a no. extra goes into the packet too.
    void CancelTimeVote(const std::string& room, const char* reason = "",
                        const nlohmann::json& extra = nlohmann::json::object());
    // Asks everybody with a loaded save who was not asked yet.
    void AskVoters(const std::string& room, TimeVote& vote);
    // Late players and votes that take too long.
    void UpdateTimeVotes();
    bool AllLoadedClientsAgree(const std::string& room, const TimeVote& vote) const;
    // From a command. The room must have a clock. who: for the notice in the chat.
    void SetRoomClock(const std::string& room, uint8_t day, uint16_t time, int8_t timeSpeedOffset,
                      const std::string& who);
    // Song of Time: the clock goes to day 1 morning.
    void ResetRoomClockToDayOne(const std::string& room, uint32_t requesterId);
    // Song of Double Time: daytime goes to night, night goes to dawn of the
    // next day.
    // Daytime goes to the night, night to the next dawn. applyType is the packet
    // that tells the clients: SDT_APPLY, or KAKASI_APPLY for the dance of Pierre.
    void ApplySongOfDoubleTime(const std::string& room, uint32_t requesterId,
                               const char* applyType = "SDT_APPLY");
    // Inverted Song of Time: toggle the clock between normal and one third
    // speed.
    void ApplyInvertedSongOfTime(const std::string& room, uint32_t requesterId);

    // Handles the WORLD_ packets. False for another type.
    // Returns true for a change that the room already has. Tells the game that it is here.
    bool ConfirmWorldChange(Client& client, const nlohmann::json& payload);
    bool HandleWorldPacket(Client& client, const std::string& type, const nlohmann::json& payload);
    // Tells a client that joined the id of its room's save slots.
    void SendRoomInfo(Client& client);
    void SendWorldState(Client& client);
    // The flags that only last while somebody is in the scene.
    void RecordKoumeSaver(const Client& client, bool gavePotion);
    void ForgetEmptyScene(const std::string& room, int sceneNum, uint32_t exceptId = 0);
    void StartNewWorldCycle(const std::string& room, bool moonCrash);
    // A new day: the flags that only last for one day go off (Sram_IncrementDay).
    void StartNewWorldDay(const std::string& room);

    // Reads and writes the room clocks and the worlds in the state file next to the server.
    void LoadState();
    nlohmann::json StateSnapshot() const;
    void ScheduleSave(uint64_t now);

    int m_port;
    SoxHandle m_listenSocket = INVALID_SOCKET;
    bool m_running = false;
    uint32_t m_nextClientId = 1;
    static constexpr uint32_t FIRST_PENDING_ID = 0x80000000u;
    uint32_t m_nextPendingId = FIRST_PENDING_ID;

    std::unordered_map<uint32_t, std::unique_ptr<Client>> m_clients;
    std::unordered_map<std::string, RoomClock> m_roomClocks;
    std::unordered_map<std::string, TimeVote> m_timeVotes;
    // When Pierre last danced in a room.
    std::unordered_map<std::string, uint64_t> m_lastDanceMs;
    std::unordered_map<std::string, RoomWorld> m_worlds;

    std::string m_statePath;
    uint64_t m_lastSaveMs = 0;
    bool m_saveRequested = false;
    std::future<bool> m_writer;

    // --one-room: the room of the last room owner that joined, empty before one did.
    bool m_oneRoom = false;
    Terminal m_terminal;
    // The players that the host made admins, by their session: a name can be copied, and
    // the session is a secret that comes back with a lost connection.
    struct Admin {
        std::string room;
        std::string name;
    };
    std::unordered_map<std::string, Admin> m_admins;
    // Picked with /room. Empty: see FindTerminalRoom.
    std::string m_terminalRoom;
    std::string m_ownerKey;
    // True when this handshake may pick the room for everybody.
    bool IsRoomOwner(const Client& client, const nlohmann::json& handshake) const;
    uint64_t m_voteMs;
    std::string m_ownerRoom;
};

} // namespace MMOnline

#endif // MM_ONLINE_SERVER_H
