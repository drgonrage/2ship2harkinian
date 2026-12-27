#include "Network.h"
#include "TlsStream.h"
#ifndef _WIN32
#include <signal.h>
#endif

#include <algorithm>
#include <chrono>
#include <iterator>
#include <utility>

namespace {
constexpr int RECV_CHUNK = 8192;
using namespace std::chrono_literals;
constexpr size_t MAX_QUEUE_BYTES = 2 * FrameCodec::MAX_FRAME;
constexpr size_t MAX_MESSAGES = 512;
constexpr int MAX_FRAMES_PER_PASS = 32;
constexpr int MAX_READS_PER_PASS = 8;
constexpr size_t MAX_WRITE_PER_PASS = 128 * 1024;
constexpr auto RETRY_DELAY = 2s;
// Another try gives the same answer until somebody updates the server.
constexpr auto REFUSED_RETRY_DELAY = 30s;

bool RetrySocketOperation(int error) {
#ifdef _WIN32
    return error == WSAEWOULDBLOCK || error == WSAEINTR;
#else
    return error == EWOULDBLOCK || error == EAGAIN || error == EINTR;
#endif
}

// Starts the socket library once and stops it at exit. Windows needs this.
struct SocketLibrary {
    SocketLibrary() {
        soxInitialize();
    }
    ~SocketLibrary() {
        soxCleanup();
    }
} sSocketLibrary;
} // namespace

Network::~Network() {
    Disable();
}

void Network::Enable(const char* host, uint16_t port) {
    if (isEnabled) {
        return;
    }

    disconnectReason.clear();

    m_tlsHost.clear();
    m_tlsFingerprint.clear();
    if (std::string(host).rfind("tls://", 0) == 0) {
        // tls://name#fingerprint: the server prints it when it made its own certificate.
        m_tlsHost = host + 6;
        const size_t mark = m_tlsHost.find('#');
        if (mark != std::string::npos) {
            for (unsigned char c : m_tlsHost.substr(mark + 1)) {
                if (c != ' ')
                    m_tlsFingerprint += (char)std::tolower(c);
            }
            m_tlsHost.resize(mark);
            if (m_tlsFingerprint.size() != 64 ||
                m_tlsFingerprint.find_first_not_of("0123456789abcdef") != std::string::npos) {
                disconnectReason = "The part after # in Host is not complete. Copy the whole address of the server";
                return;
            }
        }
        host = m_tlsHost.c_str();
        if (!*host) {
            disconnectReason = "TLS needs a server name";
            return;
        }
#ifndef MMO_OPENSSL
        disconnectReason = "TLS is unavailable in this build";
        return;
#endif
    }
    if (!soxResolveHost(host, &m_address) || m_address == nullptr) {
        disconnectReason = std::string("Cannot resolve host ") + host;
        return;
    }

    m_port = port;
    isRefused = false;
    m_refused = false;
    m_stopRequested = false;
    isEnabled = true;

    m_thread = std::thread(&Network::ThreadMain, this);
}

void Network::Disable() {
    if (!isEnabled) {
        return;
    }

    {
        std::lock_guard lock(m_mutex);
        m_stopRequested = true;
    }
    m_wake.notify_one();
    m_thread.join();
    PollConnection();
    isEnabled = false;
    soxReleaseAddress(m_address);
    m_address = nullptr;
}

void Network::PollConnection() {
    bool open;
    {
        std::lock_guard lock(m_mutex);
        if (m_session == m_generation) {
            return;
        }
        m_session = m_generation;
        disconnectReason = m_closeReason;
        isRefused = m_refused;
        open = m_open;
    }

    // Even if both transitions happened between ticks, clean up the old
    // actors before building a handshake from the current game state.
    if (isConnected.exchange(false)) {
        OnDisconnected();
    }
    if (open) {
        disconnectReason.clear();
        isConnected = true;
        OnConnected();
    }
}

Network::Snapshot Network::Classify(const nlohmann::json& payload) {
    Snapshot key;
    const auto& type = payload.at("type");
    if (type == "NPC_UPDATE") {
        key.kind = Snapshot::Npc;
    } else if (type == "ENEMY_UPDATE" && !payload.contains("carried") && !payload.contains("bossEffects")) {
        key.kind = Snapshot::Enemy;
    } else if (type == "PLAYER_UPDATE") {
        // These player packets also carry actions that the next pose cannot reproduce.
        for (const char* field : { "shotEvents", "sfx", "note", "song", "door", "cutscene", "cutsceneExit", "text",
                                   "push", "boss", "minibosses", "goneHeads", "ruins" }) {
            if (payload.contains(field)) {
                return {};
            }
        }
        key.kind = Snapshot::Player;
    } else {
        return {};
    }
    key.sender = payload.value("clientId", 0u);
    key.target = payload.value("targetClientId", 0u);
    key.scene = payload.value("sceneNum", -1);
    key.room = payload.value("roomNum", -1);
    key.form = payload.value("form", -1);
    key.frozen = payload.value("frozen", 0);
    return key;
}

