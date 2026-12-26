#ifndef MM_ONLINE_ENEMY_STATE_TABLE_H
#define MM_ONLINE_ENEMY_STATE_TABLE_H

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ENEMY_STATE_MAX_RANGES 8
#define ENEMY_STATE_MAX_COLLIDERS 13

typedef struct {
    u32 offset;
    u32 size;
} EnemyStateRange;

// Where one enemy keeps its AI state. All offsets come from the compiler, so
// they are right for this build. Only plain data is listed. Pointers and
// handles that belong to one machine (effects, lights, cameras) are left out.
typedef struct {
    s16 actorId;
    u32 instanceSize;
    u32 actionFunc;
    u32 rangeCount;
    EnemyStateRange ranges[ENEMY_STATE_MAX_RANGES];
    u32 colliderCount;
    u32 colliders[ENEMY_STATE_MAX_COLLIDERS];
    // Its code tells about its hits (MMOnline_NotifyBossHit) and takes care that
    // it hurts the player of this machine. Its colliders keep old hits.
    bool reportsHits;
} EnemyStateLayout;

// Where a prop keeps the collider that takes hits.
typedef enum {
    PROP_CYLINDER,
    PROP_JNTSPH,
    PROP_TRIS,
} PropShape;

typedef struct {
    s16 actorId;
    u32 collider;
    PropShape shape;
    // Lifted, thrown and broken by its own code. The player can carry it.
    bool canCarry;
    // Shows its break in a cutscene that holds the player. Only the player who
    // broke it gets that one.
    bool hasCutscene;
} PropLayout;

// Returns NULL for a prop that is not synced.
const PropLayout* PropTable_Find(s16 actorId);

// Returns NULL for an enemy whose AI state is not synced.
const EnemyStateLayout* EnemyStateTable_Find(s16 actorId);

#ifdef __cplusplus
}
#endif

#endif // MM_ONLINE_ENEMY_STATE_TABLE_H
