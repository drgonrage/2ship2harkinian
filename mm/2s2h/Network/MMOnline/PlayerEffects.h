#pragma once

#include "ultra64.h"
#include "z64math.h"

// One frame of cosmetic cues produced by the local player's movement.
typedef struct MMOnlinePlayerEffects {
    u8 foot;
    u8 dust;
    u8 bubbles;
    u8 ripple;
    s16 splash;
    u8 splashType;
} MMOnlinePlayerEffects;

#ifdef __cplusplus
extern "C" {
#endif
MMOnlinePlayerEffects MMOnline_TakePlayerEffects(void);
Vec3s* MMOnline_BunnyEarRotation(void);
#ifdef __cplusplus
}
#endif
