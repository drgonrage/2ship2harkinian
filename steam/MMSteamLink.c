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
// The Steam library (libsteam_api.so, steam_api64.dll) is loaded at run time
// and only its flat C API is used, so the helper builds without the Steamworks
// SDK. It runs as Valve's test app Spacewar (AppID 480, steam_appid.txt).
// It runs on Linux and Windows; the platform layer below hides the difference.

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601 // Windows 7: WSAPoll
#endif
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <conio.h>
#include <io.h>
// RtlGenRandom, in advapi32. ntsecapi.h names it with a macro.
BOOLEAN NTAPI SystemFunction036(PVOID buffer, ULONG size);
#else
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The lobby says which helper made it. A friend with another version is told so.
#define LINK_MARKER "mmsteamlink"
#define LINK_VERSION "1"
#define DEFAULT_SERVER_PORT 21051
#define DEFAULT_LOCAL_PORT 21061
#define MAX_LINKS 64
#define MAX_PAYLOAD 16384
#define MAX_MEMBERS 8
#define TCP_BACKLOG_BYTES (512 * 1024)
#define SEND_TIMEOUT_MS 3000
#define DRAIN_MS 250
#define HOST_SILENCE_MS 20000
#define PATH_SIZE 4096

// MARK: - Platform

#ifdef _WIN32
#define SEP "\\"
#define STEAM_LIBRARY "steam_api64.dll"
#define SERVER_NAME "MMOnlineServer.exe"
typedef SOCKET Socket;
typedef WSAPOLLFD PollFd;
#define BAD_SOCKET INVALID_SOCKET
#define SEND_FLAGS 0
typedef struct {
    HANDLE handle;
    DWORD id;
} Program;
#else
#define SEP "/"
#define STEAM_LIBRARY "libsteam_api.so"
#define SERVER_NAME "MMOnlineServer"
typedef int Socket;
typedef struct pollfd PollFd;
#define BAD_SOCKET (-1)
#define SEND_FLAGS MSG_NOSIGNAL
typedef struct {
    pid_t id;
} Program;
#endif

static volatile int sStop = 0;

static int64_t NowMs(void) {
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

static void SleepMs(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

static bool FileExists(const char* path) {
#ifdef _WIN32
    DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    return access(path, R_OK) == 0;
#endif
}

static bool CanRun(const char* path) {
#ifdef _WIN32
    return FileExists(path);
#else
    return access(path, X_OK) == 0;
#endif
}

static bool HasTerminal(void) {
#ifdef _WIN32
    return _isatty(_fileno(stdout)) != 0;
#else
    return isatty(STDOUT_FILENO) != 0;
#endif
}

static bool HasKeyboard(void) {
#ifdef _WIN32
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

// The longest line that can be typed.
#define MAX_TYPED 4097

// What is typed so far. This program shows it itself, because a message would otherwise
// break it apart. See Say.
static char sTyped[MAX_TYPED];
static size_t sTypedLength;
// Stands in front of it, such as "command: ".
static const char* sPrompt = "";
static bool sPromptShown;

static bool IsInForeground(void) {
#ifdef _WIN32
    return true;
#else
    // -1: a terminal without such groups, which has no background.
    const pid_t group = tcgetpgrp(STDIN_FILENO);
    return group == -1 || group == getpgrp();
#endif
}

static int TerminalWidth(void) {
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
        return info.srWindow.Right - info.srWindow.Left + 1;
    }
#else
    struct winsize size;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0) {
        return size.ws_col;
    }
#endif
    return 80;
}

static void ErasePrompt(void) {
    if (sPromptShown) {
        sPromptShown = false;
        printf("\r%*s\r", TerminalWidth() - 1, "");
        fflush(stdout);
    }
}

static void DrawPrompt(void) {
    ErasePrompt();
    if (!HasKeyboard() || !HasTerminal() || !IsInForeground() || (sPrompt[0] == '\0' && sTypedLength == 0)) {
        return;
    }
    // The end of a text that is too long for one row.
    int room = TerminalWidth() - (int)strlen(sPrompt) - 1;
    size_t start = room > 0 && sTypedLength > (size_t)room ? sTypedLength - (size_t)room : 0;
    while (start < sTypedLength && ((unsigned char)sTyped[start] & 0xC0) == 0x80) {
        start++;
    }
    printf("%s%.*s", sPrompt, (int)(sTypedLength - start), sTyped + start);
    fflush(stdout);
    sPromptShown = true;
}

#ifndef _WIN32
static struct termios sSavedMode;

static void RestoreTerminal(void) {
    if (IsInForeground()) {
        tcsetattr(STDIN_FILENO, TCSANOW, &sSavedMode);
    }
}

// The terminal gives each key at once and does not show it itself.
static void TakeKeys(void) {
    static bool saved = false;
    struct termios mode;
    if (tcgetattr(STDIN_FILENO, &mode) != 0 || !(mode.c_lflag & ICANON)) {
        return;
    }
    if (!saved) {
        saved = true;
        sSavedMode = mode;
        atexit(RestoreTerminal);
    }
    mode.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    mode.c_cc[VMIN] = 1;
    mode.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &mode);
}
#endif

// The next key that is waiting, or -1.
static int NextKey(void) {
#ifdef _WIN32
    if (!_kbhit()) {
        return -1;
    }
    int key = _getch();
    if (key == 0 || key == 0xE0) {
        _getch(); // the second half of an arrow or function key
        return 0;
    }
    return key < 127 ? key : 0;
#else
    struct pollfd input = { STDIN_FILENO, POLLIN, 0 };
    unsigned char key;
    if (!IsInForeground()) {
        return -1;
    }
    TakeKeys();
    return poll(&input, 1, 0) > 0 && read(STDIN_FILENO, &key, 1) == 1 ? key : -1;
#endif
}

// A line typed on the terminal, without waiting for it. True when Enter was
// pressed; the line is in `line` then.
static bool ReadTypedLine(char* line, size_t size) {
    // Inside of an arrow or function key: 1 after Escape, 2 until its last letter.
    static int sequence = 0;
    if (!HasKeyboard()) {
        return false;
    }
    int key;
    bool changed = !sPromptShown && sPrompt[0] != '\0';
    while ((key = NextKey()) >= 0) {
        if (sequence == 2) {
            sequence = key >= 0x40 && key < 0x7F ? 0 : 2;
            continue;
        }
        if (sequence == 1) {
            sequence = 0;
            if (key == '[' || key == 'O') {
                sequence = 2;
                continue;
            }
        }
        changed = true;
        if (key == '\r' || key == '\n') {
            DrawPrompt();
            sPromptShown = false;
            putchar('\n');
            fflush(stdout);
            snprintf(line, size, "%.*s", (int)sTypedLength, sTyped);
            sTypedLength = 0;
            return true;
        }
        if (key == '\b' || key == 0x7F) {
            while (sTypedLength > 0 && ((unsigned char)sTyped[sTypedLength - 1] & 0xC0) == 0x80) {
                sTypedLength--;
            }
            sTypedLength -= sTypedLength > 0;
        } else if (key == 0x15) { // Ctrl+U
            sTypedLength = 0;
        } else if (key == 0x1B) {
            sequence = 1;
        } else if (key >= 32 && sTypedLength + 1 < sizeof(sTyped)) {
            sTyped[sTypedLength++] = (char)key;
        }
    }
    if (changed) {
        DrawPrompt();
    }
    return false;
}

static void ShowErrorWindow(const char* text) {
#ifdef _WIN32
    MessageBoxA(NULL, text, "MMSteamLink", MB_OK | MB_ICONERROR);
#else
    pid_t pid = fork();
    if (pid == 0) {
        execlp("zenity", "zenity", "--error", "--title=MMSteamLink", "--text", text, (char*)NULL);
        execlp("kdialog", "kdialog", "--title", "MMSteamLink", "--error", text, (char*)NULL);
        _exit(127);
    }
    if (pid > 0) {
        waitpid(pid, NULL, 0);
    }
#endif
}

static void* OpenLibrary(const char* path) {
#ifdef _WIN32
    return (void*)LoadLibraryA(path);
#else
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
}

static void* LibrarySymbol(void* library, const char* name) {
#ifdef _WIN32
    return (void*)GetProcAddress((HMODULE)library, name);
#else
    return dlsym(library, name);
#endif
}

