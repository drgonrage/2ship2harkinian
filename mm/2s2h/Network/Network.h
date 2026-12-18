#ifndef MM_NETWORK_H
#define MM_NETWORK_H
#ifdef __cplusplus

#include <atomic>
#include <cstdint>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "FrameCodec.h"
#include "sox.hpp"

// Threaded TCP client that exchanges newline-free JSON documents.
//
// Every message on the wire is: 4 byte little endian length, then that many
// bytes of JSON text, mostly compressed (see FrameCodec.h). The receive thread
// never touches game state. It parses the JSON and hands whole payloads to the game thread through the virtual
// OnIncomingJson(), which subclasses must forward to their own queue.
class Network {
  public:
    virtual ~Network();

    bool isEnabled = false;
    std::atomic<bool> isConnected{ false };
    std::string disconnectReason;

    void Enable(const char* host, uint16_t port);
    void Disable();

    void SendJsonToRemote(nlohmann::json payload);

    // Called from the network thread.
    virtual void OnIncomingJson(nlohmann::json payload) {}
    virtual void OnConnected() {}
    virtual void OnDisconnected() {}

  private:
    void ThreadMain();
    bool TryConnect();
    void ReadAvailable();
    // False when the connection was closed.
    bool DeliverFrames();
    void FlushSendQueue();
    void CloseConnection(const std::string& reason);
    void CloseSocket();

    SoxHandle m_socket = INVALID_SOCKET;
    struct addrinfo* m_address = nullptr;
    uint16_t m_port = 0;

    std::thread m_thread;
    std::atomic<bool> m_stopRequested{ false };

    std::mutex m_sendMutex;
    struct OutgoingMessage {
        std::string text;
        bool compress = true;
    };
    std::vector<OutgoingMessage> m_sendQueue;
    // Only the network thread uses it.
    FrameCodec m_codec;

    std::string m_recvBuffer;
    time_t m_lastConnectAttempt = 0;
};

#endif // __cplusplus
#endif // MM_NETWORK_H
