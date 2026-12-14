#ifndef MM_ONLINE_H
#define MM_ONLINE_H
#ifdef __cplusplus

#include <cstdint>
#include <ctime>
#include <map>
#include <mutex>
#include <queue>
#include <string>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "2s2h/Network/Network.h"

extern "C" {
#include "z64.h"
#include "variables.h"
#include "functions.h"
}

// Verbose logs. They print only when the debug CVar is on.
#define MMO_DEBUG_LOG(...)                     \
    do {                                       \
        if (MMOnline::DebugLogsEnabled()) {    \
            SPDLOG_INFO(__VA_ARGS__);          \
        }                                      \
    } while (0)

// The CVar names are shared by the menu and the network code.
namespace MMOnlineCVar {
inline constexpr const char* Enabled = "gMMOnline.Enabled";
inline constexpr const char* Host = "gMMOnline.Host";
inline constexpr const char* Port = "gMMOnline.Port";
inline constexpr const char* Name = "gMMOnline.Name";
inline constexpr const char* Room = "gMMOnline.Room";
inline constexpr const char* ShowOtherPlayers = "gMMOnline.ShowOtherPlayers";
// Share the current scene flags (switches, chests and rooms) with the other
// players.
inline constexpr const char* FlagSync = "gMMOnline.FlagSync";
inline constexpr const char* Debug = "gMMOnline.Debug";
// Test aid. When it is 1, the client kills the enemies near the local player
// once, when another player is in the scene. The test uses it to make an
// authority kill an enemy without keyboard input.
inline constexpr const char* DebugKillEnemies = "gMMOnline.DebugKillEnemies";
} // namespace MMOnlineCVar

// One connected client, as this machine knows it.
struct MMOnlineClientState {
    uint32_t clientId = 0;
    std::string name;
    std::string room;
    std::string version;
    bool online = false;
    bool self = false;
    bool isSaveLoaded = false;

    // Slow changing data, sent on scene changes.
    s16 sceneNum = -1;
    s8 roomNum = -1;
    s32 entranceIndex = 0;
    u8 form = PLAYER_FORM_HUMAN;

    // Realtime data, sent every frame while another player is in the scene.
    PosRot posRot{};
    Vec3s joints[PLAYER_LIMB_MAX]{};
    u8 modelGroup = 0;
    u8 currentMask = 0;
    u8 sword = 0;
    u8 shield = 0;
    Vec3s prevTransl{};

    // Tip of the remote hookshot while it is out. Not used when inactive.
    Vec3f hookTip{};
    bool hookActive = false;

    // Local puppet actor (null when the player is not in this scene).
    Actor* puppet = nullptr;
};

// One enemy actor of another client, as this machine sees it.
struct MMOnlineEnemyState {
    s16 id = 0;
    s16 params = 0;
    s16 variant = 0;
    Vec3f pos{};
    s16 rotX = 0;
    s16 rotY = 0;
    s16 rotZ = 0;
    Vec3f velocity{};
    // Health and the colour filter of the last hit. The filter draws the
    // damage flash on the follower's copy.
    u8 health = 0;
    u16 colorFilterParams = 0;
    u8 colorFilterTimer = 0;
    bool hasHealth = false;
};

// One NPC actor of another client, as this machine sees it.
struct MMOnlineNpcState {
    s16 id = 0;
    s16 params = 0;
    // Number of this actor among the actors with the same id and params. Both
    // machines sort that group by home position, so the number is the same on
    // both sides and the match never swaps to another actor.
    s16 variant = 0;
    Vec3f pos{};
    s16 rotX = 0;
    s16 rotY = 0;
    s16 rotZ = 0;
    Vec3f velocity{};
};

class MMOnline : public Network {
  public:
    static MMOnline* Instance;

    static constexpr const char* ClientVersion = "MMO000001";

    // Set by the gMMOnline.Debug CVar. Guards the verbose puppet logs.
    static bool DebugLogsEnabled();

    inline static const std::string HANDSHAKE = "HANDSHAKE";
    inline static const std::string ALL_CLIENT_STATE = "ALL_CLIENT_STATE";
    inline static const std::string UPDATE_CLIENT_STATE = "UPDATE_CLIENT_STATE";
    inline static const std::string PLAYER_UPDATE = "PLAYER_UPDATE";
    inline static const std::string NPC_UPDATE = "NPC_UPDATE";
    inline static const std::string ENEMY_UPDATE = "ENEMY_UPDATE";
    inline static const std::string ENEMY_DEATH = "ENEMY_DEATH";
    inline static const std::string FLAG_STATE = "FLAG_STATE";
    inline static const std::string WORLD_TIME = "WORLD_TIME";
    inline static const std::string TIME_STATE = "TIME_STATE";
    inline static const std::string SERVER_MESSAGE = "SERVER_MESSAGE";
    inline static const std::string HEARTBEAT = "HEARTBEAT";

