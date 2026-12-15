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

// Draw state of the form-specific player poses. A puppet draws with the local
// Player_Draw, so it needs the same values that Player_Draw reads for the
// remote player.
struct MMOnlinePoseState {
    u32 flags1 = 0;       // stateFlags1 bits in MMOnline::DrawStateFlags1
    u32 flags3 = 0;       // stateFlags3 bits in MMOnline::DrawStateFlags3
    u8 trail = 0;         // player->unk_3D0.unk_00: Goron roll trail kind (1, 2, 3)
    u8 zoraFin = 0;       // heldItemAction == PLAYER_IA_ZORA_BOOMERANG: Zora fins open
    f32 sink = 0.0f;      // player->unk_ABC: Deku flower burrow depth, Goron roll height
    f32 glow = 0.0f;      // player->unk_B10[0]: Goron roll colour blend
    s16 barrier = 0;      // player->unk_B62: Zora barrier strength
    s16 rollAngle = 0;    // player->unk_B86[0]: Goron roll angle, Deku bud counter
    s16 spikes = 0;       // player->unk_B86[1]: Goron roll spike level
    s16 rollAxis = 0;     // player->unk_B28: axis yaw of the Goron roll
    s16 tilt = 0;         // player->unk_AAA: Zora body tilt
    s16 barrierRoll = 0;  // player->unk_B8E: Zora barrier roll direction
    s16 charge = 0;       // player->av1.actionVar1: Goron roll charge timer
    Vec3f spinPos{};      // player->unk_AF0[0]: position of the Deku spin effect
};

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

    // Draw state of the form-specific player poses, from the remote player.
    MMOnlinePoseState pose;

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
    // The spawn point from scene load. It names the enemy, because it stays
    // the same on every client while the enemy walks.
    Vec3f home{};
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

    // The state bits that change the player draw code. A puppet copies only
    // these:
    //  stateFlags1: shield held (shield model, Zora fin blade), Zora fins
    //               thrown.
    //  stateFlags3: Deku flower dive, launch, hover and spin; Goron roll ball
    //               and charge aura; Zora swim.
    static constexpr u32 DrawStateFlags1 = PLAYER_STATE1_400000 | PLAYER_STATE1_ZORA_BOOMERANG_THROWN;
    static constexpr u32 DrawStateFlags3 = PLAYER_STATE3_100 | PLAYER_STATE3_200 | PLAYER_STATE3_1000 |
                                           PLAYER_STATE3_2000 | PLAYER_STATE3_40000 | PLAYER_STATE3_8000;

    // Set by the gMMOnline.Debug CVar. Guards the verbose puppet logs.
    static bool DebugLogsEnabled();

    inline static const std::string HANDSHAKE = "HANDSHAKE";
    inline static const std::string ALL_CLIENT_STATE = "ALL_CLIENT_STATE";
    inline static const std::string UPDATE_CLIENT_STATE = "UPDATE_CLIENT_STATE";
    inline static const std::string PLAYER_UPDATE = "PLAYER_UPDATE";
    inline static const std::string NPC_UPDATE = "NPC_UPDATE";
    inline static const std::string ENEMY_UPDATE = "ENEMY_UPDATE";
    inline static const std::string ENEMY_DEATH = "ENEMY_DEATH";
    inline static const std::string ENEMY_SPAWN = "ENEMY_SPAWN";
    inline static const std::string FLAG_STATE = "FLAG_STATE";
    inline static const std::string WORLD_TIME = "WORLD_TIME";
    inline static const std::string TIME_STATE = "TIME_STATE";
    inline static const std::string SOT_REQUEST = "SOT_REQUEST";
    inline static const std::string SOT_PROMPT = "SOT_PROMPT";
    inline static const std::string SOT_VOTE = "SOT_VOTE";
    inline static const std::string SOT_CANCEL = "SOT_CANCEL";
    inline static const std::string SOT_RESET = "SOT_RESET";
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

    // The local player draw reads and then changes some values: it clears the
    // Goron roll trail kind (unk_3D0.unk_00) and writes the spike and fin
    // scale into unk_AF0[0]. Tick runs after the draw, so a hook saves them
    // just before the draw, and PlayerUpdate sends the saved values.
    u8 capturedTrail = 0;
    Vec3f capturedSpinPos{};
    void CaptureLocalDrawState(Player* player);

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
    // Sends the enemies that this machine has not reported yet. The server
    // gives them to the clients near the sender.
    void SendEnemySpawns();
    void SendPacket_EnemySpawn(Actor* actor);
    // Sends the pause state, the clock and the day to the server, once a
    // second.
    void SendPacket_TimeState();
    // Song of Time vote. The client that plays the song asks the room. The
    // other clients get the game prompt and vote. When every client agrees the
    // server resets the room clock to the morning of day 1.
    void SendPacket_SongOfTimeRequest();
    void SendPacket_SongOfTimeVote(bool agree);
    void OnLocalSongOfTimePlayed();
    void OnSongOfTimeChoice(bool agree);
    void HandlePacket_SongOfTimePrompt(nlohmann::json& payload);
    void HandlePacket_SongOfTimeCancel(nlohmann::json& payload);
    void HandlePacket_SongOfTimeReset(nlohmann::json& payload);
    // Runs every frame. Shows the queued prompt and starts the new cycle when
    // the message box is free.
    void ApplySongOfTimeState();
    void ResetSongOfTimeState();
    // True while this client's Song of Time prompt takes part in the vote.
    bool sotLocalRequest = false;
    bool sotPromptQueued = false;
    bool sotPromptOpen = false;
    bool sotResetPending = false;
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
    // Makes the enemy that another client spawned.
    void HandlePacket_EnemySpawn(nlohmann::json& payload);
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
    uint32_t RoomAuthorityClientId() const;
    // The client that owns an enemy: the nearest player in the same scene and
    // room, with the lowest client id on a tie. Every client computes this from
    // the same data, so no packet decides it.
    uint32_t EnemyOwnerClientId(const Vec3f& home) const;
    // True when the owner is near this enemy and its latest enemy list does not
    // have it, so this machine must report the enemy to the owner.
    bool OwnerLacksEnemy(uint32_t owner, s16 id, s16 params, const Vec3f& spawn) const;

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
