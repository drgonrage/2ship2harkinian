#ifndef MM_ONLINE_ENEMY_STATE_TABLE_H
#define MM_ONLINE_ENEMY_STATE_TABLE_H

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ENEMY_STATE_MAX_RANGES 5
#define ENEMY_STATE_MAX_COLLIDERS 4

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
} EnemyStateLayout;

// Returns NULL for an enemy whose AI state is not synced.
const EnemyStateLayout* EnemyStateTable_Find(s16 actorId);

#ifdef __cplusplus
}
#endif

#endif // MM_ONLINE_ENEMY_STATE_TABLE_H
