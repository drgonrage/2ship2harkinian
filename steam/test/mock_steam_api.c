// A stand-in for libsteam_api.so, for the tests of MMSteamLink on one machine.
//
// It exports the flat API functions that MMSteamLink uses. Each process is one
// Steam user (MOCK_STEAM_ID, MOCK_STEAM_NAME). Messages go over Unix datagram
// sockets in MOCK_STEAM_DIR, and lobbies and rich presence are files there.
// The layouts of the structures follow the Linux Steam headers, as MMSteamLink
// reads them, so this checks the logic of the helper, not Steam itself.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))
#define MAX_QUEUE 4096

typedef struct {
    int32_t user;
    int32_t callback;
    uint8_t* param;
    int32_t paramSize;
} CallbackMsg;

typedef struct {
    _Alignas(8) uint8_t bytes[136];
} Identity;

typedef struct {
    void* data;
    int32_t size;
    uint32_t connection;
    Identity peer;
    uint8_t rest[64];
} NetMessage;

typedef struct {
    int id;
    uint8_t data[300];
    int size;
} Callback;

typedef struct {
    uint64_t from;
    int channel;
    uint8_t* data;
    int size;
} Datagram;

static struct {
    bool started;
    uint64_t self;
    char name[64];
    char dir[512];
    int sock;
    Callback callbacks[64];
    int callbackCount;
    bool holdingCallback;
    uint64_t nextCall;
    uint64_t resultCall[16];
    uint8_t resultData[16][64];
    int resultSize[16];
    uint64_t accepted[64];
    int acceptedCount;
    uint64_t requested[64];
    int requestedCount;
    Datagram queue[MAX_QUEUE];
    int queueCount;
} mock;

static int sObject;

static void Start(void) {
    if (mock.started) {
        return;
    }
    mock.started = true;
    const char* id = getenv("MOCK_STEAM_ID");
    const char* name = getenv("MOCK_STEAM_NAME");
    const char* dir = getenv("MOCK_STEAM_DIR");
    mock.self = id != NULL ? strtoull(id, NULL, 10) : 76561197960265729ull;
    snprintf(mock.name, sizeof(mock.name), "%s", name != NULL ? name : "Player");
    snprintf(mock.dir, sizeof(mock.dir), "%s", dir != NULL ? dir : "/tmp");
    mock.nextCall = 1000;

    mock.sock = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    snprintf(address.sun_path, sizeof(address.sun_path), "%s/%llu.sock", mock.dir, (unsigned long long)mock.self);
    unlink(address.sun_path);
    bind(mock.sock, (struct sockaddr*)&address, sizeof(address));
    fcntl(mock.sock, F_SETFL, O_NONBLOCK);
}

static void PushCallback(int id, const void* data, int size) {
    if (mock.callbackCount >= 64) {
        return;
    }
    Callback* callback = &mock.callbacks[mock.callbackCount++];
    callback->id = id;
    memcpy(callback->data, data, (size_t)size);
    callback->size = size;
}

static uint64_t PushCallResult(int callbackId, const void* data, int size) {
    uint64_t call = mock.nextCall++;
    int slot = (int)(call % 16);
    mock.resultCall[slot] = call;
    memcpy(mock.resultData[slot], data, (size_t)size);
    mock.resultSize[slot] = size;
    // SteamAPICallCompleted_t: the call, the callback id, the size.
    uint8_t done[16];
    memcpy(done, &call, 8);
    memcpy(done + 8, &callbackId, 4);
    memcpy(done + 12, &size, 4);
    PushCallback(703, done, 16);
    return call;
}

static void LobbyPath(uint64_t lobby, char* path, size_t size) {
    snprintf(path, size, "%s/lobby_%llu.txt", mock.dir, (unsigned long long)lobby);
}

// MARK: - Core

EXPORT bool SteamAPI_IsSteamRunning(void) {
    return getenv("MOCK_STEAM_OFF") == NULL;
}

EXPORT int SteamAPI_InitFlat(char* error) {
    (void)error;
    Start();
    return 0;
}

EXPORT bool SteamAPI_InitSafe(void) {
    Start();
    return true;
}

EXPORT void SteamAPI_Shutdown(void) {
    char path[600];
    snprintf(path, sizeof(path), "%s/%llu.sock", mock.dir, (unsigned long long)mock.self);
    unlink(path);
    close(mock.sock);
}

EXPORT int32_t SteamAPI_GetHSteamPipe(void) {
    return 1;
}

EXPORT void SteamAPI_ManualDispatch_Init(void) {
}

