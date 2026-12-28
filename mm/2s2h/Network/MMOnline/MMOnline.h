#ifndef MM_ONLINE_H
#define MM_ONLINE_H
#ifdef __cplusplus

#include <array>
#include <cstdint>
#include <ctime>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "2s2h/Network/Network.h"
#include "ActorSync.h"
#include "RemoteAudio.h"
#include "RemoteText.h"
#include "RemoteMotion.h"
#include "CartSync.h"
#include "HideoutSync.h"
#include "RobberySync.h"
#include "SceneSync.h"

extern "C" {
#include "z64.h"
#include "PlayerEffects.h"
#include "variables.h"
#include "functions.h"
}

// Verbose logs. They print only when the debug CVar is on.
#define MMO_DEBUG_LOG(...)                  \
    do {                                    \
        if (MMOnline::DebugLogsEnabled()) { \
            SPDLOG_INFO(__VA_ARGS__);       \
        }                                   \
    } while (0)

// The CVar names are shared by the menu and the network code.
namespace MMOnlineCVar {
inline constexpr const char* Enabled = "gMMOnline.Enabled";
inline constexpr const char* Host = "gMMOnline.Host";
inline constexpr const char* Port = "gMMOnline.Port";
inline constexpr const char* Name = "gMMOnline.Name";
inline constexpr const char* Room = "gMMOnline.Room";
inline constexpr const char* ShowOtherPlayers = "gMMOnline.ShowOtherPlayers";
// Share the world: switches, doors, chests, torches and items (WorldSync.h).
inline constexpr const char* FlagSync = "gMMOnline.FlagSync";
// Share the quest items that go to characters, and what they remember of it.
inline constexpr const char* QuestSync = "gMMOnline.QuestSync";
// Share the story: cleared temples, side quests and what the characters remember.
inline constexpr const char* StorySync = "gMMOnline.StorySync";
// Show the text chat and open it with Y or a slash (Chat.h).
inline constexpr const char* Chat = "gMMOnline.Chat";
// The name of the key that shows the pings of the room (PingMenu.h).
inline constexpr const char* PingKey = "gMMOnline.PingKey";
inline constexpr const char* Debug = "gMMOnline.Debug";
// Test aid. When it is 1, the client kills the enemies near the local player
// once, when another player is in the scene. The test uses it to make an
// authority kill an enemy without keyboard input.
inline constexpr const char* DebugKillEnemies = "gMMOnline.DebugKillEnemies";
// Test aid for the boss fights (debug_scripts/boss_test.py), a sum of these bits.
// 1: a boss that waits for its intro longer than a few seconds skips it.
// 2: every few seconds the nearest boss loses some health, as from a hit of the
//    player of this machine. A Bio Deku Baba loses its head instead.
// 4: the hits of 2 come also while no other player is in the scene.
inline constexpr const char* DebugBossTest = "gMMOnline.DebugBossTest";
// Test aid for a conversation next to a cutscene of another player, a sum of these
// bits. It starts once another player is in the scene, and logs the state every second.
// 1: after 5 s the player talks to the nearest NPC and stays in the conversation.
// 2: after 10 s the player starts a camera cutscene of the scene, for 6 s.
// 4: after 5 s the player talks to the mayor (the mayor's meeting with Mutoh and
//    Viscen) and presses A through the text, then logs when the talk is over.
// 8: as 4, but the player talks to Mutoh: Mutoh and Viscen argue, then the mayor
//    takes the player into the meeting.
// 16: with 4 or 8, the player starts 12 s later, while the other's meeting goes on.
inline constexpr const char* DebugTalkTest = "gMMOnline.DebugTalkTest";
// Test aid for the shared story, owl statues and map, a sum of these bits.
// 1: 5 s after the save loads, the player sets some of them, shared ones and ones
//    that stay with each player. It sets more 5 s after another player is there.
// 2: the player logs what it has of them every 2 s.
// 4: as the save loads, before the room's save comes, the player writes some
//    progress of its own straight into the save, as if it played alone before.
// 8: as the save loads, before the room's save comes, the player gets the items of
//    a skipped first cycle (magic, Ocarina, Deku Mask, Song of Time and of Healing).
//    With 2 it also logs which of them it has.
// 16: 5 s after another player is there, the player starts the game of the Bombers
//    as a human and catches the first and the third Bomber, as the game does. With 2
//    it also logs the Bombers caught and their count.
// 32: 5 s after another player is there, the player starts the ride with Cremia,
//    as her cart does. With 2 it also logs the ride flag and the entrance.
// 64: the player goes next to Jim of the Bombers, and logs where Jim is once a second.
// 128: 5 s after another player is there, the player starts the game of the Bombers
//    as a human, loads the scene again and logs the hidden Bombers and the caught
//    ones. With 256 the player also goes to a hidden Bomber until it is caught.
// 512: 5 s after another player is there, the player picks up a Piece of Heart (the
//    collectible 10 of the scene), then resets the game as Ctrl+R does and logs its
//    hearts after the save loads again.
// 2048: with 32 the ride starts at the track. Its intro is skipped for this player.
// 4096: on the ride, this player hits each bandit that attacks while the game of
//    another player runs the chase.
// 8192: on the ride, this player shoots an arrow at each bandit just before it reaches the pots.
inline constexpr const char* DebugStoryTest = "gMMOnline.DebugStoryTest";
// Test aid for the songs of time, a sum of these bits. The steps start 8 s after
// another player is in the scene.
// 1: the player plays the songs one after the other, 20 s apart: the Song of Double
//    Time twice (to the night, then to the dawn), the Inverted Song of Time twice
//    (slow, then normal) and the Song of Time. It opens the prompt as the game does
//    after the song.
// 2: the player answers yes to every prompt of a song of time, as with the A button.
// 4: the player logs its clock every second.
// 8: the player plays only the Song of Time.
// 16: when the vote of another player's Song of Time comes, the player plays the
//    Song of Time too, before the prompt of that vote opens. On the roof of the
//    Clock Tower at the end of the first cycle every player holds the ocarina.
inline constexpr const char* DebugSongTest = "gMMOnline.DebugSongTest";
// Test aid for whole quests: with 1 a script plays the game through a file, and the game logs
// the characters, flags and items of the quest (QuestTest.cpp).
inline constexpr const char* DebugQuestTest = "gMMOnline.DebugQuestTest";
// Test aid for the enemies that grab the player. The actor id that the room master
// spawns 8 s after another player came, in front of that player, with the params of
// DebugEnemyParams. Every player logs what holds them every second.
inline constexpr const char* DebugEnemyTest = "gMMOnline.DebugEnemyTest";
inline constexpr const char* DebugEnemyParams = "gMMOnline.DebugEnemyParams";
// Test aid for Epona: with 1 the player comes into the scene on her, with 2 the player
// only logs what it sees of her.
inline constexpr const char* DebugHorseTest = "gMMOnline.DebugHorseTest";
// Test aid for a rescue: the room master lets a bomb go off at the test enemy
// (DebugEnemyTest) when it has held another player for this many tenths of a second.
inline constexpr const char* DebugRescueTest = "gMMOnline.DebugRescueTest";
// With DebugEnemyTest: the scene has that enemy already, so the test only watches it.
inline constexpr const char* DebugEnemyNatural = "gMMOnline.DebugEnemyNatural";
// With DebugEnemyTest: every machine spawns that actor at DebugEnemySpotX/Z, as a
// scene would (minibosses and Cuccos are not sent as spawns).
inline constexpr const char* DebugEnemyEverywhere = "gMMOnline.DebugEnemyEverywhere";
inline constexpr const char* DebugEnemySpotX = "gMMOnline.DebugEnemySpotX";
inline constexpr const char* DebugEnemySpotZ = "gMMOnline.DebugEnemySpotZ";
// The follower hurts its Cucco until it calls its swarm.
inline constexpr const char* DebugEnemyRage = "gMMOnline.DebugEnemyRage";
// Test aid for the guards: the player has form value - 1 at save load, and is put
// in front of the first Clock Town gate guard of the scene.
inline constexpr const char* DebugGuardTest = "gMMOnline.DebugGuardTest";
// Test aid for the blocks: every machine places one push block at the same spot, the
// other player pushes it, and then puts its own copy back at the start.
inline constexpr const char* DebugBlockTest = "gMMOnline.DebugBlockTest";
} // namespace MMOnlineCVar