template <class T> bool Network::Queue<T>::Push(T data, size_t size, Snapshot snapshot) {
    // Keep a short burst for interpolation. Remove old samples in place so
    // events between them stay ordered and precede the newest position.
    if (snapshot.kind != Snapshot::Event && entries.size() >= 4) {
        int matches = 0;
        for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
            if (it->snapshot == snapshot && ++matches == 4) {
                bytes -= it->bytes;
                entries.erase(std::prev(it.base()));
                ++skipped;
                break;
            }
        }
    }

    while (entries.size() >= MAX_MESSAGES || bytes + size > MAX_QUEUE_BYTES) {
        auto stale = std::find_if(entries.begin(), entries.end(),
                                  [](const Entry& e) { return e.snapshot.kind != Snapshot::Event; });
        if (stale == entries.end()) {
            if (snapshot.kind == Snapshot::Event) {
                return false; // reconnect instead of silently losing ordered events
            }
            ++skipped;
            return true;
        }
        bytes -= stale->bytes;
        entries.erase(stale);
        ++skipped;
    }
    entries.push_back({ std::move(data), size, snapshot });
    bytes += size;
    return true;
}

template <class T> T Network::Queue<T>::Pop() {
    auto& first = entries.front();
    bytes -= first.bytes;
    T data = std::move(first.data);
    entries.pop_front();
    return data;
}

Network::QueueStats Network::GetQueueStats() {
    std::lock_guard lock(m_mutex);
    return { m_incoming.entries.size(), m_sendQueue.entries.size(), m_incoming.bytes, m_sendQueue.bytes,
             m_incoming.skipped,        m_sendQueue.skipped,        m_blockedWrites };
}

void Network::SendJsonToRemote(const nlohmann::json& payload) {
    if (!isConnected) {
        return;
    }
    Snapshot snapshot = Classify(payload);
    std::string text = payload.dump();
    size_t size = text.size();
    std::lock_guard lock(m_mutex);
    if (!m_open || m_session != m_generation || m_overflow) {
        return;
    }
    m_overflow = size > FrameCodec::MAX_FRAME ||
                 !m_sendQueue.Push(
                     { std::move(text), payload.at("type") != "HANDSHAKE" && payload.at("type") != "PROFILE_AUTH" },
                     size, snapshot);
}

bool Network::TakeIncoming(nlohmann::json& payload, size_t& bytes) {
    std::lock_guard lock(m_mutex);
    if (m_session != m_generation || m_incoming.entries.empty()) {
        return false;
    }
    bytes = m_incoming.entries.front().bytes;
    payload = m_incoming.Pop();
    return true;
}

void Network::ThreadMain() {
#ifndef _WIN32
    // OpenSSL writes to the socket without MSG_NOSIGNAL.
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &blocked, nullptr);
#endif
    while (!m_stopRequested) {
        if (m_socket == INVALID_SOCKET && TryConnect()) {
            m_codec.Reset();
            m_accepted = false;
            m_serverMessage.clear();
            std::lock_guard lock(m_mutex);
            m_open = true;
            ++m_generation;
        }

        if (m_socket != INVALID_SOCKET) {
            ReadAvailable();
        }
        if (m_socket != INVALID_SOCKET && !m_stopRequested) {
            FlushSendQueue();
        }
        if (m_socket == INVALID_SOCKET) {
            std::unique_lock lock(m_mutex);
            const auto delay = m_refused ? REFUSED_RETRY_DELAY : RETRY_DELAY;
            m_wake.wait_for(lock, delay, [this] { return m_stopRequested.load(); });
        } else {
            std::this_thread::sleep_for(2ms);
        }
    }
    CloseConnection("Stopped");
}

bool Network::TryConnect() {
    SoxHandle socket = soxCreateTcpSocket(m_address);
    if (socket == INVALID_SOCKET) {
        return false;
    }
    if (!soxUnblockSocket(socket)) {
        soxCloseSocket(socket);
        return false;
    }
    soxDisableNagle(socket);
    soxEnableKeepAlive(socket);

    if (!soxTcpConnect(socket, m_address, m_port)) {
        int error = soxLastError();
#ifdef _WIN32
        bool pending = error == WSAEWOULDBLOCK;
#else
        bool pending = error == EINPROGRESS || error == EWOULDBLOCK;
#endif
        int status = 0;
        for (int i = 0; pending && !m_stopRequested && i < 300; ++i) {
            status = soxTcpConnectStatus(socket);
            if (status != 0) {
                break;
            }
            std::this_thread::sleep_for(10ms);
        }
        if (status != 1) {
            soxCloseSocket(socket);
            return false;
        }
    }
    m_socket = socket;
    if (!m_tlsHost.empty()) {
        m_tls = std::make_shared<TlsStream>();
        m_accepted = false;
        m_serverMessage.clear();
        if (m_tls->Connect(socket, m_tlsHost, m_tlsFingerprint)) {
            for (int i = 0; !m_stopRequested && i < 500; ++i) {
                int result = m_tls->Handshake();
                if (result > 0)
                    return true;
                if (!result)
                    break;
                std::this_thread::sleep_for(10ms);
            }
        }
        m_serverMessage = m_tlsFingerprint.empty()
                              ? "TLS failed. Enter the whole address that the server shows, with the part after #"
                              : "TLS failed. The server has another certificate than the address in Host, or no TLS";
        CloseConnection(m_serverMessage);
        return false;
    }
    return true;
}