    uint32_t ownClientId = 0;
    std::map<uint32_t, MMOnlineClientState> clients;
    // Latest NPC list per client. Only the authority client is applied.
    std::map<uint32_t, std::vector<MMOnlineNpcState>> remoteNpcs;
    // Time when each NPC list arrived, in milliseconds.
    std::map<uint32_t, int64_t> remoteNpcTimeMs;
    // The clock that the server owns. Every client follows it.
    bool hasServerTime = false;
    u16 serverTime = 0;
    u8 serverDay = 0;
    int64_t serverTimeMs = 0;
    // Latest enemy list per client.
    std::map<uint32_t, std::vector<MMOnlineEnemyState>> remoteEnemies;
    std::map<uint32_t, int64_t> remoteEnemyTimeMs;

    void Enable();
    void Disable();

    void OnConnected() override;
    void OnDisconnected() override;
    void OnIncomingJson(nlohmann::json payload) override;

    // Runs on the game thread once per frame.
    void Tick();

    // Puppet handling lives in RemotePlayer.cpp.
    void RefreshPuppets();
    void RemovePuppets();
    void OnPuppetActorKilled(Actor* actor);
    // Removes the puppet of one client, for example when the server drops it.
    void KillPuppetForClient(uint32_t clientId);

    bool IsSaveLoaded() const;

    void SendPacket_Handshake();
    void SendPacket_UpdateClientState();
    void SendPacket_PlayerUpdate();
    void SendPacket_NpcUpdate();
    void SendPacket_EnemyUpdate();
    // Sends the pause state, the clock and the day to the server, once a
    // second.
    void SendPacket_TimeState();
    // Sends the scene flags of the local game, once a second, when flag sync
    // is on.
    void SendPacket_FlagState();
    // Sends the death of one enemy to the other clients. Only the authority
    // calls this.
    void SendPacket_EnemyDeath(Actor* actor);

    void HandlePacket_AllClientState(nlohmann::json& payload);
    void HandlePacket_UpdateClientState(nlohmann::json& payload);
    void HandlePacket_PlayerUpdate(nlohmann::json& payload);
    void HandlePacket_NpcUpdate(nlohmann::json& payload);
    void HandlePacket_EnemyUpdate(nlohmann::json& payload);
    void HandlePacket_EnemyDeath(nlohmann::json& payload);
    // Sets the flags that another client reports. Flags are added, never
    // cleared, so two players cannot undo each other.
    void HandlePacket_FlagState(nlohmann::json& payload);
    // Test aid for the two-client test. Kills the enemies near the local
    // player. It only runs when gMMOnline.DebugKillEnemies is set.
    void DebugKillNearbyEnemies();
    void HandlePacket_WorldTime(nlohmann::json& payload);
    // Sets the local clock to the clock of the server.
    void ApplyServerTime();
    // Moves the local NPCs to the positions of the authority client.
    void ApplyRemoteNpcs();
    // Moves the local enemies to the positions of the authority client.
    void ApplyRemoteEnemies();
    // Drops the saved enemy home positions. Call this when the scene or the
    // connection changes, because the saved positions then belong to another
    // set of actors.
    void ResetEnemySyncState();
    void HandlePacket_ServerMessage(nlohmann::json& payload);

    nlohmann::json PrepClientState();

  private:
    void ProcessIncoming();
    bool HasOtherPlayerInScene() const;
    std::string CurrentRoomSceneSignature() const;
    // Lowest client id that is in this scene. Its NPCs, enemies and clock
    // win.
    uint32_t AuthorityClientId() const;

    std::mutex m_incomingMutex;
    std::queue<nlohmann::json> m_incoming;

    time_t m_lastPlayerUpdate = 0;
    int64_t m_lastNpcUpdateMs = 0;
    time_t m_lastHeartbeat = 0;
    time_t m_lastStateCheck = 0;
    time_t m_lastTimeState = 0;
    time_t m_lastFlagState = 0;
    std::string m_lastSignature;
};

#endif // __cplusplus
#endif // MM_ONLINE_H