static bool IsAccepted(uint64_t peer) {
    for (int i = 0; i < mock.acceptedCount; i++) {
        if (mock.accepted[i] == peer) {
            return true;
        }
    }
    return false;
}

static void Accept(uint64_t peer) {
    if (!IsAccepted(peer) && mock.acceptedCount < 64) {
        mock.accepted[mock.acceptedCount++] = peer;
    }
}

// Reads the datagrams that came. A new peer raises a session request.
EXPORT void SteamAPI_ManualDispatch_RunFrame(int32_t pipe) {
    (void)pipe;
    uint8_t buffer[70000];
    for (;;) {
        ssize_t got = recv(mock.sock, buffer, sizeof(buffer), 0);
        if (got < 12 || mock.queueCount >= MAX_QUEUE) {
            break;
        }
        Datagram* datagram = &mock.queue[mock.queueCount++];
        memcpy(&datagram->from, buffer, 8);
        memcpy(&datagram->channel, buffer + 8, 4);
        datagram->size = (int)got - 12;
        datagram->data = malloc((size_t)datagram->size + 1);
        memcpy(datagram->data, buffer + 12, (size_t)datagram->size);
        if (!IsAccepted(datagram->from)) {
            bool asked = false;
            for (int i = 0; i < mock.requestedCount; i++) {
                asked = asked || mock.requested[i] == datagram->from;
            }
            if (!asked && mock.requestedCount < 64) {
                mock.requested[mock.requestedCount++] = datagram->from;
                Identity identity = { { 0 } };
                identity.bytes[0] = 16;
                memcpy(identity.bytes + 8, &datagram->from, 8);
                PushCallback(1251, &identity, sizeof(identity));
            }
        }
    }
}

EXPORT bool SteamAPI_ManualDispatch_GetNextCallback(int32_t pipe, CallbackMsg* out) {
    (void)pipe;
    if (mock.callbackCount == 0) {
        return false;
    }
    out->user = 1;
    out->callback = mock.callbacks[0].id;
    out->param = mock.callbacks[0].data;
    out->paramSize = mock.callbacks[0].size;
    mock.holdingCallback = true;
    return true;
}

EXPORT void SteamAPI_ManualDispatch_FreeLastCallback(int32_t pipe) {
    (void)pipe;
    if (mock.holdingCallback && mock.callbackCount > 0) {
        memmove(&mock.callbacks[0], &mock.callbacks[1], sizeof(Callback) * (size_t)(mock.callbackCount - 1));
        mock.callbackCount--;
    }
    mock.holdingCallback = false;
}

EXPORT bool SteamAPI_ManualDispatch_GetAPICallResult(int32_t pipe, uint64_t call, void* out, int size, int callback,
                                                     bool* failed) {
    (void)pipe;
    (void)callback;
    int slot = (int)(call % 16);
    if (mock.resultCall[slot] != call || size < mock.resultSize[slot]) {
        *failed = true;
        return false;
    }
    memcpy(out, mock.resultData[slot], (size_t)mock.resultSize[slot]);
    *failed = false;
    return true;
}

// MARK: - Interfaces

EXPORT void* SteamAPI_SteamUser_v023(void) {
    return &sObject;
}
EXPORT void* SteamAPI_SteamFriends_v018(void) {
    return &sObject;
}
EXPORT void* SteamAPI_SteamMatchmaking_v009(void) {
    return &sObject;
}
EXPORT void* SteamAPI_SteamNetworkingMessages_SteamAPI_v002(void) {
    return &sObject;
}
EXPORT void* SteamAPI_SteamNetworkingUtils_SteamAPI_v004(void) {
    return &sObject;
}

EXPORT uint64_t SteamAPI_ISteamUser_GetSteamID(void* self) {
    (void)self;
    return mock.self;
}

// MARK: - Friends

EXPORT const char* SteamAPI_ISteamFriends_GetPersonaName(void* self) {
    (void)self;
    return mock.name;
}

EXPORT const char* SteamAPI_ISteamFriends_GetFriendPersonaName(void* self, uint64_t id) {
    (void)self;
    static char name[64];
    snprintf(name, sizeof(name), "Friend %llu", (unsigned long long)(id % 1000));
    return name;
}

EXPORT int SteamAPI_ISteamFriends_GetFriendCount(void* self, int flags) {
    (void)self;
    (void)flags;
    return 0;
}

EXPORT uint64_t SteamAPI_ISteamFriends_GetFriendByIndex(void* self, int index, int flags) {
    (void)self;
    (void)index;
    (void)flags;
    return 0;
}