void Network::ReadAvailable() {
    int reads = 0;
    for (int i = 0; i < MAX_FRAMES_PER_PASS && !m_stopRequested;) {
        std::string text, error;
        auto result = m_codec.TakeFrame(m_recvBuffer, text, error);
        if (result == FrameCodec::Result::Incomplete) {
            if (++reads > MAX_READS_PER_PASS) {
                return;
            }
            char chunk[RECV_CHUNK];
            int got = m_tls ? m_tls->Read(chunk, sizeof(chunk)) : soxTcpRead(m_socket, chunk, sizeof(chunk));
            if (got > 0) {
                m_recvBuffer.append(chunk, (size_t)got);
                continue;
            }
            if (got == 0) {
                CloseConnection("Peer closed the connection");
            } else {
                int err = soxLastError();
                if (!RetrySocketOperation(err)) {
                    CloseConnection("Read error " + std::to_string(err));
                }
            }
            return;
        }
        if (result == FrameCodec::Result::Error) {
            CloseConnection("Bad data from the server: " + error);
            return;
        }
        ++i;
        try {
            auto payload = nlohmann::json::parse(text);
            if (!payload.contains("type") || !payload["type"].is_string()) {
                continue;
            }
            if (!m_accepted) {
                // Closing the connection empties the queue, often before the game
                // thread has seen the message. Keep it for the close reason.
                if (payload["type"] == "SERVER_MESSAGE") {
                    m_serverMessage = payload.value("message", std::string());
                } else if (payload["type"] == "ALL_CLIENT_STATE") {
                    m_accepted = true;
                }
            }
            if (payload["type"] == "HEARTBEAT") {
                // The game thread only sees it at its next tick, up to 50 ms later.
                payload["receivedMs"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now().time_since_epoch())
                                            .count();
            }
            Snapshot snapshot = Classify(payload);
            std::lock_guard lock(m_mutex);
            m_refused = m_refused && !m_accepted;
            if (m_incoming.Push(std::move(payload), text.size(), snapshot)) {
                continue;
            }
        } catch (const nlohmann::json::exception&) { continue; }
        CloseConnection("Incoming event queue full");
        return;
    }
}

void Network::FlushSendQueue() {
    size_t budget = MAX_WRITE_PER_PASS;
    for (int i = 0; i < MAX_FRAMES_PER_PASS && budget && !m_stopRequested; ++i) {
        Outgoing message;
        {
            std::unique_lock lock(m_mutex);
            if (m_overflow) {
                lock.unlock();
                CloseConnection("Outgoing event queue full");
                return;
            }
            if (m_frame.empty()) {
                if (m_sendQueue.entries.empty()) {
                    return;
                }
                message = m_sendQueue.Pop();
            }
        }
        if (m_frame.empty()) {
            // Once encoded, this frame is part of the continuous deflate stream.
            m_codec.AppendFrame(m_frame, message.text, message.compress);
            m_lastProgress = std::chrono::steady_clock::now();
        }

        size_t size = std::min(budget, m_frame.size() - m_sent);
        int wrote =
            m_tls ? m_tls->Write(m_frame.data() + m_sent, size) : soxTcpWrite(m_socket, m_frame.data() + m_sent, size);
        if (wrote <= 0) {
            int error = soxLastError();
            if (wrote == 0 || !RetrySocketOperation(error)) {
                CloseConnection("Write error " + std::to_string(error));
            } else if (std::chrono::steady_clock::now() - m_lastProgress >= 5s) {
                CloseConnection("Send stalled for 5 seconds");
            } else {
                std::lock_guard lock(m_mutex);
                ++m_blockedWrites;
            }
            return; // resume this frame after servicing incoming packets
        }

        m_lastProgress = std::chrono::steady_clock::now();
        m_sent += (size_t)wrote;
        budget -= (size_t)wrote;
        if (m_sent == m_frame.size()) {
            m_frame.clear();
            m_sent = 0;
        }
    }
}

void Network::CloseConnection(const std::string& reason) {
    if (m_socket == INVALID_SOCKET) {
        return;
    }
    m_tls.reset();
    soxCloseSocket(m_socket);
    m_socket = INVALID_SOCKET;
    m_recvBuffer.clear();
    m_frame.clear();
    m_sent = 0;
    // Release parsed JSON outside the lock. A large backlog should not
    // stall the game thread while it checks the connection.
    Queue<nlohmann::json> incoming;
    Queue<Outgoing> outgoing;
    std::lock_guard lock(m_mutex);
    m_open = false;
    ++m_generation;
    m_refused = !m_accepted && !m_serverMessage.empty() && !m_stopRequested;
    m_closeReason = m_refused ? m_serverMessage : reason;
    std::swap(outgoing, m_sendQueue);
    std::swap(incoming, m_incoming);
    m_overflow = false;
    m_blockedWrites = 0;
}