// Draw state of the form-specific player poses. A puppet draws with the local
// Player_Draw, so it needs the same values that Player_Draw reads for the
// remote player.
struct MMOnlinePoseState {
    u32 flags1 = 0; // stateFlags1 bits in MMOnline::DrawStateFlags1
    u32 flags3 = 0; // stateFlags3 bits in MMOnline::DrawStateFlags3
    // PLAYER_STATE2_8: the player made a noise, such as a fast step. A ReDead or a
    // Gibdo of the room master wakes up from that of a puppet too.
    bool noise = false;
    u16 movementFlags = 0;
    Vec3s bunnyEars{};
    MMOnlinePlayerEffects effects{};
    f32 waterDepth = -1.0f;
    s16 sceneLayer = -1;
    u8 trail = 0;        // player->unk_3D0.unk_00: Goron roll trail kind (1, 2, 3)
    f32 sink = 0.0f;     // player->unk_ABC: Deku flower burrow depth, Goron roll height
    s16 barrier = 0;     // player->unk_B62: Zora barrier strength
    s16 rollAngle = 0;   // player->unk_B86[0]: Goron roll angle, Deku bud counter
    s16 spikes = 0;      // player->unk_B86[1]: Goron roll spike level
    s16 rollAxis = 0;    // player->unk_B28: axis yaw of the Goron roll
    s16 tilt = 0;        // player->unk_AAA: Zora body tilt
    s16 barrierRoll = 0; // player->unk_B8E: Zora barrier roll direction
    s16 charge = 0;      // player->av1.actionVar1: Goron roll charge timer

    // Player_Draw picks the instruments, the Deku petals, the Zora fins and the
    // Goron punch from the animation that plays, and their size from its frame.
    u8 anim = 0;          // 1 + index in sDrawAnims (RemotePlayer.cpp), 0 for any other animation
    f32 animFrame = 0.0f; // player->skelAnime.curFrame
    f32 scales[6]{};      // player->arr_AF0: position of the Deku spin effect, size of the pipes and fins
    f32 values[6]{};      // player->unk_B10: Goron roll colour blend, frame of each drum
    s16 twist = 0;        // player->unk_B8A: Deku petal spin, Zora fin size
    f32 velocityY = 0.0f; // opens and closes the Deku petals
    Vec3s headRot{};
    Vec3s upperRot{}; // the guitar hand follows this
    s8 heldItem = 0;
    s8 item = 0;
    f32 stretch = 0.0f; // player->unk_B08: bow string
    f32 length = 0.0f;  // player->unk_B0C: Deku Stick length

    // The trail of a sword, punch, fin or spin.
    u8 swing = 0;         // meleeWeaponState is not 0
    s8 swingAnim = 0;     // player->meleeWeaponAnimation
    s8 combo = 0;         // player->unk_ADD: makes the trail longer
    u8 trailDuration = 0; // frames that the trail stays, 0 without a trail
};

// Tatl, as the owner sees her.
struct MMOnlineFairyState {
    bool visible = false;
    bool sparkles = false;
    Vec3f pos{};
    s16 yaw = 0;
    f32 scale = 0.0f;
    s16 glowRadius = 0;
    Color_RGB8 inner{};
    Color_RGB8 outer{};
};

