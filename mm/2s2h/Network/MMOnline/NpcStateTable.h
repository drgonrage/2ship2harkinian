#ifndef MM_ONLINE_NPC_STATE_TABLE_H
#define MM_ONLINE_NPC_STATE_TABLE_H

#include "z64.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    // Copied as it is.
    NPC_FIELD_DATA,
    // The address of a function or a constant table of the game.
    NPC_FIELD_CODE,
    // A path of the scene. Sent as its number in the path list.
    NPC_FIELD_PATH,
    // A pointer of one machine. It stays local, but it has to be set on both
    // sides or on none, because the AI may use it without a check.
    NPC_FIELD_POINTER,
    // A value that names local data. The state is only used when it is equal.
    NPC_FIELD_SAME,
    // Only the switches are sent.
    NPC_FIELD_CYLINDER,
} NpcFieldKind;

typedef struct {
    u32 kind;
    u32 offset;
    u32 size;
} NpcStateField;

typedef struct {
    s16 actorId;
    u32 instanceSize;
    u32 fieldCount;
    const NpcStateField* fields;
} NpcStateLayout;

// Some actors use the id of another one: the bomb shop and Goron shopkeepers have the
// id of the trading post shopkeeper. The size tells them apart. Returns NULL for an
// NPC whose AI state is not synced.
const NpcStateLayout* NpcStateTable_Find(s16 actorId, u32 instanceSize);

#ifdef __cplusplus
}
#endif

#endif // MM_ONLINE_NPC_STATE_TABLE_H
