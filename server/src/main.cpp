#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "Server.hpp"

// The server folder, set by CMake. The clock file lives there, so a clean
// rebuild does not reset the clock.
#ifndef MMONLINE_SERVER_DIR
#define MMONLINE_SERVER_DIR "."
#endif

namespace {
volatile std::sig_atomic_t sStop = 0;

void OnStopSignal(int) {
    sStop = 1;
}
} // namespace

bool MMOnline::StopRequested() {
    return sStop != 0;
}

int main(int argc, char** argv) {
    std::signal(SIGINT, OnStopSignal);
    std::signal(SIGTERM, OnStopSignal);
#ifdef SIGBREAK
    // Windows: MMSteamLink stops the server with Ctrl+Break.
    std::signal(SIGBREAK, OnStopSignal);
#endif

    int port = 21051;
    std::string statePath = std::string(MMONLINE_SERVER_DIR) + "/mmo_server_state.json";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--state") == 0 && i + 1 < argc) {
            statePath = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0) {
            printf("Usage: MMOnlineServer [--port <number>] [--state <file>]\n");
            printf("  --state  JSON file for the room clocks (default: %s)\n", statePath.c_str());
            return 0;
        }
    }

    MMOnline::Server server(port, statePath);
    return server.Run();
}
