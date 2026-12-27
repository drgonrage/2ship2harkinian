// profiles_test.py builds this and runs it against a real server.
// Connects as the game does to the address in the first argument, and prints
// "connected" or the reason why not.
#include "Network.h"

#include <cstdio>
#include <cstdlib>

struct Client : Network {
    using Network::PollConnection;

    void OnConnected() override {
        SendJsonToRemote({ { "type", "HANDSHAKE" } });
    }
};

int main(int argc, char** argv) {
    if (argc != 3)
        return 2;
    soxInitialize();
    Client client;
    client.Enable(argv[1], (uint16_t)atoi(argv[2]));
    for (int i = 0; i < 300 && client.isEnabled && !client.isRefused; ++i) {
        client.PollConnection();
        if (client.isConnected && client.IsSecure())
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::puts(client.isConnected && client.IsSecure() ? "connected" : client.disconnectReason.c_str());
    client.Disable();
}
