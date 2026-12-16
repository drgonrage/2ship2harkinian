#include "EnemyStateTable.h"

#include <stddef.h>

#include "global.h"
#include "overlays/actors/ovl_Boss_01/z_boss_01.h"
#include "overlays/actors/ovl_En_Am/z_en_am.h"
#include "overlays/actors/ovl_En_Baguo/z_en_baguo.h"
#include "overlays/actors/ovl_En_Bat/z_en_bat.h"
#include "overlays/actors/ovl_En_Bb/z_en_bb.h"
#include "overlays/actors/ovl_En_Bee/z_en_bee.h"
#include "overlays/actors/ovl_En_Crow/z_en_crow.h"
#include "overlays/actors/ovl_En_Dekubaba/z_en_dekubaba.h"
#include "overlays/actors/ovl_En_Dekunuts/z_en_dekunuts.h"
#include "overlays/actors/ovl_En_Dodongo/z_en_dodongo.h"
#include "overlays/actors/ovl_En_Firefly/z_en_firefly.h"
#include "overlays/actors/ovl_En_Grasshopper/z_en_grasshopper.h"
#include "overlays/actors/ovl_En_Kame/z_en_kame.h"
#include "overlays/actors/ovl_En_Karebaba/z_en_karebaba.h"
#include "overlays/actors/ovl_En_Neo_Reeba/z_en_neo_reeba.h"
#include "overlays/actors/ovl_En_Okuta/z_en_okuta.h"
#include "overlays/actors/ovl_En_Peehat/z_en_peehat.h"
#include "overlays/actors/ovl_En_Rat/z_en_rat.h"
#include "overlays/actors/ovl_En_Sb/z_en_sb.h"
#include "overlays/actors/ovl_En_Skb/z_en_skb.h"
#include "overlays/actors/ovl_En_Slime/z_en_slime.h"
#include "overlays/actors/ovl_En_St/z_en_st.h"
#include "overlays/actors/ovl_En_Tite/z_en_tite.h"
#include "overlays/actors/ovl_En_Vm/z_en_vm.h"
#include "overlays/actors/ovl_En_Wf/z_en_wf.h"
#include "overlays/actors/ovl_En_Ishi/z_en_ishi.h"
#include "overlays/actors/ovl_En_Kusa/z_en_kusa.h"
#include "overlays/actors/ovl_En_Niw/z_en_niw.h"
#include "overlays/actors/ovl_Obj_Flowerpot/z_obj_flowerpot.h"
#include "overlays/actors/ovl_Obj_Hamishi/z_obj_hamishi.h"
#include "overlays/actors/ovl_Obj_Kibako/z_obj_kibako.h"
#include "overlays/actors/ovl_Obj_Snowball2/z_obj_snowball2.h"
#include "overlays/actors/ovl_Obj_Tsubo/z_obj_tsubo.h"

// All bytes from member `first` up to and including member `last`.
#define RANGE(type, first, last) \
    { offsetof(type, first), offsetof(type, last) + sizeof(((type*)0)->last) - offsetof(type, first) }
#define HEAD(id, type) id, sizeof(type), offsetof(type, actionFunc)
#define COL(type, member) offsetof(type, member.base)