EXPORT bool SteamAPI_ISteamFriends_GetFriendGamePlayed(void* self, uint64_t id, void* info) {
    (void)self;
    (void)id;
    (void)info;
    return false;
}

EXPORT bool SteamAPI_ISteamFriends_SetRichPresence(void* self, const char* key, const char* value) {
    (void)self;
    char path[600];
    snprintf(path, sizeof(path), "%s/presence_%llu.txt", mock.dir, (unsigned long long)mock.self);
    FILE* file = fopen(path, "a");
    if (file != NULL) {
        fprintf(file, "%s=%s\n", key, value);
        fclose(file);
    }
    return true;
}

EXPORT void SteamAPI_ISteamFriends_ClearRichPresence(void* self) {
    (void)self;
}

EXPORT void SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog(void* self, uint64_t lobby) {
    (void)self;
    (void)lobby;
}

// MARK: - Lobbies

static void AppendLobby(uint64_t lobby, const char* line) {
    char path[600];
    LobbyPath(lobby, path, sizeof(path));
    FILE* file = fopen(path, "a");
    if (file != NULL) {
        fprintf(file, "%s\n", line);
        fclose(file);
    }
}

// Reads the lobby file: the owner, the members and the data.
static int ReadLobby(uint64_t lobby, uint64_t* owner, uint64_t* members, int maxMembers, const char* key, char* value,
                     size_t valueSize) {
    char path[600];
    LobbyPath(lobby, path, sizeof(path));
    FILE* file = fopen(path, "r");
    if (file == NULL) {
        return -1;
    }
    int count = 0;
    char line[512];
    while (fgets(line, sizeof(line), file) != NULL) {
        line[strcspn(line, "\n")] = '\0';
        if (strncmp(line, "owner ", 6) == 0 && owner != NULL) {
            *owner = strtoull(line + 6, NULL, 10);
        } else if (strncmp(line, "member ", 7) == 0) {
            if (members != NULL && count < maxMembers) {
                members[count] = strtoull(line + 7, NULL, 10);
            }
            count++;
        } else if (strncmp(line, "data ", 5) == 0 && key != NULL) {
            char* name = line + 5;
            char* space = strchr(name, ' ');
            if (space != NULL) {
                *space = '\0';
                if (strcmp(name, key) == 0) {
                    snprintf(value, valueSize, "%s", space + 1);
                }
            }
        }
    }
    fclose(file);
    return count;
}

EXPORT uint64_t SteamAPI_ISteamMatchmaking_CreateLobby(void* self, int type, int maxMembers) {
    (void)self;
    (void)type;
    (void)maxMembers;
    uint64_t lobby = 0x0186000000000000ull | (mock.self & 0xFFFFFFFFull);
    char line[64];
    char path[600];
    LobbyPath(lobby, path, sizeof(path));
    unlink(path);
    snprintf(line, sizeof(line), "owner %llu", (unsigned long long)mock.self);
    AppendLobby(lobby, line);
    snprintf(line, sizeof(line), "member %llu", (unsigned long long)mock.self);
    AppendLobby(lobby, line);
    // LobbyCreated_t, 4-byte packing: the result, then the lobby at 4.
    uint8_t result[12];
    int ok = 1;
    memcpy(result, &ok, 4);
    memcpy(result + 4, &lobby, 8);
    return PushCallResult(513, result, 12);
}

EXPORT uint64_t SteamAPI_ISteamMatchmaking_JoinLobby(void* self, uint64_t lobby) {
    (void)self;
    uint64_t owner = 0;
    int members = ReadLobby(lobby, &owner, NULL, 0, NULL, NULL, 0);
    if (members >= 0) {
        char line[64];
        snprintf(line, sizeof(line), "member %llu", (unsigned long long)mock.self);
        AppendLobby(lobby, line);
    }
    // LobbyEnter_t: the lobby, permissions, locked, then the answer at 16.
    uint8_t result[20] = { 0 };
    uint32_t answer = members >= 0 ? 1 : 2;
    memcpy(result, &lobby, 8);
    memcpy(result + 16, &answer, 4);
    return PushCallResult(504, result, 20);
}

EXPORT void SteamAPI_ISteamMatchmaking_LeaveLobby(void* self, uint64_t lobby) {
    (void)self;
    (void)lobby;
}

EXPORT bool SteamAPI_ISteamMatchmaking_SetLobbyData(void* self, uint64_t lobby, const char* key, const char* value) {
    (void)self;
    char line[512];
    snprintf(line, sizeof(line), "data %s %s", key, value);
    AppendLobby(lobby, line);
    return true;
}

