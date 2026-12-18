// MMSteamLink: plays MM Online over the Steam relay.
//
// The game and the server keep talking plain TCP on 127.0.0.1. This helper
// carries those bytes between the machines through Steam's relay network, so
// nobody needs an IP address or an open port, and the Steam friends list finds
// the host.
//
//   host: runs MMOnlineServer, opens a friends-only Steam lobby, starts the game
//         on the server and lets the lobby members in. Each TCP stream of a
//         friend becomes one TCP connection to the server.
//   join: finds a lobby (friends list, Steam invite or lobby id), listens on a
//         local port, starts the game on it and sends each of its TCP streams
//         to the host.
//
// libsteam_api.so is loaded at run time and only its flat C API is used, so the
// helper builds without the Steamworks SDK. It runs as Valve's test app Spacewar
// (AppID 480, steam_appid.txt). Linux only for now.

#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// The lobby says which helper made it. A friend with another version is told so.
#define LINK_MARKER "mmsteamlink"
#define LINK_VERSION "1"
#define DEFAULT_SERVER_PORT 21051
#define DEFAULT_LOCAL_PORT 21061
#define MAX_LINKS 64
#define MAX_PAYLOAD 16384
#define HOST_SILENCE_MS 20000

// MARK: - Steam types (flat API, Linux layout)

typedef uint64_t SteamID;
typedef uint64_t SteamAPICall;
typedef int32_t HSteamPipe;

// CallbackMsg_t
typedef struct {
    int32_t user;
    int32_t callback;
    uint8_t* param;
    int32_t paramSize;
} CallbackMsg;

// SteamNetworkingIdentity is 136 bytes. Only the helpers of the library read it.
typedef struct {
    _Alignas(8) uint8_t bytes[136];
} Identity;

// The start of SteamNetworkingMessage_t.
typedef struct {
    void* data;
    int32_t size;
    uint32_t connection;
    Identity peer;
} NetMessage;

// FriendGameInfo_t
typedef struct {
    uint64_t gameId;
    uint32_t gameIp;
    uint16_t gamePort;
    uint16_t queryPort;
    SteamID lobby;
} FriendGameInfo;

enum {
    CB_GAME_LOBBY_JOIN_REQUESTED = 333,
    CB_GAME_RICH_PRESENCE_JOIN_REQUESTED = 337,
    CB_LOBBY_ENTER = 504,
    CB_LOBBY_CHAT_UPDATE = 506,
    CB_LOBBY_CREATED = 513,
    CB_API_CALL_COMPLETED = 703,
    CB_SESSION_REQUEST = 1251,
    CB_SESSION_FAILED = 1252,
};

enum {
    RESULT_OK = 1,
    RESULT_LIMIT_EXCEEDED = 25,
    LOBBY_FRIENDS_ONLY = 1,
    FRIEND_FLAG_IMMEDIATE = 4,
    SEND_RELIABLE_NO_NAGLE = 9,
    CHAT_MEMBER_LEFT = 0x2 | 0x4 | 0x8 | 0x10,
};

static struct {
    void* library;
    bool (*IsSteamRunning)(void);
    int (*InitFlat)(char* errorMessage);
    void (*Shutdown)(void);
    HSteamPipe (*GetHSteamPipe)(void);
    void (*DispatchInit)(void);
    void (*DispatchRunFrame)(HSteamPipe);
    bool (*DispatchNextCallback)(HSteamPipe, CallbackMsg*);
    void (*DispatchFreeLastCallback)(HSteamPipe);
    bool (*DispatchGetCallResult)(HSteamPipe, SteamAPICall, void*, int, int, bool*);
    void* (*SteamUser)(void);
    void* (*SteamFriends)(void);
    void* (*SteamMatchmaking)(void);
    void* (*SteamNetworkingMessages)(void);
    void* (*SteamNetworkingUtils)(void);
    SteamID (*GetSteamID)(void*);
    const char* (*GetPersonaName)(void*);
    const char* (*GetFriendPersonaName)(void*, SteamID);
    int (*GetFriendCount)(void*, int);
    SteamID (*GetFriendByIndex)(void*, int, int);
    bool (*GetFriendGamePlayed)(void*, SteamID, FriendGameInfo*);
    bool (*SetRichPresence)(void*, const char*, const char*);
    void (*ClearRichPresence)(void*);
    void (*InviteDialog)(void*, SteamID);
    SteamAPICall (*CreateLobby)(void*, int, int);
    SteamAPICall (*JoinLobby)(void*, SteamID);
    void (*LeaveLobby)(void*, SteamID);
    bool (*SetLobbyData)(void*, SteamID, const char*, const char*);
    const char* (*GetLobbyData)(void*, SteamID, const char*);
    SteamID (*GetLobbyOwner)(void*, SteamID);
    int (*GetNumLobbyMembers)(void*, SteamID);
    SteamID (*GetLobbyMemberByIndex)(void*, SteamID, int);
    int (*SendMessageToUser)(void*, const Identity*, const void*, uint32_t, int, int);
    int (*ReceiveMessagesOnChannel)(void*, int, NetMessage**, int);
    bool (*AcceptSessionWithUser)(void*, const Identity*);
    bool (*CloseSessionWithUser)(void*, const Identity*);
    void (*InitRelayNetworkAccess)(void*);
    void (*SetSteamID64)(Identity*, uint64_t);
    uint64_t (*GetSteamID64)(const Identity*);
    void (*ReleaseMessage)(NetMessage*);

    HSteamPipe pipe;
    void* user;
    void* friends;
    void* matchmaking;
    void* messages;
    void* utils;
    bool running;
} steam;

// MARK: - Options and state

typedef enum { MODE_ASK, MODE_HOST, MODE_JOIN } Mode;