// Enemies that are not here still sync their transform, pose, health and hit
// flash. They are left out when their state grabs the player (ReDead,
// Wallmaster, Floormaster, Like Like), needs another actor (Eeno, Freezard) or
// drives a camera or a light (Dinolfos, Poe).
static const EnemyStateLayout sLayouts[] = {
    // Odolwa and his bugs. The cameras of the cutscenes are left out.
    { HEAD(ACTOR_BOSS_01, Boss01), 4,
      { RANGE(Boss01, frameCounter, lookAtPlayer), RANGE(Boss01, animEndFrame, headRotX),
        RANGE(Boss01, cutsceneTimer, cutsceneTimer), RANGE(Boss01, bugDrawDmgEffScale, drawDmgEffTimer) },
      6,
      { COL(Boss01, swordCollider), COL(Boss01, shieldCollider), COL(Boss01, bodyCollider),
        COL(Boss01, kickAndShieldBashCollider), COL(Boss01, bugACCollider), COL(Boss01, bugATCollider) },
      true },
    { HEAD(ACTOR_EN_AM, EnAm), 1, { RANGE(EnAm, textureBlend, drawDmgEffScale) },
      2, { COL(EnAm, enemyCollider), COL(EnAm, interactCollider) } },
    { HEAD(ACTOR_EN_BAGUO, EnBaguo), 1, { RANGE(EnBaguo, eyeIndex, targetRotation) }, 1, { COL(EnBaguo, collider) } },
    { HEAD(ACTOR_EN_BAT, EnBat), 1, { RANGE(EnBat, drawDmgEffType, drawDmgEffAlpha) }, 1, { COL(EnBat, collider) } },
    // bodyPartDrawStatus goes with limbDList, which only the local draw sets.
    { HEAD(ACTOR_EN_BB, EnBb), 1, { RANGE(EnBb, drawDmgEffType, drawDmgEffFrozenSteamScale) },
      1, { COL(EnBb, collider) } },
    { HEAD(ACTOR_EN_BEE, EnBee), 2, { RANGE(EnBee, attackDelayTimer, posIndex), RANGE(EnBee, targetPos, targetPos) },
      1, { COL(EnBee, collider) } },
    { HEAD(ACTOR_EN_CROW, EnCrow), 2,
      { RANGE(EnCrow, drawDmgEffType, yawTarget), RANGE(EnCrow, drawDmgEffAlpha, drawDmgEffScale) },
      1, { COL(EnCrow, collider) } },
    { HEAD(ACTOR_EN_DEKUBABA, EnDekubaba), 2,
      { RANGE(EnDekubaba, drawDmgEffType, stemSectionAngle), RANGE(EnDekubaba, size, drawDmgEffFrozenSteamScale) },
      1, { COL(EnDekubaba, collider) } },
    { HEAD(ACTOR_EN_DEKUNUTS, EnDekunuts), 2,
      { RANGE(EnDekunuts, unk_18C, unk_194), RANGE(EnDekunuts, drawDmgEffAlpha, drawDmgEffFrozenSteamScale) },
      1, { COL(EnDekunuts, collider) } },
    { HEAD(ACTOR_EN_DODONGO, EnDodongo), 1, { RANGE(EnDodongo, drawDmgEffType, drawDmgEffFrozenSteamScale) },
      3, { COL(EnDodongo, collider1), COL(EnDodongo, collider2), COL(EnDodongo, collider3) } },
    { HEAD(ACTOR_EN_FIREFLY, EnFirefly), 2,
      { RANGE(EnFirefly, auraType, pitchTarget), RANGE(EnFirefly, maxAltitude, drawDmgEffFrozenSteamScale) },
      1, { COL(EnFirefly, collider) } },
    { HEAD(ACTOR_EN_GRASSHOPPER, EnGrasshopper), 4,
      { RANGE(EnGrasshopper, decision, drawDmgEffFrozenSteamScale), RANGE(EnGrasshopper, bodyPartIndex, bobPhase),
        RANGE(EnGrasshopper, targetApproachPos, effectBasePos),
        RANGE(EnGrasshopper, waterSurface, targetBankRot) },
      1, { COL(EnGrasshopper, collider) } },
    { HEAD(ACTOR_EN_KAME, EnKame), 1, { RANGE(EnKame, eyeIndex, targetPos) }, 1, { COL(EnKame, collider) } },
    { HEAD(ACTOR_EN_KAREBABA, EnKarebaba), 1, { RANGE(EnKarebaba, drawDmgEffType, drawDmgEffFrozenSteamScale) },
      2, { COL(EnKarebaba, attackCollider), COL(EnKarebaba, hurtCollider) } },
    { HEAD(ACTOR_EN_NEO_REEBA, EnNeoReeba), 2,
      { RANGE(EnNeoReeba, targetPos, velToTarget), RANGE(EnNeoReeba, sinkRiseRate, drawEffectType) },
      1, { COL(EnNeoReeba, collider) } },
    { HEAD(ACTOR_EN_OKUTA, EnOkuta), 2,
      { RANGE(EnOkuta, drawDmgEffType, numConsecutiveProjectiles), RANGE(EnOkuta, drawDmgEffAlpha, headScale) },
      1, { COL(EnOkuta, collider) } },
    // unk_2AC counts the larvae that this machine spawned.
    { HEAD(ACTOR_EN_PEEHAT, EnPeehat), 1, { RANGE(EnPeehat, unk_2AD, unk_2D4) },
      3, { COL(EnPeehat, colliderCylinder), COL(EnPeehat, colliderSphere), COL(EnPeehat, colliderTris) } },
    { HEAD(ACTOR_EN_RAT, EnRat), 3,
      { RANGE(EnRat, hasLostTrackOfPlayer, damageReaction), RANGE(EnRat, axisForwards, axisLeft),
        RANGE(EnRat, visualJitter, revivePosY) },
      1, { COL(EnRat, collider) } },
    { HEAD(ACTOR_EN_SB, EnSb), 1, { RANGE(EnSb, fireCount, isDrawn) }, 1, { COL(EnSb, collider) } },
    { HEAD(ACTOR_EN_SKB, EnSkb), 2,
      { RANGE(EnSkb, drawDmgEffAlpha, drawDmgEffScale), RANGE(EnSkb, unk_3D0, drawDmgEffType) },
      1, { COL(EnSkb, collider) } },
    { HEAD(ACTOR_EN_SLIME, EnSlime), 2,
      { RANGE(EnSlime, iceBlockTimer, iceBlockSnapPos), RANGE(EnSlime, drawDmgEffAlpha, reviveScale) },
      1, { COL(EnSlime, collider) } },
    { HEAD(ACTOR_EN_ST, EnSt), 2, { RANGE(EnSt, unk_18C, drawDmgEffType), RANGE(EnSt, unk_2C4, unk_34C) },
      4, { COL(EnSt, collider1), COL(EnSt, collider2), COL(EnSt, collider3), COL(EnSt, collider4) } },
    // unk_2BA goes with unk_3A8, which only the local draw sets.
    { HEAD(ACTOR_EN_TITE, EnTite), 2,
      { RANGE(EnTite, unk_2B8, unk_2B9), RANGE(EnTite, drawDmgEffType, drawDmgEffFrozenSteamScale) },
      1, { COL(EnTite, collider) } },
    { HEAD(ACTOR_EN_VM, EnVm), 1, { RANGE(EnVm, unk_210, unk_234) },
      2, { COL(EnVm, colliderJntSph), COL(EnVm, colliderTris) } },
    { HEAD(ACTOR_EN_WF, EnWf), 1, { RANGE(EnWf, eyeIndex, drawDmgEffFrozenSteamScale) },
      3, { COL(EnWf, collider1), COL(EnWf, collider2), COL(EnWf, collider3) } },
};

