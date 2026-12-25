// From the repo root, in bash:
// c++ -std=c++20 -pthread -O1 -Iserver/src -Imm/2s2h/Network server/test/client_network_test.cpp mm/2s2h/Network/{Network,FrameCodec,sox}.cpp -lz -o /tmp/client-test && /tmp/client-test
#include "Network.h"

#ifdef NDEBUG
#error Run this test with assertions enabled
#endif
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;

template <class Predicate> static void WaitFor(Predicate ready) {
    auto deadline = Clock::now() + 6s;
    while (!ready()) {
        assert(Clock::now() < deadline);
        std::this_thread::sleep_for(1ms);
    }
}

struct Client : Network {
    using Network::GetQueueStats;
    using Network::PollConnection;
    using Network::TakeIncoming;

    std::thread::id gameThread = std::this_thread::get_id();
    std::string transitions;

    void OnConnected() override {
        assert(std::this_thread::get_id() == gameThread && isConnected);
        transitions += '+';
        SendJsonToRemote({ { "type", "HANDSHAKE" } });
    }
    void OnDisconnected() override {
        assert(std::this_thread::get_id() == gameThread && !isConnected);
        transitions += '-';
    }
};

struct Peer {
    SoxHandle socket = INVALID_SOCKET;
    FrameCodec codec;
    std::string buffer;

    explicit Peer(SoxHandle listener) {
        WaitFor([&] { return (socket = soxTcpAccept(listener)) != INVALID_SOCKET; });
        assert(soxUnblockSocket(socket));
    }
    ~Peer() {
        soxCloseSocket(socket);
    }

    void Send(const std::vector<Json>& packets) {
        std::string bytes;
        for (auto& packet : packets) {
            codec.AppendFrame(bytes, packet.dump(), true);
        }
        size_t sent = 0;
        WaitFor([&] {
            int n = soxTcpWrite(socket, bytes.data() + sent, bytes.size() - sent);
            if (n > 0) {
                sent += n;
            }
            return sent == bytes.size();
        });
    }

    Json Read() {
        std::string text, error;
        WaitFor([&] {
            char chunk[65536];
            int n = soxTcpRead(socket, chunk, sizeof(chunk));
            if (n > 0) {
                buffer.append(chunk, n);
            }
            auto result = codec.TakeFrame(buffer, text, error);
            assert(result != FrameCodec::Result::Error);
            return result == FrameCodec::Result::Frame;
        });
        return Json::parse(text);
    }
};

static void BlockWrites(Client& client, const Json& large) {
    for (int i = 0; i < 9; ++i) {
        client.SendJsonToRemote(large);
    }
    WaitFor([&] { return client.GetQueueStats().blockedWrites > 0; });
}

