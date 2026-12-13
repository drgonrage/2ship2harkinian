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

    bool Connected() const {
        return socket != INVALID_SOCKET;
    }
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

    int m_port;
    SoxHandle m_listenSocket = INVALID_SOCKET;
    bool m_running = false;
    uint32_t m_nextClientId = 1;
    uint32_t m_nextPendingId = 0x80000000u;

    std::unordered_map<uint32_t, std::unique_ptr<Client>> m_clients;
};

} // namespace MMOnline

#endif // MM_ONLINE_SERVER_H
