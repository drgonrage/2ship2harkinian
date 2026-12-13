#include "Network.h"

#include <chrono>
#include <cstring>

namespace {
constexpr int RECV_CHUNK = 8192;
constexpr int CONNECT_RETRY_SECONDS = 2;

void AppendLength(std::string& out, uint32_t length) {
    out.push_back((char)(length & 0xFF));
    out.push_back((char)((length >> 8) & 0xFF));
    out.push_back((char)((length >> 16) & 0xFF));
    out.push_back((char)((length >> 24) & 0xFF));
}

uint32_t ReadLength(const unsigned char* data) {
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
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

    if (!soxResolveHost(host, &m_address) || m_address == nullptr) {
        disconnectReason = std::string("Cannot resolve host ") + host;
        return;
    }

    m_port = port;
    m_stopRequested = false;
    isEnabled = true;

    m_thread = std::thread(&Network::ThreadMain, this);
}

void Network::Disable() {
    if (!isEnabled) {
        return;
    }

    m_stopRequested = true;

    if (m_thread.joinable()) {
        m_thread.join();
    }

    CloseConnection("Disable()");
    isEnabled = false;

    if (m_address != nullptr) {
        soxReleaseAddress(m_address);
        m_address = nullptr;
    }
}

void Network::SendJsonToRemote(nlohmann::json payload) {
    std::string text = payload.dump();
    std::string frame;
    frame.reserve(text.size() + 4);
    AppendLength(frame, (uint32_t)text.size());
    frame += text;

    std::lock_guard<std::mutex> lock(m_sendMutex);
    m_sendQueue.push_back(std::move(frame));
}

void Network::ThreadMain() {
    while (!m_stopRequested) {
        if (!isConnected) {
            if (TryConnect()) {
                isConnected = true;
                m_recvBuffer.clear();
                OnConnected();
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                continue;
            }
        }

        ReadAvailable();
        FlushSendQueue();

        if (!isConnected) {
            continue;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    CloseConnection("Stopped");
}

bool Network::TryConnect() {
    time_t now = time(nullptr);
    if (now - m_lastConnectAttempt < CONNECT_RETRY_SECONDS && m_lastConnectAttempt != 0) {
        return false;
    }
    m_lastConnectAttempt = now;

    if (m_address == nullptr) {
        return false;
    }

    SoxHandle socket = soxCreateTcpSocket(m_address);
    if (socket == INVALID_SOCKET) {
        return false;
    }

    soxUnblockSocket(socket);
    soxDisableNagle(socket);
    soxEnableKeepAlive(socket);

    if (!soxTcpConnect(socket, m_address, m_port)) {
        int err = soxLastError();
        bool inProgress = err == EINPROGRESS || err == EWOULDBLOCK;
#if defined(_WIN32) || defined(WIN32)
        inProgress = err == WSAEWOULDBLOCK;
#endif
        if (!inProgress) {
            soxCloseSocket(socket);
            return false;
        }

        // Wait up to 3 seconds for the handshake to finish.
        for (int i = 0; i < 300; i++) {
            if (m_stopRequested) {
                soxCloseSocket(socket);
                return false;
            }
            if (soxTcpConnected(socket)) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        if (!soxTcpConnected(socket)) {
            soxCloseSocket(socket);
            return false;
        }
    }

    m_socket = socket;
    return true;
}

void Network::ReadAvailable() {
    if (m_socket == INVALID_SOCKET) {
        return;
    }

    for (;;) {
        char chunk[RECV_CHUNK];
        int got = soxTcpRead(m_socket, chunk, sizeof(chunk));

        if (got > 0) {
            m_recvBuffer.append(chunk, (size_t)got);
            DeliverFrames();
            continue;
        }

        if (got == 0) {
            CloseConnection("Peer closed the connection");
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
        CloseConnection("Read error " + std::to_string(err));
        return;
    }
}

void Network::DeliverFrames() {
    for (;;) {
        if (m_recvBuffer.size() < 4) {
            return;
        }

        uint32_t length = ReadLength(reinterpret_cast<const unsigned char*>(m_recvBuffer.data()));
        if (m_recvBuffer.size() < (size_t)length + 4) {
            return;
        }

        std::string text = m_recvBuffer.substr(4, length);
        m_recvBuffer.erase(0, (size_t)length + 4);

        nlohmann::json payload;
        try {
            payload = nlohmann::json::parse(text);
        } catch (const std::exception&) {
            continue;
        }

        OnIncomingJson(payload);
    }
}

void Network::FlushSendQueue() {
    std::vector<std::string> queue;
    {
        std::lock_guard<std::mutex> lock(m_sendMutex);
        queue.swap(m_sendQueue);
    }

    if (queue.empty()) {
        return;
    }

    if (m_socket == INVALID_SOCKET || !isConnected) {
        return;
    }

    for (const std::string& frame : queue) {
        size_t sent = 0;
        while (sent < frame.size()) {
            int wrote = soxTcpWrite(m_socket, frame.data() + sent, frame.size() - sent);
            if (wrote > 0) {
                sent += (size_t)wrote;
                continue;
            }

            int err = soxLastError();
            if (err == EWOULDBLOCK) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
#if !defined(_WIN32) && !defined(WIN32)
            if (err == EINTR) {
                continue;
            }
#endif
            CloseConnection("Write error " + std::to_string(err));
            return;
        }
    }
}

void Network::CloseSocket() {
    if (m_socket != INVALID_SOCKET) {
        soxCloseSocket(m_socket);
        m_socket = INVALID_SOCKET;
    }
}

void Network::CloseConnection(const std::string& reason) {
    bool wasConnected = isConnected;
    isConnected = false;
    CloseSocket();
    m_recvBuffer.clear();

    {
        std::lock_guard<std::mutex> lock(m_sendMutex);
        m_sendQueue.clear();
    }

    if (wasConnected) {
        disconnectReason = reason;
        OnDisconnected();
    }
}
