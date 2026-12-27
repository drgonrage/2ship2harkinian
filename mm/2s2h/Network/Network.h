#ifndef MM_NETWORK_H
#define MM_NETWORK_H
#ifdef __cplusplus

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "FrameCodec.h"
#include "sox.hpp"

class TlsStream;

// The worker owns the socket and both compression streams. The game thread
// observes session changes before consuming any messages from that session.
class Network {
  public:
    virtual ~Network();

    bool isEnabled = false;
    std::atomic<bool> isConnected{ false };
    std::string disconnectReason;
    // The server answered the handshake with a message and closed the connection, for
    // example because it needs another version. disconnectReason is that message. It
    // stays set until a server accepts the client or the network starts again.
    bool isRefused = false;

    void Enable(const char* host, uint16_t port);
    void Disable();
    bool IsSecure() const { return isConnected && !m_tlsHost.empty(); }
    void SendJsonToRemote(const nlohmann::json& payload);

  protected:
    virtual void OnConnected() {}
    virtual void OnDisconnected() {}
    void PollConnection();
    bool TakeIncoming(nlohmann::json& payload, size_t& bytes);
    uint32_t SessionId() const { return m_session; }

    struct QueueStats {
        size_t incoming, outgoing, incomingBytes, outgoingBytes;
        uint64_t skippedIncoming, skippedOutgoing, blockedWrites;
    };
    QueueStats GetQueueStats();

  private:
    void ThreadMain();
    bool TryConnect();
    void ReadAvailable();
    void FlushSendQueue();
    void CloseConnection(const std::string& reason);

    // Empty for events. Only snapshots for the same recipient, sender and
    // location can replace one another, before compression or after decoding.
    struct Snapshot {
        enum Kind { Event, Player, Npc, Enemy } kind = Event;
        uint32_t sender = 0, target = 0;
        int scene = -1, room = -1, form = -1, frozen = 0;
        bool operator==(const Snapshot&) const = default;
    };
    static Snapshot Classify(const nlohmann::json& payload);

    struct Outgoing {
        std::string text;
        bool compress = true;
    };

    template <class T> struct Queue {
        struct Entry {
            T data;
            size_t bytes;
            Snapshot snapshot;
        };
        std::deque<Entry> entries;
        size_t bytes = 0;
        uint64_t skipped = 0;
        bool Push(T data, size_t size, Snapshot snapshot);
        T Pop();
    };

    // Shared only under m_mutex. A reconnect invalidates both queues at once.
    std::mutex m_mutex;
    Queue<Outgoing> m_sendQueue;
    Queue<nlohmann::json> m_incoming;
    uint32_t m_generation = 0;
    bool m_open = false;
    bool m_overflow = false;
    std::string m_closeReason;
    bool m_refused = false;
    uint64_t m_blockedWrites = 0;

    uint32_t m_session = 0; // game thread's last observed generation
    std::string m_tlsHost;
    std::string m_tlsFingerprint;
    std::shared_ptr<TlsStream> m_tls;
    struct addrinfo* m_address = nullptr;
    uint16_t m_port = 0;
    std::thread m_thread;
    std::atomic<bool> m_stopRequested{ false };
    std::condition_variable m_wake;

    SoxHandle m_socket = INVALID_SOCKET;
    FrameCodec m_codec;
    // Worker only: what the server said before it accepted this connection.
    bool m_accepted = false;
    std::string m_serverMessage;
    std::string m_recvBuffer;
    std::string m_frame;
    size_t m_sent = 0;
    std::chrono::steady_clock::time_point m_lastProgress;
};

#endif // __cplusplus
#endif // MM_NETWORK_H