// Epona of a player: while they ride her, and after they got off in that scene.
struct MMOnlineHorseState {
    static constexpr int MAX_LIMBS = 64;
    bool visible = false;
    bool jumping = false;
    Vec3f pos{};
    Vec3s rot{};
    f32 scale = 0.01f;
    std::vector<Vec3s> joints;
};

// The light of a spin attack or the beam of a sword (ACTOR_EN_M_THUNDER).
struct MMOnlineThunderState {
    Vec3f pos{};
    Vec3s rot{};
    f32 scale = 0.0f;
    f32 scroll = 0.0f;
    f32 alpha = 0.0f;
    f32 charge = 0.0f;
    u8 chargeAlpha = 0;
    u8 subtype = 0;
    u8 type = 0;
};

// The bubble of a Deku player, in front of its mouth or in flight.
struct MMOnlineBubbleState {
    Vec3f pos{};
    Vec3s rot{};
    f32 size = 0.0f;
    f32 speed = 0.0f;
};

// A thrown fin of a Zora player.
struct MMOnlineFinState {
    bool active = false;
    Vec3f pos{};
    Vec3s rot{};
    u8 spin = 0;
};

enum class MMOnlineShotKind : u8 { Arrow, Bomb, Bombchu, BombFlower, Max };

// Something that a player shot, threw or holds: an arrow, a Deku nut, a bomb.
struct MMOnlineShotState {
    u32 id = 0; // the same as long as it exists
    MMOnlineShotKind kind = MMOnlineShotKind::Arrow;
    u8 type = 0; // arrow: its params. Bomb: 1 is a powder keg
    bool hidden = false;
    bool hit = false;     // arrow: it sticks or bounced. Bombchu: it does not drive
    bool bounced = false; // arrow
    Vec3f pos{};
    Vec3s rot{};
    f32 scale = 0.0f;
    f32 speed = 0.0f;
    f32 velocityY = 0.0f;
    s16 timer = 0;
    f32 glow = 0.0f; // bomb: the red of the fuse
    s16 roll = 0;    // powder keg
    s16 yaw = 0;     // powder keg: where it rolls to
    // The fire, ice or light of a magic arrow.
    bool magic = false;
    Vec3f magicPos{};
    Vec3s magicRot{};
    s16 magicRadius = 0;
    f32 magicHeight = 0.0f;
    u8 magicAlpha = 0;
    u16 magicTimer = 0;
};

enum class MMOnlineShotEffect : u8 { Explosion, BigExplosion, WetBomb, Flash, IceFloe, Max };

// What a shot left behind. It is sent once.
struct MMOnlineShotEvent {
    MMOnlineShotEffect effect = MMOnlineShotEffect::Explosion;
    Vec3f pos{};
    u16 sfxId = 0; // 0: the sound is sent with the other sounds, or there is none
};

// The cutscene that a player started and that the players nearby join.
struct MMOnlineCutsceneState {
    u32 serial = 0; // 0: no cutscene
    s16 csId = -1;
    s16 sceneLayer = 0;
    s8 roomNum = -1;
    u8 startMethod = 0;
    // Where the player stood when it started.
    Vec3f pos{};
    // The actor of the cutscene. Id -1: none, or the player.
    s16 actorId = -1;
    s16 actorParams = 0;
    u8 actorCategory = 0;
    Vec3f actorHome{};
};

// A change of the scene that starts a cutscene there, for example the warp after a
// boss. The players nearby go along.
struct MMOnlineCutsceneExitState {
    u32 serial = 0; // 0: none
    u16 entrance = 0;
    u16 cutsceneIndex = 0;
    u8 transitionType = 0;
    u8 nextTransitionType = 0;
    s16 bossWarpScene = 0;
    s16 sceneLayer = 0;
    s8 roomNum = -1;
    Vec3f pos{};
};

// The boss in the room of a player, see BossSync.h.
struct MMOnlineBossState {
    s16 actorId = -1;
    u8 stage = 0; // BossStage
    int64_t timeMs = 0;
    // Where the warp comes up after the fight.
    bool hasWarp = false;
    f32 warpX = 0.0f;
    f32 warpZ = 0.0f;
    // The player attacks: Player.unk_ADC and Player.unk_D57.
    s8 swing = 0;
    u8 shoot = 0;
};

// One miniboss in the room of a player. There can be more than one.
struct MMOnlineMinibossState {
    s16 id = -1;
    s16 params = 0;
    Vec3f home{};
    u8 stage = 0; // BossStage
    // The parts that are gone, one bit for each (the bubbles of Wart).
    u32 goneParts[3] = {};
};

// One connected client, as this machine knows it.
// The actors that a machine does not update at the moment, for example in the
// pause menu or a cutscene. Another client runs them in that time.
enum MMOnlineFrozenActors : u8 {
    MMONLINE_FROZEN_ENEMIES = 1 << 0,
    MMONLINE_FROZEN_NPCS = 1 << 1,
    MMONLINE_WAITS_FOR_OTHERS = 1 << 2, // has just come in, and knows nothing about the characters yet
};

struct MMOnlineClientState {
    uint32_t clientId = 0;
    std::string name;
    std::string room;
    std::string version;
    bool online = false;
    bool self = false;
    bool isSaveLoaded = false;
    // On the ride with Cremia. Only the players on the ride have its cart in their game.
    bool isInCart = false;
    MMOnlineCartState cart;
    MMOnlineHideoutState hideout;
    MMOnlineRobberyState robbery;
    MMOnlineSharedSceneState sharedScene;
    // The swamp tour boat that carries this player, or waits for them at its stop.
    // It only moves in their game (ApplyRemoteBoat).
    bool hasBoat = false;
    Vec3f boatPos{};
    s16 boatYaw = 0;
    int64_t boatTimeMs = 0;

    // Slow changing data, sent on scene changes.
    s16 sceneNum = -1;
    s8 roomNum = -1;
    s32 entranceIndex = 0;
    u8 form = PLAYER_FORM_HUMAN;

