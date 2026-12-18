#ifndef MM_ONLINE_BOSS_SYNC_H
#define MM_ONLINE_BOSS_SYNC_H

#include "z64.h"

// The boss sync. A boss fights like any other synced enemy: the room master runs
// it. Its cutscenes are different, because each one moves the camera and the
// player of its own machine. So every client runs them with its own copy, and
// they only start together.

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BOSS_STAGE_NONE,       // it fights
    BOSS_STAGE_INTRO_WAIT, // waits for the player to come closer
    BOSS_STAGE_INTRO,
    BOSS_STAGE_SUMMON, // the cutscene in the middle of the fight
    BOSS_STAGE_DEATH,
    BOSS_STAGE_DEAD,     // the warp is there
    BOSS_STAGE_SUMMON_2, // another cutscene in the middle of the fight
    BOSS_STAGE_HOLD,     // it has the player of that machine
    BOSS_STAGE_BUSY,     // a cutscene that the others do not have to start
    BOSS_STAGE_MAX
} BossStage;

typedef enum { BOSS_EFFECT_FALLING_BLOCK, BOSS_EFFECT_RING_OF_FIRE, BOSS_EFFECT_MOTHS, BOSS_EFFECT_MAX } BossEffect;

// MARK: - Odolwa (z_boss_01.c). The actor is Odolwa, not one of the bugs.

s32 Boss01_GetStage(Actor* thisx);
s32 Boss01_HasSummonedBugs(Actor* thisx);
// True for the actions that run a cutscene. They are never copied.
s32 Boss01_IsCutsceneAction(const void* actionFunc);
// Starts BOSS_STAGE_SUMMON or BOSS_STAGE_DEATH.
void Boss01_StartStage(Actor* thisx, PlayState* play, s32 stage);
// For a player who comes in while the others already fight, or after the fight.
void Boss01_SkipIntro(Actor* thisx, PlayState* play);
void Boss01_SkipToDead(Actor* thisx, PlayState* play);
void Boss01_SpawnRemoteEffect(PlayState* play, s32 effect, Vec3f* pos);

// MARK: - Minibosses (sMinibosses in BossSync.cpp)

// GetStage: the BossStage. BOSS_STAGE_DEATH starts with the last hit, not with the
//     cutscene, so nobody starts it twice.
// IsCutsceneAction: true for the actions that every client runs by itself. They
//     are never copied.
// StartStage: another player is in this stage. Returns false when it does not fit
//     this copy now.
// SkipIntro: for a player who comes in while the others already fight.
#define MINIBOSS_FUNCTIONS(name)                                     \
    s32 name##_GetStage(Actor* thisx);                               \
    s32 name##_IsCutsceneAction(const void* actionFunc);             \
    s32 name##_StartStage(Actor* thisx, PlayState* play, s32 stage); \
    void name##_SkipIntro(Actor* thisx, PlayState* play);

MINIBOSS_FUNCTIONS(EnDinofos)
MINIBOSS_FUNCTIONS(EnWiz)
MINIBOSS_FUNCTIONS(EnJso2)
MINIBOSS_FUNCTIONS(EnEgol) // no SkipIntro
MINIBOSS_FUNCTIONS(EnIk)   // no SkipIntro
MINIBOSS_FUNCTIONS(EnDeath)
MINIBOSS_FUNCTIONS(EnBigpo)
MINIBOSS_FUNCTIONS(Boss04)
MINIBOSS_FUNCTIONS(EnPametfrog) // no SkipIntro
MINIBOSS_FUNCTIONS(EnBigokuta)  // no SkipIntro
MINIBOSS_FUNCTIONS(EnBigslime)
MINIBOSS_FUNCTIONS(EnKnight)
MINIBOSS_FUNCTIONS(Boss06) // the curtains of Igos, no SkipIntro

MINIBOSS_FUNCTIONS(EnBsb)
MINIBOSS_FUNCTIONS(EnJso)
MINIBOSS_FUNCTIONS(EnKaizoku)

s32 EnBsb_IsFighter(const Actor* thisx); // not one of his bones
void EnBsb_AfterState(Actor* thisx, PlayState* play);
void EnJso_AfterState(Actor* thisx, PlayState* play);

// Around the state of another copy. BeforeState gets the action and the draw
// function that come next, and returns false to refuse them.
s32 EnBigslime_BeforeState(Actor* thisx, PlayState* play, const void* actionFunc, const void* draw);
void EnBigslime_AfterState(Actor* thisx, PlayState* play);
void EnBigslime_GetGoneParts(Actor* thisx, PlayState* play, u32* mask);
void EnBigslime_RemoveParts(Actor* thisx, PlayState* play, const u32* mask);

s32 EnKnight_IsFighter(const Actor* thisx);
s32 EnKnight_HasMovingHome(const Actor* thisx);
void EnKnight_AfterState(Actor* thisx, PlayState* play);
// No health is not the end of him, he only falls over.
void EnKnight_LoseAllHealth(Actor* thisx, PlayState* play);
void Boss06_GetGoneParts(Actor* thisx, PlayState* play, u32* mask);
void Boss06_RemoveParts(Actor* thisx, PlayState* play, const u32* mask);
void Boss06_SkipClosing(Actor* thisx);

s32 EnBigpo_IsFighter(const Actor* thisx);
void Boss04_GetGoneParts(Actor* thisx, PlayState* play, u32* mask);
void Boss04_RemoveParts(Actor* thisx, PlayState* play, const u32* mask);

