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

// "tls=0" and the like. Anything else than 0 or 1 is a mistake.
bool ReadSwitch(const char* argument, bool& value) {
    const char* text = strchr(argument, '=') + 1;
    if (strcmp(text, "0") != 0 && strcmp(text, "1") != 0) {
        fprintf(stderr, "MMOnlineServer: use 0 or 1 in '%s'\n", argument);
        return false;
    }
    value = text[0] == '1';
    return true;
}
} // namespace

bool MMOnline::StopRequested() {
    return sStop != 0;
}

int main(int argc, char** argv) {
    std::signal(SIGINT, OnStopSignal);
    std::signal(SIGTERM, OnStopSignal);
#ifdef SIGPIPE
    std::signal(SIGPIPE, SIG_IGN);
#endif
#ifdef SIGBREAK
    // Windows: MMSteamLink stops the server with Ctrl+Break.
    std::signal(SIGBREAK, OnStopSignal);
#endif

    int port = 21051;
    bool oneRoom = false;
    int voteSeconds = 60;
    bool tls = true;
    const char* profileSetting = getenv("MMO_PROFILES");
    bool profiles = profileSetting == nullptr || strcmp(profileSetting, "0") != 0;
    // From the environment, because everybody on the machine can read the arguments.
    const char* ownerKey = getenv("MMO_ROOM_KEY");
    std::string statePath = std::string(MMONLINE_SERVER_DIR) + "/mmo_server_state.json";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--state") == 0 && i + 1 < argc) {
            statePath = argv[++i];
        } else if (strcmp(argv[i], "--vote-seconds") == 0 && i + 1 < argc) {
            voteSeconds = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--one-room") == 0) {
            oneRoom = true;
        } else if (strncmp(argv[i], "tls=", 4) == 0) {
            if (!ReadSwitch(argv[i], tls))
                return 1;
        } else if (strncmp(argv[i], "profiles=", 9) == 0) {
            if (!ReadSwitch(argv[i], profiles))
                return 1;
        } else if (strcmp(argv[i], "--help") == 0) {
            printf("Usage: MMOnlineServer [tls=0] [profiles=0] [--port <number>] [--state <file>] [--one-room]\n"
                   "                      [--vote-seconds <number>]\n");
            printf("  tls=0       connections and passwords without encryption\n");
            printf("  profiles=0  no logins and player saves\n");
            printf("  --state     JSON file for the room clocks (default: %s)\n", statePath.c_str());
            printf("  --one-room  everybody plays in the room of the room owner (the game of the\n"
                   "              host, which MMSteamLink starts), whatever room they have set,\n"
                   "              until they pick another room in the game. Set MMO_ROOM_KEY to the\n"
                   "              same secret for the server and the owner's game\n");
            printf("  --vote-seconds  how long a vote for a time song stays open (default: 60)\n");
            return 0;
        }
    }

    MMOnline::Server server(port, statePath, oneRoom, ownerKey != nullptr ? ownerKey : "", voteSeconds, tls, profiles);
    return server.Run();
}