    // Realtime data, sent every frame while another player is in the scene.
    PosRot posRot{};
    RemoteMotion motion;
    // The moving part that the player stands on (its key and which piece), and the place on it.
    // See EnvironmentSync::PlaceRider.
    bool isRiding = false;
    std::array<int, 7> ride{};
    Vec3f ridePos{};
    RemoteMotion rideMotion;
    bool rideShown = false;
    Vec3f rideShownPos{};
    Vec3f rideGap{};
    // In the small copy of Twinmold's arena (Giant's Mask). posRot is in the arena of
    // this machine already.
    bool inGiantArena = false;
    // The last door that this player opened, see MMOnline_NotifyDoorOpened.
    u32 doorSerial = 0;
    Vec3s joints[PLAYER_LIMB_MAX]{};
    u8 modelGroup = 0;
    u8 currentMask = 0;
    u8 sword = 0;
    u8 shield = 0;
    Vec3s prevTransl{};

    // Draw state of the form-specific player poses, from the remote player.
    MMOnlinePoseState pose;
    MMOnlineFairyState fairy;
    MMOnlineHorseState horse;
    std::vector<MMOnlineThunderState> thunder;
    std::vector<MMOnlineBubbleState> bubbles;
    MMOnlineFinState fins[2]; // by the params of EN_BOOM
    std::vector<MMOnlineShotState> shots;
    std::vector<MMOnlineShotEvent> shotEvents; // until the puppet shows them

    MMOnlineCutsceneState cutscene;
    MMOnlineCutsceneExitState cutsceneExit;
    int64_t cutsceneTimeMs = 0;
    MMOnlineBossState boss;
    std::vector<MMOnlineMinibossState> minibosses;

    // Which actors stand still on that machine (MMOnlineFrozenActors).
    u8 frozenActors = 0;
    // That player has the pause menu open. Their name tag shows it.
    bool isPaused = false;
    // Of the name tag above the position of the puppet.
    float nameTagHeight = 0.0f;
    // The aliens attack Romani Ranch in the game of that player.
    bool defendsRanch = false;

    // The textbox of the NPC that the player talks to, and where that NPC stands.
    MMOnlineTextState text{};
    Vec3f textNpcPos{};
    bool textActive = false;
    int64_t textTimeMs = 0;

    // Tip of the remote hookshot while it is out. Not used when inactive.
    Vec3f hookTip{};
    bool hookActive = false;

    // The sounds of the player that did not play yet, one entry for each packet.
    std::deque<MMOnlineAudioFrame> audioFrames;

    // Local puppet actor (null when the player is not in this scene).
    Actor* puppet = nullptr;
};

// One enemy actor of the room master, as this machine sees it.
// An actor that one player has to itself: it is in the player's hands, talks to
// the player or looks at it. The client of that player controls the actor in that
// time, not the authority. HELD is exclusive. RELEASED gives way to a HELD of
// another player.
enum MMOnlineCarryState : u8 {
    MMONLINE_CARRY_NONE,
    MMONLINE_CARRY_HELD,
    MMONLINE_CARRY_RELEASED,
    // An enemy that holds the player of the sender: it grabbed, swallowed or carries
    // them away. Exclusive like HELD, and the others do not run its AI meanwhile.
    MMONLINE_CARRY_HOLDS_PLAYER,
};

struct MMOnlineEnemyState {
    s16 id = 0;
    s16 params = 0;
    // The spawn point from scene load. It names the enemy, because it stays
    // the same on every client while the enemy walks.
    Vec3f home{};
    Vec3f pos{};
    RemoteMotion motion;
    s16 worldRotX = 0;
    s16 worldRotY = 0;
    s16 worldRotZ = 0;
    s16 shapeRotX = 0;
    s16 shapeRotY = 0;
    s16 shapeRotZ = 0;
    Vec3f velocity{};
    f32 speed = 0.0f;
    f32 gravity = 0.0f;
    Vec3f scale{ 0.01f, 0.01f, 0.01f };
    // Health and the colour filter of the last hit. The filter draws the
    // damage flash on the follower's copy.
    u8 health = 0;
    u16 colorFilterParams = 0;
    u8 colorFilterTimer = 0;
    bool hasHealth = false;
    u16 freezeTimer = 0;
    u16 bgCheckFlags = 0;
    f32 shapeYOffset = 0.0f;
    f32 shadowScale = 0.0f;
    u8 shadowAlpha = 0;
    // Pose and AI state of the master's copy.
    std::vector<ActorSync::Skeleton> skeletons;
    ActorSync::Behavior behavior;
    // Where the master's player is, as the enemy sees it. The follower's AI
    // uses it too, so it makes the same decisions.
    bool hasTarget = false;
    f32 xzDistToPlayer = 0.0f;
    f32 playerHeightRel = 0.0f;
    s16 yawTowardsPlayer = 0;
    // The player that the enemy is after. 0 when the sender did not say.
    uint32_t targetClientId = 0;
    // MMOnlineCarryState: whether the player of the sender carries it.
    u8 carry = 0;
    // True until the state was applied once.
    bool fresh = true;
};

// State of one time vote on this client (Song of Time or Song of Double Time).
struct MMOnlineTimeVoteState {
    bool localRequest = false;
    bool promptQueued = false;
    bool promptOpen = false;
    bool applyPending = false;

    void Reset() {
        localRequest = false;
        promptQueued = false;
        promptOpen = false;
        applyPending = false;
    }
};

// Blue while the player has the pause menu open.
Color_RGBA8 NameTagColor(const MMOnlineClientState& client);

// The arrows, nuts and bombs of the local player (Packets.cpp).
bool MMOnline_IsOwnShot(const Actor* actor);
void MMOnline_OnShotKilled(const Actor* actor);
void MMOnline_OnIceFloeSpawned(const Actor* actor);
void MMOnline_ClearShotEvents();
extern bool gMMOnlineSpawnsRemoteShot;
extern bool gMMOnlineDebugPressA;