static void CloseLibrary(void* library) {
#ifdef _WIN32
    FreeLibrary((HMODULE)library);
#else
    dlclose(library);
#endif
}

static const char* LibraryError(void) {
#ifdef _WIN32
    static char text[64];
    snprintf(text, sizeof(text), "Windows error %lu", (unsigned long)GetLastError());
    return text;
#else
    const char* text = dlerror();
    return text != NULL ? text : "unknown error";
#endif
}

static void CloseSocket(Socket sock) {
#ifdef _WIN32
    closesocket(sock);
#else
    close(sock);
#endif
}

static bool SetNonBlocking(Socket sock) {
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(sock, FIONBIO, &on) == 0;
#else
    int flags = fcntl(sock, F_GETFL);
    return flags >= 0 && fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

static void SetNoDelay(Socket sock) {
    int on = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof(on));
}

// True when the last socket call only had to wait.
static bool SocketMustWait(void) {
#ifdef _WIN32
    int error = WSAGetLastError();
    return error == WSAEWOULDBLOCK || error == WSAEINTR;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

static int PollSockets(PollFd* fds, int count, int waitMs) {
    if (count == 0) {
        SleepMs(waitMs);
        return 0;
    }
#ifdef _WIN32
    return WSAPoll(fds, (ULONG)count, waitMs);
#else
    return poll(fds, (nfds_t)count, waitMs);
#endif
}

// MARK: - Steam types (flat API)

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
typedef union {
    uint64_t align;
    uint8_t bytes[136];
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

// Steam packs its callbacks to 4 bytes on Linux and to 8 on Windows. In
// LobbyCreated_t that moves the lobby id after the 4-byte result.
#ifdef _WIN32
#define LOBBY_CREATED_ID_OFFSET 8
#else
#define LOBBY_CREATED_ID_OFFSET 4
#endif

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
    char serverExe[PATH_SIZE];
    char gameExe[PATH_SIZE];
    char statePath[PATH_SIZE];
    bool noServer;
    bool noGame;
    bool quietErrors;
} options = { .serverPort = DEFAULT_SERVER_PORT, .localPort = DEFAULT_LOCAL_PORT };

static char sDir[PATH_SIZE];
static Program sServer;
static Program sGame;

// The lobby that this helper is in.
static SteamID sLobby = 0;
static SteamID sHost = 0;
static char sBridgeKey[33];
static SteamAPICall sPendingCall = 0;
static bool sLobbyFailed = false;
static SteamID sInviteLobby = 0;
// The host checks membership on session request and evicts peers on lobby leave.
static SteamID sPeers[MAX_MEMBERS];
static bool sClosing = false;

// One TCP stream that the relay carries. On the host it is a connection to the
// server, on a friend it is a connection from the game.
typedef struct {
    bool used;
    SteamID peer;
    uint32_t id;
    Socket socket;
    bool connecting;
    // Stop reading TCP while Steam is full. Only one frame needs a retry.
    uint8_t frame[5 + MAX_PAYLOAD];
    uint32_t frameSize;
    int64_t retryAt;
    int64_t retryUntil;
    // Steam can deliver more bytes while a local write is blocked.
    uint8_t* backlog;
    size_t offset;
    size_t pending;
    int64_t writeUntil;
    bool remoteClosed;
} Link;

static Link sLinks[MAX_LINKS];
static uint32_t sNextLinkId = 1;
static Socket sListenSocket = BAD_SOCKET;
static uint64_t sBytesSent = 0;
static uint64_t sBytesReceived = 0;
static int64_t sLastFromHostMs = 0;
static uint64_t sRetries = 0;
static size_t sPeakPending = 0;
static int64_t sSlowestPass = 0;

enum { FRAME_OPEN = 1, FRAME_DATA = 2, FRAME_CLOSE = 3 };

// MARK: - Output

static char sSessionDir[PATH_SIZE];
static bool sStartedServer;

// Keep stderr from the Steam library (including its shutdown assertions) in
// the same timeline as the relay. The interactive console stays on stdout.
static bool OpenSessionLog(void) {
    char stamp[64];
#ifdef _WIN32
    SYSTEMTIME now;
    GetLocalTime(&now);
    snprintf(stamp, sizeof(stamp), "%04u%02u%02u-%02u%02u%02u", now.wYear, now.wMonth, now.wDay,
             now.wHour, now.wMinute, now.wSecond);
    unsigned long pid = GetCurrentProcessId();
    CreateDirectoryA("logs", NULL);
#else
    time_t now = time(NULL);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));
    unsigned long pid = (unsigned long)getpid();
    mkdir("logs", 0700);
#endif
    char dir[PATH_SIZE];
    int length = snprintf(dir, sizeof(dir), "%s" SEP "logs" SEP "MMOnline-%s-%s-%lu", sDir, stamp,
                          options.mode == MODE_HOST ? "host" : "join", pid);
    if (length < 0 || (size_t)length + 32 >= sizeof(dir)) {
        return false;
    }
#ifdef _WIN32
    if (!CreateDirectoryA(dir, NULL)) {
#else
    if (mkdir(dir, 0700) != 0) {
#endif
        return false;
    }
    char path[PATH_SIZE];
    snprintf(path, sizeof(path), "%s" SEP "relay.log", dir);
    FILE* file = fopen(path, "a");
    if (!file) {
        return false;
    }
#ifdef _WIN32
    int result = _dup2(_fileno(file), _fileno(stderr));
    if (result == 0) {
        SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(_fileno(stderr)));
    }
#else
    int result = dup2(fileno(file), STDERR_FILENO);
#endif
    fclose(file);
    if (result < 0) {
        return false;
    }
    strcpy(sSessionDir, dir);
    return true;
}

static void Trace(const char* format, ...) {
    if (!sSessionDir[0]) {
        return;
    }
    char text[PATH_SIZE + 256];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
#ifdef _WIN32
    SYSTEMTIME now;
    GetLocalTime(&now);
    fprintf(stderr, "[%02u:%02u:%02u.%03u] %s\n", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, text);
#else
    struct timespec now;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &now);
    localtime_r(&now.tv_sec, &tm);
    fprintf(stderr, "[%02d:%02d:%02d.%03ld] %s\n", tm.tm_hour, tm.tm_min, tm.tm_sec, now.tv_nsec / 1000000, text);
#endif
    fflush(stderr);
}

// Keep MMOnlineServer.log at its usual location while the server is running.
// Archive only the log of a server we started ourselves.
static void ArchiveServerLog(void) {
    char path[PATH_SIZE];
    snprintf(path, sizeof(path), "%s" SEP "server.log", sSessionDir);
    FILE* source = fopen("MMOnlineServer.log", "rb");
    FILE* dest = source ? fopen(path, "wb") : NULL;
    bool ok = dest != NULL;
    if (dest) {
        char buffer[8192];
        size_t count;
        while ((count = fread(buffer, 1, sizeof(buffer), source)) != 0) {
            if (fwrite(buffer, 1, count, dest) != count) {
                ok = false;
                break;
            }
        }
        if (fclose(dest) != 0 || ferror(source)) {
            ok = false;
        }
    }
    if (source) {
        fclose(source);
    }
    if (!ok) {
        Trace("Could not archive MMOnlineServer.log");
    }
}

static void Say(const char* format, ...) {
    char text[PATH_SIZE + 256];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    bool hadPrompt = sPromptShown;
    ErasePrompt();
    puts(text);
    fflush(stdout);
    if (hadPrompt) {
        DrawPrompt();
    }
    Trace("%s", text);
}