static struct {
    Mode mode;
    int serverPort;
    int localPort;
    SteamID lobbyArg;
    char serverExe[PATH_MAX];
    char gameExe[PATH_MAX];
    char statePath[PATH_MAX];
    bool noServer;
    bool noGame;
    bool quietErrors;
} options = { .serverPort = DEFAULT_SERVER_PORT, .localPort = DEFAULT_LOCAL_PORT };

static char sDir[PATH_MAX];
static volatile sig_atomic_t sStop = 0;
static pid_t sServerPid = 0;
static pid_t sGamePid = 0;

// The lobby that this helper is in.
static SteamID sLobby = 0;
static SteamID sHost = 0;
static SteamAPICall sPendingCall = 0;
static bool sLobbyFailed = false;
static SteamID sInviteLobby = 0;

// One TCP stream that the relay carries. On the host it is a connection to the
// server, on a friend it is a connection from the game.
typedef struct {
    bool used;
    SteamID peer;
    uint32_t id;
    int socket;
} Link;

static Link sLinks[MAX_LINKS];
static uint32_t sNextLinkId = 1;
static int sListenSocket = -1;
static uint64_t sBytesSent = 0;
static uint64_t sBytesReceived = 0;
static int64_t sLastFromHostMs = 0;

enum { FRAME_OPEN = 1, FRAME_DATA = 2, FRAME_CLOSE = 3 };

// MARK: - Output