// Puppets stand in for the other players (RemotePlayer.cpp).
extern "C" bool MMOnline_IsPuppetActor(Actor* actor);

// The object slots, for objects that the online code needs in the middle of a scene.
// Object_SpawnPersistent is for the start of a scene only. Later it makes every slot of
// the rooms persistent, so each room change adds the objects of the new room after
// them, and past the 35 slots it writes into the RoomContext that follows: a wrong
// room, a crash in the collision check, or an exit to entrance 0 (the Mayor's
// Residence). See RemotePlayer.cpp.
// The slot of the object if the scene has it, else the slot of gameplay_keep. The port
// loads no object data into the slots, so any loaded slot draws the same.
s32 MMOnline_ObjectSlotOrKeep(PlayState* play, s16 objectId);
// Adds the object for a test aid: not persistent, so the next room change drops it as
// the game does, and never past the slots. OBJECT_SLOT_NONE when full.
s32 MMOnline_AddObjectForTest(PlayState* play, s16 objectId);
extern "C" int MMOnline_DebugPuppetHorses(void);
// An enemy, or a boss that is synced like one.
bool MMOnline_IsSyncedEnemy(const Actor* actor);
// The spawn point that names an actor in the packets.
const Vec3f& MMOnline_HomeOf(Actor* actor);

// BossSync.cpp
namespace BossSync {
// A boss or miniboss itself, not one of its helpers. It is never killed or spawned
// by a packet: it dies by its own cutscene.
bool IsBoss(const Actor* actor);
bool IsMiniboss(const Actor* actor);
// Call it when a scene starts.
void OnSceneInit();
// This miniboss must not start its intro yet, see the definition.
bool HoldsIntro(Actor* actor);
// A part of a miniboss. It comes and goes with its own miniboss.
bool IsMinion(const Actor* actor);
// Never created by a packet, because it needs the actors around it, or because it
// is missing when this player beat it before.
bool IsNeverSpawned(s16 id, s16 params);
// An actor of the enemy category that is no enemy, so it is not synced.
bool IsLocalOnly(const Actor* actor);
// The params that name an actor in the packets. Some actors change their own.
s16 SyncParams(const Actor* actor);
// True for an action that every client runs by itself.
bool IsCutsceneAction(const Actor* actor, const void* actionFunc);
bool HasMovingHome(const Actor* actor);
// Around the state of another copy. BeforeState returns false to refuse it.
bool BeforeState(Actor* actor, const void* actionFunc, const void* draw);
void AfterState(Actor* actor);
// Something that a boss makes and that is synced like an enemy.
bool IsHelper(s16 id, s16 params);
bool IsSynced(const Actor* actor);
// Odolwa, or null.
Actor* Find();
s32 Stage(Actor* actor); // BossStage
// True when the copy of a boss takes over the state of the room master now. It
// first skips the intro when the fight already runs.
bool CanFollow(Actor* actor, uint32_t masterId);
// Starts the cutscenes that the boss of another player has started.
void Update();
void AddToPayload(nlohmann::json& payload);
void ReadFromPayload(const nlohmann::json& payload, MMOnlineClientState& client);
void AddEffects(nlohmann::json& payload);
void ReadEffects(const nlohmann::json& payload);
// Test aid, see MMOnlineCVar::DebugBossTest. Returns the boss that it hit, or null.
Actor* DebugStep(bool skipIntro, bool damage);
// Test aid: a miniboss that a test placed has no intro cutscene, so it skips it.
void SkipIntro(Actor* actor);
} // namespace BossSync

// The player picked a room in the menu in this run. The server (--one-room) then
// does not put them into the room of the host.
bool MMOnline_IsRoomChosen();

class MMOnline : public Network {
  public:
    static MMOnline* Instance;

    static constexpr const char* ClientVersion = "MMO000010";

    // The state bits that change the player draw code. A puppet copies only
    // these:
    //  stateFlags1: shield held (shield model, Zora fin blade), Zora fins
    //               thrown, swimming (closed hands, trail of the Zora fins).
    //  stateFlags3: Deku flower dive, launch, hover and spin; trail of the Deku
    //               spin attack; Goron roll ball and charge aura; Zora swim.
    static constexpr u32 DrawStateFlags1 =
        PLAYER_STATE1_400000 | PLAYER_STATE1_ZORA_BOOMERANG_THROWN | PLAYER_STATE1_8000000;
    static constexpr u32 DrawStateFlags3 = PLAYER_STATE3_100 | PLAYER_STATE3_200 | PLAYER_STATE3_1000 |
                                           PLAYER_STATE3_2000 | PLAYER_STATE3_40000 | PLAYER_STATE3_8000 |
                                           PLAYER_STATE3_100000 | PLAYER_STATE3_20000000;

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
    inline static const std::string ENEMY_HIT = "ENEMY_HIT";
    inline static const std::string WORLD_TIME = "WORLD_TIME";
    inline static const std::string TIME_STATE = "TIME_STATE";
    inline static const std::string SOT_REQUEST = "SOT_REQUEST";
    inline static const std::string SOT_PROMPT = "SOT_PROMPT";
    inline static const std::string SOT_VOTE = "SOT_VOTE";
    inline static const std::string SOT_CANCEL = "SOT_CANCEL";
    inline static const std::string SOT_RESET = "SOT_RESET";
    inline static const std::string SDT_REQUEST = "SDT_REQUEST";
    inline static const std::string SDT_PROMPT = "SDT_PROMPT";
    inline static const std::string SDT_VOTE = "SDT_VOTE";
    inline static const std::string SDT_CANCEL = "SDT_CANCEL";
    inline static const std::string SDT_APPLY = "SDT_APPLY";
    inline static const std::string IST_REQUEST = "IST_REQUEST";
    inline static const std::string IST_PROMPT = "IST_PROMPT";
    inline static const std::string IST_VOTE = "IST_VOTE";
    inline static const std::string IST_CANCEL = "IST_CANCEL";
    inline static const std::string IST_APPLY = "IST_APPLY";
    // Pierre the scarecrow dances the night away (see KakasiDance).
    inline static const std::string KAKASI_REQUEST = "KAKASI_REQUEST";
    inline static const std::string KAKASI_PROMPT = "KAKASI_PROMPT";
    inline static const std::string KAKASI_VOTE = "KAKASI_VOTE";
    inline static const std::string KAKASI_CANCEL = "KAKASI_CANCEL";
    inline static const std::string KAKASI_APPLY = "KAKASI_APPLY";
    inline static const std::string KAKASI_DIG = "KAKASI_DIG";
    inline static const std::string CHAT = "CHAT";
    inline static const std::string SERVER_MESSAGE = "SERVER_MESSAGE";
    // The id of the save slots of the room. Sent after the handshake.
    inline static const std::string ROOM_INFO = "ROOM_INFO";
    inline static const std::string HEARTBEAT = "HEARTBEAT";