// Goht (z_boss_hakugin.c), Gyorg (z_boss_03.c), Twinmold (z_boss_02.c) and Majora
// (z_boss_07.c). SkipToDead: for a player who comes in after the others beat it.
MINIBOSS_FUNCTIONS(BossHakugin)
MINIBOSS_FUNCTIONS(Boss03)
MINIBOSS_FUNCTIONS(Boss02)
MINIBOSS_FUNCTIONS(Boss07)
void BossHakugin_SkipToDead(Actor* thisx, PlayState* play);
s32 Boss03_IsFighter(const Actor* thisx); // not the seaweed
void Boss03_SkipToDead(Actor* thisx, PlayState* play);
s32 Boss02_IsFighter(const Actor* thisx); // one of the two worms
void Boss02_SkipToDead(Actor* thisx, PlayState* play);
void Boss02_AfterState(Actor* thisx, PlayState* play);
s32 Boss07_IsFighter(const Actor* thisx); // the mask, Incarnation or Wrath

// Twinmold fights in the normal arena, or in a small copy of it while the player
// wears the Giant's Mask. The packets hold the normal arena.
s32 Boss02_IsGiantSpace(void);
void Boss02_ToGiantSpace(Vec3f* pos);
void Boss02_ToNormalSpace(Vec3f* pos);
// Around the code that writes the state of a worm into a packet.
void Boss02_BeginShare(Actor* thisx);
void Boss02_EndShare(Actor* thisx);
// Does nothing for other params, or outside of the small arena.
void Boss02_FromSharedState(s16 params, Vec3f* pos, Vec3f* velocity, f32* speed, f32* gravity, Vec3f* scale);

// Bio Deku Baba (z_boss_05.c). The room master decides when a lily pad loses its head.
s32 Boss05_HasHead(const Actor* thisx);
s32 Boss05_IsLooseHead(s16 params);
s32 Boss05_IsFragment(s16 params);
s32 Boss05_IsFallingHead(s16 params);
// The head comes off whole (BIO_BABA_HEAD_HIT_REACTION_DEATCH).
#define BOSS05_REACTION_DETACH 10
void Boss05_RemoveHead(Actor* thisx, PlayState* play, s32 hitReaction);

// For actors whose params do not name them.
s32 EnMinideath_GetSyncParams(const Actor* thisx);
s32 EnPoSisters_GetSyncParams(const Actor* thisx);
s32 EnMinislime_GetSyncParams(const Actor* thisx);

// MARK: - Called by the bosses

// True when this copy follows the one of the room master. Then it must not make
// the things that the room master sends.
s32 MMOnline_IsFollowedActor(Actor* actor);
// Around the code that hurts or pushes the player. That is always the player of
// this machine, also while the boss is after another one.
void MMOnline_PauseActorTarget(PlayState* play, Actor* actor);
void MMOnline_ResumeActorTarget(PlayState* play, Actor* actor);
// z_eventmgr.c
void CutsceneManager_ClearWaitingFor(s16 csId);
// The player of this machine, also while the boss is after another one.
Player* MMOnline_LocalPlayer(PlayState* play);
// The other player that this boss has (BOSS_STAGE_HOLD), or null.
Player* MMOnline_FindHeldPlayer(Actor* actor);
// Another player in this radius fights the miniboss with this id and spawn point.
s32 MMOnline_IsFoughtByOthers(s16 id, const Vec3f* home, f32 radius);
// The boss took a hit and reacts to it.
void MMOnline_NotifyBossHit(Actor* actor);
// The enemy did something to the player of this machine that the others must not
// undo, such as Takkuri after a theft. This machine runs it for that long.
void MMOnline_NotifyEnemyEngaged(Actor* actor, s32 ms);
// Actions of an enemy that each machine runs by itself: they are never copied.
s32 EnDragon_IsLocalAction(const void* actionFunc);  // the grab and the death, with their cutscenes
s32 EnSnowman_IsLocalAction(const void* actionFunc); // the stun, which keeps the action before it
// A hit on this copy that only the room master may carry out, for an enemy that
// loses a part. The reaction is the actor's own number.
void MMOnline_NotifyEnemyPartHit(Actor* actor, s32 reaction);
// The room master carried it out.
void MMOnline_NotifyEnemyPartGone(Actor* actor, s32 reaction);
// The intro of this miniboss waits for the state of the other players.
s32 MMOnline_HoldsIntro(Actor* actor);
// Another player in this room has a miniboss with this id and params.
s32 MMOnline_HasCopyOf(s16 id, s16 params);
void MMOnline_NotifyBossEffect(s32 effect, Vec3f* pos);
// Another player started the intro and this player can join it.
s32 MMOnline_JoinsBossIntro(PlayState* play);
// The same for one miniboss.
s32 MMOnline_JoinsIntroOf(Actor* actor, PlayState* play);
// A place next to the other players, for a cutscene that puts all of them on one
// spot.
f32 MMOnline_BossCutsceneOffsetX(void);
// The nearest bomb of another player. A `maxDist` of 0 means everywhere.
s32 MMOnline_FindRemoteBomb(Vec3f* from, f32 maxDist, Vec3f* pos);
// The warp has to be at the same place for everybody.
void MMOnline_ProposeBossWarp(f32 x, f32 z);
s32 MMOnline_IsRemotePlayerNear(f32 x, f32 z, f32 dist);
void MMOnline_PlaceBossWarp(f32* x, f32* z);
int MMOnline_IsConnected(void);

#ifdef __cplusplus
}
#endif

#endif // MM_ONLINE_BOSS_SYNC_H