// Without a terminal (started by Steam) the error also shows in a window.
static void Fail(const char* format, ...) {
    char text[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (sSessionDir[0]) {
        Say("MMSteamLink: %s", text);
    } else {
        fprintf(stderr, "MMSteamLink: %s\n", text);
        fflush(stderr);
    }
    if (!options.quietErrors && !HasTerminal()) {
        ShowErrorWindow(text);
    }
}

// MARK: - Steam

#define NEED(field, name)                                             \
    do {                                                              \
        *(void**)(&steam.field) = LibrarySymbol(steam.library, name); \
        if (steam.field == NULL) {                                    \
            Fail("%s is missing %s (too old?)", STEAM_LIBRARY, name); \
            return false;                                             \
        }                                                             \
    } while (0)

// The interfaces that the helper uses, newest version first. An older version that
// has the same functions works too: the flat functions of the library match the
// interface of that library. Many games ship a library with SteamFriends_v017.
static const char* const FRIENDS_VERSIONS[] = { "SteamAPI_SteamFriends_v018", "SteamAPI_SteamFriends_v017", NULL };

static void* FirstSymbol(void* library, const char* const* names) {
    for (size_t i = 0; names[i] != NULL; i++) {
        void* symbol = LibrarySymbol(library, names[i]);
        if (symbol != NULL) {
            return symbol;
        }
    }
    return NULL;
}

static bool HasAllSymbols(void* library) {
    static const char* const NAMES[] = { "SteamAPI_InitFlat", "SteamAPI_SteamNetworkingMessages_SteamAPI_v002",
                                         "SteamAPI_SteamNetworkingUtils_SteamAPI_v004",
                                         "SteamAPI_SteamMatchmaking_v009", "SteamAPI_SteamUser_v023",
                                         "SteamAPI_ManualDispatch_Init" };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        if (LibrarySymbol(library, NAMES[i]) == NULL) {
            return false;
        }
    }
    return FirstSymbol(library, FRIENDS_VERSIONS) != NULL;
}

#define MAX_STEAM_ROOTS 32

// Adds `<library>/steamapps/common` once.
static void AddSteamRoot(char roots[][PATH_SIZE], int* count, const char* library) {
    char root[PATH_SIZE];
    snprintf(root, sizeof(root), "%s" SEP "steamapps" SEP "common", library);
#ifndef _WIN32
    // ~/.steam/steam is usually a link to ~/.local/share/Steam.
    char real[PATH_MAX];
    if (realpath(root, real) == NULL) {
        return;
    }
    snprintf(root, sizeof(root), "%s", real);
#endif
    for (int i = 0; i < *count; i++) {
#ifdef _WIN32
        if (_stricmp(roots[i], root) == 0) {
#else
        if (strcmp(roots[i], root) == 0) {
#endif
            return;
        }
    }
    if (*count < MAX_STEAM_ROOTS) {
        snprintf(roots[(*count)++], PATH_SIZE, "%s", root);
    }
}

// Each Steam install lists all of its library folders (other drives too) in
// steamapps/libraryfolders.vdf, as lines like `"path"  "D:\\SteamLibrary"`.
static void AddLibraryFolders(char roots[][PATH_SIZE], int* count, const char* steam) {
    AddSteamRoot(roots, count, steam);
    char vdf[PATH_SIZE];
    snprintf(vdf, sizeof(vdf), "%s" SEP "steamapps" SEP "libraryfolders.vdf", steam);
    FILE* file = fopen(vdf, "r");
    if (file == NULL) {
        return;
    }
    char line[PATH_SIZE];
    while (fgets(line, sizeof(line), file) != NULL) {
        char* key = strstr(line, "\"path\"");
        if (key == NULL) {
            continue;
        }
        char* open = strchr(key + 6, '"');
        if (open == NULL) {
            continue;
        }
        char folder[PATH_SIZE];
        size_t length = 0;
        for (char* c = open + 1; *c != '\0' && *c != '"' && length + 1 < sizeof(folder); c++) {
            if (c[0] == '\\' && c[1] != '\0') {
                c++;
            }
            folder[length++] = *c;
        }
        folder[length] = '\0';
        if (length > 0) {
            AddSteamRoot(roots, count, folder);
        }
    }
    fclose(file);
}

// The folders of the installed Steam games, in every Steam library.
static int SteamGameRoots(char roots[][PATH_SIZE]) {
    int count = 0;
#ifdef _WIN32
    char steamPath[PATH_SIZE] = { 0 };
    DWORD size = sizeof(steamPath);
    if (RegGetValueA(HKEY_CURRENT_USER, "Software\\Valve\\Steam", "SteamPath", RRF_RT_REG_SZ, NULL, steamPath, &size) ==
        ERROR_SUCCESS) {
        AddLibraryFolders(roots, &count, steamPath);
    }
    size = sizeof(steamPath);
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\WOW6432Node\\Valve\\Steam", "InstallPath", RRF_RT_REG_SZ, NULL,
                     steamPath, &size) == ERROR_SUCCESS) {
        AddLibraryFolders(roots, &count, steamPath);
    }
    AddLibraryFolders(roots, &count, "C:\\Program Files (x86)\\Steam");
#else
    const char* home = getenv("HOME");
    if (home != NULL) {
        static const char* const INSTALLS[] = { "/.local/share/Steam", "/.steam/steam", "/.steam/root",
                                                "/.var/app/com.valvesoftware.Steam/.local/share/Steam",
                                                "/snap/steam/common/.local/share/Steam" };
        for (size_t i = 0; i < sizeof(INSTALLS) / sizeof(INSTALLS[0]); i++) {
            char steam[PATH_SIZE];
            snprintf(steam, sizeof(steam), "%s%s", home, INSTALLS[i]);
            AddLibraryFolders(roots, &count, steam);
        }
    }
#endif
    return count;
}

static bool IsGoodLibrary(const char* path) {
    void* library = OpenLibrary(path);
    if (library == NULL) {
        return false; // for example a 32-bit copy
    }
    bool good = HasAllSymbols(library);
    CloseLibrary(library);
    return good;
}

// Looks for the library in `folder` and its subfolders, `depth` levels down. A game
// keeps it in its own place: bin, linux64, <Game>_Data/Plugins/x86_64 (Unity),
// Engine/Binaries/ThirdParty/Steamworks/... (Unreal), dist/lib64 (Proton).
static bool SearchFolder(const char* folder, int depth, char* path, size_t size) {
    snprintf(path, size, "%s" SEP STEAM_LIBRARY, folder);
    if (FileExists(path) && IsGoodLibrary(path)) {
        return true;
    }
    if (depth == 0) {
        return false;
    }
    char child[PATH_SIZE];
#ifdef _WIN32
    char pattern[PATH_SIZE];
    snprintf(pattern, sizeof(pattern), "%s\\*", folder);
    WIN32_FIND_DATAA entry;
    HANDLE find = FindFirstFileA(pattern, &entry);
    if (find == INVALID_HANDLE_VALUE) {
        return false;
    }
    do {
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && entry.cFileName[0] != '.') {
            snprintf(child, sizeof(child), "%s\\%s", folder, entry.cFileName);
            if (SearchFolder(child, depth - 1, path, size)) {
                FindClose(find);
                return true;
            }
        }
    } while (FindNextFileA(find, &entry));
    FindClose(find);
#else
    DIR* dir = opendir(folder);
    if (dir == NULL) {
        return false;
    }
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        snprintf(child, sizeof(child), "%s/%s", folder, entry->d_name);
        struct stat info;
        // lstat: links are not followed, so a link loop cannot trap the search.
        if (lstat(child, &info) != 0 || !S_ISDIR(info.st_mode)) {
            continue;
        }
        if (SearchFolder(child, depth - 1, path, size)) {
            closedir(dir);
            return true;
        }
    }
    closedir(dir);
#endif
    return false;
}

// A copy of the Steam library ships with many Steam games. Without one next to
// the helper, one from the installed games that is new enough is used.
static bool FindSteamLibrary(char* path, size_t size) {
    static char roots[MAX_STEAM_ROOTS][PATH_SIZE];
    int count = SteamGameRoots(roots);
    for (int r = 0; r < count; r++) {
        // Each game folder, then up to 5 levels inside it.
        if (SearchFolder(roots[r], 6, path, size)) {
            return true;
        }
    }
    return false;
}

