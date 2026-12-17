#ifndef MM_ONLINE_SHARED_CODE_TABLE_H
#define MM_ONLINE_SHARED_CODE_TABLE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A function or a constant table that the AI state of a synced actor can point
// to. Its place in the list is the same in every build from the same source.
typedef struct {
    const char* name;
    const void* address;
    // The source file it belongs to, or 0 when any actor may use it.
    uint32_t group;
} SharedCode;

extern const SharedCode gSharedCode[];
extern const uint32_t gSharedCodeCount;

#ifdef __cplusplus
}
#endif

#endif // MM_ONLINE_SHARED_CODE_TABLE_H