int main() {
    SoxHandle listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int window = 8192;
    assert(setsockopt(listener, SOL_SOCKET, SO_RCVBUF, (const char*)&window, sizeof(window)) == 0);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(local);
    assert(bind(listener, (sockaddr*)&local, len) == 0);
    assert(getsockname(listener, (sockaddr*)&local, &len) == 0);
    assert(listen(listener, 1) == 0 && soxUnblockSocket(listener));

    std::mt19937 rng(42);
    std::string data(768 * 1024, ' ');
    for (char& ch : data) {
        ch = '0' + rng() % 40;
    }
    const Json large{ { "type", "WORLD_STATE" }, { "data", data } };
    Client client;
    size_t bytes;
    client.Enable("127.0.0.1", ntohs(local.sin_port));
    {
        Peer peer(listener);
        WaitFor([&] {
            client.PollConnection();
            return client.isConnected.load();
        });
        assert(peer.Read()["type"] == "HANDSHAKE");
        BlockWrites(client, large);

        // Delay both consumers. The worker must keep decoding even while its
        // send buffer is full. Events and distinct recipients must survive.
        std::vector<Json> burst{
            { { "type", "PLAYER_UPDATE" }, { "shotEvents", { 1 } } },
            { { "type", "PLAYER_UPDATE" }, { "targetClientId", 2 } },
            { { "type", "ENEMY_UPDATE" }, { "carried", true }, { "enemies", Json::array() } },
            { { "type", "ENEMY_DEATH" } },
        };
        auto expected = burst;
        for (int i = 0; i < 100; ++i) {
            for (auto type : { "PLAYER_UPDATE", "NPC_UPDATE", "ENEMY_UPDATE" }) {
                burst.push_back({ { "type", type }, { "seq", i } });
                if (i >= 96) {
                    expected.push_back(burst.back());
                }
            }
        }
        peer.Send(burst);
        for (auto& packet : burst) {
            client.SendJsonToRemote(packet);
        }
        WaitFor([&] { return client.GetQueueStats().skippedIncoming == 288; });
        assert(client.GetQueueStats().skippedOutgoing == 288);
        Json packet;
        for (auto& wanted : expected) {
            assert(client.TakeIncoming(packet, bytes) && packet == wanted && bytes == wanted.dump().size());
        }
        assert(!client.TakeIncoming(packet, bytes));

        // Resume halfway through a compressed frame. Decode every byte in order.
        for (int i = 0; i < 9; ++i) {
            assert(peer.Read() == large);
        }
        for (auto& wanted : expected) {
            assert(peer.Read() == wanted);
        }
        peer.Send({ { { "type", "OLD_SESSION" } } });
        WaitFor([&] { return client.GetQueueStats().incoming == 1; });
    }

    // Miss the entire disconnect interval, as if the game paused in a menu.
    {
        Peer peer(listener);
        peer.Send({ { { "type", "NEW_SESSION" } } });
        WaitFor([&] { return client.GetQueueStats().incoming == 1; });
        Json packet;
        assert(!client.TakeIncoming(packet, bytes));
        client.SendJsonToRemote({ { "type", "STALE" } });
        client.PollConnection();
        assert(client.transitions == "+-+" && peer.Read()["type"] == "HANDSHAKE");
        assert(client.TakeIncoming(packet, bytes) && packet["type"] == "NEW_SESSION");

        // The last event displaces a replaceable snapshot at the count limit.
        std::vector<Json> full(512, Json{ { "type", "WORLD_ITEM" } });
        full.insert(full.begin(), Json{ { "type", "NPC_UPDATE" } });
        peer.Send(full);
        WaitFor([&] { return client.GetQueueStats().skippedIncoming == 1; });
        assert(client.GetQueueStats().incoming == 512);
        // A queue made entirely of reliable events must fail explicitly.
        peer.Send({ { { "type", "ENEMY_DEATH" } } });
        WaitFor([&] {
            client.PollConnection();
            return !client.isConnected.load();
        });
        assert(client.disconnectReason == "Incoming event queue full");
    }
    {
        Peer peer(listener);
        WaitFor([&] {
            client.PollConnection();
            return client.isConnected.load();
        });
        assert(peer.Read()["type"] == "HANDSHAKE");
        BlockWrites(client, large);
        // Overflow the byte budget while the worker has a partial write.
        for (int i = 0; i < 12; ++i) {
            client.SendJsonToRemote(large);
        }
        WaitFor([&] {
            client.PollConnection();
            return !client.isConnected.load();
        });
        assert(client.disconnectReason == "Outgoing event queue full");
        auto start = Clock::now();
        client.Disable();
        assert(Clock::now() - start < 500ms); // interrupt the reconnect delay
    }
    {
        client.Enable("127.0.0.1", ntohs(local.sin_port));
        Peer peer(listener);
        WaitFor([&] {
            client.PollConnection();
            return client.isConnected.load();
        });
        assert(peer.Read()["type"] == "HANDSHAKE");
        BlockWrites(client, large);
        auto start = Clock::now();
        client.Disable();
        assert(Clock::now() - start < 500ms);
        assert(client.transitions == "+-+-+-+-");
    }
    {
        // The server refuses the handshake and closes at once, before the game thread
        // looks at the queue. The reason must survive, and the retry must slow down.
        client.Enable("127.0.0.1", ntohs(local.sin_port));
        {
            Peer peer(listener);
            peer.Send({ { { "type", "SERVER_MESSAGE" }, { "message", "Version X is required" } } });
        }
        WaitFor([&] {
            client.PollConnection();
            return client.isRefused;
        });
        assert(!client.isConnected && client.disconnectReason == "Version X is required");
        auto start = Clock::now();
        while (Clock::now() - start < 2500ms) { // the normal retry comes after 2 seconds
            assert(soxTcpAccept(listener) == INVALID_SOCKET);
            std::this_thread::sleep_for(10ms);
        }
        start = Clock::now();
        client.Disable();
        assert(Clock::now() - start < 500ms); // interrupt the long delay too

        // A message after the server accepted the client is no refusal.
        client.Enable("127.0.0.1", ntohs(local.sin_port));
        assert(!client.isRefused);
        {
            Peer peer(listener);
            peer.Send({ { { "type", "ALL_CLIENT_STATE" } },
                        { { "type", "SERVER_MESSAGE" }, { "message", "Unknown packet type" } } });
        }
        Peer again(listener); // the normal retry
        WaitFor([&] {
            client.PollConnection();
            return client.isConnected.load();
        });
        assert(!client.isRefused);
        client.Disable();
    }
    soxCloseSocket(listener);
    std::puts("Client congestion, ordering, reconnect, refusal, overflow and shutdown passed");
}
