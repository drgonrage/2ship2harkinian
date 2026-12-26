#include "EnemyStateTable.h"

#include <stddef.h>

#include "global.h"
#include "overlays/actors/ovl_Boss_01/z_boss_01.h"
#include "overlays/actors/ovl_Boss_02/z_boss_02.h"
#include "overlays/actors/ovl_Boss_03/z_boss_03.h"
#include "overlays/actors/ovl_Boss_04/z_boss_04.h"
#include "overlays/actors/ovl_Boss_05/z_boss_05.h"
#include "overlays/actors/ovl_Boss_07/z_boss_07.h"
#include "overlays/actors/ovl_Boss_Hakugin/z_boss_hakugin.h"
#include "overlays/actors/ovl_En_Bigslime/z_en_bigslime.h"
#include "overlays/actors/ovl_En_Bsb/z_en_bsb.h"
#include "overlays/actors/ovl_En_Jso/z_en_jso.h"
#include "overlays/actors/ovl_En_Kaizoku/z_en_kaizoku.h"
#include "overlays/actors/ovl_En_Knight/z_en_knight.h"
#include "overlays/actors/ovl_En_Minislime/z_en_minislime.h"
#include "overlays/actors/ovl_En_Am/z_en_am.h"
#include "overlays/actors/ovl_En_Baguo/z_en_baguo.h"
#include "overlays/actors/ovl_En_Bat/z_en_bat.h"
#include "overlays/actors/ovl_En_Bb/z_en_bb.h"
#include "overlays/actors/ovl_En_Bee/z_en_bee.h"
#include "overlays/actors/ovl_En_Bigpamet/z_en_bigpamet.h"
#include "overlays/actors/ovl_En_Bigpo/z_en_bigpo.h"
#include "overlays/actors/ovl_En_Crow/z_en_crow.h"
#include "overlays/actors/ovl_En_Death/z_en_death.h"
#include "overlays/actors/ovl_En_Dekubaba/z_en_dekubaba.h"
#include "overlays/actors/ovl_En_Dekunuts/z_en_dekunuts.h"
#include "overlays/actors/ovl_En_Dinofos/z_en_dinofos.h"
#include "overlays/actors/ovl_En_Dodongo/z_en_dodongo.h"
#include "overlays/actors/ovl_En_Egol/z_en_egol.h"
#include "overlays/actors/ovl_En_Firefly/z_en_firefly.h"
#include "overlays/actors/ovl_En_Grasshopper/z_en_grasshopper.h"
#include "overlays/actors/ovl_En_Ik/z_en_ik.h"
#include "overlays/actors/ovl_En_Jso2/z_en_jso2.h"
#include "overlays/actors/ovl_En_Kame/z_en_kame.h"
#include "overlays/actors/ovl_En_Karebaba/z_en_karebaba.h"
#include "overlays/actors/ovl_En_Minideath/z_en_minideath.h"
#include "overlays/actors/ovl_En_Neo_Reeba/z_en_neo_reeba.h"
#include "overlays/actors/ovl_En_Okuta/z_en_okuta.h"
#include "overlays/actors/ovl_En_Pametfrog/z_en_pametfrog.h"
#include "overlays/actors/ovl_En_Peehat/z_en_peehat.h"
#include "overlays/actors/ovl_En_Po_Sisters/z_en_po_sisters.h"
#include "overlays/actors/ovl_En_Rat/z_en_rat.h"
#include "overlays/actors/ovl_En_Sb/z_en_sb.h"
#include "overlays/actors/ovl_En_Skb/z_en_skb.h"
#include "overlays/actors/ovl_En_Slime/z_en_slime.h"
#include "overlays/actors/ovl_En_St/z_en_st.h"
#include "overlays/actors/ovl_En_Tite/z_en_tite.h"
#include "overlays/actors/ovl_En_Vm/z_en_vm.h"
#include "overlays/actors/ovl_En_Wf/z_en_wf.h"
#include "overlays/actors/ovl_En_Wiz/z_en_wiz.h"
#include "overlays/actors/ovl_En_Bbfall/z_en_bbfall.h"
#include "overlays/actors/ovl_En_Dragon/z_en_dragon.h"
#include "overlays/actors/ovl_En_Famos/z_en_famos.h"
#include "overlays/actors/ovl_En_Floormas/z_en_floormas.h"
#include "overlays/actors/ovl_En_Fz/z_en_fz.h"
#include "overlays/actors/ovl_En_Mkk/z_en_mkk.h"
#include "overlays/actors/ovl_En_Poh/z_en_poh.h"
#include "overlays/actors/ovl_En_Pp/z_en_pp.h"
#include "overlays/actors/ovl_En_Pr/z_en_pr.h"
#include "overlays/actors/ovl_En_Pr2/z_en_pr2.h"
#include "overlays/actors/ovl_En_Prz/z_en_prz.h"
#include "overlays/actors/ovl_En_Rail_Skb/z_en_rail_skb.h"
#include "overlays/actors/ovl_En_Railgibud/z_en_railgibud.h"
#include "overlays/actors/ovl_En_Rd/z_en_rd.h"
#include "overlays/actors/ovl_En_Rr/z_en_rr.h"
#include "overlays/actors/ovl_En_Ruppecrow/z_en_ruppecrow.h"
#include "overlays/actors/ovl_En_Snowman/z_en_snowman.h"
#include "overlays/actors/ovl_En_Talk_Gibud/z_en_talk_gibud.h"
#include "overlays/actors/ovl_En_Thiefbird/z_en_thiefbird.h"
#include "overlays/actors/ovl_En_Wallmas/z_en_wallmas.h"
#include "overlays/actors/ovl_En_Wdhand/z_en_wdhand.h"
#include "overlays/actors/ovl_En_Bigokuta/z_en_bigokuta.h"
#include "overlays/actors/ovl_Bg_Icicle/z_bg_icicle.h"
#include "overlays/actors/ovl_Bg_Ikana_Block/z_bg_ikana_block.h"
#include "overlays/actors/ovl_Bg_Kin2_Picture/z_bg_kin2_picture.h"
#include "overlays/actors/ovl_Bg_Kin2_Shelf/z_bg_kin2_shelf.h"
#include "overlays/actors/ovl_Obj_Armos/z_obj_armos.h"
#include "overlays/actors/ovl_Obj_Comb/z_obj_comb.h"
#include "overlays/actors/ovl_Obj_Ghaka/z_obj_ghaka.h"
#include "overlays/actors/ovl_Obj_Oshihiki/z_obj_oshihiki.h"
#include "overlays/actors/ovl_Obj_Pzlblock/z_obj_pzlblock.h"
#include "overlays/actors/ovl_Obj_Skateblock/z_obj_skateblock.h"
#include "overlays/actors/ovl_Obj_Snowball/z_obj_snowball.h"
#include "overlays/actors/ovl_En_Ishi/z_en_ishi.h"
#include "overlays/actors/ovl_En_Kusa/z_en_kusa.h"
#include "overlays/actors/ovl_En_Niw/z_en_niw.h"
#include "overlays/actors/ovl_Obj_Flowerpot/z_obj_flowerpot.h"
#include "overlays/actors/ovl_Obj_Hamishi/z_obj_hamishi.h"
#include "overlays/actors/ovl_En_Bombal/z_en_bombal.h"
#include "overlays/actors/ovl_Obj_Bombiwa/z_obj_bombiwa.h"
#include "overlays/actors/ovl_Obj_Hugebombiwa/z_obj_hugebombiwa.h"
#include "overlays/actors/ovl_Obj_Kibako/z_obj_kibako.h"
#include "overlays/actors/ovl_Obj_Snowball2/z_obj_snowball2.h"
#include "overlays/actors/ovl_Obj_Tsubo/z_obj_tsubo.h"

