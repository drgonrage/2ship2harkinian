#ifndef MM_ONLINE_SERVER_H
#define MM_ONLINE_SERVER_H

#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "sox.hpp"

namespace MMOnline {

struct Client {
    uint32_t id = 0;
    SoxHandle socket = INVALID_SOCKET;
    std::string recvBuffer;
    std::string sendBuffer;
    std::string room = "default";
    nlohmann::json state = nlohmann::json::object();
    time_t connectedAt = 0;
    time_t lastReceivedAt = 0;
    bool handshaken = false;
    // From the last TIME_STATE packet. A paused client must not stop the room
    // clock while another client still plays.
    bool paused = true;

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
};

class Server {
  public:
    explicit Server(int port);
    ~Server();

    int Run();

  private:
    void AcceptClients();
    void PollClients();
    void ReadClient(Client& client);
    void FlushClient(Client& client);
    void ProcessFrames(Client& client);
    void HandlePacket(Client& client, nlohmann::json& payload);
    void Disconnect(Client& client, const std::string& reason);
    void ReapClients();

    void Send(Client& client, nlohmann::json payload);
    void BroadcastState(const std::string& room);
    void BroadcastToRoom(const std::string& room, nlohmann::json payload, uint32_t exceptId = 0);

    // Smallest handshaken client id in the room. Its clock wins.
    uint32_t LowestClientIdInRoom(const std::string& room) const;
    // Sends the room clock to one client. Does nothing without a clock.
    void SendWorldTime(Client& client);
    void BroadcastWorldTime(const std::string& room);
    // Advances every room clock by the game rate. Stops a clock only when all
    // loaded clients in that room are paused.
    void TickClocks();
    bool RoomAllPaused(const std::string& room) const;

    int m_port;
    SoxHandle m_listenSocket = INVALID_SOCKET;
    bool m_running = false;
    uint32_t m_nextClientId = 1;
    uint32_t m_nextPendingId = 0x80000000u;

    std::unordered_map<uint32_t, std::unique_ptr<Client>> m_clients;
    std::unordered_map<std::string, RoomClock> m_roomClocks;
};

} // namespace MMOnline

#endif // MM_ONLINE_SERVER_H