    uint32_t ownClientId = 0;
    // From ROOM_INFO. Empty without a connection.
    std::string roomSaveId;
    // From the "features" of ROOM_INFO. The server answers each lasting change of the
    // world, gives one player update to everybody in the scene, has a chat, and has a lobby
    // before the opening cutscene.
    bool serverConfirmsWorld = false;
    bool serverRelaysPlayers = false;
    bool serverHasChat = false;
    bool serverHasLobby = false;
    int roundTripMs = 0;
    int64_t heartbeatSentMs = 0;
    // For the ping menu, -1 while unknown. Unlike roundTripMs without the wait for the
    // next game tick. roomPings is what the other players of the room measured.
    int pingMs = -1;
    std::map<uint32_t, int> roomPings;
    // The host and the admins of the room.
    std::set<uint32_t> roomAdmins;
    // Who turns the texts of a shared scene, else the room master.
    uint32_t LeaderClientId() const;
    // The crown of the leader and the star of an admin (NameTagIcon).
    uint8_t NameTagIcons(uint32_t clientId) const;
    bool serverProfiles = false;
    // The server has accounts with a password. Over Steam it knows the players by itself.
    bool serverHasLogin = false;
    bool profileLinked = false;
    // From ROOM_INFO. Proves to the server that ownClientId is this client's, so that a
    // reconnect takes the id back from a connection that the server still holds open.
    std::string sessionKey;
    // The server accepted the handshake of this connection.
    bool isAccepted = false;
    // The connection as the game thread saw it last, for the notifications.
    bool wasConnected = false;
    bool hasLostConnection = false;
    // The reason of the refusal that the player was told.
    std::string shownRefusal;
    std::map<uint32_t, MMOnlineClientState> clients;
    // Latest NPC list per client. Only the authority client is applied.
    std::map<uint32_t, std::vector<MMOnlineEnemyState>> remoteNpcs;
    // Time when each NPC list arrived, in milliseconds.
    std::map<uint32_t, int64_t> remoteNpcTimeMs;
    // The clock that the server owns. Every client follows it.
    bool hasServerTime = false;
    u16 serverTime = 0;
    u8 serverDay = 0;
    s8 serverTimeSpeedOffset = 0;
    int64_t serverTimeMs = 0;
    // The clock of the server, moved on every frame. Between two packets it runs by itself,
    // and small differences go away slowly, so what moves with it never jumps.
    double smoothTime = 0.0;
    int64_t smoothTimeMs = 0;
    // The end of the third day. The local game keeps its own clock from Pending
    // until the new cycle starts.
    enum class MoonCrash { None, Pending, Falling };
    MoonCrash moonCrash = MoonCrash::None;
    // A time song that everybody agreed to. The server changes its clock at
    // once, but here the cutscene of the song comes first and the dawn or the
    // night follows. Until then the local game keeps its own clock.
    //  Reset:      Song of Time, until day 1 starts.
    //  DoubleTime: the cutscene of the song has not started yet.
    //  Settling:   the clock stands at dawn or at nightfall. EnTest4 moves it
    //              on when its transition is done.
    enum class TimeSong { None, Reset, DoubleTime, Settling };
    TimeSong timeSong = TimeSong::None;
    // Latest enemy list per client.
    std::map<uint32_t, std::vector<MMOnlineEnemyState>> remoteEnemies;
    // The actors that other clients control (MMOnlineCarryState).
    std::map<uint32_t, std::vector<MMOnlineEnemyState>> remoteCarried;
    std::map<uint32_t, int64_t> remoteCarriedTimeMs;
    std::map<uint32_t, int64_t> remoteEnemyTimeMs;

    void Enable();
    void Disable();

    void OnConnected() override;
    void OnDisconnected() override;

    // Runs on the game thread once per frame.
    void Tick();

    // The local player draw reads and then changes some values: it clears the
    // Goron roll trail kind (unk_3D0.unk_00) and writes the spike and fin
    // scale into unk_AF0, and it counts the sword combo. Tick runs after the
    // draw, so a hook saves them just before the draw, and PlayerUpdate sends the
    // saved values.
    u8 capturedTrail = 0;
    s8 capturedCombo = 0;
    f32 capturedScales[6]{};
    void CaptureLocalDrawState(Player* player);

    // Draws the conversation of a player nearby, when this player has none.
    void DrawRemoteText(PlayState* play, Gfx** gfxP);

    // Puppet handling lives in RemotePlayer.cpp.
    void RefreshPuppets();
    void RemovePuppets();
    void OnPuppetActorKilled(Actor* actor);
    // Number of the animation for MMOnlinePoseState::anim.
    static u8 DrawAnimIndex(const void* animation);
    // Removes the puppet of one client, for example when the server drops it.
    void KillPuppetForClient(uint32_t clientId);