const EnemyStateLayout* EnemyStateTable_Find(s16 actorId) {
    for (u32 i = 0; i < ARRAY_COUNT(sLayouts); i++) {
        if (sLayouts[i].actorId == actorId) {
            return &sLayouts[i];
        }
    }

    return NULL;
}

// Every client has its own copy of a prop. A hit or a throw is repeated on the
// copies, and each copy then breaks by its own code.
static const PropLayout sProps[] = {
    { ACTOR_EN_ISHI, offsetof(EnIshi, collider), false, true },
    { ACTOR_EN_KUSA, offsetof(EnKusa, collider), false, true },
    { ACTOR_OBJ_FLOWERPOT, offsetof(ObjFlowerpot, collider), true, true },
    { ACTOR_OBJ_KIBAKO, offsetof(ObjKibako, collider), false, true },
    { ACTOR_OBJ_SNOWBALL2, offsetof(ObjSnowball2, collider), true, true },
    { ACTOR_OBJ_TSUBO, offsetof(ObjTsubo, cylinderCollider), false, true },
    { ACTOR_OBJ_HAMISHI, offsetof(ObjHamishi, collider), false, false },
    { ACTOR_EN_NIW, offsetof(EnNiw, collider), false, true },
};

const PropLayout* PropTable_Find(s16 actorId) {
    for (u32 i = 0; i < ARRAY_COUNT(sProps); i++) {
        if (sProps[i].actorId == actorId) {
            return &sProps[i];
        }
    }

    return NULL;
}
