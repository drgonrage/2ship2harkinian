#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Server.hpp"

int main(int argc, char** argv) {
    int port = 21051;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--help") == 0) {
            printf("Usage: MMOnlineServer [--port <number>]\n");
            return 0;
        }
    }

    MMOnline::Server server(port);
    return server.Run();
}