    bool IsSaveLoaded() const;
    void RestoreProfileInventory(int cycle);
    // True, once, when the player save on the server is from another cycle of the room.
    bool TakeMissedCycle(int cycle);
    // This machine was silent, so another client runs the enemies and NPCs. Follow it
    // for a moment before taking them back, or they would jump to an old state.
    void FollowAfterSilence();
    // Tells the player when the connection goes or comes back, or is refused.
    void NotifyConnection();
    // True when the loaded save is one of the room's save slots. Only then the
    // world, the quests and the story are shared, so a save that is played
    // offline never takes the room's progress. A debug save counts too.
    bool IsRoomSave() const;
    // Picks the save slots that the file select shows: the room's while online
    // with something to share, else the slots of the game.
    void UpdateSaveFolder();
    std::string WantedSaveFolder() const;

    void SendPacket_Handshake();
    void SendPacket_UpdateClientState();
    void SendPacket_PlayerUpdate();
    void SendPacket_NpcUpdate();
    void SendPacket_EnemyUpdate();
    // True when this client is the room master for enemies: the lowest client
    // id in this scene and room. Only that client sends enemy state, spawns
    // and deaths.
    bool IsEnemyRoomMaster() const;
    // Sends the enemies that the room master has not reported yet. The server
    // gives them to the clients near the sender.
    void SendEnemySpawns();
    void SendPacket_EnemySpawn(Actor* actor);
    // Sends the pause state, the clock and the day to the server, once a
    // second.
    // False when there is no connection.
    bool SendPacket_Chat(const std::string& text);
    void SignIn(bool create, const char* password);
    void SendPacket_TimeState();
    // Time votes (Song of Time and Song of Double Time). The client that
    // plays the song asks the room. The other clients get the game prompt and
    // vote. When every client agrees the server changes the room clock.
    void SendPacket_SongRequest(const std::string& type);
    // busy: why this player cannot answer now. See BusyReason.
    void SendPacket_SongVote(const std::string& type, bool agree, const std::string& busy = "");
    // Why this player must not be asked about a song of time now: "horse", "cart", "game", "ranch",
    // "hideout", "cutscene" or "talk". Empty when they can be asked.
    std::string BusyReason() const;
    // Every frame: how long the player is held already.
    void UpdateBusy();
    // The prompt of another player's song may open. When this player became busy, it answers no.
    bool MayOpenVotePrompt(MMOnlineTimeVoteState& state, const std::string& voteType);
    int64_t m_heldSinceMs = 0;
    void OnLocalSongPlayed(MMOnlineTimeVoteState& state, const std::string& requestType);
    void OnSongChoice(MMOnlineTimeVoteState& state, const std::string& voteType, bool agree);
    void HandleSongVotePrompt(MMOnlineTimeVoteState& state, const std::string& voteType);
    void HandleSongVoteCancel(const nlohmann::json& payload, MMOnlineTimeVoteState& state, u8 promptMode,
                              u8 remotePromptMode);
    void HandleSongVoteApply(MMOnlineTimeVoteState& state, u8 promptMode, u8 remotePromptMode);
    void CloseSongVoteTextbox(u8 promptMode, u8 remotePromptMode);
    // Run every frame. Show the queued prompt and start the local effect when
    // the message box is free.
    void ApplySongOfTimeState();
    void ApplySongOfDoubleTimeState();
    void ApplyInvertedSongOfTimeState();
    // Spawns the Song of Time effect actor with the given ocarina mode. The
    // local player did not play the ocarina in multiplayer, so the effect
    // starts here on every client.
    void StartSongOfTimeEffect(u8 ocarinaMode);
    void ResetSongVoteStates();
    void StartTimeSong(TimeSong song);
    void UpdateTimeSong();
    int64_t m_timeSongStartMs = 0;
    bool m_sawNewCycle = false;
    // The save already has the new cycle, and only the way to its cutscene is left.
    bool m_savedNewCycle = false;
    int64_t m_newCycleIdleMs = 0;
    // A scene that loads at the wrong moment takes the new cycle away. Starts it again.
    void RetryNewCycle();
    // Where the Song of Double Time goes: 6:00 or 18:00. -1 when the server did
    // not say.
    int m_timeSongTarget = -1;
    MMOnlineTimeVoteState sotVote;
    MMOnlineTimeVoteState sdtVote;
    MMOnlineTimeVoteState istVote;

    // Pierre the scarecrow dances the night away, a vote like the Song of Double
    // Time. Only the player who talks to him chooses. Every other loaded player of
    // the room agrees when it stands near him in the same scene, and refuses
    // otherwise. When the vote passes, the Pierre near each of them dances too, and
    // the clock goes to the night or the next dawn. On the third night he digs away
    // instead and the clock stays: the players near him see that too.
    //  Waiting:  this player asked. Its Pierre holds the dance.
    //  Approved: every player is near. Its Pierre dances.
    //  Refused:  somebody is not near, or the server did not answer.
    enum class KakasiDance { None, Waiting, Approved, Refused };
    KakasiDance kakasiDance = KakasiDance::None;
    int64_t m_kakasiRequestMs = 0;
    // This player was near the Pierre of another player's vote, or of its dig.
    // Its own Pierre starts when the player is free.
    bool m_kakasiAgreed = false;
    bool m_kakasiStartPending = false;
    // The pending start is the dig of the third night, not a dance.
    bool m_kakasiDig = false;
    int64_t m_kakasiStartMs = 0;
    // The Pierre here dances for another player's vote. Only the player who talked
    // to him gets his talk after the dance.
    bool m_kakasiForOther = false;
    // False when the dance here was another player's.
    bool TakeKakasiTalks();
    s16 m_kakasiScene = -1;
    Vec3f m_kakasiPos{};
    // Returns true when the dance must wait for the room.
    bool OnKakasiDanceChosen(Actor* kakasi);
    // 0 while waiting, 1 to dance, -1 when refused.
    int TakeKakasiDanceAnswer();
    // The time of the dance that the server set, or -1.
    int TakeKakasiDanceTime();
    void HandleKakasiPrompt(const nlohmann::json& payload);
    void HandleKakasiApply(const nlohmann::json& payload);
    void HandleKakasiCancel();
    void HandleKakasiDig(const nlohmann::json& payload);
    bool IsNearKakasi(const nlohmann::json& payload);
    void ApplyKakasiDanceState();
    void ApplyRemoteBoat();
    void ResetKakasiDance();
    // Sends the death of one enemy to the other clients. Only the room master
    // calls this.
    // part: the enemy only lost a part, see MMOnline_NotifyEnemyPartGone.
    void SendPacket_EnemyDeath(Actor* actor, int part = -1);
    // A follower reports a hit on its copy of an enemy. The room master lowers
    // the health and sends the death when the enemy dies. The packet carries the
    // reaction of the enemy, so the room master shows it too. Set `force` for a
    // hit without damage, such as a stun.
    void SendPacket_EnemyHit(Actor* actor, u8 health, bool force = false);