EXPORT const char* SteamAPI_ISteamMatchmaking_GetLobbyData(void* self, uint64_t lobby, const char* key) {
    (void)self;
    static char value[256];
    value[0] = '\0';
    ReadLobby(lobby, NULL, NULL, 0, key, value, sizeof(value));
    return value;
}

EXPORT uint64_t SteamAPI_ISteamMatchmaking_GetLobbyOwner(void* self, uint64_t lobby) {
    (void)self;
    uint64_t owner = 0;
    ReadLobby(lobby, &owner, NULL, 0, NULL, NULL, 0);
    return owner;
}

EXPORT int SteamAPI_ISteamMatchmaking_GetNumLobbyMembers(void* self, uint64_t lobby) {
    (void)self;
    int count = ReadLobby(lobby, NULL, NULL, 0, NULL, NULL, 0);
    return count < 0 ? 0 : count;
}

EXPORT uint64_t SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex(void* self, uint64_t lobby, int index) {
    (void)self;
    uint64_t members[64] = { 0 };
    int count = ReadLobby(lobby, NULL, members, 64, NULL, NULL, 0);
    return index >= 0 && index < count && index < 64 ? members[index] : 0;
}

// MARK: - Networking

EXPORT void SteamAPI_SteamNetworkingIdentity_SetSteamID64(Identity* identity, uint64_t id) {
    memset(identity, 0, sizeof(*identity));
    identity->bytes[0] = 16;
    memcpy(identity->bytes + 8, &id, 8);
}

EXPORT uint64_t SteamAPI_SteamNetworkingIdentity_GetSteamID64(const Identity* identity) {
    uint64_t id;
    memcpy(&id, identity->bytes + 8, 8);
    return id;
}

EXPORT int SteamAPI_ISteamNetworkingMessages_SendMessageToUser(void* self, const Identity* peer, const void* data,
                                                               uint32_t size, int flags, int channel) {
    (void)self;
    (void)flags;
    uint64_t to = SteamAPI_SteamNetworkingIdentity_GetSteamID64(peer);
    // Whoever sends first has the session open.
    Accept(to);
    uint8_t buffer[70000];
    if (size + 12 > sizeof(buffer)) {
        return 2;
    }
    memcpy(buffer, &mock.self, 8);
    memcpy(buffer + 8, &channel, 4);
    memcpy(buffer + 12, data, size);
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    snprintf(address.sun_path, sizeof(address.sun_path), "%s/%llu.sock", mock.dir, (unsigned long long)to);
    // Tests can make Steam busy for a while, like k_EResultLimitExceeded.
    static int sBusy = -1;
    if (sBusy < 0) {
        sBusy = getenv("MOCK_STEAM_BUSY") != NULL ? atoi(getenv("MOCK_STEAM_BUSY")) : 0;
    }
    static unsigned sSends = 0;
    if (sBusy > 0 && (++sSends % (unsigned)sBusy) == 0) {
        return 25;
    }
    ssize_t sent = sendto(mock.sock, buffer, size + 12, 0, (struct sockaddr*)&address, sizeof(address));
    if (sent < 0) {
        return errno == EAGAIN || errno == EWOULDBLOCK ? 25 : 3;
    }
    return 1;
}

EXPORT int SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel(void* self, int channel, NetMessage** out,
                                                                      int max) {
    (void)self;
    SteamAPI_ManualDispatch_RunFrame(1);
    int count = 0;
    int kept = 0;
    for (int i = 0; i < mock.queueCount; i++) {
        Datagram* datagram = &mock.queue[i];
        if (count < max && datagram->channel == channel && IsAccepted(datagram->from)) {
            NetMessage* message = calloc(1, sizeof(NetMessage));
            message->data = datagram->data;
            message->size = datagram->size;
            SteamAPI_SteamNetworkingIdentity_SetSteamID64(&message->peer, datagram->from);
            out[count++] = message;
        } else {
            mock.queue[kept++] = *datagram;
        }
    }
    mock.queueCount = kept;
    return count;
}

EXPORT bool SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser(void* self, const Identity* peer) {
    (void)self;
    Accept(SteamAPI_SteamNetworkingIdentity_GetSteamID64(peer));
    return true;
}

EXPORT bool SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser(void* self, const Identity* peer) {
    (void)self;
    (void)peer;
    return true;
}

EXPORT void SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess(void* self) {
    (void)self;
}

EXPORT void SteamAPI_SteamNetworkingMessage_t_Release(NetMessage* message) {
    free(message->data);
    free(message);
}
