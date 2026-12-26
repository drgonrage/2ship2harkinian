#ifndef Z_EN_NWC_H
#define Z_EN_NWC_H

#include "global.h"
#include "objects/object_niw/object_niw.h"
#include "overlays/actors/ovl_En_Hs/z_en_hs.h" // grog

typedef enum EnNwcState {
    /* -1 */ NWC_STATE_NIW_LOADED = -1, // set after loading object_niw
    /*  0 */ NWC_STATE_CHECK_BREMAN,    // checking for breman mask
    /*  1 */ NWC_STATE_TURNING,         // turning to face a new direction to explore
    /*  2 */ NWC_STATE_HOPPING_FORWARD, // hopping to go explore
    /*  3 */ NWC_STATE_FOLLOWING,       // following the player
    /*  4 */ NWC_STATE_RUNNING          // running from the player after failed breman march
} EnNwcState;

struct EnNwc;

typedef void (*EnNwcActionFunc)(struct EnNwc*, PlayState*);

typedef struct EnNwc {
    /* 0x000 */ Actor actor;
    /* 0x144 */ SkelAnime niwSkeleton; // this skeleton is for when the chicks grow up into adults during the breman march
    /* 0x188 */ Vec3s jointTable[NIW_LIMB_MAX];
    /* 0x1E8 */ Vec3s morphTable[NIW_LIMB_MAX];
    /* 0x248 */ s8 niwObjectSlot;
    /* 0x249 */ s8 nwcObjectIndex;
    /* 0x24A */ s16 blinkState;
    /* 0x24C */ s16 blinkTimer;
    /* 0x250 */ EnHs* grog;
    /* 0x254 */ s16 stateTimer; // count frames to next state change
    /* 0x256 */ union {
                  s16 mixedValue256;  // default name for reset
                  s16 transformTimer; // frames since transformation sequence started
                  s16 fallingRotY;    // target rotation if off the ground in state 1
                };
    /* 0x258 */ s16 randomRot;
    /* 0x25A */ s16 state;
    /* 0x25C */ u16 hasGrownUp; // treated as both a boolean and a flag variable (0x1)
    /* 0x25E */ s16 footRotY;
    /* 0x260 */ s16 footRotZ;
    /* 0x262 */ s16 upperBodyRotY;
    /* 0x264 */ EnNwcActionFunc actionFunc;
} EnNwc; // size = 0x268

#endif // Z_EN_NWC_H
