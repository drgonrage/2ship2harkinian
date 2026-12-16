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
    BOSS_STAGE_SUMMON,     // the cutscene in the middle of the fight
    BOSS_STAGE_DEATH,
    BOSS_STAGE_DEAD, // the warp is there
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

// MARK: - Called by the bosses

// True when this copy follows the one of the room master. Then it must not make
// the things that the room master sends.
s32 MMOnline_IsFollowedActor(Actor* actor);
// Around the code that hurts or pushes the player. That is always the player of
// this machine, also while the boss is after another one.
void MMOnline_PauseActorTarget(PlayState* play, Actor* actor);
void MMOnline_ResumeActorTarget(PlayState* play, Actor* actor);
// The boss took a hit and reacts to it.
void MMOnline_NotifyBossHit(Actor* actor);
void MMOnline_NotifyBossEffect(s32 effect, Vec3f* pos);
// Another player started the intro and this player can join it.
s32 MMOnline_JoinsBossIntro(PlayState* play);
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