    void HandlePacket_AllClientState(nlohmann::json& payload);
    void HandlePacket_UpdateClientState(nlohmann::json& payload);
    void HandlePacket_PlayerUpdate(nlohmann::json& payload);
    void HandlePacket_NpcUpdate(nlohmann::json& payload);
    void HandlePacket_EnemyUpdate(nlohmann::json& payload);
    void HandlePacket_EnemyDeath(nlohmann::json& payload);
    // Makes the enemy that the room master spawned.
    void HandlePacket_EnemySpawn(nlohmann::json& payload);
    // The room master takes a hit that a follower reported.
    void HandlePacket_EnemyHit(nlohmann::json& payload);
    // Test aid for the two-client test. Kills the enemies near the local
    // player. It only runs when gMMOnline.DebugKillEnemies is set.
    void DebugKillNearbyEnemies();
    // See MMOnlineCVar::DebugBossTest.
    void DebugBossStep();
    // See MMOnlineCVar::DebugTalkTest.
    void DebugTalkStep();
    // See MMOnlineCVar::DebugStoryTest.
    void DebugStoryStep();
    // See MMOnlineCVar::DebugSongTest.
    void DebugSongStep();
    // See MMOnlineCVar::DebugEnemyTest and DebugHorseTest.
    void DebugEnemyStep();
    void HandlePacket_WorldTime(nlohmann::json& payload);
    // Sets the local clock to the clock of the server.
    void ApplyServerTime();
    void UpdateSmoothTime();
    // Collects the arrows, nuts and bombs of the local player, for the next packet.
    void UpdateOwnShots();
    // Finds the cutscene that the local player started, for the next packet.
    void UpdateOwnCutscene();
    // Starts the cutscene of a player nearby here too, and ends it with that player.
    void UpdateRemoteCutscene();
    void UpdateOwnCutsceneExit();
    void UpdateRemoteCutsceneExit();
    void OnCutsceneActorDestroy(Actor* actor);
    void OnMoonCrashStart();
    void UpdateMoonCrash();
    // Match the local NPCs and enemies with the latest state of the authority
    // client. The state itself is applied in AfterActorUpdate.
    void ApplyRemoteNpcs();
    void ApplyRemoteEnemies();
    // Run around the update of every actor. The remote state must go in after
    // the local update and before the draw, or the local AI overwrites it.
    void BeginActorSyncFrame();
    // The game only updates actors that its own camera can see. The authority
    // also has to run the actors that are near the other players.
    void WakeActorsNearRemotePlayers();
    // Finds out which actors this machine does not update, and gives the
    // control over them away or takes it back.
    void UpdateActorAuthority();
    void ApplyRemoteCarried();
    void SendPacket_Carried();
    void SendPacket_PropHit(Actor* actor, u32 dmgFlags);
    // A hit on an enemy that holds another player, for the machine of that player.
    void SendPacket_RescueHit(Actor* actor, const ActorSync::RescueHit& hit);
    void HandlePacket_RescueHit(nlohmann::json& payload);
    void HandlePacket_PropHit(nlohmann::json& payload);
    // The characters that the scene places only for a player who came through one entrance.
    void UpdateGuests();
    void RemoveGuests();
    bool BeforeActorUpdate(Actor* actor);
    void AfterActorUpdate(Actor* actor);
    // A guard that deals with another player is drawn as the one of that player.
    void BeforeActorDraw(Actor* actor);
    void AfterActorDraw(Actor* actor);
    void ForgetGuardDraw(Actor* actor);
    void DebugGuardStep();
    void DebugBlockStep();
    // Puts a guard that was drawn as another one back in its place.
    void RestoreGuards();
    // Drops the saved enemy home positions. Call this when the scene or the
    // connection changes, because the saved positions then belong to another
    // set of actors.
    void ResetEnemySyncState();
    void HandlePacket_ServerMessage(nlohmann::json& payload);
    void HandlePacket_Chat(nlohmann::json& payload);

    nlohmann::json PrepClientState();

  private:
    void ProcessIncoming();
    bool HasOtherPlayerInScene() const;
    std::string CurrentRoomSceneSignature() const;
    // Lowest client id that is in this scene. Its NPCs, enemies and clock
    // win.
    uint32_t AuthorityClientId() const;
    // Lowest client id in this scene and room. That client is the room master
    // for enemies.
    uint32_t RoomAuthorityClientId() const;
    uint32_t LowestActiveClientId(bool sameRoom, u8 frozenMask) const;

    std::tuple<uint32_t, int, int, bool> m_motionContext{};

    time_t m_lastPlayerUpdate = 0;
    int64_t m_lastNpcUpdateMs = 0;
    int64_t m_lastEnemyUpdateMs = 0;
    time_t m_lastHeartbeat = 0;
    time_t m_lastStateCheck = 0;
    time_t m_lastTimeState = 0;
    std::string m_lastSignature;
};

#endif // __cplusplus
#endif // MM_ONLINE_H