static bool LoadSteam(void) {
    char path[PATH_SIZE];
    const char* forced = getenv("MMSTEAMLINK_STEAM_LIB");
    if (forced != NULL && forced[0] != '\0') {
        snprintf(path, sizeof(path), "%s", forced);
    } else {
        snprintf(path, sizeof(path), "%s" SEP STEAM_LIBRARY, sDir);
        if (!FileExists(path) && !FindSteamLibrary(path, sizeof(path))) {
#ifdef _WIN32
            Fail("No Steam game on this computer has a copy of %s that MMSteamLink can use, and there is "
                 "none next to it.\n\nCopy one next to MMSteamLink.exe: many Steam games have it in their "
                 "folder (look for steam_api64.dll, not steam_api.dll), and so does the free Steamworks SDK "
                 "(redistributable_bin\\win64). You can also name it in MMSTEAMLINK_STEAM_LIB.",
                 STEAM_LIBRARY);
#else
            Fail("No Steam game on this computer has a copy of %s that MMSteamLink can use, and there is "
                 "none next to it.\n\nCopy one next to MMSteamLink: many Steam games have it in their "
                 "folder (a 64-bit copy), and so does the free Steamworks SDK "
                 "(redistributable_bin/linux64). You can also name it in MMSTEAMLINK_STEAM_LIB.",
                 STEAM_LIBRARY);
#endif
            return false;
        }
    }
    steam.library = OpenLibrary(path);
    if (steam.library == NULL) {
        Fail("Could not load %s: %s", path, LibraryError());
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
    *(void**)(&steam.SteamFriends) = FirstSymbol(steam.library, FRIENDS_VERSIONS);
    if (steam.SteamFriends == NULL) {
        Fail("%s is too old: it lacks %s. Use a newer copy (see README-Steam.md).", path, FRIENDS_VERSIONS[0]);
        return false;
    }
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
    char appIdPath[PATH_SIZE];
    snprintf(appIdPath, sizeof(appIdPath), "%s" SEP "steam_appid.txt", sDir);
    if (!FileExists(appIdPath)) {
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

static int PeerSlot(SteamID peer) {
    for (int i = 0; i < MAX_MEMBERS; i++) {
        if (sPeers[i] == peer) {
            return i;
        }
    }
    return -1;
}

static void OnCallback(int id, const uint8_t* data, int size) {
    switch (id) {
        case CB_LOBBY_CREATED: {
            if (size < LOBBY_CREATED_ID_OFFSET + 8) {
                break;
            }
            int result = (int)ReadU32(data);
            SteamID lobby = ReadU64(data + LOBBY_CREATED_ID_OFFSET);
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
                char connect[257];
                int length = size - 8 < 256 ? size - 8 : 256;
                memcpy(connect, data + 8, (size_t)length);
                connect[length] = '\0';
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
            if (!peer) {
                break;
            }
            if (options.mode == MODE_HOST && sLobby != 0 && LobbyHasMember(sLobby, peer)) {
                int slot = PeerSlot(peer);
                if (slot < 0) {
                    slot = PeerSlot(0);
                }
                if (slot >= 0 && steam.AcceptSessionWithUser(steam.messages, &identity)) {
                    sPeers[slot] = peer;
                    Say("%s connected.", steam.GetFriendPersonaName(steam.friends, peer));
                }
            } else if (options.mode == MODE_JOIN && peer == sHost) {
                steam.AcceptSessionWithUser(steam.messages, &identity);
            } else {
                Say("Ignored a connection from %llu, who is not in the lobby.", (unsigned long long)peer);
            }
            break;
        }
        case CB_SESSION_FAILED:
            if (size >= (int)sizeof(Identity)) {
                Identity identity;
                memcpy(&identity, data, sizeof(identity));
                SteamID peer = steam.GetSteamID64(&identity);
                if (peer && (PeerSlot(peer) >= 0 || (options.mode == MODE_JOIN && peer == sHost))) {
                    CloseLinksOf(peer);
                }
            }
            Say("Steam lost the connection to a player.");
            break;
        default:
            break;
    }
}

static void PumpSteam(void) {
    steam.DispatchRunFrame(steam.pipe);
    CallbackMsg message;
    for (int i = 0; i < 64 && steam.DispatchNextCallback(steam.pipe, &message); i++) {
        if (sClosing) {
            // Release late callbacks without accepting new sessions during teardown.
            steam.DispatchFreeLastCallback(steam.pipe);
            continue;
        }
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

// MARK: - Links

static Link* FindLink(SteamID peer, uint32_t id) {
    for (int i = 0; i < MAX_LINKS; i++) {
        if (sLinks[i].used && sLinks[i].peer == peer && sLinks[i].id == id) {
            return &sLinks[i];
        }
    }
    return NULL;
}

static Link* NewLink(SteamID peer, uint32_t id, Socket sock) {
    for (int i = 0; i < MAX_LINKS; i++) {
        if (!sLinks[i].used) {
            Link* link = &sLinks[i];
            link->used = true;
            link->peer = peer;
            link->id = id;
            link->socket = sock;
            memcpy(link->frame + 1, &id, 4);
            Trace("Stream opened: slot=%d id=%u", i, id);
            return link;
        }
    }
    return NULL;
}

static void DropLink(Link* link) {
    Trace("Stream closed: slot=%d id=%u local_pending=%zu steam_pending=%u remote_closed=%d",
          (int)(link - sLinks), link->id, link->pending, link->frameSize, link->remoteClosed);
    if (link->socket != BAD_SOCKET) {
        CloseSocket(link->socket);
    }
    free(link->backlog);
    memset(link, 0, sizeof(*link));
}

static void CloseLinksOf(SteamID peer) {
    for (int i = 0; i < MAX_LINKS; i++) {
        if (sLinks[i].used && sLinks[i].peer == peer) {
            DropLink(&sLinks[i]);
        }
    }
    int slot = PeerSlot(peer);
    if (slot >= 0) {
        sPeers[slot] = 0;
    }
    Identity identity = PeerIdentity(peer);
    steam.CloseSessionWithUser(steam.messages, &identity);
}

// A busy peer keeps its frame until the next pass. Do not dispatch callbacks
// inside a send: a lobby departure can invalidate the link being sent.
static void FlushFrame(Link* link) {
    Identity identity = PeerIdentity(link->peer);
    int result =
        steam.SendMessageToUser(steam.messages, &identity, link->frame, link->frameSize, SEND_RELIABLE_NO_NAGLE, 0);
    if (result == RESULT_LIMIT_EXCEEDED && NowMs() < link->retryUntil) {
        sRetries++;
        link->retryAt = NowMs() + 5;
        return;
    }
    if (result != RESULT_OK) {
        Say("Steam send failed on stream %u (result %d).", link->id, result);
        DropLink(link);
        return;
    }
    sBytesSent += link->frameSize - 5;
    link->frameSize = 0;
    if (link->frame[0] == FRAME_CLOSE) {
        DropLink(link);
    }
}

static void SendFrame(Link* link, uint8_t type, uint32_t size) {
    link->frame[0] = type;
    link->frameSize = 5 + size;
    link->retryUntil = NowMs() + SEND_TIMEOUT_MS;
    FlushFrame(link);
}

static void CloseLocal(Link* link) {
    if (link->remoteClosed) {
        DropLink(link);
        return;
    }
    if (link->socket != BAD_SOCKET) {
        CloseSocket(link->socket);
        link->socket = BAD_SOCKET;
    }
    SendFrame(link, FRAME_CLOSE, 0);
}

static void QueueLocal(Link* link, const uint8_t* data, size_t size) {
    if (link->pending == 0 && !link->connecting) {
        int written = (int)send(link->socket, (const char*)data, (int)size, SEND_FLAGS);
        if (written == (int)size) {
            return;
        }
        if (written > 0) {
            data += written;
            size -= (size_t)written;
        } else if (written == 0 || !SocketMustWait()) {
            CloseLocal(link);
            return;
        }
        link->writeUntil = NowMs() + SEND_TIMEOUT_MS;
    }
    if (link->backlog == NULL) {
        link->backlog = malloc(TCP_BACKLOG_BYTES);
    }
    if (link->backlog == NULL || link->pending + size > TCP_BACKLOG_BYTES) {
        Say("Local write queue full on stream %u.", link->id);
        CloseLocal(link);
        return;
    }
    if (link->offset + link->pending + size > TCP_BACKLOG_BYTES) {
        memmove(link->backlog, link->backlog + link->offset, link->pending);
        link->offset = 0;
    }
    memcpy(link->backlog + link->offset + link->pending, data, size);
    link->pending += size;
    if (link->pending > sPeakPending) {
        sPeakPending = link->pending;
    }
}

static void FlushLocal(Link* link) {
    int written = (int)send(link->socket, (const char*)link->backlog + link->offset, (int)link->pending, SEND_FLAGS);
    if (written > 0) {
        link->pending -= (size_t)written;
        link->offset = link->pending ? link->offset + (size_t)written : 0;
        link->writeUntil = NowMs() + SEND_TIMEOUT_MS;
        if (!link->pending && link->remoteClosed) {
            DropLink(link);
        }
    } else if (written == 0 || !SocketMustWait()) {
        CloseLocal(link);
    }
}

static struct sockaddr_in LoopbackAddress(int port) {
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return address;
}

// The startup port probe can wait. A relay connection must let other streams progress.
static Socket ConnectLocal(int port, Link* link) {
    Socket sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == BAD_SOCKET) {
        return BAD_SOCKET;
    }
    if (link != NULL && !SetNonBlocking(sock)) {
        CloseSocket(sock);
        return BAD_SOCKET;
    }
    struct sockaddr_in address = LoopbackAddress(port);
    if (connect(sock, (struct sockaddr*)&address, sizeof(address)) != 0) {
#ifdef _WIN32
        bool pending = WSAGetLastError() == WSAEWOULDBLOCK;
#else
        bool pending = errno == EINPROGRESS;
#endif
        if (!pending || link == NULL) {
            CloseSocket(sock);
            return BAD_SOCKET;
        }
        link->connecting = true;
        link->writeUntil = NowMs() + SEND_TIMEOUT_MS;
    }
    SetNoDelay(sock);
    return sock;
}

static Socket ListenLocal(int port) {
    Socket sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == BAD_SOCKET) {
        return BAD_SOCKET;
    }
#ifndef _WIN32
    // On Windows this would let two programs share the port.
    int on = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof(on));
#endif
    struct sockaddr_in address = LoopbackAddress(port);
    if (bind(sock, (struct sockaddr*)&address, sizeof(address)) != 0 || listen(sock, 8) != 0 || !SetNonBlocking(sock)) {
        CloseSocket(sock);
        return BAD_SOCKET;
    }
    return sock;
}

static bool IsPortTaken(int port) {
    Socket sock = ConnectLocal(port, NULL);
    if (sock != BAD_SOCKET) {
        CloseSocket(sock);
        return true;
    }
    return false;
}

// Limit the batch so a continuous stream cannot starve sockets or callbacks.
static void ReceiveFrames(void) {
    NetMessage* messages[32];
    int count = steam.ReceiveMessagesOnChannel(steam.messages, 0, messages, 32);
    for (int i = 0; i < count; i++) {
        NetMessage* message = messages[i];
        SteamID peer = steam.GetSteamID64(&message->peer);
        const uint8_t* data = (const uint8_t*)message->data;
        bool fromHost = options.mode == MODE_JOIN && peer == sHost;
        if (peer && message->size >= 5 && message->size <= 5 + MAX_PAYLOAD && (fromHost || PeerSlot(peer) >= 0)) {
            uint8_t type = data[0];
            uint32_t id = ReadU32(data + 1);
            Link* link = FindLink(peer, id);
            if (fromHost) {
                sLastFromHostMs = NowMs();
            }
            if (type == FRAME_OPEN && options.mode == MODE_HOST && link == NULL) {
                link = NewLink(peer, id, BAD_SOCKET);
                if (link == NULL) {
                    uint8_t reject[5] = { FRAME_CLOSE };
                    memcpy(reject + 1, &id, 4);
                    steam.SendMessageToUser(steam.messages, &message->peer, reject, 5, SEND_RELIABLE_NO_NAGLE, 0);
                } else {
                    link->socket = ConnectLocal(options.serverPort, link);
                    if (link->socket == BAD_SOCKET) {
                        CloseLocal(link);
                    } else if (sBridgeKey[0]) {
                        // This first frame is constructed here from Steam's sender, never from the game.
                        uint8_t frame[192];
                        int n = snprintf((char*)frame + 4, sizeof(frame) - 4,
                                         "{\"type\":\"STEAM_IDENTITY\",\"key\":\"%s\",\"id\":\"%llu\"}", sBridgeKey,
                                         (unsigned long long)peer);
                        for (int i = 0; i < 4; ++i)
                            frame[i] = (uint8_t)((uint32_t)n >> (8 * i));
                        QueueLocal(link, frame, (size_t)n + 4);
                    }
                }
            } else if (link != NULL && link->socket != BAD_SOCKET && !link->remoteClosed) {
                if (type == FRAME_DATA && message->size > 5) {
                    sBytesReceived += (uint64_t)(message->size - 5);
                    QueueLocal(link, data + 5, (size_t)(message->size - 5));
                } else if (type == FRAME_CLOSE) {
                    // Deliver bytes already received before closing the TCP stream.
                    link->remoteClosed = true;
                    link->frameSize = 0;
                    if (!link->pending) {
                        DropLink(link);
                    }
                }
            }
        }
        steam.ReleaseMessage(message);
    }
}

static void AcceptGameStreams(void) {
    for (int i = 0; i < 8; i++) {
        Socket sock = accept(sListenSocket, NULL, NULL);
        if (sock == BAD_SOCKET) {
            return;
        }
        SetNoDelay(sock);
        if (!SetNonBlocking(sock)) {
            CloseSocket(sock);
            continue;
        }
        Link* link = NewLink(sHost, sNextLinkId++, sock);
        if (link == NULL) {
            CloseSocket(sock);
        } else {
            SendFrame(link, FRAME_OPEN, 0);
        }
    }
}

static void PumpSockets(int waitMs) {
    PollFd fds[MAX_LINKS + 1];
    Link* owners[MAX_LINKS + 1];
    int count = 0;
    memset(fds, 0, sizeof(fds));
    if (sListenSocket != BAD_SOCKET) {
        fds[count].fd = sListenSocket;
        fds[count].events = POLLIN;
        owners[count++] = NULL;
    }
    for (int i = 0; i < MAX_LINKS; i++) {
        Link* link = &sLinks[i];
        if (!link->used) {
            continue;
        }
        if (link->frameSize && NowMs() >= link->retryAt) {
            FlushFrame(link);
        }
        if (!link->used || link->socket == BAD_SOCKET) {
            continue;
        }
        if ((link->pending || link->connecting) && NowMs() >= link->writeUntil) {
            Say("Local socket timed out on stream %u.", link->id);
            CloseLocal(link);
            continue;
        }
        if (!link->frameSize && !link->remoteClosed && !sClosing) {
            fds[count].events |= POLLIN;
        }
        if (link->pending || link->connecting) {
            fds[count].events |= POLLOUT;
        }
        if (fds[count].events) {
            fds[count].fd = link->socket;
            owners[count++] = link;
        }
    }
    if (PollSockets(fds, count, waitMs) <= 0) {
        return;
    }
    for (int i = 0; i < count; i++) {
        if (!fds[i].revents) {
            continue;
        }
        Link* link = owners[i];
        if (link == NULL) {
            AcceptGameStreams();
            continue;
        }
        if (link->connecting) {
            int error = 0;
#ifdef _WIN32
            int length = sizeof(error);
#else
            socklen_t length = sizeof(error);
#endif
            if (getsockopt(link->socket, SOL_SOCKET, SO_ERROR, (char*)&error, &length) != 0 || error != 0) {
                CloseLocal(link);
                continue;
            }
            link->connecting = false;
        }
        if (link->pending && (fds[i].revents & POLLOUT)) {
            FlushLocal(link);
        }
        if (!link->used || link->socket == BAD_SOCKET) {
            continue;
        }
        if (link->frameSize || link->remoteClosed || sClosing) {
            if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                CloseLocal(link);
            }
            continue;
        }
        for (int frame = 0; frame < 4; frame++) {
            int got = (int)recv(link->socket, (char*)link->frame + 5, MAX_PAYLOAD, 0);
            if (got <= 0) {
                if (got == 0 || !SocketMustWait()) {
                    CloseLocal(link);
                }
                break;
            }
            SendFrame(link, FRAME_DATA, (uint32_t)got);
            if (!link->used || link->frameSize) {
                break;
            }
        }
    }
}

static void LogTraffic(void) {
    int streams = 0, blocked = 0;
    for (int i = 0; i < MAX_LINKS; i++) {
        if (sLinks[i].used) {
            streams++;
            blocked += sLinks[i].frameSize != 0;
        }
    }
    Trace("Relay: streams=%d waiting_for_steam=%d sent_bytes=%llu received_bytes=%llu retries=%llu "
          "peak_local_queue_bytes=%zu slowest_pass_ms=%lld", streams, blocked, (unsigned long long)sBytesSent,
          (unsigned long long)sBytesReceived, (unsigned long long)sRetries, sPeakPending, (long long)sSlowestPass);
    sSlowestPass = 0;
    sPeakPending = 0;
}

static void RelayStep(void) {
    int64_t start = NowMs();
    PumpSteam();
    int64_t callbacks = NowMs();
    ReceiveFrames();
    int64_t received = NowMs();
    PumpSockets(5);
    int64_t end = NowMs();
    if (end - start > sSlowestPass) {
        sSlowestPass = end - start;
    }
    static int64_t nextStats;
    if (sSessionDir[0] && end >= nextStats) {
        LogTraffic();
        nextStats = end + 5000;
    }
    static int64_t nextReport;
    if (end - start >= 50 && end >= nextReport) {
        Say("Slow relay pass (ms): callbacks %lld, Steam receive %lld, sockets and sends %lld.",
            (long long)(callbacks - start), (long long)(received - callbacks), (long long)(end - received));
        nextReport = end + 5000;
    }
}

// MARK: - Programs

// The server that this helper started: its input, and its log, which has the replies.
static FILE* sServerReplies;
#ifdef _WIN32
static HANDLE sServerInput = INVALID_HANDLE_VALUE;
#else
static int sServerInput = -1;
#endif

// Starts a program. `serverAddress` and `playerName` go to the game. `hasInput`: this
// helper writes to it through sServerInput.
static bool Launch(Program* program, const char* exe, const char* const args[], const char* logName,
                   const char* serverAddress, const char* playerName, bool hasInput) {
    char logPath[PATH_SIZE] = { 0 };
    if (logName != NULL) {
        snprintf(logPath, sizeof(logPath), "%s" SEP "%s", sDir, logName);
    }
#ifdef _WIN32
    char command[8192];
    size_t used = (size_t)snprintf(command, sizeof(command), "\"%s\"", exe);
    for (int i = 0; args[i] != NULL && used < sizeof(command); i++) {
        used += (size_t)snprintf(command + used, sizeof(command) - used, " \"%s\"", args[i]);
    }
    // The child gets these through the environment of this process.
    if (serverAddress != NULL) {
        SetEnvironmentVariableA("MMO_SERVER", serverAddress);
        SetEnvironmentVariableA("MMO_NAME", playerName != NULL && playerName[0] != '\0' ? playerName : NULL);
        SetEnvironmentVariableA("MMO_LOG_DIR", sSessionDir[0] ? sSessionDir : NULL);
    }
    STARTUPINFOA startup;
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    HANDLE log = INVALID_HANDLE_VALUE;
    HANDLE input = INVALID_HANDLE_VALUE;
    if (logName != NULL) {
        SECURITY_ATTRIBUTES inherit = { sizeof(inherit), NULL, TRUE };
        log =
            CreateFileA(logPath, GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (log != INVALID_HANDLE_VALUE) {
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
            if (hasInput && CreatePipe(&input, &sServerInput, &inherit, 0)) {
                // Only the server gets an end of the pipe, and only the one to read.
                SetHandleInformation(sServerInput, HANDLE_FLAG_INHERIT, 0);
                startup.hStdInput = input;
            }
            startup.hStdOutput = log;
            startup.hStdError = log;
        }
    }
    PROCESS_INFORMATION process;
    memset(&process, 0, sizeof(process));
    // Its own group: a Ctrl+Break for it does not reach this helper.
    BOOL started = CreateProcessA(NULL, command, NULL, NULL, log != INVALID_HANDLE_VALUE, CREATE_NEW_PROCESS_GROUP,
                                  NULL, sDir, &startup, &process);
    if (log != INVALID_HANDLE_VALUE) {
        CloseHandle(log);
    }
    if (input != INVALID_HANDLE_VALUE) {
        CloseHandle(input);
    }
    if (serverAddress != NULL) {
        SetEnvironmentVariableA("MMO_SERVER", NULL);
        SetEnvironmentVariableA("MMO_NAME", NULL);
        SetEnvironmentVariableA("MMO_LOG_DIR", NULL);
    }
    if (!started) {
        Fail("Could not start %s (Windows error %lu).", exe, (unsigned long)GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    program->handle = process.hProcess;
    program->id = process.dwProcessId;
    return true;
#else
    int input[2] = { -1, -1 };
    if (hasInput && pipe(input) == 0) {
        // Not for the game, which starts later.
        fcntl(input[0], F_SETFD, FD_CLOEXEC);
        fcntl(input[1], F_SETFD, FD_CLOEXEC);
        // A server that hangs must not stop the relay too.
        fcntl(input[1], F_SETFL, O_NONBLOCK);
    }
    pid_t pid = fork();
    if (pid != 0) {
        if (input[0] >= 0) {
            close(input[0]);
            sServerInput = input[1];
        }
        program->id = pid;
        return pid > 0;
    }
    if (input[0] >= 0) {
        dup2(input[0], STDIN_FILENO);
    }
    if (logName != NULL) {
        int log = open(logPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (log >= 0) {
            dup2(log, STDOUT_FILENO);
            dup2(log, STDERR_FILENO);
            close(log);
        }
    }
    if (serverAddress != NULL) {
        setenv("MMO_SERVER", serverAddress, 1);
        if (sSessionDir[0]) {
            setenv("MMO_LOG_DIR", sSessionDir, 1);
        }
        if (playerName != NULL && playerName[0] != '\0') {
            setenv("MMO_NAME", playerName, 1);
        }
        // An AppImage without FUSE unpacks itself instead.
        if (access("/dev/fuse", F_OK) != 0) {
            setenv("APPIMAGE_EXTRACT_AND_RUN", "1", 1);
        }
    }
    setpgid(0, 0);
    char* argv[16];
    int argc = 0;
    argv[argc++] = (char*)exe;
    for (int i = 0; args[i] != NULL && argc < 15; i++) {
        argv[argc++] = (char*)args[i];
    }
    argv[argc] = NULL;
    execv(exe, argv);
    fprintf(stderr, "MMSteamLink: could not start %s: %s\n", exe, strerror(errno));
    _exit(127);
#endif
}

static bool IsRunning(const Program* program) {
#ifdef _WIN32
    return program->handle != NULL;
#else
    return program->id > 0;
#endif
}

static bool HasExited(Program* program) {
    if (!IsRunning(program)) {
        return false;
    }
#ifdef _WIN32
    if (WaitForSingleObject(program->handle, 0) == WAIT_OBJECT_0) {
        if (program == &sServer) {
            DWORD code;
            if (GetExitCodeProcess(program->handle, &code)) {
                Trace("Server exit code %lu", (unsigned long)code);
            }
        }
        if (program == &sGame) {
            DWORD code;
            if (!GetExitCodeProcess(program->handle, &code)) {
                Say("The game closed. Could not read the exit code (Windows error %lu).",
                    (unsigned long)GetLastError());
            } else if (code == 0) {
                Say("The game closed normally (exit code 0).");
            } else {
                Say("The game exited with code %lu (0x%08lX). Check logs for the game log and any crash dump.",
                    (unsigned long)code, (unsigned long)code);
            }
        }
        CloseHandle(program->handle);
        program->handle = NULL;
        return true;
    }
#else
    int status;
    if (waitpid(program->id, &status, WNOHANG) == program->id) {
        if (program == &sServer) {
            Trace("Server exit code %d, signal %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1,
                  WIFSIGNALED(status) ? WTERMSIG(status) : 0);
        }
        if (program == &sGame) {
            if (WIFSIGNALED(status)) {
                Say("The game stopped on signal %d (%s). Check the game log in logs/.", WTERMSIG(status),
                    strsignal(WTERMSIG(status)));
            } else if (WEXITSTATUS(status) != 0) {
                Say("The game exited with code %d. Check the game log in logs/.", WEXITSTATUS(status));
            } else {
                Say("The game closed normally (exit code 0).");
            }
        }
        program->id = 0;
        return true;
    }
#endif
    return false;
}

// Asks the program to stop (SIGTERM, or Ctrl+Break on Windows) and waits 5 s.
static void StopProgram(Program* program, const char* name) {
    if (!IsRunning(program)) {
        return;
    }
#ifdef _WIN32
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, program->id);
#else
    kill(program->id, SIGTERM);
#endif
    for (int i = 0; i < 100; i++) {
        if (HasExited(program)) {
            return;
        }
        SleepMs(50);
    }
    Say("%s did not stop, ending it.", name);
#ifdef _WIN32
    TerminateProcess(program->handle, 1);
    WaitForSingleObject(program->handle, 5000);
    CloseHandle(program->handle);
    program->handle = NULL;
#else
    kill(program->id, SIGKILL);
    waitpid(program->id, NULL, 0);
    program->id = 0;
#endif
}

// Only use sibling build trees for a helper running from this checkout's
// steam/build directory. Packaged copies look beside themselves as before.
static bool InSourceBuild(void) {
    const char suffix[] = SEP "steam" SEP "build";
    size_t length = strlen(sDir);
    return length >= sizeof(suffix) - 1 && strcmp(sDir + length - (sizeof(suffix) - 1), suffix) == 0 &&
           FileExists(".." SEP "MMSteamLink.c") && FileExists(".." SEP ".." SEP "CMakeLists.txt");
}

static bool FindGame(void) {
    if (options.gameExe[0] != '\0') {
        return CanRun(options.gameExe);
    }
#ifdef _WIN32
    static const char* const NAMES[] = { "2ship.exe" };
#else
    static const char* const NAMES[] = { "2ship.appimage", "2s2h.elf", "2ship2harkinian.appimage" };
#endif
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        snprintf(options.gameExe, sizeof(options.gameExe), "%s" SEP "%s", sDir, NAMES[i]);
        if (CanRun(options.gameExe)) {
            return true;
        }
    }
    if (InSourceBuild()) {
#ifdef _WIN32
        const char* game = "2ship.exe";
#else
        const char* game = "2s2h.elf";
#endif
        snprintf(options.gameExe, sizeof(options.gameExe), "%s" SEP ".." SEP ".." SEP "build" SEP "mm" SEP "%s", sDir,
                 game);
        if (CanRun(options.gameExe))
            return true;
    }
    options.gameExe[0] = '\0';
    return false;
}

// For the programs that this helper starts. NULL removes it.
static void SetVariable(const char* name, const char* value) {
#ifdef _WIN32
    SetEnvironmentVariableA(name, value);
#else
    if (value != NULL) {
        setenv(name, value, 1);
    } else {
        unsetenv(name);
    }
#endif
}

// roomOwner: the game of the host. Its room is the room of everybody (the server
// runs with --one-room), so a friend never ends up alone in a room of their own.
static void SetRoomOwner(bool roomOwner) {
    SetVariable("MMO_ROOM_OWNER", roomOwner ? "1" : NULL);
}

// The server and the game of the host both get this key, so that no friend can say
// that they are the host and move everybody to another room. With --no-server the
// server has its own key or none: a key that is already set is kept for that.
static bool PrepareKey(const char* variable) {
    const char* given = getenv(variable);
    if (strcmp(variable, "MMO_ROOM_KEY") == 0 && given != NULL && given[0] != '\0') {
        return true;
    }
    uint8_t bytes[16];
#ifdef _WIN32
    bool isRandom = SystemFunction036(bytes, sizeof(bytes)) != 0;
#else
    int file = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    bool isRandom = file >= 0 && read(file, bytes, sizeof(bytes)) == (ssize_t)sizeof(bytes);
    if (file >= 0) {
        close(file);
    }
#endif
    if (!isRandom) {
        Fail("Could not make a key for the room.");
        return false;
    }
    char key[2 * sizeof(bytes) + 1];
    for (size_t i = 0; i < sizeof(bytes); i++) {
        snprintf(key + 2 * i, 3, "%02x", bytes[i]);
    }
    SetVariable(variable, key);
    if (strcmp(variable, "MMO_STEAM_BRIDGE") == 0)
        memcpy(sBridgeKey, key, sizeof(key));
    return true;
}

static bool StartGame(int port, bool roomOwner) {
    if (options.noGame) {
        Say("Start the game yourself. It must connect to 127.0.0.1 port %d.", port);
        return true;
    }
    if (!FindGame()) {
#ifdef _WIN32
        Fail("The game was not found next to MMSteamLink (2ship.exe). Use --game-exe.");
#else
        Fail("The game was not found next to MMSteamLink (2ship.appimage). Use --game-exe.");
#endif
        return false;
    }
    char address[64];
    snprintf(address, sizeof(address), "127.0.0.1:%d", port);
    // Steam is not used by the child, so the name is read here.
    char name[128];
    snprintf(name, sizeof(name), "%s", steam.running ? steam.GetPersonaName(steam.friends) : "");
    const char* const args[] = { NULL };
    SetRoomOwner(roomOwner);
    bool started = Launch(&sGame, options.gameExe, args, NULL, address, name, false);
    SetRoomOwner(false);
    if (!started) {
        return false;
    }
    Say("Started the game: %s", options.gameExe);
    return true;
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
        snprintf(options.serverExe, sizeof(options.serverExe), "%s" SEP SERVER_NAME, sDir);
        if (!CanRun(options.serverExe) && InSourceBuild())
            snprintf(options.serverExe, sizeof(options.serverExe),
                     "%s" SEP ".." SEP ".." SEP "server" SEP "build" SEP SERVER_NAME, sDir);
    }
    if (options.statePath[0] == '\0') {
        snprintf(options.statePath, sizeof(options.statePath), "%s" SEP "mmo_server_state.json", sDir);
    }
    if (!CanRun(options.serverExe)) {
        Fail("The server was not found: %s. Use --server-exe.", options.serverExe);
        return false;
    }
    char port[16];
    snprintf(port, sizeof(port), "%d", options.serverPort);
    // Without the bridge the helper connects to it as a game does: over loopback, without TLS.
    const char* const args[] = { "--port", port, "--state", options.statePath, "--one-room",
                                 sBridgeKey[0] ? NULL : "tls=0", NULL };
    if (!Launch(&sServer, options.serverExe, args, "MMOnlineServer.log", NULL, NULL, true)) {
        return false;
    }
    sStartedServer = true;
    for (int i = 0; i < 100; i++) {
        SleepMs(50);
        if (HasExited(&sServer)) {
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

// MARK: - Host

static bool WaitForLobby(int timeoutMs) {
    int64_t end = NowMs() + timeoutMs;
    while (sLobby == 0 && !sLobbyFailed && !sStop && NowMs() < end) {
        PumpSteam();
        SleepMs(10);
    }
    return sLobby != 0;
}

static void StopSteam(void) {
    if (!steam.running) {
        return;
    }
    sClosing = true;
    Trace("Closing Steam sessions");
    LogTraffic();
    if (sListenSocket != BAD_SOCKET) {
        CloseSocket(sListenSocket);
        sListenSocket = BAD_SOCKET;
    }
    // Give queued bytes and close frames one shared deadline for all streams.
    int64_t deadline = NowMs() + DRAIN_MS;
    while (NowMs() < deadline) {
        bool waiting = false;
        for (int i = 0; i < MAX_LINKS; i++) {
            Link* link = &sLinks[i];
            if (link->used && !link->pending && !link->frameSize) {
                CloseLocal(link);
            }
            waiting |= link->used;
        }
        if (!waiting) {
            break;
        }
        PumpSteam();
        PumpSockets(5);
    }
    for (int i = 0; i < MAX_MEMBERS; i++) {
        if (sPeers[i]) {
            CloseLinksOf(sPeers[i]);
        }
    }
    if (options.mode == MODE_JOIN && sHost) {
        CloseLinksOf(sHost);
    }
    if (sLobby != 0) {
        steam.LeaveLobby(steam.matchmaking, sLobby);
        sLobby = 0;
    }
    if (steam.friends != NULL) {
        steam.ClearRichPresence(steam.friends);
    }
    PumpSteam();
    Trace("Calling SteamAPI_Shutdown");
    steam.Shutdown();
    Trace("Steam shutdown complete");
    steam.running = false;
}

// Gives a typed command to the server.
static void SendToServer(const char* line) {
    char text[MAX_TYPED + 2];
    int size = snprintf(text, sizeof(text), "%s\n", line);
    bool sent = false;
    if (sStartedServer && sServerReplies == NULL) {
        char logPath[PATH_SIZE];
        snprintf(logPath, sizeof(logPath), "%s" SEP "MMOnlineServer.log", sDir);
        sServerReplies = fopen(logPath, "rb");
        if (sServerReplies != NULL) {
            fseek(sServerReplies, 0, SEEK_END);
        }
    }
#ifdef _WIN32
    DWORD written = 0;
    sent = sServerInput != INVALID_HANDLE_VALUE && WriteFile(sServerInput, text, (DWORD)size, &written, NULL);
#else
    sent = sServerInput >= 0 && write(sServerInput, text, (size_t)size) == size;
#endif
    if (!sent) {
        Say(sStartedServer ? "The server did not take the command."
                           : "Commands go to a server that this program started. Type this one in its own terminal.");
    }
}

// Shows the replies, which the server marks in its log.
static void ShowServerReplies(void) {
    static char line[1024];
    static size_t length = 0;
    if (sServerReplies == NULL) {
        return;
    }
    clearerr(sServerReplies);
    int c;
    while ((c = fgetc(sServerReplies)) != EOF) {
        if (c != '\n') {
            if (length + 1 < sizeof(line)) {
                line[length++] = (char)c;
            }
            continue;
        }
        line[length] = '\0';
        length = 0;
        if (strncmp(line, "> ", 2) == 0) {
            Say("%s", line + 2);
        }
    }
}

static int RunHost(void) {
    const char* profiles = getenv("MMO_PROFILES");
    const char* roomKey = getenv("MMO_ROOM_KEY");
    // On by default. Not with a server that already runs, because it does not know the key
    // of the bridge, and not with a game that the host starts without the key of the room:
    // the server would not let it in.
    bool byDefault = !options.noServer && (!options.noGame || (roomKey != NULL && roomKey[0] != '\0'));
    if (profiles != NULL ? strcmp(profiles, "0") != 0 : byDefault) {
        SteamID host = steam.GetSteamID(steam.user);
        if (!host || options.noServer || !PrepareKey("MMO_STEAM_BRIDGE")) {
            Fail("Player profiles need Steam and a server started by the host.");
            return 1;
        }
        char id[32];
        snprintf(id, sizeof(id), "%llu", (unsigned long long)host);
        SetVariable("MMO_STEAM_HOST", id);
    }
    if (!PrepareKey("MMO_ROOM_KEY") || !StartServer()) {
        return 1;
    }
    SetVariable("MMO_STEAM_BRIDGE", NULL);
    SetVariable("MMO_STEAM_HOST", NULL);
    sPendingCall = steam.CreateLobby(steam.matchmaking, LOBBY_FRIENDS_ONLY, MAX_MEMBERS);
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
    if (sStartedServer) {
        Say("Type /help and Enter for the commands of the server.");
    }
    sPrompt = "command: ";
    Say("");

    if (!StartGame(options.serverPort, true)) {
        return 1;
    }
    while (!sStop) {
        RelayStep();
        if (HasExited(&sGame)) {
            break;
        }
        if (HasExited(&sServer)) {
            Fail("The server stopped. See MMOnlineServer.log.");
            break;
        }
        ShowServerReplies();
        char line[MAX_TYPED];
        if (ReadTypedLine(line, sizeof(line))) {
            if (line[0] == '/') {
                SendToServer(line);
            }
            if (line[0] == 'q' || line[0] == 'Q') {
                break;
            }
            if (line[0] == 'i' || line[0] == 'I') {
                steam.InviteDialog(steam.friends, sLobby);
            }
        }
    }
    ErasePrompt();
    sPrompt = "";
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
    if (!HasKeyboard()) {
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
        char line[64];
        if (ReadTypedLine(line, sizeof(line))) {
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
        SleepMs(50);
    }
    return 0;
}

static int RunJoin(void) {
    SetVariable("MMO_ROOM_KEY", NULL);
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
    if (sListenSocket == BAD_SOCKET) {
        Fail("Could not listen on 127.0.0.1 port %d. Use --local-port.", options.localPort);
        return 1;
    }
    steam.SetRichPresence(steam.friends, "status", "Playing Majora's Mask online");
    if (!StartGame(options.localPort, false)) {
        return 1;
    }
    sLastFromHostMs = NowMs();
    bool warned = false;
    while (!sStop) {
        RelayStep();
        if (HasExited(&sGame)) {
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
        char line[64];
        if (ReadTypedLine(line, sizeof(line)) && (line[0] == 'q' || line[0] == 'Q')) {
            break;
        }
    }
    return 0;
}

// MARK: - Main

#ifdef _WIN32
static volatile LONG sCleanedUp = 0;

// Ctrl+C stops the helper. Closing the window gives it a few seconds, enough
// to stop the server so that it saves the room.
static BOOL WINAPI OnConsoleEvent(DWORD event) {
    sStop = 1;
    if (event == CTRL_CLOSE_EVENT || event == CTRL_LOGOFF_EVENT || event == CTRL_SHUTDOWN_EVENT) {
        for (int i = 0; i < 90 && !sCleanedUp; i++) {
            Sleep(50);
        }
    }
    return TRUE;
}
#else
static void OnSignal(int signal) {
    (void)signal;
    sStop = 1;
}
#endif

static void Usage(void) {
    printf("Usage: MMSteamLink [host | join [lobby id]] [options]\n"
           "  --port <n>         port of the server on the host (default %d)\n"
           "  --local-port <n>   port that the game of a friend uses (default %d)\n"
           "  --server-exe <p>   the server (default: %s next to this)\n"
           "  --state <p>        the state file of the server (default: next to this)\n"
           "  --game-exe <p>     the game (default: the game next to this)\n"
           "  --no-server        use a server that already runs on --port\n"
           "  --no-game          do not start the game\n"
           "  --quiet-errors     no error windows\n",
           DEFAULT_SERVER_PORT, DEFAULT_LOCAL_PORT, SERVER_NAME);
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

// The folder of this program. Everything it needs is next to it.
static bool FindOwnFolder(void) {
#ifdef _WIN32
    DWORD length = GetModuleFileNameA(NULL, sDir, (DWORD)sizeof(sDir));
    if (length == 0 || length >= sizeof(sDir)) {
        return false;
    }
    char* slash = strrchr(sDir, '\\');
    if (slash != NULL) {
        *slash = '\0';
    }
    return SetCurrentDirectoryA(sDir) != 0;
#else
    ssize_t length = readlink("/proc/self/exe", sDir, sizeof(sDir) - 1);
    if (length <= 0) {
        return false;
    }
    sDir[length] = '\0';
    char* slash = strrchr(sDir, '/');
    if (slash != NULL) {
        *slash = '\0';
    }
    return chdir(sDir) == 0;
#endif
}

int main(int argc, char** argv) {
    if (!FindOwnFolder()) {
        fprintf(stderr, "MMSteamLink: cannot find its own folder\n");
        return 1;
    }
    if (!ReadOptions(argc, argv)) {
        return 1;
    }
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        Fail("Windows sockets did not start.");
        return 1;
    }
    SetConsoleCtrlHandler(OnConsoleEvent, TRUE);
#else
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = OnSignal;
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    signal(SIGPIPE, SIG_IGN);
#endif

    if (options.mode == MODE_ASK) {
        if (!HasKeyboard()) {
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

    if (OpenSessionLog()) {
        Say("Session logs: %s", sSessionDir);
        Trace("MMSteamLink protocol %s, mode=%s, server_port=%d local_port=%d", LINK_VERSION,
              options.mode == MODE_HOST ? "host" : "join", options.serverPort, options.localPort);
    } else {
        Say("Could not create session logs. Continuing with console output.");
    }
    int result = 1;
    if (StartSteam()) {
        result = options.mode == MODE_HOST ? RunHost() : RunJoin();
    }
    StopSteam();
    if (options.mode == MODE_JOIN && result == 0) {
        Say("Sent %llu bytes, received %llu bytes.", (unsigned long long)sBytesSent, (unsigned long long)sBytesReceived);
    }
    if (IsRunning(&sServer)) {
        Say("Stopping the server, it saves the room.");
        StopProgram(&sServer, "The server");
    }
    if (sStartedServer && sSessionDir[0]) {
        ArchiveServerLog();
    }
    Trace("MMSteamLink exit code %d", result);
#ifdef _WIN32
    WSACleanup();
    sCleanedUp = 1;
#endif
    return result;
}