// All bytes from member `first` up to and including member `last`.
#define RANGE(type, first, last) \
    { offsetof(type, first), offsetof(type, last) + sizeof(((type*)0)->last) - offsetof(type, first) }
#define HEAD(id, type) id, sizeof(type), offsetof(type, actionFunc)
#define COL(type, member) offsetof(type, member.base)

// Enemies that are not here still sync their transform, pose, health and hit
// flash. An enemy that grabs the player (ReDead, Gibdo, Like Like, Floormaster,
// Wallmaster, Dexihand, Deep Python) is run by the machine of the player it holds
// while it holds them (HoldsLocalPlayer in Packets.cpp). Pointers, cameras,
// cutscenes, lights and effects of one machine are left out.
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

    // The minibosses. The cameras of their cutscenes are left out, see BossSync.h.
    // Goht. Its rocks, lights and effects are left out: every machine makes its own.
    { HEAD(ACTOR_BOSS_HAKUGIN, BossHakugin), 6,
      { RANGE(BossHakugin, lightningHitSomething, iceAlpha), RANGE(BossHakugin, finishedFallingDown, electricBallCount),
        RANGE(BossHakugin, deathCutsceneRandomHeadRot, drawDmgEffAlpha), RANGE(BossHakugin, headRot, headRot),
        RANGE(BossHakugin, chargingLightningPos, chargingLightningPos),
        RANGE(BossHakugin, electricBallPos, electricBallRot) },
      3, { COL(BossHakugin, bodyCollider), COL(BossHakugin, iceCollider), COL(BossHakugin, electricBallCollider) },
      true },
    // Gyorg. The small fish it calls are left out.
    { HEAD(ACTOR_BOSS_03, Boss03), 3,
      { RANGE(Boss03, unk_240, workTimer), RANGE(Boss03, bubbleEffectSpawnCount, unk_2C4),
        RANGE(Boss03, unk_2D5, shapeRotTargetZ) },
      2, { COL(Boss03, headCollider), COL(Boss03, bodyCollider) } },
    // Twinmold. The trail of its body is left out, it follows the head on every machine.
    { HEAD(ACTOR_BOSS_02, Boss02), 5,
      { RANGE(Boss02, unk_0144, unk_014C), RANGE(Boss02, unk_0150, unk_015C), RANGE(Boss02, unk_0164, unk_01A8),
        RANGE(Boss02, unk_01B0, unk_01B0), RANGE(Boss02, unk_1678, unk_1678) },
      3, { COL(Boss02, colliderSphere1), COL(Boss02, colliderSphere2), COL(Boss02, colliderCylinder) } },
    // Majora. The whips and tentacles are left out, they follow the body on every machine.
    { HEAD(ACTOR_BOSS_07, Boss07), 8,
      { RANGE(Boss07, frameCounter, flySpeedTarget), RANGE(Boss07, animEndFrame, animEndFrame),
        RANGE(Boss07, shockOrbScale, shockSparkScale), RANGE(Boss07, whipTopIndex, whipShockMinIndex),
        RANGE(Boss07, whipWrapStartIndex, whipWrapRotX), RANGE(Boss07, incarnationArmScale, drawDmgEffTimer),
        RANGE(Boss07, maskShakeTimer, reflectedBeamYaw), RANGE(Boss07, knockbackMovementX, beamDamageTimer) },
      6, { COL(Boss07, bodyCollider), COL(Boss07, kickCollider), COL(Boss07, maskFrontCollider),
           COL(Boss07, maskBackCollider), COL(Boss07, generalCollider), COL(Boss07, unusedCollider) } },
    { HEAD(ACTOR_BOSS_04, Boss04), 5,
      { RANGE(Boss04, unk_1F4, unk_200), RANGE(Boss04, unk_2C8, unk_2DE), RANGE(Boss04, unk_6C8, unk_6D4),
        RANGE(Boss04, unk_6F4, unk_6F4), RANGE(Boss04, unk_6F8, unk_700) },
      2, { COL(Boss04, collider1), COL(Boss04, collider2) } },
    { HEAD(ACTOR_EN_BIGPAMET, EnBigpamet), 3,
      { RANGE(EnBigpamet, actor.params, actor.params), RANGE(EnBigpamet, unk_29C, unk_29E),
        RANGE(EnBigpamet, unk_2A4, unk_2A8) },
      1, { COL(EnBigpamet, collider) } },
    { HEAD(ACTOR_EN_BIGPO, EnBigpo), 3,
      { RANGE(EnBigpo, idleTimer, unk20C), RANGE(EnBigpo, hoverHeightCycleTimer, drawDmgEffScale),
        RANGE(EnBigpo, mainColor, mainColor) },
      1, { COL(EnBigpo, collider) } },
    // dynamicVtxState and the shape of the jelly belong to one machine, see EnBigslime_AfterState.
    { HEAD(ACTOR_EN_BIGSLIME, EnBigslime), 7,
      { RANGE(EnBigslime, minislimeState, minislimeState), RANGE(EnBigslime, formBigslimeTimer, gekkoYaw),
        RANGE(EnBigslime, idleTimer, numGekkoPosGrabPlayer), RANGE(EnBigslime, rotation, gekkoPosOffset),
        RANGE(EnBigslime, frozenPos, frozenPos), RANGE(EnBigslime, gekkoDrawDmgEffAlpha, gekkoScale),
        RANGE(EnBigslime, vtxScaleX, shockwaveScale) },
      13, { COL(EnBigslime, gekkoCollider), COL(EnBigslime, bigslimeCollider[0]), COL(EnBigslime, bigslimeCollider[1]),
            COL(EnBigslime, bigslimeCollider[2]), COL(EnBigslime, bigslimeCollider[3]),
            COL(EnBigslime, bigslimeCollider[4]), COL(EnBigslime, bigslimeCollider[5]),
            COL(EnBigslime, bigslimeCollider[6]), COL(EnBigslime, bigslimeCollider[7]),
            COL(EnBigslime, bigslimeCollider[8]), COL(EnBigslime, bigslimeCollider[9]),
            COL(EnBigslime, bigslimeCollider[10]), COL(EnBigslime, bigslimeCollider[11]) } },
    // The light of lightArrowDamageTimer is only on where the arrow hit.
    { HEAD(ACTOR_EN_DEATH, EnDeath), 4,
      { RANGE(EnDeath, unk_18C, flameAlphas), RANGE(EnDeath, floatTimer, explosiveDamageTimer),
        RANGE(EnDeath, scytheScale, coreVelocity), RANGE(EnDeath, dmgEffectScale, corePos) },
      4, { COL(EnDeath, bodyCollider), COL(EnDeath, weaponCollider), COL(EnDeath, coreCollider),
           COL(EnDeath, weaponSpinningCollider) } },
    { HEAD(ACTOR_EN_DINOFOS, EnDinofos), 3,
      { RANGE(EnDinofos, envColorAlpha, timer2), RANGE(EnDinofos, circlingRate, circlingRate),
        RANGE(EnDinofos, drawDmgEffAlpha, drawDmgEffFrozenSteamScale) },
      2, { COL(EnDinofos, bodyAndFireCollider), COL(EnDinofos, knifeCollider) } },
    { HEAD(ACTOR_EN_EGOL, EnEgol), 5,
      { RANGE(EnEgol, waypoint, dmgEffectTimer), RANGE(EnEgol, animIndex, animEndFrame),
        RANGE(EnEgol, laserLightScale, hitPlayer), RANGE(EnEgol, laserScale, laserScaleTarget),
        RANGE(EnEgol, waypointPos, texScroll) },
      3, { COL(EnEgol, bodyCollider), COL(EnEgol, eyeCollider), COL(EnEgol, laserCollider) } },
    { HEAD(ACTOR_EN_IK, EnIk), 3,
      { RANGE(EnIk, drawArmorFlags, blurEffectSpawnLock), RANGE(EnIk, invincibilityFrames, invincibilityFrames),
        RANGE(EnIk, drawDmgEffAlpha, drawDmgEffFrozenSteamScale) },
      3, { COL(EnIk, colliderCylinder), COL(EnIk, colliderQuad), COL(EnIk, colliderTris) } },
    { HEAD(ACTOR_EN_JSO2, EnJso2), 6,
      { RANGE(EnJso2, action, timer), RANGE(EnJso2, drawDmgEffAlpha, drawDmgEffFrozenSteamScale),
        RANGE(EnJso2, alpha, scale), RANGE(EnJso2, knockbackVelocity, knockbackVelocity),
        RANGE(EnJso2, animIndex, animIndex), RANGE(EnJso2, cutsceneTimer, cutsceneState) },
      3, { COL(EnJso2, bodyCollider), COL(EnJso2, rightSwordCollider), COL(EnJso2, leftSwordCollider) } },
    // unk_02AF and unk_02DC tell which music runs, see EnBsb_AfterState.
    { HEAD(ACTOR_EN_BSB, EnBsb), 8,
      { RANGE(EnBsb, waypoint, waypoint), RANGE(EnBsb, unk_0292, unk_0294), RANGE(EnBsb, unk_0298, unk_02AE),
        RANGE(EnBsb, unk_02B4, unk_02B4), RANGE(EnBsb, unk_02BC, unk_02BC), RANGE(EnBsb, animEndFrame, animEndFrame),
        RANGE(EnBsb, animIndex, animIndex), RANGE(EnBsb, unk_0310, drawDmgEffFrozenSteamScale) },
      1, { COL(EnBsb, collider) } },
    { HEAD(ACTOR_EN_JSO, EnJso), 5,
      { RANGE(EnJso, action, isGuarding), RANGE(EnJso, isAttacking, drawDmgEffFrozenSteamScale),
        RANGE(EnJso, disableBlure, slashHitSomething), RANGE(EnJso, animEndFrame, animEndFrame),
        RANGE(EnJso, knockbackVelocity, knockbackVelocity) },
      3, { COL(EnJso, bodyCollider), COL(EnJso, rightSwordCollider), COL(EnJso, leftSwordCollider) } },
    { HEAD(ACTOR_EN_KAIZOKU, EnKaizoku), 8,
      { RANGE(EnKaizoku, action, drawDmgEffType), RANGE(EnKaizoku, drawDmgEffScale, drawDmgEffFrozenSteamScale),
        RANGE(EnKaizoku, spinAttackState, swordState), RANGE(EnKaizoku, animationsDisabled, animationsDisabled),
        RANGE(EnKaizoku, animEndFrame, animIndex), RANGE(EnKaizoku, boyoBounceVelocity, swordScaleLeft),
        RANGE(EnKaizoku, velocity, velocity), RANGE(EnKaizoku, headRot, headRot) },
      2, { COL(EnKaizoku, bodyCollider), COL(EnKaizoku, swordCollider) } },
    // The light of the room and the curtains are left out: every machine burns its own.
    { HEAD(ACTOR_EN_KNIGHT, EnKnight), 8,
      { RANGE(EnKnight, randTimer, timers), RANGE(EnKnight, doBgChecks, doBgChecks),
        RANGE(EnKnight, invincibilityTimer, shieldingInvulnerabilityTimer), RANGE(EnKnight, animEndFrame, animEndFrame),
        RANGE(EnKnight, igosCurtainReaction, animMovementZ), RANGE(EnKnight, jawRotation, retreatTowards),
        RANGE(EnKnight, swordScale, shieldHitTimer), RANGE(EnKnight, csStepValue, csStepValue) },
      5, { COL(EnKnight, headAttackCollider), COL(EnKnight, swordCollider), COL(EnKnight, shieldCollider),
           COL(EnKnight, bodyCollider), COL(EnKnight, headCollider) }, true },
    { HEAD(ACTOR_EN_MINIDEATH, EnMinideath), 2,
      { RANGE(EnMinideath, crowdState, initialHeightDiffFromParent), RANGE(EnMinideath, effects, effects) },
      1, { COL(EnMinideath, collider) } },
    { HEAD(ACTOR_EN_MINISLIME, EnMinislime), 2,
      { RANGE(EnMinislime, actor.params, actor.params), RANGE(EnMinislime, frozenAlpha, shakeRefPos) },
      1, { COL(EnMinislime, collider) } },
    // unk_2AE tells that the music already runs.
    { HEAD(ACTOR_EN_PAMETFROG, EnPametfrog), 4,
      { RANGE(EnPametfrog, actor.params, actor.params), RANGE(EnPametfrog, drawDmgEffType, wallPauseTimer),
        RANGE(EnPametfrog, timer, spinYaw), RANGE(EnPametfrog, freezeTimer, unk_2E8) },
      1, { COL(EnPametfrog, collider) } },
    { HEAD(ACTOR_EN_PO_SISTERS, EnPoSisters), 3,
      { RANGE(EnPoSisters, floatingBobbingTimer, megClonesRemaining), RANGE(EnPoSisters, color, firePos),
        RANGE(EnPoSisters, megDistToPlayer, drawDmgEffScale) },
      1, { COL(EnPoSisters, collider) } },
    { HEAD(ACTOR_EN_WIZ, EnWiz), 6,
      { RANGE(EnWiz, action, introCutsceneState), RANGE(EnWiz, animEndFrame, platformLightPos),
        RANGE(EnWiz, animLoopCounter, animLoopCounter), RANGE(EnWiz, platformCount, curPlatformIndex),
        RANGE(EnWiz, isDead, drawDmgEffFrozenSteamScale), RANGE(EnWiz, ghostAlpha, ghostRot) },
      2, { COL(EnWiz, collider), COL(EnWiz, ghostColliders) } },
    // Red Bubble. bodyPartDrawStatus goes with limbDList, which only the local draw sets.
    { HEAD(ACTOR_EN_BBFALL, EnBbfall), 2,
      { RANGE(EnBbfall, flameOpacity, isBgCheckCollisionEnabled),
        RANGE(EnBbfall, drawDmgEffType, drawDmgEffFrozenSteamScale) },
      1, { COL(EnBbfall, collider) } },
    // Deep Python. The cutscenes of the grab and of the death stay with one machine
    // (EnDragon_IsLocalAction), and so do their ids and the camera.
    { HEAD(ACTOR_EN_DRAGON, EnDragon), 3,
      { RANGE(EnDragon, animIndex, action), RANGE(EnDragon, state, state), RANGE(EnDragon, grabTimer, scale) },
      1, { COL(EnDragon, collider) } },
    // Death Armos. cratorDespawnTimer goes with the crater, which is the child of
    // this machine's copy. The falling rocks are effects.
    { HEAD(ACTOR_EN_FAMOS, EnFamos), 3,
      { RANGE(EnFamos, animatedMaterialIndex, flippedTimer), RANGE(EnFamos, targetYaw, flipRot),
        RANGE(EnFamos, baseHeight, calmPos) },
      3, { COL(EnFamos, collider1), COL(EnFamos, collider2), COL(EnFamos, emblemCollider) } },
    // Floormaster. The three parts are parent and child of each other on every machine.
    { HEAD(ACTOR_EN_FLOORMAS, EnFloormas), 2,
      { RANGE(EnFloormas, drawDmgEffType, unk_194), RANGE(EnFloormas, drawDmgEffAlpha, drawDmgEffFrozenSteamScale) },
      1, { COL(EnFloormas, collider) } },
    // Freezard. The breath is effects that each machine makes by itself.
    { HEAD(ACTOR_EN_FZ, EnFz), 3,
      { RANGE(EnFz, wallHitPos, distToTargetSq), RANGE(EnFz, drawDmgEffAlpha, drawDmgEffTimer),
        RANGE(EnFz, originPos, attackTimer) },
      3, { COL(EnFz, collider1), COL(EnFz, collider2), COL(EnFz, collider3) } },
    // Boe.
    { HEAD(ACTOR_EN_MKK, EnMkk), 1, { RANGE(EnMkk, primColorSelect, unk_178) }, 1, { COL(EnMkk, collider) } },
    // Poe. Its light belongs to each machine.
    { HEAD(ACTOR_EN_POH, EnPoh), 2, { RANGE(EnPoh, unk_18C, unk_19B), RANGE(EnPoh, drawDmgEffAlpha, drawDmgEffScale) },
      2, { COL(EnPoh, colliderCylinder), COL(EnPoh, colliderSph) } },
    // Hiploop. The floor of the shadow and the sword trail stay local.
    { HEAD(ACTOR_EN_PP, EnPp), 2, { RANGE(EnPp, chargesInStraightLines, maskAccelY), RANGE(EnPp, animIndex, damagedVelocity) },
      3, { COL(EnPp, maskCollider), COL(EnPp, bodyCollider), COL(EnPp, hornCollider) } },
    // Desbreko. unk_2F8 is the last Skullfish that this machine made.
    { HEAD(ACTOR_EN_PR, EnPr), 1, { RANGE(EnPr, unk_204, unk_2E0) }, 1, { COL(EnPr, collider) } },
    // Skullfish. The path is the same scene path on every machine.
    { HEAD(ACTOR_EN_PR2, EnPr2), 2, { RANGE(EnPr2, waypoint, randomTargetHeightOffset), RANGE(EnPr2, animIndex, newHome) },
      1, { COL(EnPr2, collider) } },
    // The Skullfish of a Desbreko. unk_220 is the next one in the swarm of this machine.
    { HEAD(ACTOR_EN_PRZ, EnPrz), 1, { RANGE(EnPrz, unk_1C8, unk_218) }, 1, { COL(EnPrz, collider) } },
    // The Stalchildren around the graves of Ikana. The grave is found by each machine.
    { HEAD(ACTOR_EN_RAIL_SKB, EnRailSkb), 2,
      { RANGE(EnRailSkb, bodyPartsCount, drawDmgEffScale), RANGE(EnRailSkb, drawDmgEffTimer, drawDmgEffType) },
      1, { COL(EnRailSkb, collider) } },
    // The Gibdos of the Music Box House.
    { HEAD(ACTOR_EN_RAILGIBUD, EnRailgibud), 2,
      { RANGE(EnRailgibud, currentPoint, drawDmgEffScale), RANGE(EnRailgibud, headRot, unk_405) },
      1, { COL(EnRailgibud, collider) } },
    // ReDead and Gibdo. setupDanceFunc comes from the params.
    { HEAD(ACTOR_EN_RD, EnRd), 2, { RANGE(EnRd, bodyPartIndex, drawDmgEffScale), RANGE(EnRd, headShakeTimer, unk_3F1) },
      1, { COL(EnRd, collider) } },
    // Like Like. unk_324 is the wobble of its body, which each machine draws.
    { HEAD(ACTOR_EN_RR, EnRr), 1, { RANGE(EnRr, drawDmgEffType, unk_228) },
      2, { COL(EnRr, collider1), COL(EnRr, collider2) } },
    // The Guay that circles Clock Town. The rupees it drops are pointers of each machine.
    { HEAD(ACTOR_EN_RUPPECROW, EnRuppecrow), 2,
      { RANGE(EnRuppecrow, currentPoint, currentPoint), RANGE(EnRuppecrow, isGoingCounterClockwise, iceSfxTimer) },
      1, { COL(EnRuppecrow, collider) } },
    // Eeno. The three small ones are parent and child of each other. The stun keeps
    // the action from before, which only this machine has (EnSnowman_IsLocalAction).
    { HEAD(ACTOR_EN_SNOWMAN, EnSnowman), 1, { RANGE(EnSnowman, isHoldingSnowball, snowballPos) },
      1, { COL(EnSnowman, collider) } },
    // The Gibdos under the well that ask for items.
    { HEAD(ACTOR_EN_TALK_GIBUD, EnTalkGibud), 2,
      { RANGE(EnTalkGibud, requestedItemIndex, drawDmgEffScale), RANGE(EnTalkGibud, textId, unk_3F7) },
      1, { COL(EnTalkGibud, collider) } },
    // Takkuri. unk_3EC is the item on the ground that it goes for on this machine.
    { HEAD(ACTOR_EN_THIEFBIRD, EnThiefbird), 2,
      { RANGE(EnThiefbird, drawDmgEffType, unk_196), RANGE(EnThiefbird, drawDmgEffAlpha, unk_3E0) },
      1, { COL(EnThiefbird, collider) } },
    { HEAD(ACTOR_EN_WALLMAS, EnWallmas), 2,
      { RANGE(EnWallmas, drawDmgEffType, switchFlag), RANGE(EnWallmas, yTarget, drawDmgEffFrozenSteamScale) },
      1, { COL(EnWallmas, collider) } },
    // Dexihand.
    { HEAD(ACTOR_EN_WDHAND, EnWdhand), 1, { RANGE(EnWdhand, limbIndexBeforeCut, endPoints) },
      1, { COL(EnWdhand, collider) } },
    // The camera of its grab stays with the player it holds (subCamId, csId), and where
    // it holds that player is that machine's (playerPos, playerHoldPos).
    { HEAD(ACTOR_EN_BIGOKUTA, EnBigokuta), 2,
      { RANGE(EnBigokuta, drawDmgEffType, timer), RANGE(EnBigokuta, drawDmgEffAlpha, drawDmgEffFrozenSteamScale) }, 2,
      { COL(EnBigokuta, shellCollider), COL(EnBigokuta, bodyCollider) } },

    // Blocks that a player pushes or pulls (BlockMoved in Packets.cpp). They are no
    // enemies: the player who moves one runs it, and the others take its state. The
    // floors under a block are found again by its own code.
    { HEAD(ACTOR_OBJ_OSHIHIKI, ObjOshihiki), 2,
      { RANGE(ObjOshihiki, stateFlags, direction), RANGE(ObjOshihiki, textureStep, color) }, 0, { 0 } },
    { HEAD(ACTOR_OBJ_PZLBLOCK, ObjPzlblock), 1, { RANGE(ObjPzlblock, unk_168, unk_178) }, 0, { 0 } },
    { HEAD(ACTOR_OBJ_SKATEBLOCK, ObjSkateblock), 3,
      { RANGE(ObjSkateblock, unk_160, unk_168), RANGE(ObjSkateblock, unk_170, unk_180),
        RANGE(ObjSkateblock, unk_1C0, unk_1C1) }, 0, { 0 } },
    { HEAD(ACTOR_BG_IKANA_BLOCK, BgIkanaBlock), 1, { RANGE(BgIkanaBlock, unk_168, unk_17F) }, 0, { 0 } },
    { HEAD(ACTOR_OBJ_ARMOS, ObjArmos), 2, { RANGE(ObjArmos, unk_250, unk_250), RANGE(ObjArmos, unk_260, unk_270) },
      0, { 0 } },
    { HEAD(ACTOR_OBJ_GHAKA, ObjGhaka), 1, { RANGE(ObjGhaka, unk_168, unk_168) }, 0, { 0 } },
    { HEAD(ACTOR_BG_KIN2_SHELF, BgKin2Shelf), 1, { RANGE(BgKin2Shelf, unk_160, unk_167) }, 0, { 0 } },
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
    { ACTOR_EN_ISHI, offsetof(EnIshi, collider), PROP_CYLINDER, true },
    { ACTOR_EN_KUSA, offsetof(EnKusa, collider), PROP_CYLINDER, true },
    { ACTOR_OBJ_FLOWERPOT, offsetof(ObjFlowerpot, collider), PROP_JNTSPH, true },
    { ACTOR_OBJ_KIBAKO, offsetof(ObjKibako, collider), PROP_CYLINDER, true },
    { ACTOR_OBJ_SNOWBALL2, offsetof(ObjSnowball2, collider), PROP_JNTSPH, true },
    { ACTOR_OBJ_TSUBO, offsetof(ObjTsubo, cylinderCollider), PROP_CYLINDER, true },
    { ACTOR_OBJ_HAMISHI, offsetof(ObjHamishi, collider), PROP_CYLINDER, false },
    { ACTOR_EN_NIW, offsetof(EnNiw, collider), PROP_CYLINDER, true },
    // The balloon of the Bombers in North Clock Town, and the rocks that a bomb or
    // a Powder Keg breaks, such as the boulder on Milk Road. Each sets a switch flag,
    // which a player who comes later finds set.
    { ACTOR_EN_BOMBAL, offsetof(EnBombal, collider), PROP_CYLINDER, false },
    { ACTOR_OBJ_BOMBIWA, offsetof(ObjBombiwa, collider), PROP_CYLINDER, false },
    { ACTOR_OBJ_HUGEBOMBIWA, offsetof(ObjHugebombiwa, collider), PROP_CYLINDER, false },
    { ACTOR_BG_ICICLE, offsetof(BgIcicle, collider), PROP_CYLINDER, false },
    { ACTOR_OBJ_SNOWBALL, offsetof(ObjSnowball, collider), PROP_JNTSPH, false, true },
    { ACTOR_OBJ_COMB, offsetof(ObjComb, collider), PROP_JNTSPH, false, true },
    { ACTOR_BG_KIN2_PICTURE, offsetof(BgKin2Picture, colliderTris), PROP_TRIS, false, true },
};

const PropLayout* PropTable_Find(s16 actorId) {
    for (u32 i = 0; i < ARRAY_COUNT(sProps); i++) {
        if (sProps[i].actorId == actorId) {
            return &sProps[i];
        }
    }

    return NULL;
}