static int64_t NowMs(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void Say(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
}

// Without a terminal (started by Steam) the error also shows in a window.
static void Fail(const char* format, ...) {
    char text[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    fprintf(stderr, "MMSteamLink: %s\n", text);
    fflush(stderr);
    if (!options.quietErrors && !isatty(STDOUT_FILENO)) {
        pid_t pid = fork();
        if (pid == 0) {
            execlp("zenity", "zenity", "--error", "--title=MMSteamLink", "--text", text, (char*)NULL);
            execlp("kdialog", "kdialog", "--title", "MMSteamLink", "--error", text, (char*)NULL);
            _exit(127);
        }
        if (pid > 0) {
            waitpid(pid, NULL, 0);
        }
    }
}

// MARK: - Steam

static void* FindSymbol(const char* name) {
    return dlsym(steam.library, name);
}

#define NEED(field, name)                                           \
    do {                                                            \
        *(void**)(&steam.field) = FindSymbol(name);                 \
        if (steam.field == NULL) {                                  \
            Fail("libsteam_api.so is missing %s (too old?)", name); \
            return false;                                           \
        }                                                           \
    } while (0)

static bool HasAllSymbols(void* library) {
    static const char* const NAMES[] = { "SteamAPI_InitFlat", "SteamAPI_SteamNetworkingMessages_SteamAPI_v002",
                                         "SteamAPI_SteamMatchmaking_v009", "SteamAPI_SteamFriends_v018",
                                         "SteamAPI_SteamUser_v023" };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        if (dlsym(library, NAMES[i]) == NULL) {
            return false;
        }
    }
    return true;
}

// A copy of libsteam_api.so ships with many Steam games. Without one next to
// the helper, one from the Steam library that is new enough is used.
static bool FindSteamLibrary(char* path, size_t size) {
    const char* home = getenv("HOME");
    char roots[3][PATH_MAX];
    int rootCount = 0;
    if (home != NULL) {
        snprintf(roots[rootCount++], PATH_MAX, "%s/.local/share/Steam/steamapps/common", home);
        snprintf(roots[rootCount++], PATH_MAX, "%s/.steam/steam/steamapps/common", home);
    }
    for (int r = 0; r < rootCount; r++) {
        DIR* games = opendir(roots[r]);
        if (games == NULL) {
            continue;
        }
        struct dirent* game;
        while ((game = readdir(games)) != NULL) {
            if (game->d_name[0] == '.') {
                continue;
            }
            static const char* const PLACES[] = { "", "/bin", "/linux64", "/lib", "/bin/linux64" };
            for (size_t p = 0; p < sizeof(PLACES) / sizeof(PLACES[0]); p++) {
                snprintf(path, size, "%s/%s%s/libsteam_api.so", roots[r], game->d_name, PLACES[p]);
                if (access(path, R_OK) != 0) {
                    continue;
                }
                void* library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
                if (library == NULL) {
                    continue;
                }
                bool good = HasAllSymbols(library);
                dlclose(library);
                if (good) {
                    closedir(games);
                    return true;
                }
            }
        }
        closedir(games);
    }
    return false;
}

static bool LoadSteam(void) {
    char path[PATH_MAX];
    const char* forced = getenv("MMSTEAMLINK_STEAM_LIB");
    if (forced != NULL && forced[0] != '\0') {
        snprintf(path, sizeof(path), "%s", forced);
    } else {
        snprintf(path, sizeof(path), "%s/libsteam_api.so", sDir);
        if (access(path, R_OK) != 0 && !FindSteamLibrary(path, sizeof(path))) {
            Fail("libsteam_api.so was not found. Put it next to MMSteamLink (it is in the Steamworks SDK, in "
                 "redistributable_bin/linux64, and in the folder of many Steam games).");
            return false;
        }
    }
    steam.library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (steam.library == NULL) {
        Fail("Could not load %s: %s", path, dlerror());
        return false;
    }
    Say("Steam library: %s", path);

    NEED(IsSteamRunning, "SteamAPI_IsSteamRunning");
    NEED(InitFlat, "SteamAPI_InitFlat");
    NEED(Shutdown, "SteamAPI_Shutdown");
    NEED(GetHSteamPipe, "SteamAPI_GetHSteamPipe");
    NEED(DispatchInit, "SteamAPI_ManualDispatch_Init");
    NEED(DispatchRunFrame, "SteamAPI_ManualDispatch_RunFrame");
    NEED(DispatchNextCallback, "SteamAPI_ManualDispatch_GetNextCallback");
    NEED(DispatchFreeLastCallback, "SteamAPI_ManualDispatch_FreeLastCallback");
    NEED(DispatchGetCallResult, "SteamAPI_ManualDispatch_GetAPICallResult");
    NEED(SteamUser, "SteamAPI_SteamUser_v023");
    NEED(SteamFriends, "SteamAPI_SteamFriends_v018");
    NEED(SteamMatchmaking, "SteamAPI_SteamMatchmaking_v009");
    NEED(SteamNetworkingMessages, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002");
    NEED(SteamNetworkingUtils, "SteamAPI_SteamNetworkingUtils_SteamAPI_v004");
    NEED(GetSteamID, "SteamAPI_ISteamUser_GetSteamID");
    NEED(GetPersonaName, "SteamAPI_ISteamFriends_GetPersonaName");
    NEED(GetFriendPersonaName, "SteamAPI_ISteamFriends_GetFriendPersonaName");
    NEED(GetFriendCount, "SteamAPI_ISteamFriends_GetFriendCount");
    NEED(GetFriendByIndex, "SteamAPI_ISteamFriends_GetFriendByIndex");
    NEED(GetFriendGamePlayed, "SteamAPI_ISteamFriends_GetFriendGamePlayed");
    NEED(SetRichPresence, "SteamAPI_ISteamFriends_SetRichPresence");
    NEED(ClearRichPresence, "SteamAPI_ISteamFriends_ClearRichPresence");
    NEED(InviteDialog, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog");
    NEED(CreateLobby, "SteamAPI_ISteamMatchmaking_CreateLobby");
    NEED(JoinLobby, "SteamAPI_ISteamMatchmaking_JoinLobby");
    NEED(LeaveLobby, "SteamAPI_ISteamMatchmaking_LeaveLobby");
    NEED(SetLobbyData, "SteamAPI_ISteamMatchmaking_SetLobbyData");
    NEED(GetLobbyData, "SteamAPI_ISteamMatchmaking_GetLobbyData");
    NEED(GetLobbyOwner, "SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    NEED(GetNumLobbyMembers, "SteamAPI_ISteamMatchmaking_GetNumLobbyMembers");
    NEED(GetLobbyMemberByIndex, "SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex");
    NEED(SendMessageToUser, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    NEED(ReceiveMessagesOnChannel, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    NEED(AcceptSessionWithUser, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
    NEED(CloseSessionWithUser, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser");
    NEED(InitRelayNetworkAccess, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess");
    NEED(SetSteamID64, "SteamAPI_SteamNetworkingIdentity_SetSteamID64");
    NEED(GetSteamID64, "SteamAPI_SteamNetworkingIdentity_GetSteamID64");
    NEED(ReleaseMessage, "SteamAPI_SteamNetworkingMessage_t_Release");
    return true;
}

static bool StartSteam(void) {
    char appIdPath[PATH_MAX];
    snprintf(appIdPath, sizeof(appIdPath), "%s/steam_appid.txt", sDir);
    if (access(appIdPath, R_OK) != 0) {
        FILE* file = fopen(appIdPath, "w");
        if (file != NULL) {
            fputs("480\n", file);
            fclose(file);
        }
    }
    if (!LoadSteam()) {
        return false;
    }
    if (!steam.IsSteamRunning()) {
        Fail("Steam is not running. Start Steam, log in, and try again.");
        return false;
    }
    char error[1024] = { 0 };
    if (steam.InitFlat(error) != 0) {
        Fail("Steam did not start: %s", error[0] != '\0' ? error : "unknown error");
        return false;
    }
    steam.running = true;
    steam.DispatchInit();
    steam.pipe = steam.GetHSteamPipe();
    steam.user = steam.SteamUser();
    steam.friends = steam.SteamFriends();
    steam.matchmaking = steam.SteamMatchmaking();
    steam.messages = steam.SteamNetworkingMessages();
    steam.utils = steam.SteamNetworkingUtils();
    if (steam.user == NULL || steam.friends == NULL || steam.matchmaking == NULL || steam.messages == NULL ||
        steam.utils == NULL) {
        Fail("Steam did not give its interfaces.");
        return false;
    }
    steam.InitRelayNetworkAccess(steam.utils);
    Say("Logged in to Steam as %s", steam.GetPersonaName(steam.friends));
    return true;
}

static void StopSteam(void) {
    if (!steam.running) {
        return;
    }
    if (sLobby != 0) {
        steam.LeaveLobby(steam.matchmaking, sLobby);
        sLobby = 0;
    }
    steam.ClearRichPresence(steam.friends);
    steam.Shutdown();
    steam.running = false;
}

static Identity PeerIdentity(SteamID id) {
    Identity identity;
    memset(&identity, 0, sizeof(identity));
    steam.SetSteamID64(&identity, id);
    return identity;
}

static uint64_t ReadU64(const uint8_t* bytes) {
    uint64_t value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

static uint32_t ReadU32(const uint8_t* bytes) {
    uint32_t value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

// A lobby id: universe 1 (public) in the top byte, account type 8 (chat) below
// it. Lobby ids start with 0x0186.
static bool IsLobbyId(SteamID id) {
    return (id >> 52) == 0x018;
}

static bool LobbyHasMember(SteamID lobby, SteamID user) {
    int count = steam.GetNumLobbyMembers(steam.matchmaking, lobby);
    for (int i = 0; i < count; i++) {
        if (steam.GetLobbyMemberByIndex(steam.matchmaking, lobby, i) == user) {
            return true;
        }
    }
    return false;
}

static void CloseLinksOf(SteamID peer);

static void OnCallback(int id, const uint8_t* data, int size) {
    switch (id) {
        case CB_LOBBY_CREATED: {
            if (size < 12) {
                break;
            }
            int result = (int)ReadU32(data);
            // The lobby id follows the result. With 4-byte packing (Linux) it
            // is at 4; check 8 as well in case the library is packed to 8.
            SteamID lobby = ReadU64(data + 4);
            if (!IsLobbyId(lobby) && size >= 16) {
                lobby = ReadU64(data + 8);
            }
            if (result == RESULT_OK && IsLobbyId(lobby)) {
                sLobby = lobby;
            } else {
                Fail("Steam could not create the lobby (result %d).", result);
                sLobbyFailed = true;
            }
            break;
        }
        case CB_LOBBY_ENTER: {
            if (size < 20) {
                break;
            }
            SteamID lobby = ReadU64(data);
            uint32_t response = ReadU32(data + 16);
            if (options.mode == MODE_JOIN && sLobby == 0) {
                if (response == 1) {
                    sLobby = lobby;
                } else {
                    Fail("Could not join the lobby (Steam answer %u). It may be full or gone.", response);
                    sLobbyFailed = true;
                }
            }
            break;
        }
        case CB_LOBBY_CHAT_UPDATE: {
            if (size < 28) {
                break;
            }
            SteamID lobby = ReadU64(data);
            SteamID changed = ReadU64(data + 8);
            uint32_t state = ReadU32(data + 24);
            if (lobby != sLobby || (state & CHAT_MEMBER_LEFT) == 0) {
                break;
            }
            if (options.mode == MODE_JOIN && changed == sHost) {
                Say("The host left the lobby.");
                sStop = 1;
            } else if (options.mode == MODE_HOST) {
                Say("%s left.", steam.GetFriendPersonaName(steam.friends, changed));
                CloseLinksOf(changed);
            }
            break;
        }
        case CB_GAME_LOBBY_JOIN_REQUESTED:
            if (size >= 8) {
                sInviteLobby = ReadU64(data);
            }
            break;
        case CB_GAME_RICH_PRESENCE_JOIN_REQUESTED:
            if (size >= 8 + 16) {
                const char* connect = (const char*)data + 8;
                const char* found = strstr(connect, "+connect_lobby ");
                if (found != NULL) {
                    sInviteLobby = strtoull(found + 15, NULL, 10);
                }
            }
            break;
        case CB_SESSION_REQUEST: {
            if (size < (int)sizeof(Identity)) {
                break;
            }
            Identity identity;
            memcpy(&identity, data, sizeof(identity));
            SteamID peer = steam.GetSteamID64(&identity);
            if (options.mode == MODE_HOST && sLobby != 0 && LobbyHasMember(sLobby, peer)) {
                steam.AcceptSessionWithUser(steam.messages, &identity);
                Say("%s connected.", steam.GetFriendPersonaName(steam.friends, peer));
            } else if (options.mode == MODE_JOIN && peer == sHost) {
                steam.AcceptSessionWithUser(steam.messages, &identity);
            } else {
                Say("Ignored a connection from %llu, who is not in the lobby.", (unsigned long long)peer);
            }
            break;
        }
        case CB_SESSION_FAILED:
            Say("Steam lost the connection to a player.");
            break;
        default:
            break;
    }
}

static void PumpSteam(void) {
    steam.DispatchRunFrame(steam.pipe);
    CallbackMsg message;
    while (steam.DispatchNextCallback(steam.pipe, &message)) {
        if (message.callback == CB_API_CALL_COMPLETED && message.paramSize >= 16) {
            // SteamAPICallCompleted_t: the call, its callback id, its size.
            SteamAPICall call = ReadU64(message.param);
            int callback = (int)ReadU32(message.param + 8);
            int size = (int)ReadU32(message.param + 12);
            uint8_t result[4096];
            bool failed = false;
            if (size > 0 && size <= (int)sizeof(result) &&
                steam.DispatchGetCallResult(steam.pipe, call, result, size, callback, &failed) && !failed) {
                OnCallback(callback, result, size);
            } else if (call == sPendingCall) {
                Fail("A Steam request failed.");
                sLobbyFailed = true;
            }
            if (call == sPendingCall) {
                sPendingCall = 0;
            }
        } else {
            OnCallback(message.callback, message.param, message.paramSize);
        }
        steam.DispatchFreeLastCallback(steam.pipe);
    }
}

// Reliable and in order. Steam can be busy for a moment: wait up to 3 s.
static bool SendFrame(SteamID peer, uint8_t type, uint32_t link, const void* payload, size_t size) {
    uint8_t frame[5 + MAX_PAYLOAD];
    frame[0] = type;
    memcpy(frame + 1, &link, 4);
    if (size > 0) {
        memcpy(frame + 5, payload, size);
    }
    Identity identity = PeerIdentity(peer);
    for (int attempt = 0; attempt < 1500; attempt++) {
        int result =
            steam.SendMessageToUser(steam.messages, &identity, frame, (uint32_t)(5 + size), SEND_RELIABLE_NO_NAGLE, 0);
        if (result == RESULT_OK) {
            sBytesSent += size;
            return true;
        }
        if (result != RESULT_LIMIT_EXCEEDED) {
            Say("Steam did not send a message (result %d).", result);
            return false;
        }
        usleep(2000);
        PumpSteam();
    }
    Say("Steam stayed busy for 3 s.");
    return false;
}

// MARK: - Links

static Link* FindLink(SteamID peer, uint32_t id) {
    for (int i = 0; i < MAX_LINKS; i++) {
        if (sLinks[i].used && sLinks[i].peer == peer && sLinks[i].id == id) {
            return &sLinks[i];
        }
    }
    return NULL;
}

static Link* NewLink(SteamID peer, uint32_t id, int socket) {
    for (int i = 0; i < MAX_LINKS; i++) {
        if (!sLinks[i].used) {
            sLinks[i] = (Link){ true, peer, id, socket };
            return &sLinks[i];
        }
    }
    return NULL;
}

static void DropLink(Link* link, bool tellPeer) {
    if (tellPeer) {
        SendFrame(link->peer, FRAME_CLOSE, link->id, NULL, 0);
    }
    close(link->socket);
    link->used = false;
}

static void CloseLinksOf(SteamID peer) {
    for (int i = 0; i < MAX_LINKS; i++) {
        if (sLinks[i].used && sLinks[i].peer == peer) {
            DropLink(&sLinks[i], false);
        }
    }
    Identity identity = PeerIdentity(peer);
    steam.CloseSessionWithUser(steam.messages, &identity);
}

static bool WriteAll(int socket, const uint8_t* data, size_t size) {
    while (size > 0) {
        ssize_t written = send(socket, data, size, MSG_NOSIGNAL);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd wait = { socket, POLLOUT, 0 };
                poll(&wait, 1, 100);
                continue;
            }
            return false;
        }
        data += written;
        size -= (size_t)written;
    }
    return true;
}

static int ConnectLocal(int port) {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        return -1;
    }
    struct sockaddr_in address = { 0 };
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(sock, (struct sockaddr*)&address, sizeof(address)) != 0) {
        close(sock);
        return -1;
    }
    int on = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL) | O_NONBLOCK);
    return sock;
}

static int ListenLocal(int port) {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        return -1;
    }
    int on = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in address = { 0 };
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(sock, (struct sockaddr*)&address, sizeof(address)) != 0 || listen(sock, 8) != 0) {
        close(sock);
        return -1;
    }
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL) | O_NONBLOCK);
    return sock;
}

static bool IsPortTaken(int port) {
    int sock = ConnectLocal(port);
    if (sock >= 0) {
        close(sock);
        return true;
    }
    return false;
}

// Frames from Steam go to their TCP stream.
static void ReceiveFrames(void) {
    NetMessage* messages[32];
    int count;
    while ((count = steam.ReceiveMessagesOnChannel(steam.messages, 0, messages, 32)) > 0) {
        for (int i = 0; i < count; i++) {
            NetMessage* message = messages[i];
            SteamID peer = steam.GetSteamID64(&message->peer);
            const uint8_t* data = (const uint8_t*)message->data;
            bool fromHost = options.mode == MODE_JOIN && peer == sHost;
            bool fromMember = options.mode == MODE_HOST && sLobby != 0 && LobbyHasMember(sLobby, peer);
            if (message->size >= 5 && (fromHost || fromMember)) {
                uint8_t type = data[0];
                uint32_t id = ReadU32(data + 1);
                Link* link = FindLink(peer, id);
                if (fromHost) {
                    sLastFromHostMs = NowMs();
                }
                if (type == FRAME_OPEN && options.mode == MODE_HOST && link == NULL) {
                    int sock = ConnectLocal(options.serverPort);
                    if (sock < 0 || NewLink(peer, id, sock) == NULL) {
                        if (sock >= 0) {
                            close(sock);
                        }
                        SendFrame(peer, FRAME_CLOSE, id, NULL, 0);
                    }
                } else if (type == FRAME_DATA && link != NULL) {
                    sBytesReceived += (uint64_t)(message->size - 5);
                    if (!WriteAll(link->socket, data + 5, (size_t)(message->size - 5))) {
                        DropLink(link, true);
                    }
                } else if (type == FRAME_CLOSE && link != NULL) {
                    DropLink(link, false);
                }
            }
            steam.ReleaseMessage(message);
        }
    }
}

// Bytes from the TCP streams go to Steam. Waits up to `waitMs` for them.
static void PumpSockets(int waitMs) {
    struct pollfd fds[MAX_LINKS + 1];
    Link* owners[MAX_LINKS + 1];
    int count = 0;
    if (sListenSocket >= 0) {
        fds[count] = (struct pollfd){ sListenSocket, POLLIN, 0 };
        owners[count++] = NULL;
    }
    for (int i = 0; i < MAX_LINKS; i++) {
        if (sLinks[i].used) {
            fds[count] = (struct pollfd){ sLinks[i].socket, POLLIN, 0 };
            owners[count++] = &sLinks[i];
        }
    }
    if (poll(fds, (nfds_t)count, waitMs) <= 0) {
        return;
    }
    for (int i = 0; i < count; i++) {
        if (fds[i].revents == 0) {
            continue;
        }
        if (owners[i] == NULL) {
            int sock;
            while ((sock = accept(sListenSocket, NULL, NULL)) >= 0) {
                int on = 1;
                setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
                fcntl(sock, F_SETFL, fcntl(sock, F_GETFL) | O_NONBLOCK);
                uint32_t id = sNextLinkId++;
                Link* link = NewLink(sHost, id, sock);
                if (link == NULL || !SendFrame(sHost, FRAME_OPEN, id, NULL, 0)) {
                    if (link != NULL) {
                        link->used = false;
                    }
                    close(sock);
                }
            }
            continue;
        }
        Link* link = owners[i];
        if (!link->used) {
            continue;
        }
        uint8_t buffer[MAX_PAYLOAD];
        for (;;) {
            ssize_t got = recv(link->socket, buffer, sizeof(buffer), 0);
            if (got > 0) {
                if (!SendFrame(link->peer, FRAME_DATA, link->id, buffer, (size_t)got)) {
                    DropLink(link, false);
                    break;
                }
                continue;
            }
            if (got == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                DropLink(link, true);
            }
            break;
        }
    }
}

// MARK: - Programs

static pid_t Launch(const char* exe, char* const argv[], const char* logName, const char* serverAddress) {
    // Steam is not used after fork.
    char name[128] = { 0 };
    if (serverAddress != NULL && steam.running) {
        snprintf(name, sizeof(name), "%s", steam.GetPersonaName(steam.friends));
    }
    pid_t pid = fork();
    if (pid != 0) {
        return pid;
    }
    if (logName != NULL) {
        char logPath[PATH_MAX];
        snprintf(logPath, sizeof(logPath), "%s/%s", sDir, logName);
        int log = open(logPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (log >= 0) {
            dup2(log, STDOUT_FILENO);
            dup2(log, STDERR_FILENO);
            close(log);
        }
    }
    if (serverAddress != NULL) {
        setenv("MMO_SERVER", serverAddress, 1);
        if (name[0] != '\0') {
            setenv("MMO_NAME", name, 1);
        }
        // An AppImage without FUSE unpacks itself instead.
        if (access("/dev/fuse", F_OK) != 0) {
            setenv("APPIMAGE_EXTRACT_AND_RUN", "1", 1);
        }
    }
    setpgid(0, 0);
    execv(exe, argv);
    fprintf(stderr, "MMSteamLink: could not start %s: %s\n", exe, strerror(errno));
    _exit(127);
}

static bool FindGame(void) {
    if (options.gameExe[0] != '\0') {
        return access(options.gameExe, X_OK) == 0;
    }
    static const char* const NAMES[] = { "2ship.appimage", "2s2h.elf", "2ship2harkinian.appimage" };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        snprintf(options.gameExe, sizeof(options.gameExe), "%s/%s", sDir, NAMES[i]);
        if (access(options.gameExe, X_OK) == 0) {
            return true;
        }
    }
    options.gameExe[0] = '\0';
    return false;
}

static bool StartGame(int port) {
    if (options.noGame) {
        Say("Start the game yourself. It must connect to 127.0.0.1 port %d.", port);
        return true;
    }
    if (!FindGame()) {
        Fail("The game was not found next to MMSteamLink (2ship.appimage). Use --game-exe.");
        return false;
    }
    char address[64];
    snprintf(address, sizeof(address), "127.0.0.1:%d", port);
    char* argv[] = { options.gameExe, NULL };
    sGamePid = Launch(options.gameExe, argv, NULL, address);
    Say("Started the game: %s", options.gameExe);
    return sGamePid > 0;
}

static bool StartServer(void) {
    if (options.noServer) {
        return true;
    }
    if (IsPortTaken(options.serverPort)) {
        Fail("Port %d is already in use. Is a server running? Use --no-server to use it, or --port.",
             options.serverPort);
        return false;
    }
    if (options.serverExe[0] == '\0') {
        snprintf(options.serverExe, sizeof(options.serverExe), "%s/MMOnlineServer", sDir);
    }
    if (options.statePath[0] == '\0') {
        snprintf(options.statePath, sizeof(options.statePath), "%s/mmo_server_state.json", sDir);
    }
    if (access(options.serverExe, X_OK) != 0) {
        Fail("The server was not found: %s. Use --server-exe.", options.serverExe);
        return false;
    }
    char port[16];
    snprintf(port, sizeof(port), "%d", options.serverPort);
    char* argv[] = { options.serverExe, "--port", port, "--state", options.statePath, NULL };
    sServerPid = Launch(options.serverExe, argv, "MMOnlineServer.log", NULL);
    for (int i = 0; i < 100; i++) {
        usleep(50000);
        if (waitpid(sServerPid, NULL, WNOHANG) == sServerPid) {
            sServerPid = 0;
            Fail("The server stopped at once. See MMOnlineServer.log.");
            return false;
        }
        if (IsPortTaken(options.serverPort)) {
            Say("Server running on port %d (state: %s)", options.serverPort, options.statePath);
            return true;
        }
    }
    Fail("The server did not open port %d.", options.serverPort);
    return false;
}

static void StopProgram(pid_t* pid, const char* name) {
    if (*pid <= 0) {
        return;
    }
    kill(*pid, SIGTERM);
    for (int i = 0; i < 100; i++) {
        if (waitpid(*pid, NULL, WNOHANG) == *pid) {
            *pid = 0;
            return;
        }
        usleep(50000);
    }
    Say("%s did not stop, ending it.", name);
    kill(*pid, SIGKILL);
    waitpid(*pid, NULL, 0);
    *pid = 0;
}

static bool HasExited(pid_t* pid) {
    if (*pid > 0 && waitpid(*pid, NULL, WNOHANG) == *pid) {
        *pid = 0;
        return true;
    }
    return false;
}

// Q and Enter on the terminal stop the helper.
static bool QuitTyped(void) {
    if (!isatty(STDIN_FILENO)) {
        return false;
    }
    struct pollfd input = { STDIN_FILENO, POLLIN, 0 };
    if (poll(&input, 1, 0) <= 0) {
        return false;
    }
    char line[64];
    if (fgets(line, sizeof(line), stdin) == NULL) {
        return false;
    }
    return line[0] == 'q' || line[0] == 'Q';
}

// MARK: - Host

static bool WaitForLobby(int timeoutMs) {
    int64_t end = NowMs() + timeoutMs;
    while (sLobby == 0 && !sLobbyFailed && !sStop && NowMs() < end) {
        PumpSteam();
        usleep(10000);
    }
    return sLobby != 0;
}

static int RunHost(void) {
    if (!StartServer()) {
        return 1;
    }
    sPendingCall = steam.CreateLobby(steam.matchmaking, LOBBY_FRIENDS_ONLY, 8);
    if (!WaitForLobby(20000)) {
        if (!sLobbyFailed) {
            Fail("Steam did not create the lobby in time.");
        }
        return 1;
    }
    sHost = steam.GetSteamID(steam.user);
    steam.SetLobbyData(steam.matchmaking, sLobby, LINK_MARKER, LINK_VERSION);
    steam.SetLobbyData(steam.matchmaking, sLobby, "name", steam.GetPersonaName(steam.friends));
    char connect[64];
    snprintf(connect, sizeof(connect), "+connect_lobby %llu", (unsigned long long)sLobby);
    steam.SetRichPresence(steam.friends, "connect", connect);
    steam.SetRichPresence(steam.friends, "status", "Hosting Majora's Mask online");
    Say("");
    Say("Hosting. Friends can join you from their Steam friends list (Join Game), or with this lobby id:");
    Say("    %llu", (unsigned long long)sLobby);
    Say("Type i and Enter to invite a friend, q and Enter to stop.");
    Say("");

    if (!StartGame(options.serverPort)) {
        return 1;
    }
    bool hadGame = sGamePid > 0;
    while (!sStop) {
        PumpSteam();
        ReceiveFrames();
        PumpSockets(5);
        if (hadGame && HasExited(&sGamePid)) {
            Say("The game closed.");
            break;
        }
        if (HasExited(&sServerPid)) {
            Fail("The server stopped. See MMOnlineServer.log.");
            break;
        }
        if (isatty(STDIN_FILENO)) {
            struct pollfd input = { STDIN_FILENO, POLLIN, 0 };
            if (poll(&input, 1, 0) > 0) {
                char line[64];
                if (fgets(line, sizeof(line), stdin) != NULL) {
                    if (line[0] == 'q' || line[0] == 'Q') {
                        break;
                    }
                    if (line[0] == 'i' || line[0] == 'I') {
                        steam.InviteDialog(steam.friends, sLobby);
                    }
                }
            }
        }
    }
    for (int i = 0; i < MAX_LINKS; i++) {
        if (sLinks[i].used) {
            DropLink(&sLinks[i], true);
        }
    }
    Say("Stopping the server, it saves the room.");
    StopProgram(&sServerPid, "The server");
    return 0;
}

// MARK: - Join

static bool LooksLikeLobby(const char* text, SteamID* out) {
    char* end = NULL;
    unsigned long long value = strtoull(text, &end, 10);
    while (end != NULL && (*end == '\n' || *end == '\r' || *end == ' ')) {
        end++;
    }
    if (end == text || (end != NULL && *end != '\0') || !IsLobbyId(value)) {
        return false;
    }
    *out = value;
    return true;
}

// Friends who run the helper (Spacewar) and are in a lobby.
static int ListFriendLobbies(SteamID* lobbies, SteamID* friends, int max) {
    int count = 0;
    int total = steam.GetFriendCount(steam.friends, FRIEND_FLAG_IMMEDIATE);
    for (int i = 0; i < total && count < max; i++) {
        SteamID friendId = steam.GetFriendByIndex(steam.friends, i, FRIEND_FLAG_IMMEDIATE);
        FriendGameInfo game;
        memset(&game, 0, sizeof(game));
        if (steam.GetFriendGamePlayed(steam.friends, friendId, &game) && (game.gameId & 0xFFFFFF) == 480 &&
            IsLobbyId(game.lobby)) {
            friends[count] = friendId;
            lobbies[count++] = game.lobby;
        }
    }
    return count;
}

static SteamID ChooseLobby(void) {
    if (options.lobbyArg != 0) {
        return options.lobbyArg;
    }
    SteamID lobbies[16];
    SteamID friends[16];
    int count = ListFriendLobbies(lobbies, friends, 16);
    if (count > 0) {
        Say("Friends who host:");
        for (int i = 0; i < count; i++) {
            Say("  %d) %s", i + 1, steam.GetFriendPersonaName(steam.friends, friends[i]));
        }
    } else {
        Say("No friend hosts right now.");
    }
    if (!isatty(STDIN_FILENO)) {
        Say("Waiting for a Steam invite...");
    } else {
        Say("Type a number or a lobby id and Enter, or accept a Steam invite. q and Enter stops.");
    }
    while (!sStop) {
        PumpSteam();
        if (sInviteLobby != 0) {
            Say("Joining from the Steam invite.");
            return sInviteLobby;
        }
        if (isatty(STDIN_FILENO)) {
            struct pollfd input = { STDIN_FILENO, POLLIN, 0 };
            if (poll(&input, 1, 50) > 0) {
                char line[64];
                if (fgets(line, sizeof(line), stdin) == NULL) {
                    return 0;
                }
                if (line[0] == 'q' || line[0] == 'Q') {
                    return 0;
                }
                SteamID lobby;
                int number = atoi(line);
                if (LooksLikeLobby(line, &lobby)) {
                    return lobby;
                }
                if (number >= 1 && number <= count) {
                    return lobbies[number - 1];
                }
                Say("That is not a number from the list or a lobby id.");
            }
        } else {
            usleep(50000);
        }
    }
    return 0;
}

static int RunJoin(void) {
    SteamID lobby = ChooseLobby();
    if (lobby == 0) {
        return 1;
    }
    sPendingCall = steam.JoinLobby(steam.matchmaking, lobby);
    if (!WaitForLobby(20000)) {
        if (!sLobbyFailed) {
            Fail("Steam did not join the lobby in time.");
        }
        return 1;
    }
    const char* marker = steam.GetLobbyData(steam.matchmaking, sLobby, LINK_MARKER);
    if (marker == NULL || marker[0] == '\0') {
        Fail("That lobby is not a Majora's Mask online game.");
        return 1;
    }
    if (strcmp(marker, LINK_VERSION) != 0) {
        Fail("Your friend runs another MMSteamLink version (%s, this is %s).", marker, LINK_VERSION);
        return 1;
    }
    sHost = steam.GetLobbyOwner(steam.matchmaking, sLobby);
    Say("Joined %s's game.", steam.GetFriendPersonaName(steam.friends, sHost));

    sListenSocket = ListenLocal(options.localPort);
    if (sListenSocket < 0) {
        Fail("Could not listen on 127.0.0.1 port %d. Use --local-port.", options.localPort);
        return 1;
    }
    steam.SetRichPresence(steam.friends, "status", "Playing Majora's Mask online");
    if (!StartGame(options.localPort)) {
        return 1;
    }
    bool hadGame = sGamePid > 0;
    sLastFromHostMs = NowMs();
    bool warned = false;
    while (!sStop) {
        PumpSteam();
        ReceiveFrames();
        PumpSockets(5);
        if (hadGame && HasExited(&sGamePid)) {
            Say("The game closed.");
            break;
        }
        bool hasLinks = false;
        for (int i = 0; i < MAX_LINKS; i++) {
            hasLinks = hasLinks || sLinks[i].used;
        }
        if (hasLinks && !warned && NowMs() - sLastFromHostMs > HOST_SILENCE_MS) {
            Say("No answer from the host for 20 s.");
            warned = true;
        } else if (NowMs() - sLastFromHostMs <= HOST_SILENCE_MS) {
            warned = false;
        }
        if (QuitTyped()) {
            break;
        }
    }
    for (int i = 0; i < MAX_LINKS; i++) {
        if (sLinks[i].used) {
            DropLink(&sLinks[i], true);
        }
    }
    close(sListenSocket);
    Say("Sent %llu bytes, received %llu bytes.", (unsigned long long)sBytesSent, (unsigned long long)sBytesReceived);
    return 0;
}

// MARK: - Main

static void OnSignal(int signal) {
    (void)signal;
    sStop = 1;
}

static void Usage(void) {
    printf("Usage: MMSteamLink [host | join [lobby id]] [options]\n"
           "  --port <n>         port of the server on the host (default %d)\n"
           "  --local-port <n>   port that the game of a friend uses (default %d)\n"
           "  --server-exe <p>   the server (default: MMOnlineServer next to this)\n"
           "  --state <p>        the state file of the server (default: next to this)\n"
           "  --game-exe <p>     the game (default: 2ship.appimage next to this)\n"
           "  --no-server        use a server that already runs on --port\n"
           "  --no-game          do not start the game\n"
           "  --quiet-errors     no error windows\n",
           DEFAULT_SERVER_PORT, DEFAULT_LOCAL_PORT);
}

static bool ReadOptions(int argc, char** argv) {
    for (int i = 1; i < argc; i++) {
        const char* arg = argv[i];
        bool hasValue = i + 1 < argc;
        if (strcmp(arg, "host") == 0) {
            options.mode = MODE_HOST;
        } else if (strcmp(arg, "join") == 0) {
            options.mode = MODE_JOIN;
            SteamID lobby;
            if (hasValue && LooksLikeLobby(argv[i + 1], &lobby)) {
                options.lobbyArg = lobby;
                i++;
            }
        } else if (strcmp(arg, "+connect_lobby") == 0 && hasValue) {
            // Steam starts the program like this for an invite.
            options.mode = MODE_JOIN;
            options.lobbyArg = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(arg, "--port") == 0 && hasValue) {
            options.serverPort = atoi(argv[++i]);
        } else if (strcmp(arg, "--local-port") == 0 && hasValue) {
            options.localPort = atoi(argv[++i]);
        } else if (strcmp(arg, "--server-exe") == 0 && hasValue) {
            snprintf(options.serverExe, sizeof(options.serverExe), "%s", argv[++i]);
        } else if (strcmp(arg, "--state") == 0 && hasValue) {
            snprintf(options.statePath, sizeof(options.statePath), "%s", argv[++i]);
        } else if (strcmp(arg, "--game-exe") == 0 && hasValue) {
            snprintf(options.gameExe, sizeof(options.gameExe), "%s", argv[++i]);
        } else if (strcmp(arg, "--no-server") == 0) {
            options.noServer = true;
        } else if (strcmp(arg, "--no-game") == 0) {
            options.noGame = true;
        } else if (strcmp(arg, "--quiet-errors") == 0) {
            options.quietErrors = true;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            Usage();
            exit(0);
        } else {
            Fail("Unknown option: %s", arg);
            Usage();
            return false;
        }
    }
    return true;
}

int main(int argc, char** argv) {
    char self[PATH_MAX];
    ssize_t length = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (length <= 0) {
        fprintf(stderr, "MMSteamLink: cannot find its own folder\n");
        return 1;
    }
    self[length] = '\0';
    snprintf(sDir, sizeof(sDir), "%s", self);
    char* slash = strrchr(sDir, '/');
    if (slash != NULL) {
        *slash = '\0';
    }
    if (chdir(sDir) != 0) {
        fprintf(stderr, "MMSteamLink: cannot enter %s\n", sDir);
        return 1;
    }
    if (!ReadOptions(argc, argv)) {
        return 1;
    }
    struct sigaction action = { 0 };
    action.sa_handler = OnSignal;
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (options.mode == MODE_ASK) {
        if (!isatty(STDIN_FILENO)) {
            Fail("Say host or join.");
            return 1;
        }
        printf("1) Host\n2) Join\n> ");
        fflush(stdout);
        char line[16];
        if (fgets(line, sizeof(line), stdin) == NULL) {
            return 1;
        }
        options.mode = line[0] == '1' ? MODE_HOST : line[0] == '2' ? MODE_JOIN : MODE_ASK;
        if (options.mode == MODE_ASK) {
            return 1;
        }
    }

    if (!StartSteam()) {
        return 1;
    }
    int result = options.mode == MODE_HOST ? RunHost() : RunJoin();
    StopProgram(&sServerPid, "The server");
    StopSteam();
    return result;
}
