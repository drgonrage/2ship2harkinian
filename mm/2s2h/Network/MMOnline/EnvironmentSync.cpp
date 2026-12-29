#include "MMOnline.h"
#include "EnvironmentSync.h"
#include "WorldSync.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <set>
#include <utility>
#include <libultraship/bridge/consolevariablebridge.h>
#include "2s2h/GameInteractor/GameInteractor.h"
#include "2s2h/ObjectExtension/ActorListIndex.h"

extern "C" {
#include "overlays/actors/ovl_En_Talk_Gibud/z_en_talk_gibud.h"
void EnTalkGibud_SetupDisappear(EnTalkGibud* gibdo);
#include "overlays/actors/ovl_Bg_Astr_Bombwall/z_bg_astr_bombwall.h"
#include "overlays/actors/ovl_Bg_Dblue_Balance/z_bg_dblue_balance.h"
#include "overlays/actors/ovl_Bg_Dblue_Elevator/z_bg_dblue_elevator.h"
#include "overlays/actors/ovl_Bg_Dblue_Movebg/z_bg_dblue_movebg.h"
#include "overlays/actors/ovl_Bg_Dblue_Waterfall/z_bg_dblue_waterfall.h"
#include "overlays/actors/ovl_Bg_Dkjail_Ivy/z_bg_dkjail_ivy.h"
#include "overlays/actors/ovl_Bg_Haka_Bombwall/z_bg_haka_bombwall.h"
#include "overlays/actors/ovl_Bg_Hakugin_Bombwall/z_bg_hakugin_bombwall.h"
#include "overlays/actors/ovl_Bg_Hakugin_Post/z_bg_hakugin_post.h"
#include "overlays/actors/ovl_Bg_Icicle/z_bg_icicle.h"
#include "overlays/actors/ovl_Bg_Ikana_Bombwall/z_bg_ikana_bombwall.h"
#include "overlays/actors/ovl_Bg_Ikana_Dharma/z_bg_ikana_dharma.h"
#include "overlays/actors/ovl_Bg_Ikana_Mirror/z_bg_ikana_mirror.h"
#include "overlays/actors/ovl_Bg_Ikninside/z_bg_ikninside.h"
#include "overlays/actors/ovl_Bg_Kin2_Bombwall/z_bg_kin2_bombwall.h"
#include "overlays/actors/ovl_Bg_Kin2_Fence/z_bg_kin2_fence.h"
#include "overlays/actors/ovl_Bg_Kin2_Picture/z_bg_kin2_picture.h"
#include "overlays/actors/ovl_Bg_Last_Bwall/z_bg_last_bwall.h"
#include "overlays/actors/ovl_Bg_Lotus/z_bg_lotus.h"
#include "overlays/actors/ovl_Bg_Numa_Hana/z_bg_numa_hana.h"
#include "overlays/actors/ovl_Bg_Spdweb/z_bg_spdweb.h"
#include "overlays/actors/ovl_En_Arrow/z_en_arrow.h"
#include "overlays/actors/ovl_En_Elfbub/z_en_elfbub.h"
#include "overlays/actors/ovl_En_Elforg/z_en_elforg.h"
#include "overlays/actors/ovl_En_Ge2/z_en_ge2.h"
#include "overlays/actors/ovl_En_Goroiwa/z_en_goroiwa.h"
#include "overlays/actors/ovl_En_Hidden_Nuts/z_en_hidden_nuts.h"
#include "overlays/actors/ovl_En_Kanban/z_en_kanban.h"
#include "overlays/actors/ovl_En_Raf/z_en_raf.h"
#include "overlays/actors/ovl_En_Si/z_en_si.h"
#include "overlays/actors/ovl_En_St/z_en_st.h"
#include "overlays/actors/ovl_En_Sw/z_en_sw.h"
#include "overlays/actors/ovl_En_Tubo_Trap/z_en_tubo_trap.h"
#include "overlays/actors/ovl_Obj_Bean/z_obj_bean.h"
#include "overlays/actors/ovl_Obj_Bigicicle/z_obj_bigicicle.h"
#include "overlays/actors/ovl_Obj_Boat/z_obj_boat.h"
#include "overlays/actors/ovl_Obj_Chan/z_obj_chan.h"
#include "overlays/actors/ovl_Obj_Comb/z_obj_comb.h"
#include "overlays/actors/ovl_Obj_Driftice/z_obj_driftice.h"
#include "overlays/actors/ovl_Obj_Grass/z_obj_grass.h"
#include "overlays/actors/ovl_Obj_Hakaisi/z_obj_hakaisi.h"
#include "overlays/actors/ovl_Obj_Kibako2/z_obj_kibako2.h"
#include "overlays/actors/ovl_Obj_Lightblock/z_obj_lightblock.h"
#include "overlays/actors/ovl_Obj_Mine/z_obj_mine.h"
#include "overlays/actors/ovl_Obj_Snowball/z_obj_snowball.h"
#include "overlays/actors/ovl_Obj_Spidertent/z_obj_spidertent.h"
#include "overlays/actors/ovl_Obj_Taru/z_obj_taru.h"

#include "overlays/actors/ovl_Obj_Hugebombiwa/z_obj_hugebombiwa.h"
#include "overlays/actors/ovl_En_Po_Fusen/z_en_po_fusen.h"
#include "overlays/actors/ovl_En_Invadepoh/z_en_invadepoh.h"
#include "overlays/actors/ovl_En_Nwc/z_en_nwc.h"
#include "overlays/actors/ovl_En_Ma4/z_en_ma4.h"
void EnMa4_SetupBeginHorsebackGame(EnMa4*);
void EnMa4_HorsebackGameWait(EnMa4*, PlayState*);
void func_80A54C04(ObjHugebombiwa*, PlayState*);
void func_80A53BE0(PlayState*, Vec3f*);
void func_80A541F4(ObjHugebombiwa*, PlayState*);
void EnPoFusen_IncrementRomaniPop(EnPoFusen*);
void EnPoFusen_Pop(EnPoFusen*, PlayState*);
void EnInvadepoh_Alien_FloatForward(EnInvadepoh*, PlayState*);
void EnInvadepoh_Alien_WarpIn(EnInvadepoh*, PlayState*);
void EnInvadepoh_Alien_SetupDamaged(EnInvadepoh*);
void EnInvadepoh_Alien_Damaged(EnInvadepoh*, PlayState*);
void EnInvadepoh_Alien_Dead(EnInvadepoh*, PlayState*);
void EnInvadepoh_Alien_WaitToRespawn(EnInvadepoh*, PlayState*);
void EnInvadepoh_Alien_SetupWaitToRespawn(EnInvadepoh*);
void EnInvadepoh_Alien_SetRespawnTime(s32);
s32 EnInvadepoh_Alien_AddKill(void);
s32 EnInvadepoh_IsInvasionActive(void);
void EnNwc_LoadNiwSkeleton(EnNwc*, PlayState*);
void EnNwc_ApplyFlock(EnNwc*, PlayState*, int, int, int, int);

void BgNumaHana_Open(BgNumaHana*, PlayState*);
void BgNumaHana_ClosedIdle(BgNumaHana*, PlayState*);
void BgNumaHana_OpenedIdle(BgNumaHana*, PlayState*);
void BgNumaHana_UpdatePetalPosRots(BgNumaHana*);
void func_80B84928(BgDblueWaterfall*, PlayState*); // waiting for an arrow
void func_80B84B9C(BgDblueWaterfall*, PlayState*); // freeze
void func_80B84EF0(BgDblueWaterfall*, PlayState*); // thaw
void BgDblueMovebg_StartRemoteTurn(BgDblueMovebg*, s32 direction);
s32 BgDblueMovebg_GetPushDirection(BgDblueMovebg*);
s32 BgDblueMovebg_IsValveBehind(BgDblueMovebg*, PlayState*);
s32 BgDblueElevator_GetMode(BgDblueElevator*);
void BgDblueElevator_SetMode(BgDblueElevator*, s32 mode, s32 direction, f32 posStep, s32 timer);
void BgDblueElevator_SetOffset(BgDblueElevator*, f32 posOffset);
void func_80B823B0(BgDblueBalance*);             // puts the platforms at the ends of the seesaw
void func_80B8335C(BgDblueBalance*, PlayState*); // water wheel that stands still
void func_80B833C4(BgDblueBalance*, PlayState*); // water wheel that turns
extern BgHakuginPostUnkStruct D_80A9E028;
void func_80A9D260(BgHakuginPost*, PlayState*); // waiting for the pillar camera
void func_80A9CD00(BgHakuginPost*);             // start rising
void func_80A9D0A0(BgHakuginPost*);             // start falling
void func_80A9CE1C(BgHakuginPost*, PlayState*); // stands raised
f32 BgHakuginPost_RestoreSections(BgHakuginPost*, PlayState*);
void EnTuboTrap_Idle(EnTuboTrap*, PlayState*);
void EnTuboTrap_Levitate(EnTuboTrap*, PlayState*);
void EnTuboTrap_FlyAtPlayer(EnTuboTrap*, PlayState*);
void EnTuboTrap_DropCollectible(EnTuboTrap*, PlayState*);
void EnTuboTrap_SpawnEffectsOnLand(EnTuboTrap*, PlayState*);
extern PlayState* gPlayState;
Actor* Actor_SpawnEntry(ActorContext*, ActorEntry*, PlayState*);
void func_8088ACE0(EnArrow*, PlayState*);
void EnGe2_Walk(EnGe2*, PlayState*);
void EnGe2_LookAround(EnGe2*, PlayState*);
void EnGe2_KnockedOut(EnGe2*, PlayState*);
void EnGe2_Stunned(EnGe2*, PlayState*);
void EnGe2_ApplyHit(EnGe2*, s32);
void ObjKibako2_Kill(ObjKibako2*, PlayState*);
void func_80B9B9C8(ObjTaru*, PlayState*); // splinter the panel
void func_80B9C174(ObjTaru*, PlayState*); // barrel contents
void func_80B9C1A0(ObjTaru*, PlayState*); // panel cutscene
void ObjMine_AirWater_SpawnBomb(ObjMine*, PlayState*);
void ObjMine_SetupExplode(ObjMine*);
void ObjMine_Explode(ObjMine*, PlayState*);
void ObjMine_UpdateCollider(ObjMine*);
void func_809383B4(ObjBean*);             // planted
void func_80937FC8(ObjBean*, PlayState*); // soil waiting for water
void func_80937C30(ObjBean*);             // sprout
void func_80938670(ObjBean*);             // shrink soil
void func_80938728(ObjBean*, PlayState*); // hidden platform
void func_80937130(ObjBean*);             // reset growth
void func_80938AA4(ObjBean*);             // start growth
void func_80938AD8(ObjBean*, PlayState*); // growing
void func_80938804(ObjBean*);             // set idle
void func_80938834(ObjBean*, PlayState*); // idle
void func_80938874(ObjBean*);             // start ride
void func_809388A8(ObjBean*, PlayState*); // riding
void func_8093892C(ObjBean*);             // end ride
void func_80938958(ObjBean*, PlayState*); // waiting for rider to leave
// For each obstacle that a switch removes: what it does while it is whole, and its effects.
void BgAstrBombwall_Standing(BgAstrBombwall*, PlayState*);
void BgAstrBombwall_SpawnFragments(BgAstrBombwall*, PlayState*);
void BgDkjailIvy_WaitForCut(BgDkjailIvy*, PlayState*);
void BgDkjailIvy_IvyCutEffects(BgDkjailIvy*, PlayState*);
void func_80BD6274(BgHakaBombwall*, PlayState*);
void func_80BD5E6C(BgHakaBombwall*, PlayState*);
void func_80ABCCE4(BgHakuginBombwall*, PlayState*);
void func_80ABBFC0(BgHakuginBombwall*, PlayState*); // wall
void func_80ABC2E0(BgHakuginBombwall*, PlayState*); // floor
void BgKin2Bombwall_Wait(BgKin2Bombwall*, PlayState*);
void BgKin2Bombwall_SpawnEffects(BgKin2Bombwall*, PlayState*);
void func_80BD4F2C(BgIkanaBombwall*, PlayState*);
void func_80BD4F9C(BgIkanaBombwall*, PlayState*);
void func_80BD4720(BgIkanaBombwall*, PlayState*); // wall
void func_80BD4A14(BgIkanaBombwall*, PlayState*); // floor
void func_80C072D0(BgIkninside*, PlayState*);
void BgKin2Fence_HandleMaskCode(BgKin2Fence*, PlayState*);
void BgKin2Fence_SetupWaitBeforeOpen(BgKin2Fence*);
void func_80C187F8(BgLastBwall*, PlayState*);
void func_80C184EC(BgLastBwall*, PlayState*);
void func_809CE4C8(BgSpdweb*, PlayState*); // web on the floor
void func_809CE234(BgSpdweb*, PlayState*); // burns
void func_809CEBC0(BgSpdweb*, PlayState*); // web on a wall
void func_809CE830(BgSpdweb*, PlayState*); // burns
void func_80BDB2B8(EnHiddenNuts*, PlayState*);
void EnRaf_Idle(EnRaf*, PlayState*);
void EnRaf_Explode(EnRaf*, PlayState*);
void EnRaf_SetupDissolve(EnRaf*);
void func_80AE8FD4(ObjBigicicle*, PlayState*);
void func_80AE939C(ObjBigicicle*, PlayState*);
void func_80B14460(ObjHakaisi*, PlayState*);
void func_80B14B6C(ObjHakaisi*, PlayState*, Vec3f, s16);
void ObjLightblock_Wait(ObjLightblock*, PlayState*);
void ObjLightblock_SpawnEffect(ObjLightblock*, PlayState*);
void ObjLightblock_SetupFadeAway(ObjLightblock*);
void func_80B30808(ObjSpidertent*, PlayState*);
void func_80B30410(ObjSpidertent*, Vec3f*);
void func_80B30AD4(ObjSpidertent*);
void BgIkanaDharma_WaitForHit(BgIkanaDharma*, PlayState*);
void BgKin2Picture_Wait(BgKin2Picture*, PlayState*);
void func_80AD6B68(BgLotus*, PlayState*); // underwater
void BgLotus_Draw(Actor*, PlayState*);
void func_80AD68DC(BgLotus*, PlayState*); // lily pad on the water
void EnElfbub_Pop(EnElfbub*, PlayState*);
void BgIkanaDharma_StartCutscene(BgIkanaDharma*, PlayState*);
void BgIkanaMirror_Wait(BgIkanaMirror*, PlayState*);
void BgIcicle_Wait(BgIcicle*, PlayState*);
void BgIcicle_Shiver(BgIcicle*, PlayState*);
void func_80AD6A88(BgLotus*, PlayState*); // lily pad that sinks
void ObjGrass_DropCollectible(ObjGrassElement*, PlayState*);
void ObjGrass_SpawnFragments(Vec3f*, PlayState*);
void ObjChan_PotAction(ObjChan*, PlayState*);
void func_80A671CC(ObjDriftice*); // floats
void func_80A671E0(ObjDriftice*, PlayState*);
void func_80A6743C(ObjDriftice*); // back to the start of its path
void func_80A67450(ObjDriftice*, PlayState*);
void func_80A674A8(ObjDriftice*); // turns around
void func_80A674C4(ObjDriftice*, PlayState*);
void func_80941A10(EnGoroiwa*, PlayState*); // boulder that rolls
void func_809419D0(EnGoroiwa*);             // set rolling
void func_80941E28(EnGoroiwa*, PlayState*); // thrown back
void func_80941EB4(EnGoroiwa*);             // set waiting
void func_80941F10(EnGoroiwa*, PlayState*); // waits
void func_8094220C(EnGoroiwa*, PlayState*); // two halves
void func_80942604(EnGoroiwa*, PlayState*); // gone
void func_809425CC(EnGoroiwa*);             // set gone
void func_8093E8A0(EnGoroiwa*);             // first size
void func_8093E91C(EnGoroiwa*);             // radius
void func_8093EDD8(EnGoroiwa*, PlayState*); // start of the path
void func_8093EE64(EnGoroiwa*, s32);        // to a point of the path
void func_8093EEBC(EnGoroiwa*);
void func_80940090(EnGoroiwa*, PlayState*); // splinters
void func_80941274(EnGoroiwa*, PlayState*); // sound of that
}

namespace EnvironmentSync {
namespace {
using Json = nlohmann::json;
// How long the light of another player stays on a mirror. It is sent three times in that time.
constexpr int64_t LIGHT_MS = 300;
constexpr const char* DebugTest = "gMMOnline.DebugEnvironmentTest";

bool Here(unsigned id) {
    auto& online = *MMOnline::Instance;
    auto it = online.clients.find(id);
    return id && id != online.ownClientId && it != online.clients.end() && it->second.online &&
           it->second.isSaveLoaded && it->second.sceneNum == gPlayState->sceneId &&
           it->second.roomNum == gPlayState->roomCtx.curRoom.num;
}

bool RemoteNear(Actor* a, float radius) {
    auto* online = MMOnline::Instance;
    if (!online || !online->isConnected || !gPlayState)
        return false;
    for (auto& [id, client] : online->clients) {
        if (Here(id) && Math_Vec3f_DistXZ(&a->world.pos, &client.posRot.pos) <= radius)
            return true;
    }
    return false;
}

int GuardState(const EnGe2* guard) {
    return guard->actionFunc == EnGe2_KnockedOut ? 1 : guard->actionFunc == EnGe2_Stunned ? 2 : 0;
}

// A wall, web or gate that a switch removes for good. The server shares the switch, but the
// game looks at it only when the actor spawns, so one that another player broke stayed solid
// until the scene loaded again. Only the player who broke it sees its cutscene.
struct Obstacle {
    s16 id;
    // The switch while the obstacle is whole, otherwise -1. One that was hit here is already
    // on its way and must keep its own cutscene, or that would never end.
    int (*whole)(Actor*);
    // True when the actor goes on by itself. Otherwise it is removed.
    bool (*breakUp)(Actor*, PlayState*);
};

bool Crumble(Actor* a, PlayState* play, u16 sfx) {
    SoundSource_PlaySfxAtFixedWorldPos(play, &a->world.pos, 60, sfx);
    return false;
}

#define WHOLE(Type, idle, flag) [](Actor* a) -> int { return ((Type*)a)->actionFunc == idle ? (int)(flag) : -1; }

const Obstacle OBSTACLES[] = {
    { ACTOR_OBJ_HUGEBOMBIWA, WHOLE(ObjHugebombiwa, func_80A54C04, ENHUGEBOMBIWA_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          if (ENHUGEBOMBIWA_GET_100(a)) {
              func_80A541F4((ObjHugebombiwa*)a, play);
              return Crumble(a, play, NA_SE_EV_SNOWBALL_BROKEN);
          }
          func_80A53BE0(play, &a->world.pos);
          return Crumble(a, play, NA_SE_EV_WALL_BROKEN);
      } },
    { ACTOR_BG_ASTR_BOMBWALL, WHOLE(BgAstrBombwall, BgAstrBombwall_Standing, BGASTRBOMBWALL_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          BgAstrBombwall_SpawnFragments((BgAstrBombwall*)a, play);
          return Crumble(a, play, NA_SE_EV_WALL_BROKEN);
      } },
    { ACTOR_BG_HAKA_BOMBWALL, WHOLE(BgHakaBombwall, func_80BD6274, BGHAKABOMBWALL_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          func_80BD5E6C((BgHakaBombwall*)a, play);
          return Crumble(a, play, NA_SE_EV_WALL_BROKEN);
      } },
    { ACTOR_BG_HAKUGIN_BOMBWALL, WHOLE(BgHakuginBombwall, func_80ABCCE4, BGHAKUGIN_BOMBWALL_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          (BGHAKUGIN_BOMBWALL_100(a) ? func_80ABC2E0 : func_80ABBFC0)((BgHakuginBombwall*)a, play);
          return Crumble(a, play, NA_SE_EV_WALL_BROKEN);
      } },
    { ACTOR_BG_IKANA_BOMBWALL,
      [](Actor* a) -> int {
          auto action = ((BgIkanaBombwall*)a)->actionFunc;
          return action == func_80BD4F2C || action == func_80BD4F9C ? BGIKANABOMBWALL_GET_SWITCH_FLAG(a) : -1;
      },
      [](Actor* a, PlayState* play) {
          (BGIKANABOMBWALL_GET_100(a) ? func_80BD4A14 : func_80BD4720)((BgIkanaBombwall*)a, play);
          return Crumble(a, play, NA_SE_EV_WALL_BROKEN);
      } },
    { ACTOR_BG_KIN2_BOMBWALL, WHOLE(BgKin2Bombwall, BgKin2Bombwall_Wait, BG_KIN2_BOMBWALL_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          BgKin2Bombwall_SpawnEffects((BgKin2Bombwall*)a, play);
          return Crumble(a, play, NA_SE_EV_WALL_BROKEN);
      } },
    { ACTOR_BG_LAST_BWALL, WHOLE(BgLastBwall, func_80C187F8, BGLASTBWALL_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          func_80C184EC((BgLastBwall*)a, play);
          return Crumble(a, play, NA_SE_EV_WALL_BROKEN);
      } },
    { ACTOR_BG_IKNINSIDE, WHOLE(BgIkninside, func_80C072D0, DMIKNINSIDE_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          func_800BBFB0(play, &a->world.pos, 60.0f, 8, 60, 100, 1);
          return Crumble(a, play, NA_SE_EV_WALL_BROKEN);
      } },
    { ACTOR_BG_DKJAIL_IVY, WHOLE(BgDkjailIvy, BgDkjailIvy_WaitForCut, BG_DKJAIL_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          BgDkjailIvy_IvyCutEffects((BgDkjailIvy*)a, play);
          return Crumble(a, play, NA_SE_EV_GRASS_WALL_BROKEN);
      } },
    { ACTOR_OBJ_HAKAISI,
      [](Actor* a) -> int {
          // The other kinds are its pieces, or have no switch.
          auto* grave = (ObjHakaisi*)a;
          return OBJHAKAISI_GET_FF(a) <= 2 && grave->actionFunc == func_80B14460 ? grave->switchFlag : -1;
      },
      [](Actor* a, PlayState* play) {
          func_80B14B6C((ObjHakaisi*)a, play, a->world.pos, 70);
          return Crumble(a, play, NA_SE_EV_WALL_BROKEN);
      } },
    { ACTOR_EN_HIDDEN_NUTS, WHOLE(EnHiddenNuts, func_80BDB2B8, ((EnHiddenNuts*)a)->switchFlag),
      [](Actor* a, PlayState* play) {
          func_800BBFB0(play, &a->world.pos, 30.0f, 4, 60, 40, 1);
          return Crumble(a, play, NA_SE_EN_NUTS_UP);
      } },
    { ACTOR_BG_SPDWEB,
      [](Actor* a) -> int {
          auto* web = (BgSpdweb*)a;
          return web->actionFunc == func_809CE4C8 || web->actionFunc == func_809CEBC0 ? web->switchFlag : -1;
      },
      [](Actor* a, PlayState* play) {
          auto* web = (BgSpdweb*)a;
          if (web->unk_161) { // it was about to throw this player up
              GET_PLAYER(play)->stateFlags1 &= ~PLAYER_STATE1_20;
          }
          web->unk_162 = 30;
          web->actionFunc = web->actionFunc == func_809CE4C8 ? func_809CE234 : func_809CE830;
          return true;
      } },
    { ACTOR_OBJ_SPIDERTENT, WHOLE(ObjSpidertent, func_80B30808, OBJSPIDERTENT_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState*) {
          a->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
          func_80B30410((ObjSpidertent*)a, &a->world.pos);
          func_80B30AD4((ObjSpidertent*)a);
          return true;
      } },
    { ACTOR_OBJ_LIGHTBLOCK, WHOLE(ObjLightblock, ObjLightblock_Wait, LIGHTBLOCK_GET_DESTROYED_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          ObjLightblock_SpawnEffect((ObjLightblock*)a, play);
          ObjLightblock_SetupFadeAway((ObjLightblock*)a);
          return true;
      } },
    { ACTOR_BG_KIN2_FENCE, WHOLE(BgKin2Fence, BgKin2Fence_HandleMaskCode, BG_KIN2_FENCE_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState*) {
          BgKin2Fence_SetupWaitBeforeOpen((BgKin2Fence*)a);
          return true;
      } },
    { ACTOR_OBJ_BIGICICLE, WHOLE(ObjBigicicle, func_80AE8FD4, OBJBIGICLE_GET_SWITCH_FLAG(a)),
      [](Actor* a, PlayState* play) {
          func_80AE939C((ObjBigicicle*)a, play);
          return true;
      } },
    { ACTOR_EN_RAF,
      [](Actor* a) -> int {
          // One that grows back keeps its switch, so that says nothing about it.
          auto* lily = (EnRaf*)a;
          return lily->actionFunc == EnRaf_Idle && lily->reviveTimer < 0 ? lily->switchFlag : -1;
      },
      [](Actor* a, PlayState*) {
          ((EnRaf*)a)->petalScaleType = 0; // dead
          EnRaf_SetupDissolve((EnRaf*)a);
          return true;
      } },
};
#undef WHOLE

const Obstacle* FindObstacle(s16 id) {
    auto it = std::find_if(std::begin(OBSTACLES), std::end(OBSTACLES), [id](const auto& o) { return o.id == id; });
    return it == std::end(OBSTACLES) ? nullptr : it;
}

// Only opt in variants whose state transitions can be replayed safely. Categories
// alone don't distinguish a sign from its pieces or a boat sentry from a patrol.
enum class Kind {
    None,
    Guard,
    Sign,
    Piece,
    Mine,
    Wood,
    Soil,
    Platform,
    Obstacle,
    Pillar,
    Bubble,
    Icicle,
    Lily,
    Mirror,
    Field,
    Boulder,
    Ice,
    Spider,
    Chandelier,
    Trap,
    Boat,
    Waterfall,
    Flower,
    SnowPost,
    Balloon,
    Alien,
    RanchInvasion,
    Chick,
    Valve,
    Wheel,
    Paddle,
    Seesaw,
    Elevator,
};
Kind Classify(Actor* a) {
    switch (a->id) {
        case ACTOR_EN_PO_FUSEN:
            return POE_BALLOON_IS_FUSE_TYPE(a) ? Kind::None : Kind::Balloon;
        case ACTOR_EN_INVADEPOH:
            switch (EN_INVADEPOH_GET_TYPE(a)) {
                case EN_INVADEPOH_TYPE_ALIEN:
                    return Kind::Alien;
                case EN_INVADEPOH_TYPE_INVASION_HANDLER:
                    return Kind::RanchInvasion;
                default:
                    return Kind::None;
            }
        case ACTOR_EN_NWC:
            return Kind::Chick;
        case ACTOR_BG_DBLUE_WATERFALL:
            return Kind::Waterfall;
        case ACTOR_BG_DBLUE_MOVEBG:
            switch (BGDBLUEMOVEBG_GET_F(a)) {
                case 1:
                case 7:
                    return Kind::Valve;
                case 6: // the shaft with the platforms
                case 8:
                case 9:
                    return Kind::Wheel;
            }
            return Kind::None;
        case ACTOR_BG_DBLUE_BALANCE:
            // The others are the platforms of the seesaw. They belong to it.
            return BGDBLUEBALANCE_GET_300(a) == 3   ? Kind::Paddle
                   : BGDBLUEBALANCE_GET_300(a) == 0 ? Kind::Seesaw
                                                    : Kind::None;
        case ACTOR_BG_DBLUE_ELEVATOR:
            return Kind::Elevator;
        case ACTOR_BG_NUMA_HANA:
            return BG_NUMA_HANA_GET_TYPE(a) == BG_NUMA_HANA_TYPE_NORMAL ? Kind::Flower : Kind::None;
        case ACTOR_BG_HAKUGIN_POST:
            return BGHAKUGINPOST_GET_7(a) == 7 ? Kind::SnowPost : Kind::None;
        case ACTOR_EN_TUBO_TRAP:
            return Kind::Trap;
        case ACTOR_OBJ_BOAT:
            return a->params >= 0 && ((ObjBoat*)a)->pathPoints ? Kind::Boat : Kind::None;
        case ACTOR_BG_IKANA_DHARMA:
            return Kind::Pillar;
        case ACTOR_EN_ELFBUB:
            return Kind::Bubble;
        case ACTOR_BG_ICICLE:
            return Kind::Icicle;
        case ACTOR_BG_LOTUS:
            return Kind::Lily;
        case ACTOR_BG_IKANA_MIRROR:
            return Kind::Mirror;
        case ACTOR_OBJ_GRASS:
            return Kind::Field;
        case ACTOR_EN_GOROIWA:
            return Kind::Boulder;
        case ACTOR_OBJ_DRIFTICE:
            // Most of the ice does not move at all.
            return ((ObjDriftice*)a)->pathPoints != nullptr ? Kind::Ice : Kind::None;
        case ACTOR_OBJ_CHAN:
            // Its pots are actors too, but they go through the chandelier.
            return OBJCHAN_SUBTYPE(a) == OBJCHAN_SUBTYPE_CHANDELIER ? Kind::Chandelier : Kind::None;
        case ACTOR_EN_SW:
            return ENSW_GET_3(a) != 0 ? Kind::Spider : Kind::None;
    }
    switch (a->category) {
        case ACTORCAT_NPC:
            if (a->id == ACTOR_EN_GE2 && GERUDO_PURPLE_GET_TYPE(a) == GERUDO_PURPLE_TYPE_FORTRESS)
                return Kind::Guard;
            break;
        case ACTORCAT_PROP:
            if (a->id == ACTOR_EN_KANBAN)
                return a->params == ENKANBAN_PIECE ? Kind::Piece : Kind::Sign;
            // The third type, on a path, is in no scene.
            if (a->id == ACTOR_OBJ_MINE && OBJMINE_GET_TYPE(a) != OBJMINE_TYPE_PATH)
                return Kind::Mine;
            break;
        case ACTORCAT_BG:
            if (a->id == ACTOR_OBJ_TARU || a->id == ACTOR_OBJ_KIBAKO2)
                return Kind::Wood;
            if (a->id == ACTOR_OBJ_BEAN && OBJBEAN_GET_C000(a) == ENOBJBEAN_GET_C000_0)
                return Kind::Platform;
            break;
        case ACTORCAT_ITEMACTION:
            if (a->id == ACTOR_OBJ_BEAN && OBJBEAN_GET_C000(a) == ENOBJBEAN_GET_C000_1)
                return Kind::Soil;
            break;
    }
    return FindObstacle(a->id) ? Kind::Obstacle : Kind::None;
}

constexpr int ALL_POTS = 0x1F;

using Key = std::array<int, 6>;
struct Entry {
    Kind kind;
    Key key;
    bool broken = false;
    int before = 0;
    int alienDeathSpawn = -1;
    int ranchResult = 0;
    // Allow already in-flight patrol, ride and sign snapshots to drain.
    int grace = 0;
    bool ridePending = false;
    int64_t received = 0;
    int64_t awakeUntil = 0;
    unsigned owner = 0;
    unsigned target = 0;
    RemoteMotion motion;
    Vec3f latest{};
    int travelMs = 0;
    std::vector<int> cuts;
    std::deque<int> pending;
    bool replay = false;
    bool repairing = false;
    // The cut blades of a field of grass, and the next one of them for the snapshot.
    std::set<int> mown;
    int nextMown = 0;
    // One bit for each pot that still hangs on the chandelier.
    int pots = ALL_POTS;
    // It ran since the last snapshot. A conversation or an item can hold it on one machine.
    bool ran = false;
    // How far a wheel or a seesaw is behind the one of the room master.
    int turnLeft = 0;
    // Frames that the switch of a valve says something else than the valve.
    int behind = 0;
    // What each player puts on the two platforms of a seesaw: nothing, a player or a Goron.
    struct Weight {
        std::array<int, 2> on{};
        int64_t time = 0;
    };
    std::map<unsigned, Weight> weights;
    Weight ownWeight;
};
std::map<Actor*, Entry> entries;
std::set<Key> removed;
int room = -1;
int tick = 0;

bool Active(Actor* actor) {
    return actor->update && !actor->init && (actor->room < 0 || actor->room == gPlayState->roomCtx.curRoom.num);
}

void CheckRoom() {
    if (room != gPlayState->roomCtx.curRoom.num) {
        room = gPlayState->roomCtx.curRoom.num;
        removed.clear();
        tick = 0;
    }
}

void Track(Actor* a) {
    Kind kind = Classify(a);
    if (kind == Kind::None || !a->update)
        return;
    const auto& p = a->home.pos;
    Key key{ a->id, a->params, GetActorListIndex(a), (int)p.x, (int)p.y, (int)p.z };
    // Practice and the daytime ranch use the same room. Never carry pops between layers.
    if (kind == Kind::Balloon)
        key[4] = Cutscene_GetSceneLayer(gPlayState);
    if (kind == Kind::Alien)
        key = { a->id, a->params, EN_INVADEPOH_GET_INDEX(a), 0, 0, 0 };
    // Two rooms have the same wheel in their lists, and the first of them spawns it.
    if (kind == Kind::Wheel)
        key[2] = 0;
    entries.insert_or_assign(a, Entry{ kind, key });
}

// A row is [actor key, operation, ...]. No incoming actor IDs, addresses,
// function indices or collision data are used to create or cast actors.
void Send(const Json& row) {
    auto& online = *MMOnline::Instance;
    if (!online.ownClientId || !online.IsSaveLoaded())
        return;
    MMO_DEBUG_LOG("[MMOnline] Environment send {}", row.dump());
    online.SendJsonToRemote({ { "type", MMOnline::ENEMY_HIT },
                              { "sceneNum", gPlayState->sceneId },
                              { "roomNum", gPlayState->roomCtx.curRoom.num },
                              { "environment", row } });
}

bool Integer(const Json& value, int lo, int hi) {
    if (!value.is_number_integer())
        return false;
    double n = value.get<double>();
    return n >= lo && n <= hi;
}

Json Position(Vec3f p) {
    return Json::array({ p.x, p.y, p.z });
}
bool ReadPosition(const Json& data, Vec3f& p) {
    if (!data.is_array() || data.size() != 3)
        return false;
    for (const auto& v : data)
        if (!v.is_number() || !(std::abs(v.get<double>()) <= 32767))
            return false;
    p = { data[0].get<float>(), data[1].get<float>(), data[2].get<float>() };
    return true;
}

Json GuardRow(Actor* a, const Entry& e) {
    auto* g = (EnGe2*)a;
    int state = GuardState(g);
    int timer = state == 1 ? g->timer : a->colorFilterTimer;
    return Json::array({ e.key, "down", state, timer, Position(a->world.pos), a->shape.rot.y });
}

void ReceiveGuard(Actor* a, Entry& e, const Json& row, bool snapshot) {
    auto* g = (EnGe2*)a;
    Vec3f p;
    if (Cutscene_IsCueInChannel(gPlayState, CS_CMD_ACTOR_CUE_476) ||
        GET_PLAYER(gPlayState)->csAction == PLAYER_CSACTION_26)
        return;
    if (row.size() != 6 || row[1] != "down" || !Integer(row[2], 1, 2) || !Integer(row[3], 1, 200) ||
        !ReadPosition(row[4], p) || !Integer(row[5], -32768, 32767))
        return;
    int state = row[2];
    int remaining = row[3];
    // Only a native patrol can be interrupted. Never cancel an arrest or cutscene.
    if (!GuardState(g)) {
        if (e.grace || a->home.rot.x || (g->actionFunc != EnGe2_Walk && g->actionFunc != EnGe2_LookAround))
            return;
        EnGe2_ApplyHit(g, state == 2);
    } else if (!snapshot || GuardState(g) != state)
        return;
    // Anchor at the confirmed impact on this patrol, allowing for movement delay.
    if (Math3D_Vec3fDistSq(&a->world.pos, &p) <= SQ(100.0f)) {
        a->world.pos = p;
        a->world.rot.y = a->shape.rot.y = row[5].get<s16>();
        Collider_UpdateCylinder(a, &g->collider);
    }
    g->collider.base.acFlags &= ~AC_HIT;
    if (state == 1)
        g->timer = remaining;
    else
        a->colorFilterTimer = remaining;
}

bool Panel(Actor* a) {
    return a->id == ACTOR_OBJ_TARU && OBJ_TARU_GET_80(a);
}
bool Breaking(Actor* a) {
    if (a->id == ACTOR_OBJ_KIBAKO2)
        return ((ObjKibako2*)a)->actionFunc == ObjKibako2_Kill;
    auto fn = ((ObjTaru*)a)->actionFunc;
    return fn == func_80B9C174 || fn == func_80B9C1A0;
}

void MarkBroken(Entry& e) {
    e.broken = true;
    removed.insert(e.key);
    MMO_DEBUG_LOG("[MMOnline] Environment broken {}", Json(e.key).dump());
}

int BoulderRolls(const EnGoroiwa* b) {
    return b->actionFunc == func_80941A10;
}
bool BoulderGone(const EnGoroiwa* b) {
    return b->actionFunc == func_8094220C || b->actionFunc == func_80942604;
}
void Splinter(EnGoroiwa* b) {
    b->actor.flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
    func_80940090(b, gPlayState);
    func_80941274(b, gPlayState);
}

// It takes the hit like one of this player, so it dies and leaves its token by its own code.
void StrikeSpider(EnSw* spider) {
    if (spider->actor.colChkInfo.health == 0)
        return;
    spider->actor.colChkInfo.damage = spider->actor.colChkInfo.health;
    spider->actor.colChkInfo.damageEffect = 0;
    spider->drawDmgEffType = 0;
    spider->collider.base.acFlags |= AC_HIT;
}

// Only live breaks award nearby players their own contents. A snapshot
// removes collision and graphics without replaying drops or cutscenes.
void Break(Actor* a, Entry& e, bool live) {
    if (e.broken)
        return;
    MarkBroken(e);
    if (e.kind == Kind::Trap) {
        if (live) {
            EnTuboTrap_SpawnEffectsOnLand((EnTuboTrap*)a, gPlayState);
            if (a->xyzDistToPlayerSq <= SQ(600.0f))
                EnTuboTrap_DropCollectible((EnTuboTrap*)a, gPlayState);
        }
        Actor_Kill(a);
        return;
    }
    if (e.kind == Kind::Spider) {
        StrikeSpider((EnSw*)a);
        return;
    }
    if (e.kind == Kind::Bubble) {
        if (live) {
            ((EnElfbub*)a)->actionFunc = EnElfbub_Pop;
            ((EnElfbub*)a)->popTimer = 6;
            a->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
        } else
            Actor_Kill(a);
        return;
    }
    if (e.kind == Kind::Boulder) {
        if (live) {
            Splinter((EnGoroiwa*)a);
            func_809425CC((EnGoroiwa*)a);
        } else
            Actor_Kill(a);
        return;
    }
    if (e.kind == Kind::Mine) {
        if (live) {
            auto* mine = (ObjMine*)a;
            ObjMine_AirWater_SpawnBomb(mine, gPlayState);
            ObjMine_SetupExplode(mine);
        } else
            Actor_Kill(a);
        return;
    }
    if (live && !Panel(a) && a->xyzDistToPlayerSq <= SQ(600.0f)) {
        a->home.rot.z = 1;
        a->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
        return;
    }
    if (live && Panel(a))
        func_80B9B9C8((ObjTaru*)a, gPlayState);
    DynaPoly_DisableCollision(gPlayState, &gPlayState->colCtx.dyna, ((DynaPolyActor*)a)->bgId);
    Actor_Kill(a);
}

void Push(Entry& e, Vec3f p, unsigned sender) {
    if (e.owner != sender)
        e.motion = {};
    e.latest = p;
    e.received = RemoteMotion::Now();
    e.owner = sender;
    e.motion.Push(p, e.received);
}

bool Following(const Entry& e) {
    return e.received && RemoteMotion::Now() - e.received < 500 && Here(e.owner) &&
           !MMOnline::Instance->IsEnemyRoomMaster();
}

// The boulder or the ice must be on its own path. Its collision goes where it goes.
bool OnPath(const Vec3f& p, const Vec3s& from, const Vec3s& to) {
    Vec3f v{ (float)(to.x - from.x), 0, (float)(to.z - from.z) };
    float length2 = SQ(v.x) + SQ(v.z);
    float t = length2 == 0 ? 0 : std::clamp(((p.x - from.x) * v.x + (p.z - from.z) * v.z) / length2, 0.0f, 1.0f);
    return SQ(from.x + t * v.x - p.x) + SQ(from.z + t * v.z - p.z) <= SQ(200.0f);
}

bool Number(const Json& value, float lo, float hi) {
    return value.is_number() && value.get<float>() >= lo && value.get<float>() <= hi;
}

// MARK: - Great Bay Temple

// Every machine moves the parts by its own code, from the switches that the room shares. The
// room master only keeps them together. Without the switches of the others they stay apart.
bool IsTemplePart(Kind kind) {
    return kind == Kind::Valve || kind == Kind::Wheel || kind == Kind::Paddle || kind == Kind::Seesaw ||
           kind == Kind::Elevator;
}

s16& WheelAngle(Actor* a) {
    // The shaft stands, the wheels lie.
    return a->id == ACTOR_BG_DBLUE_MOVEBG && BGDBLUEMOVEBG_GET_F(a) == 6 ? a->shape.rot.y : a->shape.rot.x;
}

int PaddleMode(const BgDblueBalance* wheel) {
    return wheel->actionFunc == func_80B8335C ? 0 : wheel->isSwitchFlagSet ? 2 : 1;
}

bool OwnPlayerOn(const DynaPolyActor& dyna) {
    const Actor& player = GET_PLAYER(gPlayState)->actor;
    return (player.bgCheckFlags & BGCHECKFLAG_GROUND) && player.floorBgId == dyna.bgId;
}

void ReceiveAngle(Actor* a, Entry& e, int angle) {
    s16& own = WheelAngle(a);
    e.turnLeft = (s16)(angle - own);
    // Far apart, as for a player who just came in. Nobody may stand on it then.
    if (std::abs(e.turnLeft) > 0x1000 && !OwnPlayerOn(*(DynaPolyActor*)a)) {
        own = angle;
        e.turnLeft = 0;
    }
}

int EaseTurn(Entry& e, int limit) {
    int step = std::clamp(e.turnLeft / 8, -limit, limit);
    if (step == 0)
        step = e.turnLeft;
    e.turnLeft -= step;
    return step;
}

Json TempleRow(Actor* a, const Entry& e) {
    switch (e.kind) {
        case Kind::Wheel:
            return Json::array({ e.key, "wheel", WheelAngle(a), ((BgDblueMovebg*)a)->unk_1CC });
        case Kind::Paddle: {
            auto* wheel = (BgDblueBalance*)a;
            return Json::array({ e.key, "paddle", WheelAngle(a), wheel->unk_178, PaddleMode(wheel) });
        }
        case Kind::Seesaw:
            return Json::array({ e.key, "tilt", a->shape.rot.z });
        case Kind::Elevator: {
            auto* lift = (BgDblueElevator*)a;
            const int mode = BgDblueElevator_GetMode(lift);
            return Json::array({ e.key, "elevator", lift->posOffset, mode, lift->direction, lift->posStep,
                                 mode == 1 ? lift->pauseTimer : lift->activationTimer });
        }
        default:
            return nullptr;
    }
}

void ReceiveTemple(Actor* a, Entry& e, const Json& row, unsigned sender, bool snapshot) {
    if (!MMOnline_SharesWorld())
        return;
    const auto& op = row[1];
    if (e.kind == Kind::Valve && !snapshot && op == "turn" && row.size() == 3 && Integer(row[2], -1, 1) &&
        row[2] != 0) {
        BgDblueMovebg_StartRemoteTurn((BgDblueMovebg*)a, row[2]);
        e.behind = 0;
    } else if (e.kind == Kind::Wheel && snapshot && op == "wheel" && row.size() == 4 &&
               Integer(row[2], -32768, 32767) && Integer(row[3], -0x16C, 0x16C)) {
        ReceiveAngle(a, e, row[2]);
        ((BgDblueMovebg*)a)->unk_1CC = row[3].get<s16>();
    } else if (e.kind == Kind::Paddle && snapshot && op == "paddle" && row.size() == 5 &&
               Integer(row[2], -32768, 32767) && Integer(row[3], -0x14, 0x1F4) && Integer(row[4], 0, 2)) {
        // Each one brakes on its own, and stops at the same place.
        auto* wheel = (BgDblueBalance*)a;
        const int mode = PaddleMode(wheel);
        e.turnLeft = 0;
        if (mode != row[4] || mode == 2)
            return;
        ReceiveAngle(a, e, row[2]);
        if (mode == 1)
            wheel->unk_178 = row[3].get<s16>();
    } else if (e.kind == Kind::Seesaw && op == "tilt" && snapshot && row.size() == 3 &&
               Integer(row[2], -0x1C72, 0x1C72)) {
        e.turnLeft = e.grace ? 0 : row[2].get<int>() - a->shape.rot.z;
    } else if (e.kind == Kind::Seesaw && op == "weight" && !snapshot && row.size() == 4 && Integer(row[2], 0, 2) &&
               Integer(row[3], 0, 2)) {
        e.weights[sender] = { { row[2].get<int>(), row[3].get<int>() }, RemoteMotion::Now() };
    } else if (e.kind == Kind::Elevator && op == "elevator" && snapshot && row.size() == 7 &&
               Number(row[2], -400, 400) && Integer(row[3], 0, 2) && Integer(row[4], -1, 1) && row[4] != 0 &&
               Number(row[5], 0, 10) && Integer(row[6], 0, 60)) {
        BgDblueElevator_SetMode((BgDblueElevator*)a, row[3], row[4], row[5], row[6]);
        const Vec3f offset{ row[2].get<float>(), 0, 0 };
        if (e.owner != sender)
            e.motion = {};
        e.latest = offset;
        e.received = RemoteMotion::Now();
        e.owner = sender;
        e.motion.Push(offset, e.received);
    }
}

// Every player who stands on a platform weighs on it, on every machine.
void ShareWeight(BgDblueBalance* seesaw, Entry& e) {
    BgDblueBalance* platforms[] = { seesaw->unk_15C, seesaw->unk_160 };
    const int64_t now = RemoteMotion::Now();
    std::array<int, 2> own{};
    for (int i = 0; i < 2; i++)
        if (platforms[i] != nullptr)
            own[i] = platforms[i]->isHeavySwitchPressed ? 2 : platforms[i]->isSwitchPressed ? 1 : 0;
    if (own != e.ownWeight.on || (own != std::array<int, 2>{} && now - e.ownWeight.time > 1000)) {
        // What the room master sent before it knew must not push the seesaw back.
        if (own != e.ownWeight.on)
            e.grace = 10;
        e.ownWeight = { own, now };
        Send(Json::array({ e.key, "weight", own[0], own[1] }));
    }
    for (const auto& [sender, weight] : e.weights) {
        if (now - weight.time > 3000 || !Here(sender))
            continue;
        for (int i = 0; i < 2; i++) {
            if (platforms[i] != nullptr) {
                platforms[i]->isSwitchPressed |= weight.on[i] >= 1;
                platforms[i]->isHeavySwitchPressed |= weight.on[i] == 2;
            }
        }
    }
}

void MoveTemplePart(Actor* a, Entry& e) {
    const bool follows = !MMOnline::Instance->IsEnemyRoomMaster();
    if (e.kind == Kind::Valve) {
        auto* valve = (BgDblueMovebg*)a;
        const int direction = BgDblueMovebg_GetPushDirection(valve);
        if (direction != 0 && e.before == 0)
            Send(Json::array({ e.key, "turn", direction }));
        // The turn comes before the switch. This is for one that never came, or for a switch
        // that the pusher did not get to change.
        e.behind = BgDblueMovebg_IsValveBehind(valve, gPlayState) ? e.behind + 1 : 0;
        if (e.behind > 40) {
            BgDblueMovebg_StartRemoteTurn(valve, 1);
            e.behind = 0;
        }
    } else if (e.kind == Kind::Elevator) {
        auto* lift = (BgDblueElevator*)a;
        if (Following(e))
            BgDblueElevator_SetOffset(lift,
                                      e.motion.Position({ lift->posOffset, 0, 0 }, e.latest, RemoteMotion::Now()).x);
    } else if (!follows) {
        e.turnLeft = 0;
    } else if (e.turnLeft != 0) {
        if (e.kind == Kind::Seesaw) {
            // Close to the end its own code lets it bounce and rest.
            auto* seesaw = (BgDblueBalance*)a;
            if (std::abs(e.turnLeft) > 0x100 && std::abs(a->shape.rot.z) < 0x1C71) {
                a->shape.rot.z = std::clamp(a->shape.rot.z + EaseTurn(e, 0x100), -0x1C70, 0x1C70);
                func_80B823B0(seesaw);
            }
        } else {
            WheelAngle(a) += EaseTurn(e, 0x100);
        }
    }
}

// The parts that carry a player, and which of the two platforms of a seesaw it is.
Actor* RidePart(Actor* a, Kind kind, int part) {
    if (kind == Kind::Seesaw && part > 0) {
        auto* seesaw = (BgDblueBalance*)a;
        BgDblueBalance* platform = part == 1 ? seesaw->unk_15C : seesaw->unk_160;
        return platform != nullptr ? &platform->dyna.actor : nullptr;
    }
    return IsTemplePart(kind) && kind != Kind::Valve && part == 0 ? a : nullptr;
}

void PartMatrix(const Actor* a, MtxF* matrix) {
    SkinMatrix_SetScaleRotateYRPTranslate(matrix, 1.0f, 1.0f, 1.0f, a->shape.rot.x, a->shape.rot.y, a->shape.rot.z,
                                          a->world.pos.x, a->world.pos.y, a->world.pos.z);
}

int IceMode(const ObjDriftice* ice) {
    return ice->actionFunc == func_80A674C4 ? 1 : ice->actionFunc == func_80A67450 ? 2 : 0;
}

void ReceiveIce(ObjDriftice* ice, Entry& e, const Json& row, unsigned sender) {
    Vec3f p;
    if (row.size() != 6 || !ReadPosition(row[2], p) || !Integer(row[3], 0, ice->unk_160) || !Integer(row[4], -1, 1) ||
        row[4] == 0 || !Integer(row[5], 0, 2))
        return;
    const int from = row[3], step = row[4], mode = row[5];
    const int to = std::clamp(from + step, 0, (int)ice->unk_160);
    if (!OnPath(p, ice->pathPoints[from], ice->pathPoints[to]) && mode != 2)
        return;
    ice->unk_164 = from;
    ice->unk_168 = step;
    if (mode != IceMode(ice)) {
        if (IceMode(ice) == 2)
            DynaPoly_EnableCollision(gPlayState, &gPlayState->colCtx.dyna, ice->dyna.bgId);
        if (mode == 2) {
            func_80A6743C(ice);
            DynaPoly_DisableCollision(gPlayState, &gPlayState->colCtx.dyna, ice->dyna.bgId);
        } else
            (mode == 1 ? func_80A674A8 : func_80A671CC)(ice);
    }
    Push(e, p, sender);
}

void ReceiveBoulder(EnGoroiwa* b, Entry& e, const Json& row, unsigned sender) {
    Vec3f p;
    if (BoulderGone(b) || e.grace || (row.size() != 8 && row.size() != 9) || !ReadPosition(row[2], p) ||
        !Integer(row[3], 0, b->unk_1D4) || !Integer(row[4], 0, b->unk_1D4) || !Integer(row[5], -1, 1) ||
        !Number(row[6], 0.01f, 0.2f) || !Integer(row[7], 0, 1) ||
        !OnPath(p, b->pathPoints[row[3].get<int>()], b->pathPoints[row[4].get<int>()]))
        return;
    // The master-to-server and server-to-guest legs each take about half a
    // round trip. Bound prediction even if a peer reports an excessive delay.
    int masterMs = row.size() == 9 && Integer(row[8], 0, 1000) ? row[8].get<int>() : 0;
    e.travelMs = std::min(150, (masterMs + MMOnline::Instance->roundTripMs) / 2);
    b->unk_1D6 = row[3].get<s16>();
    b->unk_1D8 = row[4].get<s16>();
    b->unk_1DA = row[5].get<s16>();
    Actor_SetScale(&b->actor, row[6].get<float>());
    func_8093E91C(b);
    // It can still climb or fall here where it rolls again on the other machine.
    if (row[7] == 1 && !BoulderRolls(b) && b->actionFunc != func_80941F10)
        func_809419D0(b);
    Push(e, p, sender);
}

// The boulder ran into a player. One kind breaks and starts again, the others turn around.
void HitBoulder(EnGoroiwa* b, Entry& e, const Json& row) {
    if (BoulderGone(b) || row.size() != 5 || !Integer(row[2], 0, b->unk_1D4) || !Integer(row[3], 0, b->unk_1D4) ||
        !Integer(row[4], -1, 1))
        return;
    if ((b->actor.home.rot.z & 3) == 2) {
        Splinter(b);
        if (ENGOROIWA_GET_3000(&b->actor) == ENGOROIWA_3000_2) {
            func_8093E8A0(b);
            func_8093E91C(b);
        }
        func_8093EDD8(b, gPlayState);
        func_8093EE64(b, 0);
        func_8093EEBC(b);
    } else {
        b->unk_1D6 = row[2].get<s16>();
        b->unk_1D8 = row[3].get<s16>();
        b->unk_1DA = row[4].get<s16>();
    }
    func_80941EB4(b);
    e.received = 0;
    e.motion = {};
}

ObjGrassElement* Blade(ObjGrass* field, int index) {
    return &field->grassGroups[index / OBJ_GRASS_GROUP_ELEM_COUNT_MAX].elements[index % OBJ_GRASS_GROUP_ELEM_COUNT_MAX];
}

template <typename F> void EachBlade(ObjGrass* field, F&& each) {
    for (int i = 0; i < field->activeGrassGroups; i++)
        for (int j = 0; j < field->grassGroups[i].count; j++)
            each(i * OBJ_GRASS_GROUP_ELEM_COUNT_MAX + j, field->grassGroups[i].elements[j]);
}

constexpr size_t MAX_BLADES = 40;

// The place names a blade: the order of the groups can differ after a change of the room.
Json BladeRow(ObjGrass* field, const Entry& e, const std::vector<int>& blades) {
    auto places = Json::array();
    for (int index : blades) {
        const Vec3f& p = Blade(field, index)->pos;
        places.push_back(Json::array({ (int)std::lround(p.x), (int)std::lround(p.z) }));
    }
    return Json::array({ e.key, "mow", places });
}

void Mow(ObjGrass* field, Entry& e, const Json& row, bool live) {
    if (row.size() != 3 || !row[2].is_array() || row[2].size() > MAX_BLADES)
        return;
    for (const auto& place : row[2]) {
        if (!place.is_array() || place.size() != 2 || !Integer(place[0], -32768, 32767) ||
            !Integer(place[1], -32768, 32767))
            return;
        const int x = place[0], z = place[1];
        EachBlade(field, [&](int index, ObjGrassElement& blade) {
            if ((blade.flags & OBJ_GRASS_ELEM_REMOVED) || std::abs(blade.pos.x - x) > 1 ||
                std::abs(blade.pos.z - z) > 1)
                return;
            blade.flags |= OBJ_GRASS_ELEM_REMOVED;
            e.mown.insert(index);
            if (live && Math_Vec3f_DistXZ(&GET_PLAYER(gPlayState)->actor.world.pos, &blade.pos) < 1000.0f) {
                ObjGrass_SpawnFragments(&blade.pos, gPlayState);
                ObjGrass_DropCollectible(&blade, gPlayState);
                SoundSource_PlaySfxAtFixedWorldPos(gPlayState, &blade.pos, 20, NA_SE_EV_PLANT_BROKEN);
            }
        });
    }
}

int Pots(const ObjChan* chandelier) {
    int pots = 0;
    for (int i = 0; i < ARRAY_COUNT(chandelier->pots); i++)
        if (chandelier->pots[i] != nullptr)
            pots |= 1 << i;
    return pots;
}

// The native code breaks the pot, and every player gets a Rock Sirloin of their own. Only the
// player who broke it starts the cutscene.
void BreakPot(ObjChan* chandelier, Entry& e, int index) {
    static ColliderElement blow{};
    blow.atDmgInfo.dmgFlags = 0x4004000; // what ObjChan_PotAction waits for
    e.pots &= ~(1 << index);
    ObjChan* pot = chandelier->pots[index];
    if (pot == nullptr)
        return;
    pot->actor.csId = CS_ID_NONE;
    pot->collider.base.acFlags |= AC_HIT;
    pot->collider.elem.acHitElem = &blow;
    const bool found = CHECK_WEEKEVENTREG(WEEKEVENTREG_37_10);
    ObjChan_PotAction(pot, gPlayState);
    // The flag that it was found goes to the room too and often comes first. The game then
    // leaves the pot empty, and this player would only have it after a reload of the scene.
    if (!found || CHECK_WEEKEVENTREG(WEEKEVENTREG_37_08) || gSaveContext.unk_1014 != 0 ||
        !GameInteractor_Should(VB_FIND_ROCK_SIRLOIN, index == 4))
        return;
    for (Actor* a = gPlayState->actorCtx.actorLists[ACTORCAT_ITEMACTION].first; a != nullptr; a = a->next)
        if (a->id == ACTOR_EN_MM && a->update != nullptr)
            return;
    const Vec3f& p = pot->actor.world.pos;
    Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_EN_MM, p.x, p.y, p.z, 0, 0, 0, 0x8000);
}

// Every machine turns and swings it by its own code. This only keeps them together. The fire
// starts with the switch flag, which goes to the room on its own.
void ReceiveChandelier(ObjChan* chandelier, Entry& e, const Json& row) {
    if (row.size() != 7 || !Integer(row[2], -32768, 32767) || !Integer(row[3], 0, 364) ||
        !Integer(row[4], -32768, 32767) || !Number(row[5], 0.0f, 32767.0f) || !Integer(row[6], 0, ALL_POTS))
        return;
    auto approach = [](s16& angle, s16 target) {
        const s16 difference = target - angle;
        angle += std::abs(difference) > 0x800 ? difference : difference / 4;
    };
    if (chandelier->stateFlags & OBJCHAN_STATE_ON_FIRE) {
        approach(chandelier->rotation, row[2].get<s16>());
        chandelier->rotationSpeed = row[3].get<s16>();
    }
    // What the room master sent before it knew of a broken pot must not stop the swing.
    if (e.grace)
        return;
    approach(chandelier->unk1D4, row[4].get<s16>());
    chandelier->unk1D0 = row[5].get<float>();
    // It stays when a player goes to the next room, and the others may have missed a pot then.
    const int theirs = row[6];
    for (int i = 0; i < ARRAY_COUNT(chandelier->pots); i++) {
        const int bit = 1 << i;
        if (!(theirs & bit) && (e.pots & bit)) {
            BreakPot(chandelier, e, i);
        } else if ((theirs & bit) && !(e.pots & bit)) {
            e.grace = 20;
            Send(Json::array({ e.key, "pot", i }));
        }
    }
}

// A piece of the pillar flies away without the cutscene of the player who hit it.
void HitPillar(BgIkanaDharma* piece, s16 angle) {
    if (piece->actionFunc != BgIkanaDharma_WaitForHit)
        return;
    Actor* a = &piece->dyna.actor;
    a->world.rot.y = angle;
    a->speed = 20.0f;
    a->csId = CS_ID_NONE;
    Actor_PlaySfx(a, NA_SE_EV_DARUMA_VANISH);
    piece->actionFunc = BgIkanaDharma_StartCutscene;
}

void FollowMine(ObjMine* m, Entry& e) {
    Vec3f& p = m->actor.world.pos;
    auto next = e.motion.Position(p, e.latest, RemoteMotion::Now());
    int count = OBJMINE_GET_LINK_COUNT(&m->actor);
    // Preserve the fixed end and spread the correction over the simulated links.
    for (int i = 0; i < count; ++i) {
        float weight = float(i + 1) / count;
        auto& link = m->chain.water.links[i].pos;
        link.x += (next.x - p.x) * weight;
        link.y += (next.y - p.y) * weight;
        link.z += (next.z - p.z) * weight;
    }
    p = next;
    ObjMine_UpdateCollider(m);
}

void Sprout(ObjBean* b, bool watered) {
    if (!b->unk_1FF || b->actionFunc != func_80937FC8)
        return;
    if (!(b->unk_1FE & 4)) {
        b->unk_1FE |= 5;
        func_80937C30(b);
    }
    if (watered) {
        b->unk_1E4 = 6;
        func_80938670(b);
    }
}

void Grow(ObjBean* b) {
    if (b->actionFunc != func_80938728 || b->unk_200)
        return;
    // The player who watered it owns the camera and cutscene. On the other
    // screens run the growth action, including its normal collision setup.
    func_80937130(b);
    func_80938AA4(b);
}

int Phase(ObjBean* b) {
    if (b->actionFunc == func_80938AD8)
        return 1;
    if (b->actionFunc == func_80938834)
        return 2;
    if (b->actionFunc == func_809388A8)
        return 3;
    if (b->actionFunc == func_80938958)
        return 4;
    return 0;
}

void ReceivePlatform(ObjBean* b, Entry& e, const Json& row, unsigned sender) {
    Vec3f p;
    if (row.size() != 9 || !Integer(row[2], 1, 4) || !ReadPosition(row[3], p) || !Integer(row[4], 0, b->unk_1D8 - 1) ||
        !row[5].is_number() || !(row[5].get<float>() >= 0 && row[5].get<float>() <= 50) ||
        !Integer(row[6], -32768, 32767) || !Integer(row[7], -32768, 32767) || !Integer(row[8], -32768, 32767))
        return;
    // The base travels along exactly one local path segment. A bad packet
    // must never take collision (or a rider) to an arbitrary position.
    int index = row[4];
    Vec3f start, end;
    Math_Vec3s_ToVec3f(&start, &b->pathPoints[index]);
    Math_Vec3s_ToVec3f(&end, &b->pathPoints[index + 1]);
    Vec3f v{ end.x - start.x, end.y - start.y, end.z - start.z };
    float length2 = Math3D_Vec3fDistSq(&start, &end);
    float t =
        length2 == 0
            ? 0
            : std::clamp(((p.x - start.x) * v.x + (p.y - start.y) * v.y + (p.z - start.z) * v.z) / length2, 0.0f, 1.0f);
    Vec3f nearest{ start.x + t * v.x, start.y + t * v.y, start.z + t * v.z };
    if (Math3D_Vec3fDistSq(&p, &nearest) > SQ(4.0f))
        return;
    int phase = row[2];
    Grow(b);
    if (Phase(b) < 2 || phase == 1 || (e.grace && phase == 2))
        return;
    if (phase == 3) {
        e.ridePending = false;
        e.grace = 0;
    }
    if (phase != Phase(b)) {
        if (phase == 3)
            func_80938874(b);
        else if (phase == 4 || DynaPolyActor_IsPlayerAbove(&b->dyna))
            func_8093892C(b);
        else
            func_80938804(b);
        e.motion = {};
    }
    b->unk_1DA = index;
    b->unk_1DC = b->unk_1DA + 1;
    b->dyna.actor.speed = row[5].get<float>();
    b->unk_1AC = row[6].get<s16>();
    b->unk_1AE = row[7].get<s16>();
    b->unk_1B0 = row[8].get<s16>();
    Push(e, p, sender);
}

void Repair(Actor* parent, Entry& e) {
    e.pending.clear();
    e.repairing = true;
    for (auto& [a, entry] : entries) {
        if (entry.kind != Kind::Piece || a->parent != parent || !Active(a))
            continue;
        auto* piece = (EnKanban*)a;
        piece->actionState = ENKANBAN_REPAIR;
        piece->bounceX = 1;
        a->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
    }
}

void QueueCut(Actor* a, Entry& e, const Json& cut) {
    if (!Integer(cut, 0, 5) || e.pending.size() >= 6 || e.repairing)
        return;
    int n = cut;
    if (std::find(e.cuts.begin(), e.cuts.end(), n) != e.cuts.end() ||
        std::find(e.pending.begin(), e.pending.end(), n) != e.pending.end())
        return;
    e.pending.push_back(n);
    a->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
}

void ReceiveBoat(ObjBoat* boat, Entry& e, const Json& row, unsigned sender, bool snapshot) {
    auto* a = &boat->dyna.actor;
    if (!snapshot && row[1] == "board" && !boat->timer) {
        e.ridePending = true;
        return;
    }
    Vec3f p;
    if (!snapshot || row[1] != "boat" || e.grace || row.size() != 9 || !ReadPosition(row[2], p) ||
        !Integer(row[3], 0, boat->maxPointIndex) || !Integer(row[4], -1, 1) || row[4] == 0 || !Integer(row[5], 0, 60) ||
        !Integer(row[6], -32768, 32767) || !Integer(row[7], -32768, 32767) || !Number(row[8], -5, 5) ||
        fabsf(p.y - a->home.pos.y) > 2)
        return;
    // Boats turn gradually and can cut corners. Bound them to the course with room to turn.
    bool isNear = false; // "near" is a macro on Windows
    for (int i = 1; i <= boat->maxPointIndex; ++i) {
        auto from = boat->pathPoints[i - 1], to = boat->pathPoints[i];
        isNear |= p.x >= std::min(from.x, to.x) - 600 && p.x <= std::max(from.x, to.x) + 600 &&
                  p.z >= std::min(from.z, to.z) - 600 && p.z <= std::max(from.z, to.z) + 600;
    }
    if (!isNear)
        return;
    boat->curPointIndex = row[3];
    boat->direction = row[4];
    boat->lastPointIndex = boat->direction > 0 ? boat->maxPointIndex : 0;
    boat->timer = row[5];
    boat->angle = row[6];
    a->world.rot.y = a->shape.rot.y = row[7];
    a->speed = row[8];
    Push(e, p, sender);
}

void ReceiveTrap(EnTuboTrap* pot, Entry& e, const Json& row, unsigned sender, bool snapshot) {
    auto* a = &pot->actor;
    Vec3f p;
    if (row[1] != "lift" || row.size() != (snapshot ? 8 : 3) || !Number(row[2], a->home.pos.y, a->home.pos.y + 1500))
        return;
    if (snapshot &&
        (!ReadPosition(row[3], p) || Math3D_Vec3fDistSq(&a->home.pos, &p) > SQ(2000.0f) || !row[4].is_boolean() ||
         !Integer(row[5], -32768, 32767) || !Number(row[6], -30, 0) || !Number(row[7], -3, 0)))
        return;
    if (pot->actionFunc == EnTuboTrap_Idle) {
        Actor_ChangeCategory(gPlayState, &gPlayState->actorCtx, a, ACTORCAT_ENEMY);
        a->flags |= ACTOR_FLAG_ATTENTION_ENABLED | ACTOR_FLAG_UPDATE_CULLING_DISABLED;
        pot->originPos = a->world.pos;
        pot->targetHeight = row[2];
        pot->actionFunc = EnTuboTrap_Levitate;
        e.target = sender;
        Actor_PlaySfx(a, NA_SE_EV_POT_MOVE_START);
    }
    if (snapshot) {
        pot->targetHeight = row[2];
        if (row[4].get<bool>()) {
            pot->actionFunc = EnTuboTrap_FlyAtPlayer;
            a->speed = 10;
            a->world.rot.y = row[5];
            a->velocity.y = row[6];
            a->gravity = row[7];
        }
        Push(e, p, sender);
    }
}

// Alien movement is a function of the shared clock and this invader's spawn
// time. Share that time after every kill, including for a late joiner.
int AlienPhase(EnInvadepoh* alien) {
    auto fn = alien->actionFunc;
    if (fn == EnInvadepoh_Alien_WarpIn || fn == EnInvadepoh_Alien_FloatForward)
        return 1;
    if (fn == EnInvadepoh_Alien_Damaged || fn == EnInvadepoh_Alien_Dead)
        return 2;
    return fn == EnInvadepoh_Alien_WaitToRespawn ? 3 : 0;
}

bool RunsAlienRespawns() {
    auto* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected)
        return true;
    return !online->clients.contains(online->ownClientId) || online->IsEnemyRoomMaster();
}

// The wait of a player who came to the ranch when, by their own save, it was lost already.
struct InvasionWait {
    bool waits = false;
    bool learned = false;
    int64_t until = 0;
};
InvasionWait invasionWait;
constexpr int64_t INVASION_WAIT_MS = 3000;

bool IsAlienState(const Json& row) {
    return row.size() == 5 && Integer(row[2], 1, 3) && Integer(row[3], 0, CLOCK_TIME(3, 0)) && Integer(row[4], 0, 12);
}

// There are no aliens here yet, so the rows cannot go to an actor. Only the room master
// sends them, and only while the aliens attack in its game.
void LearnInvasion(const Json& rows) {
    for (const auto& row : rows) {
        if (!row.is_array() || row.size() != 5 || row[1] != "alien" || !row[0].is_array() || row[0].size() != 6 ||
            row[0][0] != ACTOR_EN_INVADEPOH || !Integer(row[0][2], 0, 7) || !IsAlienState(row))
            continue;
        const int index = row[0][2].get<int>();
        const int delay = row[3].get<int>();
        ALIEN_SET_SPAWN_TIME_OFFSET(index, delay);
        ALIEN_SET_KILL_COUNT(row[4].get<int>());
        invasionWait.learned = true;
    }
}

void ReceiveAlien(EnInvadepoh* alien, Entry& entry, const Json& row, bool snapshot) {
    const int phase = AlienPhase(alien);
    if (!phase || !EnInvadepoh_IsInvasionActive())
        return;
    const int index = EN_INVADEPOH_GET_INDEX(&alien->actor);
    const int spawn = ALIEN_GET_SPAWN_TIME_OFFSET(index);
    if (snapshot) {
        if (!IsAlienState(row))
            return;
        const int delay = row[3].get<int>();
        // A snapshot in flight must not bring a killed alien back into its previous spawn.
        if (delay < spawn)
            return;
        ALIEN_SET_KILL_COUNT(std::max<int>(ALIEN_GET_KILL_COUNT(), row[4].get<int>()));
        if (phase == 2)
            return; // Let the current death finish playing first.
        if (delay > spawn) {
            ALIEN_SET_SPAWN_TIME_OFFSET(index, delay);
            // It did not reach the barn after all. Else the ranch falls when this player runs the room later.
            alien->pathCompleted = false;
            if (phase == 1)
                EnInvadepoh_Alien_SetupWaitToRespawn(alien);
            return;
        }
        if (row[2] != 2)
            return;
    } else if (row.size() != 3 || !Integer(row[2], 0, CLOCK_TIME(3, 0)) || row[2] != spawn) {
        return;
    }
    if (phase == 1 && entry.alienDeathSpawn != spawn) {
        entry.alienDeathSpawn = spawn;
        auto& a = alien->actor;
        a.speed = a.velocity.y = a.gravity = 0;
        alien->collider.base.acFlags &= ~AC_HIT;
        SoundSource_PlaySfxAtFixedWorldPos(gPlayState, &a.world.pos, 50, NA_SE_EN_INVADER_DEAD);
        EnInvadepoh_Alien_SetupDamaged(alien);
    }
}

void Receive(Actor* a, Entry& e, const Json& row, unsigned sender, bool snapshot) {
    const auto& op = row[1];
    if (e.broken)
        return;
    if (IsTemplePart(e.kind)) {
        ReceiveTemple(a, e, row, sender, snapshot);
        return;
    }
    if (e.kind == Kind::Balloon && op == "break") {
        MarkBroken(e);
        auto* balloon = (EnPoFusen*)a;
        if (balloon->actionFunc != EnPoFusen_Pop)
            EnPoFusen_IncrementRomaniPop(balloon);
        balloon->collider.base.acFlags &= ~AC_HIT;
        if (snapshot)
            Actor_Kill(a);
    } else if (e.kind == Kind::Balloon && snapshot && op == "bob" && row.size() == 5 &&
               Integer(row[2], -32768, 32767) && Integer(row[3], -600, 600) && Integer(row[4], -32768, 32767)) {
        auto* balloon = (EnPoFusen*)a;
        balloon->randScaleChange = row[2].get<s16>();
        balloon->randYRotChange = row[3].get<s16>();
        a->shape.rot.y = row[4].get<s16>();
    } else if (e.kind == Kind::RanchInvasion && op == "ranchResult") {
        if (row.size() == 3 && Integer(row[2], 1, 2) && e.ranchResult == 0)
            e.ranchResult = row[2].get<int>();
    } else if (e.kind == Kind::Alien && op == "alien") {
        ReceiveAlien((EnInvadepoh*)a, e, row, snapshot);
    } else if (e.kind == Kind::Chick && snapshot && op == "flock" && row.size() == 8) {
        Vec3f p;
        if (ReadPosition(row[2], p) && Integer(row[3], -32768, 32767) && Integer(row[4], 0, 19) &&
            Integer(row[5], 0, 20) && Integer(row[6], 0, 20) && Integer(row[7], 0, 600) &&
            (row[4] == 0 || (row[4].get<int>() & 1)) && row[6] <= row[5] &&
            Math3D_Vec3fDistSq(&p, &a->home.pos) < SQ(5000.0f)) {
            Push(e, p, sender);
            a->shape.rot.y = a->world.rot.y = row[3].get<s16>();
            EnNwc_ApplyFlock((EnNwc*)a, gPlayState, row[4], row[5], row[6], row[7]);
        }
    } else if (e.kind == Kind::Guard) {
        ReceiveGuard(a, e, row, snapshot);
    } else if (op == "break" && e.kind == Kind::Pillar) {
        MarkBroken(e);
        if (snapshot)
            Actor_Kill(a);
        else
            HitPillar((BgIkanaDharma*)a, row.size() == 3 && Integer(row[2], -32768, 32767) ? row[2].get<s16>() : 0);
    } else if (op == "break" && (e.kind == Kind::Mine || e.kind == Kind::Wood || e.kind == Kind::Bubble ||
                                 e.kind == Kind::Boulder || e.kind == Kind::Spider || e.kind == Kind::Trap)) {
        Break(a, e, !snapshot);
    } else if (e.kind == Kind::Flower && snapshot && op == "spin" && row.size() == 3 &&
               Integer(row[2], -32768, 32767) && ((BgNumaHana*)a)->actionFunc == BgNumaHana_OpenedIdle) {
        a->shape.rot.y = row[2];
    } else if (e.kind == Kind::Trap) {
        ReceiveTrap((EnTuboTrap*)a, e, row, sender, snapshot);
    } else if (e.kind == Kind::Boat) {
        ReceiveBoat((ObjBoat*)a, e, row, sender, snapshot);
    } else if (e.kind == Kind::Lily && snapshot && !e.grace) {
        auto* lily = (BgLotus*)a;
        if (op == "hidden" && row.size() == 3 && Integer(row[2], 0, 100)) {
            if (lily->actionFunc != func_80AD6B68) {
                a->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
                a->draw = nullptr;
                DynaPoly_DisableCollision(gPlayState, &gPlayState->colCtx.dyna, lily->dyna.bgId);
                lily->actionFunc = func_80AD6B68;
            }
            // Stay under until the authority's camera has let it return.
            lily->unk166 = std::max(5, row[2].get<int>());
        } else if (op == "float" && row.size() == 4 && Integer(row[2], -32768, 32767) && Integer(row[3], 1, 96)) {
            if (lily->actionFunc == func_80AD6B68) {
                a->draw = BgLotus_Draw;
                DynaPoly_EnableCollision(gPlayState, &gPlayState->colCtx.dyna, lily->dyna.bgId);
                Actor_SetScale(a, 0.1f);
                a->world.pos.y = std::max(lily->unk160, a->floorHeight);
                a->flags &= ~ACTOR_FLAG_UPDATE_CULLING_DISABLED;
                lily->unk166 = 0;
                lily->actionFunc = func_80AD68DC;
            }
            if (lily->actionFunc == func_80AD68DC && a->params == 0) {
                a->world.rot.y = row[2];
                lily->unk168 = row[3];
            }
        }
    } else if (e.kind == Kind::Boulder) {
        if (snapshot && op == "roll")
            ReceiveBoulder((EnGoroiwa*)a, e, row, sender);
        else if (!snapshot && op == "hit")
            HitBoulder((EnGoroiwa*)a, e, row);
    } else if (e.kind == Kind::Ice && snapshot && op == "drift") {
        ReceiveIce((ObjDriftice*)a, e, row, sender);
    } else if (e.kind == Kind::Chandelier) {
        if (snapshot && op == "turn") {
            ReceiveChandelier((ObjChan*)a, e, row);
        } else if (!snapshot && op == "pot" && row.size() == 3 && Integer(row[2], 0, 4)) {
            BreakPot((ObjChan*)a, e, row[2]);
            e.grace = 10;
        }
    } else if (e.kind == Kind::Field && op == "mow") {
        Mow((ObjGrass*)a, e, row, !snapshot);
    } else if (e.kind == Kind::Mirror && !snapshot && op == "light") {
        e.awakeUntil = RemoteMotion::Now() + LIGHT_MS;
    } else if (e.kind == Kind::Lily && !snapshot && op == "sink") {
        auto* lily = (BgLotus*)a;
        if (lily->actionFunc == func_80AD68DC) {
            lily->unk166 = 40;
            a->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
            lily->actionFunc = func_80AD6A88;
        }
    } else if (e.kind == Kind::Icicle && !snapshot && op == "fall") {
        auto* icicle = (BgIcicle*)a;
        if (icicle->actionFunc == BgIcicle_Wait) {
            icicle->shiverTimer = 10;
            icicle->actionFunc = BgIcicle_Shiver;
            e.awakeUntil = RemoteMotion::Now() + 4000;
        }
    } else if (e.kind == Kind::Mine && !snapshot && op == "swing" && row.size() == 3 &&
               OBJMINE_GET_TYPE(a) == OBJMINE_TYPE_AIR && Integer(row[2], -32768, 32767)) {
        auto& chain = ((ObjMine*)a)->chain.air;
        chain.knockbackAngle = row[2].get<s16>();
        chain.knockback = 0.04f;
        e.awakeUntil = RemoteMotion::Now() + 4000;
    } else if (e.kind == Kind::Mine && row.size() == 3 && OBJMINE_GET_TYPE(a) == OBJMINE_TYPE_WATER &&
               OBJMINE_GET_LINK_COUNT(a)) {
        Vec3f p;
        if (!ReadPosition(row[2], p))
            return;
        if (snapshot && op == "mine" &&
            Math3D_Vec3fDistSq(&p, &a->home.pos) <= SQ(80.0f + 25.0f * OBJMINE_GET_LINK_COUNT(a))) {
            Push(e, p, sender);
        } else if (!snapshot && op == "push" && Math3D_Vec3fMagnitude(&p) <= 4.21f) {
            auto& w = ((ObjMine*)a)->chain.water;
            // The sender has already consumed 40% in its first physics step.
            Math_Vec3f_Scale(&p, 1.0f / 0.6f);
            w.knockbackDir = p;
            w.knockback = 7.0f;
            // A single update only applies the first force to the chain. The
            // room master may be looking away for the entire swing.
            e.awakeUntil = RemoteMotion::Now() + 4000;
            a->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
        }
    } else if (e.kind == Kind::Platform) {
        auto* b = (ObjBean*)a;
        if (snapshot && op == "platform")
            ReceivePlatform(b, e, row, sender);
        else if (!snapshot && op == "grow")
            Grow(b);
        else if (!snapshot && op == "ride") {
            if (Phase(b) == 2)
                func_80938874(b);
            else if (Phase(b) == 1)
                e.ridePending = true;
        }
    } else if (e.kind == Kind::Soil && (op == "sprout" || op == "water")) {
        Sprout((ObjBean*)a, op == "water");
    } else if (e.kind == Kind::Sign) {
        if (!snapshot && op == "cut" && row.size() == 3)
            QueueCut(a, e, row[2]);
        if (op == "repair")
            Repair(a, e);
        if (snapshot && op == "sign" && row.size() == 3 && row[2].is_array() && row[2].size() <= 6) {
            if (row[2].empty() && !e.cuts.empty() && !e.grace && !e.repairing)
                Repair(a, e);
            if (e.grace && e.cuts.empty())
                return;
            for (const auto& cut : row[2])
                QueueCut(a, e, cut);
        }
        if (snapshot && op == "piece" && row.size() == 5 && Integer(row[2], 1, ALL_PARTS) &&
            Integer(row[4], -32768, 32767)) {
            Vec3f p;
            if (!ReadPosition(row[3], p) || Math3D_Vec3fDistSq(&a->world.pos, &p) > SQ(1500.0f))
                return;
            for (auto& [child, piece] : entries) {
                if (piece.kind == Kind::Piece && child->parent == a && ((EnKanban*)child)->partFlags == row[2] &&
                    !e.repairing) {
                    Push(piece, p, sender);
                    child->shape.rot.y = row[4].get<s16>();
                }
            }
        }
    }
}

void Read(const Json& row, unsigned sender, bool snapshot) {
    if (!row.is_array() || row.size() < 2 || row.size() > 9 || !row[1].is_string() || !row[0].is_array() ||
        row[0].size() != 6)
        return;
    Key key;
    for (size_t i = 0; i < key.size(); i++) {
        if (!Integer(row[0][i], -32768, 32767))
            return;
        key[i] = row[0][i].get<int>();
    }
    for (auto& [a, e] : entries) {
        if (e.kind != Kind::Piece && e.key == key && Active(a)) {
            if (!snapshot)
                MMO_DEBUG_LOG("[MMOnline] Environment received from {} {}", sender, row.dump());
            Receive(a, e, row, sender, snapshot);
            return;
        }
    }
}

// Launch a normal arrow already in flight. The native draw registers its swept quad
// and the game's collision pass decides whether it actually hits the guard.
void TestArrow(Actor* target) {
    auto p = target->world.pos;
    auto* arrow = (EnArrow*)Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_EN_ARROW, p.x, p.y + 30, p.z - 155, 0,
                                        0, 0, ARROW_TYPE_NORMAL);
    if (!arrow)
        return;
    arrow->actor.flags |= ACTOR_FLAG_DRAW_CULLING_DISABLED | ACTOR_FLAG_UPDATE_CULLING_DISABLED;
    arrow->actionFunc = func_8088ACE0;
    arrow->unk_228 = arrow->actor.world.pos;
    Actor_SetSpeeds(&arrow->actor, 60);
    arrow->unk_260 = 16;
    SPDLOG_INFO("[MMOnline] Test arrow fired at {}", target->params);
}

int testFrame = 0;

// The state of an actor of the case "things" of the test: 1 while nobody did anything to
// it. For a field of grass it is the number of cut blades, for a mirror whether it is lit.
int TestState(Actor* a) {
    if (a->id == ACTOR_EN_TALK_GIBUD)
        return EN_TALK_GIBUD_REQUESTED_ITEM_INDEX(a) == 1 ? 1 : -1;
    switch (a->id) {
        case ACTOR_EN_PO_FUSEN:
            return 1;
        case ACTOR_EN_INVADEPOH:
            return EN_INVADEPOH_GET_TYPE(a) == EN_INVADEPOH_TYPE_ALIEN ? AlienPhase((EnInvadepoh*)a) : -1;
        case ACTOR_EN_NWC:
            return ((EnNwc*)a)->state == NWC_STATE_FOLLOWING ? a->home.rot.z + 1 : 1;
        case ACTOR_BG_DBLUE_WATERFALL:
            return ((BgDblueWaterfall*)a)->unk_19E == 255;
        case ACTOR_BG_NUMA_HANA:
            return BG_NUMA_HANA_GET_TYPE(a) ? -1 : ((BgNumaHana*)a)->actionFunc == BgNumaHana_ClosedIdle;
        case ACTOR_BG_HAKUGIN_POST: {
            if (testFrame % 40 == 0 && testFrame < 320)
                MMO_DEBUG_LOG("[MMOnline] Test pillar height {} up {} hit {}", ((BgHakuginPost*)a)->unk_16C,
                              Flags_GetSwitch(gPlayState, 0x34), Flags_GetSwitch(gPlayState, 0x35));
            int count = 0;
            for (int i = 0; i < D_80A9E028.count; ++i)
                count += D_80A9E028.unk_0000[i].unk_34 == 1;
            return count;
        }
        case ACTOR_EN_TUBO_TRAP:
        case ACTOR_OBJ_BOAT:
        case ACTOR_BG_ICICLE:
        case ACTOR_OBJ_COMB:
        case ACTOR_EN_ELFORG:
        case ACTOR_EN_SW:
        case ACTOR_EN_ST:
        case ACTOR_EN_SI:
        case ACTOR_OBJ_DRIFTICE:
        case ACTOR_EN_WF:
        case ACTOR_EN_TITE:
        case ACTOR_EN_MM:
            return 1;
        case ACTOR_OBJ_CHAN:
            // A pot, or whether the chandelier burns.
            return OBJCHAN_SUBTYPE(a) == OBJCHAN_SUBTYPE_POT || !(((ObjChan*)a)->stateFlags & OBJCHAN_STATE_ON_FIRE);
        case ACTOR_OBJ_SNOWBALL:
            return a->draw != nullptr;
        case ACTOR_BG_KIN2_PICTURE:
            return ((BgKin2Picture*)a)->actionFunc == BgKin2Picture_Wait;
        case ACTOR_BG_IKANA_DHARMA:
            return ((BgIkanaDharma*)a)->actionFunc == BgIkanaDharma_WaitForHit;
        case ACTOR_OBJ_MINE:
            return ((ObjMine*)a)->actionFunc != ObjMine_Explode;
        case ACTOR_EN_GOROIWA:
            return ((EnGoroiwa*)a)->actionFunc != func_80942604;
        case ACTOR_BG_LOTUS:
            return ((BgLotus*)a)->actionFunc == func_80AD68DC;
        case ACTOR_EN_ELFBUB:
            return ((EnElfbub*)a)->actionFunc != EnElfbub_Pop;
        case ACTOR_BG_IKANA_MIRROR:
            return ((BgIkanaMirror*)a)->lightAbsorptionAlpha > 0 || ((BgIkanaMirror*)a)->lightEmissionAlpha > 0;
        case ACTOR_OBJ_GRASS: {
            auto* field = (ObjGrass*)a;
            int cut = 0;
            for (int i = 0; i < field->activeGrassGroups; i++)
                for (int j = 0; j < field->grassGroups[i].count; j++)
                    cut += (field->grassGroups[i].elements[j].flags & OBJ_GRASS_ELEM_REMOVED) != 0;
            return cut;
        }
        default:
            return -1;
    }
}

// A bomb and a sword hit at the collider of the actor, or the player at its place.
void TestThing(Actor* a, int test) {
    static ColliderElement hit{};
    Player* player = GET_PLAYER(gPlayState);
    if (a->id == ACTOR_EN_TALK_GIBUD)
        return; // PressForGibdo makes the trade.
    // Explosive, and light for the boulders.
    hit.atDmgInfo.dmgFlags = 0x408;
    auto strike = [&](Collider& base, ColliderElement& element) {
        base.ac = &player->actor;
        base.acFlags |= AC_HIT;
        element.acElemFlags |= ACELEM_HIT;
        element.acHitElem = &hit;
        a->colChkInfo.damage = 8;
        a->colChkInfo.damageEffect = 0;
    };
    auto stand = [&](float height) {
        player->actor.world.pos = a->world.pos;
        player->actor.world.pos.y += height;
        player->actor.prevPos = player->actor.world.pos;
    };
    if (a->id == ACTOR_EN_PO_FUSEN && testFrame == 40) {
        auto* b = (EnPoFusen*)a;
        b->collider.base.acFlags |= AC_HIT;
        a->colChkInfo.damageEffect = 0xF;
    }
    if (a->id == ACTOR_EN_INVADEPOH && EN_INVADEPOH_GET_TYPE(a) == EN_INVADEPOH_TYPE_ALIEN &&
        EN_INVADEPOH_GET_INDEX(a) == 0 && testFrame == 60) {
        auto* alien = (EnInvadepoh*)a;
        alien->collider.base.ac = &player->actor;
        alien->collider.base.acFlags |= AC_HIT;
    }
    if (a->id == ACTOR_EN_NWC && testFrame >= 40) {
        player->currentMask = PLAYER_MASK_BREMEN;
        player->stateFlags3 |= PLAYER_STATE3_20000000;
        if (a->home.pos.x == -4782 && testFrame == 40)
            stand(0);
    }
    if (a->id == ACTOR_EN_TUBO_TRAP && testFrame == 40 && a->home.pos.x == -1440) {
        a->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
        return;
    }
    if (testFrame == 40 && a->id == ACTOR_BG_DBLUE_WATERFALL)
        Flags_SetSwitch(gPlayState, BGDBLUEWATERFALL_GET_SWITCH_FLAG(a));
    if (testFrame == 40 && a->id == ACTOR_BG_NUMA_HANA)
        Flags_SetSwitch(gPlayState, BG_NUMA_HANA_SWITCH_FLAG(a));
    if (a->id == ACTOR_BG_HAKUGIN_POST && testFrame == 40)
        Flags_SetSwitch(gPlayState, BGHAKUGINPOST_GET_SWITCH_FLAG(a) + 1);
    if (a->id == ACTOR_BG_HAKUGIN_POST && testFrame == 180)
        Flags_SetSwitch(gPlayState, 0x35);
    if (a->id == ACTOR_OBJ_BOAT && testFrame == 40) {
        DynaPolyActor_SetPlayerOnTop(&((ObjBoat*)a)->dyna);
        a->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
    }
    if (a->id == ACTOR_BG_IKANA_MIRROR && testFrame >= 40 && testFrame < 100)
        return strike(((BgIkanaMirror*)a)->mirrorCollider.base, ((BgIkanaMirror*)a)->mirrorColliderElements[0].base);
    if (a->id == ACTOR_EN_ELFORG && testFrame == (STRAY_FAIRY_TYPE(a) == STRAY_FAIRY_TYPE_CLOCK_TOWN ? 40 : 100))
        return stand(-10);
    if (a->id == ACTOR_OBJ_CHAN) {
        // Fire at the chandelier, and later a Goron at two of its pots. The last one has the sirloin.
        static ColliderElement fire{}, punch{};
        fire.atDmgInfo.dmgFlags = 0x800;
        punch.atDmgInfo.dmgFlags = 0x4000;
        auto* part = (ObjChan*)a;
        const bool isPot = OBJCHAN_SUBTYPE(a) == OBJCHAN_SUBTYPE_POT;
        if (isPot ? (testFrame == 160 && (part->myPotIndex == 1 || part->myPotIndex == 4)) : testFrame == 40) {
            strike(part->collider.base, part->collider.elem);
            part->collider.elem.acHitElem = isPot ? &punch : &fire;
        }
        return;
    }
    if (a->id == ACTOR_EN_SI && testFrame == 180) {
        ((EnSi*)a)->collider.base.ocFlags2 |= OC2_HIT_PLAYER;
        return;
    }
    const bool hangs = a->id == ACTOR_BG_ICICLE && a->shape.rot.x != 0;
    // Under each of them for a moment.
    if (hangs && testFrame / 10 == (a->home.pos.z < 1000 ? 6 : 8)) {
        stand(-60);
        return;
    }
    if (a->id == ACTOR_EN_GOROIWA && test != 3 && testFrame == 140) {
        ((EnGoroiwa*)a)->collider.base.atFlags |= AT_HIT;
        return;
    }
    if (testFrame != 40)
        return;
    a->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
    switch (a->id) {
        case ACTOR_BG_ICICLE:
            if (!hangs)
                strike(((BgIcicle*)a)->collider.base, ((BgIcicle*)a)->collider.elem);
            return;
        case ACTOR_OBJ_SNOWBALL:
            return strike(((ObjSnowball*)a)->collider.base, ((ObjSnowball*)a)->colliderElements[0].base);
        case ACTOR_OBJ_COMB:
            return strike(((ObjComb*)a)->collider.base, ((ObjComb*)a)->collider.elements[0].base);
        case ACTOR_BG_KIN2_PICTURE:
            return strike(((BgKin2Picture*)a)->colliderTris.base, ((BgKin2Picture*)a)->colliderElement[0].base);
        case ACTOR_BG_IKANA_DHARMA:
            if (a->bgCheckFlags & BGCHECKFLAG_GROUND)
                strike(((BgIkanaDharma*)a)->collider.base, ((BgIkanaDharma*)a)->collider.elem);
            return;
        case ACTOR_OBJ_MINE:
            if (OBJMINE_GET_TYPE(a) == OBJMINE_TYPE_PATH || test == 3)
                ((ObjMine*)a)->collider.base.ocFlags2 |= OC2_HIT_PLAYER;
            return;
        case ACTOR_EN_GOROIWA:
            if (test == 3)
                strike(((EnGoroiwa*)a)->collider.base, ((EnGoroiwa*)a)->colliderElements[0].base);
            return;
        case ACTOR_EN_ELFBUB:
            return strike(((EnElfbub*)a)->collider.base, ((EnElfbub*)a)->collider.elem);
        case ACTOR_EN_SW:
            return strike(((EnSw*)a)->collider.base, ((EnSw*)a)->collider.elem);
        case ACTOR_EN_ST:
            strike(((EnSt*)a)->collider4.base, ((EnSt*)a)->collider4.elem);
            return strike(((EnSt*)a)->collider2.base, ((EnSt*)a)->collider2.elem);
        case ACTOR_BG_LOTUS:
            if (a->xzDistToPlayer < 100.0f)
                stand(30);
            return;
        case ACTOR_OBJ_GRASS:
            for (auto& blade : ((ObjGrass*)a)->grassElemColliders)
                if (blade.entity != nullptr)
                    strike(blade.collider.base, blade.collider.elem);
            return;
    }
}

bool FrozenByGibdo() {
    const Player* player = GET_PLAYER(gPlayState);
    return player->stateFlags1 & (PLAYER_STATE1_20 | PLAYER_STATE1_TALKING | PLAYER_STATE1_20000000);
}

// Both players stand at the Gibdo that wants beans. The one with the beans talks to it and
// shows them with the buttons, like a real player.
void PressForGibdo(Input* input, int mode) {
    if (testFrame < 60 || Flags_GetSwitch(gPlayState, 41))
        return;
    Player* player = GET_PLAYER(gPlayState);
    for (Actor* a = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; a != nullptr; a = a->next) {
        if (a->id != ACTOR_EN_TALK_GIBUD || EN_TALK_GIBUD_REQUESTED_ITEM_INDEX(a) != 1)
            continue;
        if (testFrame > 62)
            continue;
        player->actor.world.pos = a->world.pos;
        player->actor.world.pos.x += (mode == 4 ? 60 : 45) * Math_SinS(a->shape.rot.y);
        player->actor.world.pos.z += (mode == 4 ? 60 : 45) * Math_CosS(a->shape.rot.y);
        player->actor.prevPos = player->actor.world.pos;
    }
    if (mode == 4 || testFrame % 5)
        return;
    if (Message_GetState(&gPlayState->msgCtx) == TEXT_STATE_PAUSE_MENU) {
        INV_CONTENT(ITEM_MAGIC_BEANS) = ITEM_MAGIC_BEANS;
        AMMO(ITEM_MAGIC_BEANS) = 10;
        BUTTON_ITEM_EQUIP(0, EQUIP_SLOT_C_LEFT) = ITEM_MAGIC_BEANS;
        input->press.button |= BTN_CLEFT;
    } else if (gPlayState->msgCtx.msgMode != MSGMODE_NONE ||
               (player->stateFlags2 & PLAYER_STATE2_CAN_ACCEPT_TALK_OFFER)) {
        input->press.button |= BTN_A;
    }
}

void WearGibdoMask() {
    // The game takes off a mask that is on no button.
    INV_CONTENT(ITEM_MASK_GIBDO) = ITEM_MASK_GIBDO;
    BUTTON_ITEM_EQUIP(0, EQUIP_SLOT_C_RIGHT) = ITEM_MASK_GIBDO;
    gSaveContext.save.equippedMask = PLAYER_MASK_GIBDO;
    GET_PLAYER(gPlayState)->currentMask = PLAYER_MASK_GIBDO;
}

// Mode 3 hits what stands or rolls on its way too, 4 only watches.
void TestThings(int mode) {
    if (gPlayState->sceneId == SCENE_REDEAD) {
        WearGibdoMask();
        if (testFrame % 5 == 0)
            SPDLOG_INFO("[MMOnline] Test Gibdo frame {} switch {} frozen {} cs {} text {:#x} beans {}", testFrame,
                        !!Flags_GetSwitch(gPlayState, 41), FrozenByGibdo(), CutsceneManager_GetCurrentCsId(),
                        gPlayState->msgCtx.msgMode ? gPlayState->msgCtx.currentTextId : 0, AMMO(ITEM_MAGIC_BEANS));
    }
    for (auto& list : gPlayState->actorCtx.actorLists) {
        for (Actor* a = list.first; a != nullptr; a = a->next) {
            int state = TestState(a);
            if (state < 0 || !Active(a))
                continue;
            if (testFrame % 20 == 0) {
                Vec3f p = a->world.pos;
                SPDLOG_INFO("[MMOnline] Test thing {} {} {} {} {} frame {} state {} at {:.0f} {:.0f} {:.0f}", a->id,
                            a->params, (int)a->home.pos.x, (int)a->home.pos.y, (int)a->home.pos.z, testFrame, state,
                            p.x, p.y, p.z);
            }
            if (mode != 4)
                TestThing(a, mode);
        }
    }
    if (testFrame % 20 == 0)
        SPDLOG_INFO("[MMOnline] Test tokens frame {} count {} player {:.0f} {:.0f} {:.0f}", testFrame,
                    Inventory_GetSkullTokenCount(gPlayState->sceneId), GET_PLAYER(gPlayState)->actor.world.pos.x,
                    GET_PLAYER(gPlayState)->actor.world.pos.y, GET_PLAYER(gPlayState)->actor.world.pos.z);
    // The text of the fairy ends as if the player had read it.
    if (mode != 4 && testFrame == 100 && gPlayState->sceneId != SCENE_REDEAD &&
        Message_GetState(&gPlayState->msgCtx) != TEXT_STATE_NONE)
        Message_CloseTextbox(gPlayState);
}

// Mode 6 is a player whose dawn comes later than that of the room master. The enemies of
// the scene are not there yet when the room master tells about them, and then the scene
// places them. Mode 7 only counts.
void TestDawn(int mode) {
    const int count = std::abs(gPlayState->numSetupActors);
    std::map<std::pair<int, int>, int> enemies;
    for (Actor* a = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; a != nullptr; a = a->next) {
        if (a->update == nullptr)
            continue;
        const Vec3f& home = a->home.pos;
        // A copy of a guest has no place in the list of the scene, so the place names it.
        for (int i = 0; i < count; i++) {
            const ActorEntry& entry = gPlayState->setupActorList[i];
            if ((entry.id & 0x1FFF) == a->id && std::abs(entry.pos.x - home.x) < 2 &&
                std::abs(entry.pos.z - home.z) < 2) {
                enemies[{ a->id, i }]++;
                if (mode == 6 && testFrame == 40)
                    Actor_Kill(a);
                break;
            }
        }
    }
    static std::set<int> placed;
    if (testFrame == 40) {
        placed.clear();
        for (auto& [key, number] : enemies)
            placed.insert(key.second);
    }
    if (mode == 6 && testFrame == 200) {
        for (int i : placed) {
            currentActorListIndex = i;
            Actor_SpawnEntry(&gPlayState->actorCtx, &gPlayState->setupActorList[i], gPlayState);
        }
        currentActorListIndex = -1;
    }
    if (testFrame % 20 == 0)
        for (auto& [key, number] : enemies)
            SPDLOG_INFO("[MMOnline] Test enemy {} {} frame {} count {}", key.first, key.second, testFrame, number);
}

// Debug saves only. Exercise an actual scene exit, the ranch practice layer and
// its return, the night invasion and the local player's sword controls.
void TestRanch(int mode) {
    auto* play = gPlayState;
    Player* player = GET_PLAYER(play);
    if (mode == 14 && play->sceneId == SCENE_30GYOSON) {
        if (testFrame == 10 && player->transformation == PLAYER_FORM_HUMAN) {
            INV_CONTENT(ITEM_MASK_BUNNY) = ITEM_MASK_BUNNY;
            SET_CUR_FORM_BTN_ITEM(EQUIP_SLOT_C_LEFT, ITEM_MASK_BUNNY);
            SET_CUR_FORM_BTN_SLOT(EQUIP_SLOT_C_LEFT, SLOT(ITEM_MASK_BUNNY));
            player->currentMask = gSaveContext.save.equippedMask = PLAYER_MASK_BUNNY;
        } else if (testFrame == 100) {
            if (player->transformation == PLAYER_FORM_HUMAN)
                player->currentMask = gSaveContext.save.equippedMask = PLAYER_MASK_NONE;
            SPDLOG_INFO("[MMOnline] Test water entry form {}", (int)player->transformation);
            player->actor.world.pos = { -1604, 80, 4673 };
            player->actor.prevPos = player->actor.home.pos = player->actor.world.pos;
            player->actor.velocity.y = -15;
        }
        if (testFrame % 10 == 0) {
            int own = 0, remote = 0;
            for (const auto& mark : play->footprintInfo) {
                if (mark.actor == &player->actor)
                    ++own;
                else if (mark.actor) {
                    const auto& clients = MMOnline::Instance->clients;
                    if (std::any_of(clients.begin(), clients.end(),
                                    [&](const auto& c) { return c.second.puppet == mark.actor; }))
                        ++remote;
                }
            }
            SPDLOG_INFO("[MMOnline] Test prints own {} remote {} floor {} at {} {} {}", own, remote,
                        player->floorSfxOffset, player->actor.world.pos.x, player->actor.world.pos.y,
                        player->actor.world.pos.z);
        }
        return;
    }
    if ((mode == 12 || mode == 13) && play->sceneId == SCENE_INISIE_BS) {
        if (mode == 13 && testFrame == 10) {
            CUR_FORM_EQUIP(EQUIP_SLOT_B) = ITEM_NONE;
            gSaveContext.buttonStatus[EQUIP_SLOT_B] = BTN_DISABLED;
            SPDLOG_INFO("[MMOnline] Test sword empty B");
        }
        if (player->meleeWeaponState > 0)
            SPDLOG_INFO("[MMOnline] Test sword swing {}", (int)player->meleeWeaponState);
        if (testFrame % 20 == 0 && !Play_InCsMode(play)) {
            SPDLOG_INFO("[MMOnline] Test sword press equip {} B {} status {} state {} cs {}",
                        GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SWORD), CUR_FORM_EQUIP(EQUIP_SLOT_B),
                        gSaveContext.buttonStatus[EQUIP_SLOT_B], player->stateFlags1, (int)player->csAction);
        }
        return;
    }
    if (play->sceneId != SCENE_F01)
        return;
    if (mode == 10 || mode == 11 || mode == 24 || mode == 25) {
        static bool reloaded = false;
        const bool testsFinish = mode >= 24;
        if (testsFinish && gSaveContext.save.entrance == ENTRANCE(ROMANI_RANCH, 6)) {
            if (testFrame % 10 == 0 && play->msgCtx.msgMode != MSGMODE_NONE && play->msgCtx.currentTextId == 0x3331)
                SPDLOG_INFO("[MMOnline] Test Romani reward dialogue");
            return;
        }
        if (testsFinish && gSaveContext.save.entrance == ENTRANCE(ROMANI_RANCH, 7)) {
            if (testFrame == 20 && CHECK_WEEKEVENTREG(WEEKEVENTREG_RECEIVED_ALIENS_BOTTLE))
                SPDLOG_INFO("[MMOnline] Test Romani reward finished");
            return;
        }
        gSaveContext.save.time = mode == 24 && testFrame >= 160 ? CLOCK_TIME(5, 16) : CLOCK_TIME(2, 45);
        gSaveContext.save.isNight = true;
        if (!reloaded && testFrame == 20) {
            reloaded = true;
            play->nextEntrance = ENTRANCE(ROMANI_RANCH, 0);
            play->transitionTrigger = TRANS_TRIGGER_START;
            play->transitionType = TRANS_TYPE_FADE_BLACK;
        }
        if (reloaded)
            TestThings(mode == 10 || mode == 24 ? 4 : 5);
        if (testsFinish && testFrame == 140)
            SPDLOG_INFO("[MMOnline] Test Ranch kills {}", (int)ALIEN_GET_KILL_COUNT());
        return;
    }
    for (Actor* a = play->actorCtx.actorLists[ACTORCAT_NPC].first; a; a = a->next) {
        if (a->id != ACTOR_EN_MA4 || !Active(a))
            continue;
        auto* r = (EnMa4*)a;
        if (testFrame % 20 == 0)
            SPDLOG_INFO("[MMOnline] Test practice layer {} spawn {} score {} talk {} frame {}",
                        Cutscene_GetSceneLayer(play), (int)play->curSpawn, r->poppedBalloonCounter,
                        player->talkActor == a && (player->stateFlags1 & PLAYER_STATE1_TALKING), testFrame);
        if (mode == 9 && !Cutscene_GetSceneLayer(play) && play->curSpawn == 0 && testFrame == 50) {
            EnMa4_SetupBeginHorsebackGame(r);
        }
        if (r->actionFunc == EnMa4_HorsebackGameWait && testFrame > 120 && testFrame % 6 == 0) {
            for (auto& [b, entry] : entries) {
                if (entry.kind == Kind::Balloon && !entry.broken && Active(b)) {
                    ((EnPoFusen*)b)->collider.base.acFlags |= AC_HIT;
                    b->colChkInfo.damageEffect = 0xF;
                    break;
                }
            }
        }
    }
}

// Without the mask the Gibdo that wants beans attacks. In mode 16 the player walks into it, in
// mode 18 they make it come from some steps away. In modes 15 and 17 they stand behind it and
// watch, in 17 with the mask. In modes 19 and 20 they hit it once from there.
void TestGibdoGrab(int mode) {
    Player* player = GET_PLAYER(gPlayState);
    if (mode == 17)
        WearGibdoMask();
    for (Actor* a = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; a != nullptr; a = a->next) {
        if (a->id != ACTOR_EN_TALK_GIBUD || EN_TALK_GIBUD_REQUESTED_ITEM_INDEX(a) != 1)
            continue;
        // It hears steps, so the player walks on the spot until it holds them or comes.
        const bool isHeld = player->stateFlags2 & PLAYER_STATE2_80;
        const bool provokes = mode == 16 || mode == 18;
        if (testFrame == 60 || (provokes && testFrame > 60 && testFrame < 85 && !isHeld)) {
            const f32 dist = mode == 16 ? 45 : mode == 18 ? 110 : -100;
            player->actor.world.pos.x = a->home.pos.x + dist * Math_SinS(a->home.rot.y);
            player->actor.world.pos.z = a->home.pos.z + dist * Math_CosS(a->home.rot.y);
            player->actor.prevPos = player->actor.world.pos;
        }
        if ((mode == 19 || mode == 20) && testFrame == 150) {
            static ColliderElement sword{};
            sword.atDmgInfo.dmgFlags = DMG_SWORD;
            ColliderCylinder& collider = ((EnTalkGibud*)a)->collider;
            collider.elem.acHitElem = &sword;
            collider.elem.acElemFlags |= ACELEM_HIT;
            collider.base.acFlags |= AC_HIT;
            a->colChkInfo.damage = 1;
            a->colChkInfo.damageEffect = 0xF;
        }
        if (testFrame % 5 == 0)
            SPDLOG_INFO("[MMOnline] Test Gibdo grab frame {} held {} HP {} at {:.0f} {:.0f} anim {:.0f} health {}",
                        testFrame, isHeld, gSaveContext.save.saveInfo.playerData.health, a->world.pos.x, a->world.pos.z,
                        ((EnTalkGibud*)a)->skelAnime.animLength, a->colChkInfo.health);
    }
}

// Two players in the Great Bay Temple. One turns a valve or stands on a moving part, and both
// write down where every part is, so the test can compare them.
void TestTemple(int mode) {
    if (gPlayState->sceneId != SCENE_SEA)
        return;
    Player* player = GET_PLAYER(gPlayState);
    const bool first = mode == 22;
    const int frame = ++testFrame;
    // Search in circles for a dry floor of this part, not at its edge, and stand on it.
    auto standOn = [&](Actor* part, f32 radius) {
        auto floorAt = [&](Vec3f probe) {
            CollisionPoly* poly = nullptr;
            s32 bgId = BGCHECK_SCENE;
            const f32 y = BgCheck_EntityRaycastFloor5(&gPlayState->colCtx, &poly, &bgId, &player->actor, &probe);
            return bgId == ((DynaPolyActor*)part)->bgId && poly != nullptr && poly->normal.y > 0x7000 ? y
                                                                                                      : BGCHECK_Y_MIN;
        };
        const Vec3f& at = part->world.pos;
        for (int i = 0; i < 40 * 16 * 3; i++) {
            const f32 r = radius + (i / 48) * 20;
            const f32 height = at.y + (i % 3 == 0 ? 60 : i % 3 == 1 ? 300 : 700);
            const Vec3f spot{ at.x + r * Math_SinS(i / 3 * 0x1000), height, at.z + r * Math_CosS(i / 3 * 0x1000) };
            const f32 y = floorAt(spot);
            bool isWide = y > BGCHECK_Y_MIN;
            for (int side = 0; side < 4; side++)
                isWide &= std::abs(floorAt({ spot.x + 25 * Math_SinS(side * 0x4000), height,
                                             spot.z + 25 * Math_CosS(side * 0x4000) }) -
                                   y) < 5;
            WaterBox* water;
            f32 surface;
            if (!isWide ||
                (BgCheck_GetWaterSurfaceNoBgId(gPlayState, &gPlayState->colCtx, spot.x, spot.z, &surface, &water) &&
                 surface > y - 5))
                continue;
            player->actor.world.pos = player->actor.prevPos = player->actor.home.pos = { spot.x, y + 2, spot.z };
            player->actor.velocity = gZeroVec3f;
            SPDLOG_INFO("[MMOnline] Test temple stands at {:.0f} {:.0f} {:.0f}", spot.x, y, spot.z);
            return;
        }
        SPDLOG_INFO("[MMOnline] Test temple found no floor");
    };
    if (frame % 10 == 0)
        SPDLOG_INFO("[MMOnline] Test temple camera {} frame {} at {:.0f} {:.0f} {:.0f} ground {} water {:.0f}",
                    CutsceneManager_GetCurrentCsId(), frame, player->actor.world.pos.x, player->actor.world.pos.y,
                    player->actor.world.pos.z, player->actor.bgCheckFlags & BGCHECKFLAG_GROUND,
                    player->actor.depthInWater);
    for (auto& [a, e] : entries) {
        if (!IsTemplePart(e.kind) || !Active(a))
            continue;
        auto* dyna = (DynaPolyActor*)a;
        float value = 0;
        int flag = -1;
        if (e.kind == Kind::Valve) {
            auto* valve = (BgDblueMovebg*)a;
            value = (u16)a->shape.rot.y;
            flag = valve->switchFlag;
            if (valve->switchFlag == 0x33 && frame == (first ? 60 : 400)) {
                SPDLOG_INFO("[MMOnline] Test temple push");
                dyna->pushForce = 1;
            }
        } else if (e.kind == Kind::Wheel || e.kind == Kind::Paddle) {
            value = (u16)WheelAngle(a);
            flag = e.kind == Kind::Paddle ? BGDBLUEBALANCE_GET_SWITCH_FLAG(a) : ((BgDblueMovebg*)a)->switchFlag;
            if (BGDBLUEMOVEBG_GET_F(a) == 6 && e.kind == Kind::Wheel && gPlayState->roomCtx.curRoom.num == 0 && first &&
                frame % 60 == 40) // the walls of the room push the player off after a while
                standOn(a, 100);
        } else if (e.kind == Kind::Seesaw) {
            auto* seesaw = (BgDblueBalance*)a;
            value = a->shape.rot.z;
            flag = BGDBLUEBALANCE_GET_SWITCH_FLAG(a);
            // The ice leaves no room to stand on the small platform, so only put the weight there.
            if (flag == 0x63 && first && frame >= 40 && seesaw->unk_160 != nullptr)
                DynaPolyActor_SetSwitchPressed(&seesaw->unk_160->dyna);
            if (flag == 0x63 && !first && frame == 250 && seesaw->unk_15C != nullptr)
                standOn(&seesaw->unk_15C->dyna.actor, 0);
        } else {
            value = ((BgDblueElevator*)a)->posOffset;
            flag = BG_DBLUE_ELEVATOR_GET_SWITCH_FLAG(a, 0);
            if (first && a->params == 0x60 && frame == 40)
                standOn(a, 0);
        }
        if (frame % 2 == 0)
            SPDLOG_INFO("[MMOnline] Test temple part {:x} {:x} flag {} value {:.1f} frame {}", a->id, (u16)a->params,
                        Flags_GetSwitch(gPlayState, flag) != 0, value, frame);
        // How far the players are above the part that carries them, here and as others see it.
        for (int part = 0; part < 3; part++) {
            Actor* floor = RidePart(a, e.kind, part);
            if (floor == nullptr)
                continue;
            if (OwnPlayerOn(*(DynaPolyActor*)floor))
                SPDLOG_INFO("[MMOnline] Test temple rides {:x} {:x} part {} above {:.1f} frame {}", a->id,
                            (u16)a->params, part, player->actor.world.pos.y - floor->world.pos.y, frame);
            for (const auto& [id, client] : MMOnline::Instance->clients)
                if (Here(id) && client.puppet != nullptr && client.rideShown && client.ride[6] == part &&
                    std::equal(e.key.begin(), e.key.end(), client.ride.begin()))
                    SPDLOG_INFO("[MMOnline] Test temple sees {:x} {:x} part {} above {:.1f} old {:.1f} frame {}", a->id,
                                (u16)a->params, part, client.puppet->world.pos.y - floor->world.pos.y,
                                Math_Vec3f_DistXYZ(const_cast<Vec3f*>(&client.posRot.pos), &client.puppet->world.pos),
                                frame);
        }
    }
    if (frame % 100 == 0)
        SPDLOG_INFO("[MMOnline] Test temple done {}", frame);
}

// The Song of Soaring on the inverted Stone Tower, from the moment that the player picked Clock Town.
void TestSoaring() {
    Player* player = GET_PLAYER(gPlayState);
    if (gPlayState->sceneId != SCENE_F41 || !Flags_GetSwitch(gPlayState, 0x14) || Play_InCsMode(gPlayState) ||
        ++testFrame != 100)
        return;
    SPDLOG_INFO("[MMOnline] Test soars away");
    gPlayState->msgCtx.ocarinaMode = OCARINA_MODE_WARP_TO_SOUTH_CLOCK_TOWN;
    Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_EN_TEST7, player->actor.world.pos.x, player->actor.world.pos.y,
                player->actor.world.pos.z, 0, 0, 0, OCARINA_MODE_WARP_TO_SOUTH_CLOCK_TOWN);
}

// The invasion with the clock of the server. 26: both players are there from the start. 28 leaves the
// ranch and comes back when the first aliens would have reached the barn. 29 stays and shoots them.
void TestInvasion(int mode) {
    static bool left = false, returned = false, over = false;
    auto* play = gPlayState;
    const auto& clients = MMOnline::Instance->clients;
    const bool together =
        std::any_of(clients.begin(), clients.end(), [](const auto& entry) { return Here(entry.first); });
    const int now = MMOnline_InvasionTime();
    auto travel = [&](u16 entrance) {
        play->nextEntrance = entrance;
        play->transitionTrigger = TRANS_TRIGGER_START;
        play->transitionType = TRANS_TYPE_FADE_BLACK;
    };
    testFrame++;
    if (play->transitionMode != TRANS_MODE_OFF || play->transitionTrigger != TRANS_TRIGGER_OFF)
        return;
    if (play->sceneId != SCENE_F01) {
        if (mode == 28 && left && !returned && now >= CLOCK_TIME(3, 55)) {
            returned = true;
            travel(ENTRANCE(ROMANI_RANCH, 0));
        }
        return;
    }
    if (gSaveContext.save.entrance == ENTRANCE(ROMANI_RANCH, 6)) {
        if (testFrame % 20 == 0)
            SPDLOG_INFO("[MMOnline] Test invasion defended {}",
                        !!CHECK_WEEKEVENTREG(WEEKEVENTREG_DEFENDED_AGAINST_ALIENS));
        return;
    }
    if (mode == 28 && !left && together && now < CLOCK_TIME(3, 50)) {
        left = true;
        return travel(ENTRANCE(TERMINA_FIELD, 0));
    }
    if (mode == 29 && !together && now >= CLOCK_TIME(3, 43) && now < CLOCK_TIME(3, 50)) {
        // Each of them once.
        for (auto& [a, e] : entries)
            if (e.kind == Kind::Alien && AlienPhase((EnInvadepoh*)a) == 1 &&
                ALIEN_GET_SPAWN_TIME_OFFSET(EN_INVADEPOH_GET_INDEX(a)) == 0)
                EnInvadepoh_Alien_SetupDamaged((EnInvadepoh*)a);
    }
    if (!together)
        return;
    if (mode >= 28 && now >= CLOCK_TIME(4, 22))
        over = true;
    if (over) {
        gSaveContext.save.time = CLOCK_TIME(5, 16);
        return;
    }
    std::array<std::string, 8> aliens;
    for (auto& [a, e] : entries) {
        const auto* alien = (EnInvadepoh*)a;
        if (e.kind == Kind::Alien && Active(a))
            aliens[EN_INVADEPOH_GET_INDEX(a)] = fmt::format("{}:{}:{:.1f}:{:.1f}", AlienPhase((EnInvadepoh*)a),
                                                            (int)ALIEN_GET_SPAWN_TIME_OFFSET(EN_INVADEPOH_GET_INDEX(a)),
                                                            alien->currentPos.x, alien->currentPos.z);
    }
    std::string all;
    for (const auto& alien : aliens)
        all += " " + (alien.empty() ? "-" : alien);
    SPDLOG_INFO("[MMOnline] Test invasion clock {} local {} active {} kills {} aliens{}", now,
                (int)gSaveContext.save.time, DefendsRanch(), (int)ALIEN_GET_KILL_COUNT(), all);
}

void TestStep(int mode) {
    if (mode == 21)
        return TestSoaring();
    if (mode >= 26 && mode <= 29)
        return TestInvasion(mode);
    auto& online = *MMOnline::Instance;
    if (std::none_of(online.clients.begin(), online.clients.end(), [](const auto& c) { return Here(c.first); }))
        return;
    if (mode == 22 || mode == 23)
        return TestTemple(mode);
    if (++testFrame % 100 == 0)
        SPDLOG_INFO("[MMOnline] Test frame {}", testFrame);
    if (mode >= 15 && mode <= 20)
        return TestGibdoGrab(mode);
    if (mode >= 8)
        return TestRanch(mode);
    if (mode >= 6)
        return TestDawn(mode);
    if (mode >= 3)
        return TestThings(mode);
    for (auto& [a, e] : entries) {
        if (!Active(a))
            continue;
        // Only wake the shooter for the frame that injects an offscreen contact.
        // Subsequent motion and every observer update use normal camera culling.
        if (mode == 1 && (testFrame == 30 || testFrame == 40 || testFrame == 70 || testFrame == 240))
            a->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
        if (testFrame == 5)
            SPDLOG_INFO("[MMOnline] Test actor {} kind {}", Json(e.key).dump(), (int)e.kind);
        if (mode == 1 && testFrame == 40 && e.kind == Kind::Guard && a->params == 0xea)
            TestArrow(a);
        if (testFrame % 20 != 0)
            continue;
        if (e.kind == Kind::Obstacle)
            SPDLOG_INFO("[MMOnline] Test obstacle {} {} {} frame {} whole {}", a->id, e.key[3], e.key[5], testFrame,
                        FindObstacle(a->id)->whole(a) >= 0);
        if (e.kind == Kind::Guard && a->params == 0xea) {
            SPDLOG_INFO("[MMOnline] Test patrol frame {} state {} x {:.1f} z {:.1f} master {}", testFrame,
                        GuardState((EnGe2*)a), a->world.pos.x, a->world.pos.z, online.IsEnemyRoomMaster());
        } else if (e.kind == Kind::Guard && a->params == 0x4ea) {
            SPDLOG_INFO("[MMOnline] Test stun frame {} state {}", testFrame, GuardState((EnGe2*)a));
        } else if (e.kind == Kind::Platform && a->params == 0x506) {
            SPDLOG_INFO("[MMOnline] Test bean frame {} phase {} x {:.1f} y {:.1f} z {:.1f}", testFrame,
                        Phase((ObjBean*)a), a->world.pos.x, a->world.pos.y, a->world.pos.z);
        } else if (e.kind == Kind::Sign) {
            SPDLOG_INFO("[MMOnline] Test sign frame {} parts {}", testFrame, ((EnKanban*)a)->partFlags);
        } else if (e.kind == Kind::Mine) {
            SPDLOG_INFO("[MMOnline] Test mine {} frame {} x {:.1f} y {:.1f} z {:.1f}", e.key[3], testFrame,
                        a->world.pos.x, a->world.pos.y, a->world.pos.z);
        }
    }
}

// An explosion, fire and light right at the obstacle. The few that wait for a song, a fight
// or other actors do what they do at the end of that.
void TestObstacle(Actor* a) {
    static ColliderElement hit{};
    static Actor bomb{};
    hit.atDmgInfo.dmgFlags = 0xFFFFFFFF;
    bomb.id = ACTOR_EN_BOM;
    bomb.world.pos = a->world.pos;
    auto strike = [](Collider& base) {
        base.ac = &bomb;
        base.acFlags |= AC_HIT;
    };
    auto cylinder = [&](ColliderCylinder& collider) {
        strike(collider.base);
        collider.elem.acHitElem = &hit;
    };
    auto tris = [&](ColliderTris& collider) {
        strike(collider.base);
        collider.elements[0].base.acElemFlags |= ACELEM_HIT;
        collider.elements[0].base.acHitElem = &hit;
    };
    a->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
    switch (a->id) {
        case ACTOR_OBJ_HUGEBOMBIWA:
            return cylinder(((ObjHugebombiwa*)a)->collider);
        case ACTOR_BG_ASTR_BOMBWALL:
            return tris(((BgAstrBombwall*)a)->collider);
        case ACTOR_BG_LAST_BWALL:
            return tris(((BgLastBwall*)a)->colliderTris);
        case ACTOR_BG_SPDWEB:
            return tris(((BgSpdweb*)a)->collider);
        case ACTOR_OBJ_SPIDERTENT:
            return tris(((ObjSpidertent*)a)->collider);
        case ACTOR_BG_HAKA_BOMBWALL:
            return cylinder(((BgHakaBombwall*)a)->collider);
        case ACTOR_BG_HAKUGIN_BOMBWALL:
            return cylinder(((BgHakuginBombwall*)a)->collider);
        case ACTOR_BG_IKANA_BOMBWALL:
            return cylinder(((BgIkanaBombwall*)a)->collider);
        case ACTOR_BG_KIN2_BOMBWALL:
            return cylinder(((BgKin2Bombwall*)a)->collider);
        case ACTOR_BG_IKNINSIDE:
            return cylinder(((BgIkninside*)a)->collider);
        case ACTOR_BG_DKJAIL_IVY:
            return cylinder(((BgDkjailIvy*)a)->collider);
        case ACTOR_OBJ_LIGHTBLOCK:
            return cylinder(((ObjLightblock*)a)->collider);
        case ACTOR_BG_KIN2_FENCE:
            ((BgKin2Fence*)a)->masksHit = 6;
            return strike(((BgKin2Fence*)a)->collider.base);
        case ACTOR_OBJ_HAKAISI:
            ((ObjHakaisi*)a)->unk_198 = 1;
            a->colChkInfo.health = 0;
            return;
        case ACTOR_EN_RAF:
            return EnRaf_Explode((EnRaf*)a, gPlayState);
        case ACTOR_OBJ_BIGICICLE:
            Flags_SetSwitch(gPlayState, OBJBIGICLE_GET_SWITCH_FLAG(a));
            ((ObjBigicicle*)a)->actionFunc = func_80AE939C;
            return;
        case ACTOR_EN_HIDDEN_NUTS:
            Flags_SetSwitch(gPlayState, ((EnHiddenNuts*)a)->switchFlag);
            return;
    }
}

// Feed the same inputs as the native collision handlers, never the network
// callbacks. Mode 1 interacts, mode 2 observes, and both are off by default.
void TestInput(Actor* a, Entry& e) {
    static ColliderElement sword{};
    static Actor water{};
    sword.atDmgInfo.dmgFlags = DMG_SWORD;
    water.id = ACTOR_OBJ_AQUA;
    if (e.kind == Kind::Guard && a->params == 0x4ea && testFrame == 50) {
        static ColliderElement nut{};
        nut.atDmgInfo.dmgFlags = DMG_DEKU_NUT;
        auto& collider = ((EnGe2*)a)->collider;
        collider.base.ac = &GET_PLAYER(gPlayState)->actor;
        collider.base.acFlags |= AC_HIT;
        collider.elem.acHitElem = &nut;
    }
    if (e.kind == Kind::Obstacle && testFrame == 40 && FindObstacle(a->id)->whole(a) >= 0)
        TestObstacle(a);
    if (e.kind == Kind::Wood && testFrame == 40)
        a->home.rot.z = 1;
    if (e.kind == Kind::Mine && e.key[3] == 1560) {
        auto* m = (ObjMine*)a;
        if (testFrame == 30) {
            m->collider.base.ac = &GET_PLAYER(gPlayState)->actor;
            m->collider.base.acFlags |= AC_HIT;
            m->collider.elements[0].base.acHitElem = &sword;
        }
        if (testFrame == 70)
            m->collider.base.ocFlags2 |= OC2_HIT_PLAYER;
    }
    if (e.kind == Kind::Sign && testFrame == 40) {
        auto* s = (EnKanban*)a;
        s->collider.base.acFlags |= AC_HIT;
        s->collider.base.ac = &GET_PLAYER(gPlayState)->actor;
        s->collider.elem.acHitElem = &sword;
    }
    if (e.kind == Kind::Piece && testFrame == 100) {
        auto* piece = (EnKanban*)a;
        piece->actionState = ENKANBAN_REPAIR;
        piece->bounceX = 1;
    }
    if (e.kind == Kind::Soil && a->params == 0x4305) {
        auto* b = (ObjBean*)a;
        if (testFrame == 20) {
            Flags_SetSwitch(gPlayState, OBJBEAN_GET_SWITCH_FLAG_2(a, 0));
            func_809383B4(b);
        }
        if (testFrame == 160) {
            b->collider.base.ac = &water;
            b->collider.base.acFlags |= AC_HIT;
        }
    }
    if (e.kind == Kind::Platform && a->params == 0x506 && testFrame == 240)
        DynaPolyActor_SetPlayerOnTop(&((ObjBean*)a)->dyna);
}

} // namespace

void RegisterHooks() {
    CVarRegisterInteger(DebugTest, 0);
    COND_HOOK(OnGameStateMainStart, true, []() {
        if (gPlayState && gSaveContext.fileNum >= 0xFE && gSaveContext.save.entrance == ENTRANCE(ROMANI_RANCH, 6)) {
            const int mode = CVarGetInteger(DebugTest, 0);
            if ((mode == 24 || mode == 25) && gPlayState->state.frames % 5 == 0 &&
                (gPlayState->msgCtx.currentTextId != 0x3331 || testFrame > 50)) {
                CONTROLLER1(&gPlayState->state)->press.button |= BTN_A;
            }
        }
        if (gPlayState && gPlayState->sceneId == SCENE_30GYOSON && gSaveContext.fileNum >= 0xFE &&
            CVarGetInteger(DebugTest, 0) == 14 && testFrame > 10 && testFrame < 85) {
            Input* input = CONTROLLER1(&gPlayState->state);
            input->cur.stick_y = input->rel.stick_y = 60;
        }
        if (gPlayState && gPlayState->sceneId == SCENE_REDEAD && gSaveContext.fileNum >= 0xFE &&
            GET_PLAYER(gPlayState)) {
            const int test = CVarGetInteger(DebugTest, 0);
            Input* input = CONTROLLER1(&gPlayState->state);
            if (test == 4 || test == 5)
                PressForGibdo(input, test);
            if ((test == 16 || test == 18) && testFrame > 60 && testFrame < 85)
                input->cur.stick_y = input->rel.stick_y = 60;
        }
        if (!gPlayState || gPlayState->sceneId != SCENE_INISIE_BS || !MMOnline::Instance ||
            !MMOnline::Instance->isConnected || !MMOnline::Instance->IsSaveLoaded())
            return;
        Player* p = GET_PLAYER(gPlayState);
        if (!p)
            return;
        Input* input = CONTROLLER1(&gPlayState->state);
        int mode = CVarGetInteger(DebugTest, 0);
        if (gSaveContext.fileNum >= 0xFE && (mode == 12 || mode == 13) && testFrame > 0 && testFrame % 20 == 0 &&
            !Play_InCsMode(gPlayState)) {
            input->press.button |= BTN_B;
            input->cur.button |= BTN_B;
        }
        if (input->press.button & BTN_B)
            SPDLOG_INFO("[MMOnline] Twinmold B press, sword {} B {} status {}/{} form {} mask {} state {:#x} "
                        "cs {} item {} melee {}",
                        GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SWORD), CUR_FORM_EQUIP(EQUIP_SLOT_B),
                        gSaveContext.buttonStatus[EQUIP_SLOT_B], gSaveContext.bButtonStatus, p->transformation,
                        p->currentMask, p->stateFlags1, (int)p->csAction, p->heldItemAction, p->meleeWeaponState);
    });
    COND_ID_HOOK(OnActorEntryHalfDaysBits, ACTOR_EN_INVADEPOH, true, [](ActorEntry* entry, s32* halfDaysBits) {
        if (!MMOnline::Instance || !MMOnline::Instance->isConnected ||
            gSaveContext.save.entrance != ENTRANCE(ROMANI_RANCH, 6) ||
            !CHECK_WEEKEVENTREG(WEEKEVENTREG_DEFENDED_AGAINST_ALIENS)) {
            return;
        }
        const int type = EN_INVADEPOH_GET_TYPE(entry);
        if (type == EN_INVADEPOH_TYPE_ROMANI_REWARD || type == EN_INVADEPOH_TYPE_INVASION_HANDLER) {
            // The room clock can cross dawn before a player finishes the reward scene.
            *halfDaysBits = HALFDAYBIT_ALL;
        }
    });
    COND_HOOK(OnActorInit, true, [](Actor* a) { Track(a); });
    COND_HOOK(OnActorDestroy, true, [](Actor* a) {
        if (testFrame && entries.contains(a) && entries.at(a).broken)
            SPDLOG_INFO("[MMOnline] Test removed {}", Json(entries.at(a).key).dump());
        if (entries.contains(a) && entries.at(a).kind == Kind::RanchInvasion)
            invasionWait = {};
        entries.erase(a);
    });
    COND_HOOK(OnSceneInit, true, [](s8, s8) {
        room = -1;
        testFrame = 0;
        MMOnline_TakePlayerEffects();
    });
}

void Disconnect() {
    room = -1;
    removed.clear();
    for (auto& [a, e] : entries) {
        e.pending.clear();
        e.ridePending = false;
        e.awakeUntil = 0;
        e.received = 0;
        e.grace = 0;
        e.motion = {};
        e.turnLeft = 0;
        e.weights.clear();
        e.ownWeight = {};
    }
}

void ReadEvent(const Json& row, unsigned sender) {
    if (!MMOnline::Instance->IsSaveLoaded() || !Here(sender))
        return;
    CheckRoom();
    Read(row, sender, false);
}

void ReadSnapshot(const Json& rows, unsigned sender) {
    if (!rows.is_array() || rows.size() > 256 || !MMOnline::Instance->IsSaveLoaded() || !Here(sender))
        return;
    CheckRoom();
    if (invasionWait.waits)
        LearnInvasion(rows);
    for (const auto& row : rows)
        Read(row, sender, true);
}

bool DefendsRanch() {
    return gPlayState != nullptr && gPlayState->sceneId == SCENE_F01 && EnInvadepoh_IsInvasionActive();
}

bool FollowsInvasion() {
    if (gPlayState == nullptr || gPlayState->sceneId != SCENE_F01 || EnInvadepoh_IsInvasionActive())
        return false;
    const auto& clients = MMOnline::Instance->clients;
    return std::any_of(clients.begin(), clients.end(),
                       [](const auto& entry) { return Here(entry.first) && entry.second.defendsRanch; });
}

void AddToPayload(Json& payload) {
    CheckRoom();
    const bool refresh = (tick++ % 10) == 0;
    auto rows = Json::array();
    if (refresh)
        for (const auto& key : removed)
            rows.push_back(Json::array({ key, "break" }));
    for (auto& [a, e] : entries) {
        if (!Active(a) || e.broken)
            continue;
        if (IsTemplePart(e.kind)) {
            if (e.kind != Kind::Valve && std::exchange(e.ran, false) && MMOnline_SharesWorld())
                rows.push_back(TempleRow(a, e));
        } else if (e.kind == Kind::Balloon) {
            auto* b = (EnPoFusen*)a;
            rows.push_back(Json::array({ e.key, "bob", b->randScaleChange, b->randYRotChange, a->shape.rot.y }));
        } else if (e.kind == Kind::RanchInvasion && e.ranchResult != 0) {
            rows.push_back(Json::array({ e.key, "ranchResult", e.ranchResult }));
        } else if (e.kind == Kind::Alien) {
            int phase = AlienPhase((EnInvadepoh*)a);
            if (phase && EnInvadepoh_IsInvasionActive())
                rows.push_back(
                    Json::array({ e.key, "alien", phase, ALIEN_GET_SPAWN_TIME_OFFSET(EN_INVADEPOH_GET_INDEX(a)),
                                  ALIEN_GET_KILL_COUNT() }));
        } else if (e.kind == Kind::Chick) {
            auto* chick = (EnNwc*)a;
            if (!chick->grog || chick->actionFunc == EnNwc_LoadNiwSkeleton)
                continue;
            const auto& counts = chick->grog->actor.home.rot;
            const int order = chick->state == NWC_STATE_FOLLOWING ? a->home.rot.z : 0;
            rows.push_back(Json::array({ e.key, "flock", Position(a->world.pos), a->shape.rot.y, order, counts.z,
                                         counts.x, order ? chick->transformTimer : 0 }));
        } else if (e.kind == Kind::Guard && GuardState((EnGe2*)a)) {
            rows.push_back(GuardRow(a, e));
        } else if (e.kind == Kind::Flower && ((BgNumaHana*)a)->actionFunc == BgNumaHana_OpenedIdle) {
            rows.push_back(Json::array({ e.key, "spin", a->shape.rot.y }));
        } else if (e.kind == Kind::Boat) {
            auto* b = (ObjBoat*)a;
            rows.push_back(Json::array({ e.key, "boat", Position(a->world.pos), b->curPointIndex, b->direction,
                                         b->timer, b->angle, a->shape.rot.y, a->speed }));
        } else if (e.kind == Kind::Trap && ((EnTuboTrap*)a)->actionFunc != EnTuboTrap_Idle) {
            auto* t = (EnTuboTrap*)a;
            rows.push_back(
                Json::array({ e.key, "lift", t->targetHeight, Position(a->world.pos),
                              t->actionFunc == EnTuboTrap_FlyAtPlayer, a->world.rot.y, a->velocity.y, a->gravity }));
        } else if (e.kind == Kind::Lily) {
            auto* lily = (BgLotus*)a;
            if (lily->actionFunc == func_80AD6B68)
                rows.push_back(Json::array({ e.key, "hidden", lily->unk166 }));
            else if (lily->actionFunc == func_80AD68DC && (!a->params || refresh))
                rows.push_back(Json::array({ e.key, "float", a->world.rot.y, a->params ? 96 : lily->unk168 }));
        } else if (e.kind == Kind::Boulder && !BoulderGone((EnGoroiwa*)a)) {
            auto* b = (EnGoroiwa*)a;
            rows.push_back(Json::array({ e.key, "roll", Position(a->world.pos), b->unk_1D6, b->unk_1D8, b->unk_1DA,
                                         a->scale.x, BoulderRolls(b), MMOnline::Instance->roundTripMs }));
        } else if (e.kind == Kind::Ice) {
            auto* ice = (ObjDriftice*)a;
            rows.push_back(
                Json::array({ e.key, "drift", Position(a->world.pos), ice->unk_164, ice->unk_168, IceMode(ice) }));
        } else if (e.kind == Kind::Chandelier) {
            auto* chandelier = (ObjChan*)a;
            rows.push_back(Json::array({ e.key, "turn", chandelier->rotation, chandelier->rotationSpeed,
                                         chandelier->unk1D4, chandelier->unk1D0, e.pots }));
        } else if (e.kind == Kind::Field && refresh && !e.mown.empty()) {
            // A part at a time, for a player who comes later.
            std::vector<int> blades;
            auto it = e.mown.lower_bound(e.nextMown);
            for (; it != e.mown.end() && blades.size() < MAX_BLADES; ++it)
                blades.push_back(*it);
            e.nextMown = it == e.mown.end() ? 0 : *it;
            rows.push_back(BladeRow((ObjGrass*)a, e, blades));
        } else if (e.kind == Kind::Mine && OBJMINE_GET_TYPE(a) == OBJMINE_TYPE_WATER && OBJMINE_GET_LINK_COUNT(a)) {
            rows.push_back(Json::array({ e.key, "mine", Position(a->world.pos) }));
        } else if (e.kind == Kind::Sign && refresh) {
            rows.push_back(Json::array({ e.key, e.repairing ? "repair" : "sign", e.cuts }));
        } else if (e.kind == Kind::Piece && ((EnKanban*)a)->actionState != ENKANBAN_REPAIR) {
            auto it = entries.find(a->parent);
            if (it != entries.end() && it->second.kind == Kind::Sign)
                rows.push_back(Json::array(
                    { it->second.key, "piece", ((EnKanban*)a)->partFlags, Position(a->world.pos), a->shape.rot.y }));
        } else if (e.kind == Kind::Soil && refresh && (((ObjBean*)a)->unk_1FE & 4)) {
            rows.push_back(Json::array({ e.key, "sprout" }));
        } else if (e.kind == Kind::Platform) {
            auto* b = (ObjBean*)a;
            int phase = Phase(b);
            if (phase)
                rows.push_back(Json::array({ e.key, "platform", phase, Position(b->unk_1BC), b->unk_1DA, a->speed,
                                             b->unk_1AC, b->unk_1AE, b->unk_1B0 }));
        }
    }
    if (!rows.empty())
        payload["environment"] = std::move(rows);
}

void AddRide(Json& payload) {
    Actor& player = GET_PLAYER(gPlayState)->actor;
    if (!(player.bgCheckFlags & BGCHECKFLAG_GROUND) || player.floorBgId == BGCHECK_SCENE || !MMOnline_SharesWorld())
        return;
    auto* floor = (Actor*)DynaPoly_GetActor(&gPlayState->colCtx, player.floorBgId);
    if (floor == nullptr)
        return;
    for (const auto& [a, e] : entries) {
        if (!IsTemplePart(e.kind) || !Active(a))
            continue;
        for (int part = 0; part < 3; part++) {
            if (RidePart(a, e.kind, part) != floor)
                continue;
            MtxF matrix, inverse;
            PartMatrix(floor, &matrix);
            if (SkinMatrix_Invert(&matrix, &inverse) == 2)
                return;
            Vec3f place;
            SkinMatrix_Vec3fMtxFMultXYZ(&inverse, &player.world.pos, &place);
            payload["ride"] = Json::array({ e.key, part, Position(place) });
            return;
        }
    }
}

void ReadRide(const Json& payload, MMOnlineClientState& client) {
    client.isRiding = false;
    auto it = payload.find("ride");
    if (it == payload.end() || !it->is_array() || it->size() != 3 || !(*it)[0].is_array() || (*it)[0].size() != 6 ||
        !Integer((*it)[1], 0, 2))
        return;
    std::array<int, 7> ride;
    for (size_t i = 0; i < 6; i++) {
        if (!Integer((*it)[0][i], -32768, 32767))
            return;
        ride[i] = (*it)[0][i].get<int>();
    }
    ride[6] = (*it)[1].get<int>();
    Vec3f place;
    if (!ReadPosition((*it)[2], place))
        return;
    if (ride != client.ride) {
        client.ride = ride;
        client.rideMotion = {};
    }
    client.isRiding = true;
    client.ridePos = place;
    client.rideMotion.Push(place, RemoteMotion::Now());
}

Vec3f PlaceRider(MMOnlineClientState& client, const Vec3f& from, const Vec3f& pos) {
    Actor* part = nullptr;
    if (client.isRiding && MMOnline_SharesWorld() && client.sceneNum == gPlayState->sceneId) {
        for (const auto& [a, e] : entries) {
            if (std::equal(e.key.begin(), e.key.end(), client.ride.begin()) && Active(a)) {
                part = RidePart(a, e.kind, client.ride[6]);
                break;
            }
        }
    }
    Vec3f place = pos;
    if (part != nullptr) {
        client.rideShownPos = client.rideMotion.Position(client.rideShown ? client.rideShownPos : client.ridePos,
                                                         client.ridePos, RemoteMotion::Now());
        MtxF matrix;
        PartMatrix(part, &matrix);
        SkinMatrix_Vec3fMtxFMultXYZ(&matrix, &client.rideShownPos, &place);
    }
    if ((part != nullptr) != client.rideShown) {
        // It steps on or off. The two places differ a little, so walk over to the other one.
        client.rideShown = part != nullptr;
        client.rideGap = { from.x - place.x, from.y - place.y, from.z - place.z };
        if (Math3D_Vec3fMagnitude(&client.rideGap) > 150.0f)
            client.rideGap = {};
    }
    Math_Vec3f_Scale(&client.rideGap, 0.7f);
    Math_Vec3f_Sum(&place, &client.rideGap, &place);
    return place;
}

extern "C" s32 MMOnline_RanchResult(Actor* actor) {
    const auto it = entries.find(actor);
    if (it != entries.end() && it->second.ranchResult != 0)
        return it->second.ranchResult;
    return RunsAlienRespawns() ? 0 : -1;
}

extern "C" void MMOnline_SendRanchResult(Actor* actor, s32 result) {
    auto it = entries.find(actor);
    if (it == entries.end() || !MMOnline::Instance || !MMOnline::Instance->isConnected)
        return;
    it->second.ranchResult = result;
    Send(Json::array({ it->second.key, "ranchResult", result }));
}

extern "C" s32 MMOnline_StartInvasionWait(void) {
    invasionWait = {};
    const auto* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected || online->ownClientId == 0)
        return false;
    // The room is not checked: the scene is still loading here.
    invasionWait.waits = std::any_of(online->clients.begin(), online->clients.end(), [&](const auto& entry) {
        const auto& client = entry.second;
        return entry.first != online->ownClientId && client.online && client.isSaveLoaded &&
               client.sceneNum == SCENE_F01;
    });
    if (invasionWait.waits)
        MMO_DEBUG_LOG("[MMOnline] Late for the invasion, waits for the spawn times of the others");
    return invasionWait.waits;
}

extern "C" s32 MMOnline_WaitsForInvasion(void) {
    return invasionWait.waits;
}

extern "C" s32 MMOnline_PollInvasionWait(void) {
    const auto* online = MMOnline::Instance;
    const int64_t now = RemoteMotion::Now();
    if (invasionWait.learned) {
        MMO_DEBUG_LOG("[MMOnline] Joins the invasion with {} kills", (int)ALIEN_GET_KILL_COUNT());
        invasionWait = {};
        return 1;
    }
    // Counted from the first frame, so a slow scene load does not use it up. As long as
    // somebody defends the ranch there is something to wait for: they can be in a menu.
    if (invasionWait.until == 0 || (online != nullptr && online->isConnected && FollowsInvasion()))
        invasionWait.until = now + INVASION_WAIT_MS;
    if (now < invasionWait.until)
        return 0;
    MMO_DEBUG_LOG("[MMOnline] Nobody defends the ranch any more");
    invasionWait = {};
    return -1;
}

extern "C" s32 MMOnline_AlienRecordsKill(void) {
    return RunsAlienRespawns();
}

extern "C" s32 MMOnline_AlienCanRespawn(Actor* actor) {
    auto it = entries.find(actor);
    if (it == entries.end())
        return true;
    const int index = EN_INVADEPOH_GET_INDEX(actor);
    if (it->second.alienDeathSpawn != (int)ALIEN_GET_SPAWN_TIME_OFFSET(index))
        return true;
    if (!RunsAlienRespawns())
        return false;
    // If the old room master left during this death, finish scheduling it here.
    EnInvadepoh_Alien_SetRespawnTime(index);
    EnInvadepoh_Alien_AddKill();
    it->second.alienDeathSpawn = -1;
    return false;
}

bool GuardLocked(Actor* a) {
    if (a->id != ACTOR_EN_GE2)
        return false;
    auto it = entries.find(a);
    return it != entries.end() && (GuardState((EnGe2*)a) || it->second.grace);
}

void Before(Actor* a) {
    auto it = entries.find(a);
    if (it == entries.end() || !Active(a))
        return;
    auto& e = it->second;
    if (e.grace)
        --e.grace;
    if (e.kind == Kind::Alien) {
        auto* alien = (EnInvadepoh*)a;
        e.before = AlienPhase(alien) == 1 && (alien->collider.base.acFlags & AC_HIT);
    } else if (e.kind == Kind::Boat) {
        e.before = ((ObjBoat*)a)->timer;
        if (e.ridePending) {
            DynaPolyActor_SetPlayerOnTop(&((ObjBoat*)a)->dyna);
            e.ridePending = false;
            e.before = 1;
        }
    } else if (e.kind == Kind::Trap) {
        e.before = ((EnTuboTrap*)a)->actionFunc == EnTuboTrap_Idle;
        if (testFrame == 40 && a->home.pos.x == -1440 && CVarGetInteger(DebugTest, 0) == 5) {
            a->xzDistToPlayer = 50;
            a->playerHeightRel = 0;
            GET_PLAYER(gPlayState)->actor.world.pos.y = a->world.pos.y;
        }
        if (!e.before && Here(e.target))
            a->yawTowardsPlayer = Math_Vec3f_Yaw(&a->world.pos, &MMOnline::Instance->clients.at(e.target).posRot.pos);
    }
    if (testFrame && CVarGetInteger(DebugTest, 0) == 1)
        TestInput(a, e);
    switch (e.kind) {
        case Kind::Guard:
            e.before = GuardState((EnGe2*)a);
            if (!e.before && (((EnGe2*)a)->collider.base.acFlags & AC_HIT) && CVarGetInteger(DebugTest, 0)) {
                auto* hit = ((EnGe2*)a)->collider.base.ac;
                SPDLOG_INFO("[MMOnline] Test guard AC_HIT {} attacker {}", a->params, hit ? (int)hit->id : -1);
            }
            break;
        case Kind::Sign:
            e.before = ((EnKanban*)a)->partFlags;
            e.replay = false;
            break;
        case Kind::Mine:
            e.before = ((ObjMine*)a)->collider.base.acFlags & AC_HIT;
            break;
        case Kind::Pillar:
            e.before = ((BgIkanaDharma*)a)->actionFunc == BgIkanaDharma_WaitForHit;
            break;
        case Kind::Bubble:
            e.before = ((EnElfbub*)a)->actionFunc != EnElfbub_Pop;
            break;
        case Kind::Icicle:
            e.before = ((BgIcicle*)a)->actionFunc == BgIcicle_Wait;
            break;
        case Kind::Lily:
            e.before = ((BgLotus*)a)->actionFunc == func_80AD68DC;
            break;
        case Kind::Boulder:
            e.before = BoulderRolls((EnGoroiwa*)a) && (((EnGoroiwa*)a)->collider.base.atFlags & AT_HIT);
            break;
        case Kind::Spider:
            e.before = a->colChkInfo.health;
            break;
        case Kind::Mirror: {
            auto* mirror = (BgIkanaMirror*)a;
            const int64_t now = RemoteMotion::Now();
            // Light on the mirror here goes to the others. Theirs must not come back from here.
            if ((mirror->mirrorCollider.base.acFlags & AC_HIT) && now - e.received >= LIGHT_MS / 3) {
                e.received = now;
                Send(Json::array({ e.key, "light" }));
            }
            if (e.awakeUntil > now && mirror->actionFunc == BgIkanaMirror_Wait)
                mirror->mirrorCollider.base.acFlags |= AC_HIT;
            break;
        }
        case Kind::Platform:
            e.before = Phase((ObjBean*)a);
            break;
        case Kind::Valve:
            e.before = BgDblueMovebg_GetPushDirection((BgDblueMovebg*)a);
            break;
        case Kind::Seesaw:
            if (MMOnline_SharesWorld())
                ShareWeight((BgDblueBalance*)a, e);
            break;
        case Kind::Soil:
            e.before = ((ObjBean*)a)->unk_1FE & 4;
            break;
        default:
            break;
    }
}

void After(Actor* a) {
    auto it = entries.find(a);
    if (it != entries.end() && it->second.kind == Kind::Trap && !a->update && !it->second.broken) {
        MarkBroken(it->second);
        Send(Json::array({ it->second.key, "break" }));
    }
    if (it == entries.end() || !Active(a) || it->second.broken)
        return;
    auto& e = it->second;
    if (IsTemplePart(e.kind)) {
        e.ran = true;
        if (MMOnline_SharesWorld())
            MoveTemplePart(a, e);
        return;
    }
    switch (e.kind) {
        case Kind::Balloon:
            if (((EnPoFusen*)a)->actionFunc == EnPoFusen_Pop) {
                MarkBroken(e);
                Send(Json::array({ e.key, "break" }));
            }
            break;
        case Kind::Alien:
            if (e.before && AlienPhase((EnInvadepoh*)a) == 2 && EnInvadepoh_IsInvasionActive()) {
                e.alienDeathSpawn = ALIEN_GET_SPAWN_TIME_OFFSET(EN_INVADEPOH_GET_INDEX(a));
                Send(Json::array({ e.key, "alien", e.alienDeathSpawn }));
            }
            break;
        case Kind::Chick:
            if (Following(e))
                a->world.pos = e.motion.Position(a->world.pos, e.latest, RemoteMotion::Now());
            break;
        case Kind::Guard:
            if (!e.before && GuardState((EnGe2*)a)) {
                ((EnGe2*)a)->collider.base.acFlags &= ~AC_HIT;
                Send(GuardRow(a, e));
            } else if (e.before && !GuardState((EnGe2*)a)) {
                e.grace = 5;
            }
            break;
        case Kind::Wood:
            if (Breaking(a)) {
                MarkBroken(e);
                Send(Json::array({ e.key, "break" }));
            }
            break;
        case Kind::Mine: {
            auto* m = (ObjMine*)a;
            if (m->actionFunc == ObjMine_Explode) {
                MarkBroken(e);
                Send(Json::array({ e.key, "break" }));
            } else if (OBJMINE_GET_TYPE(a) == OBJMINE_TYPE_AIR) {
                if (e.before && OBJMINE_GET_LINK_COUNT(a))
                    Send(Json::array({ e.key, "swing", m->chain.air.knockbackAngle }));
            } else if (e.before && OBJMINE_GET_LINK_COUNT(a)) {
                e.awakeUntil = RemoteMotion::Now() + 4000;
                Send(Json::array({ e.key, "push", Position(m->chain.water.knockbackDir) }));
            } else if (Following(e))
                FollowMine(m, e);
            break;
        }
        case Kind::Pillar:
            if (e.before && ((BgIkanaDharma*)a)->actionFunc != BgIkanaDharma_WaitForHit) {
                MarkBroken(e);
                Send(Json::array({ e.key, "break", a->world.rot.y }));
            }
            break;
        case Kind::Bubble:
            if (e.before && ((EnElfbub*)a)->actionFunc == EnElfbub_Pop) {
                MarkBroken(e);
                Send(Json::array({ e.key, "break" }));
            }
            break;
        case Kind::Spider:
            if (e.before && a->colChkInfo.health == 0) {
                MarkBroken(e);
                Send(Json::array({ e.key, "break" }));
            }
            break;
        case Kind::Icicle:
            if (e.before && ((BgIcicle*)a)->actionFunc == BgIcicle_Shiver)
                Send(Json::array({ e.key, "fall" }));
            break;
        case Kind::Lily:
            if (e.before && ((BgLotus*)a)->actionFunc == func_80AD6A88) {
                e.grace = 8;
                Send(Json::array({ e.key, "sink" }));
            }
            break;
        case Kind::Chandelier: {
            const int pots = Pots((ObjChan*)a);
            for (int i = 0; i < 5; i++) {
                if (!(pots & (1 << i)) && (e.pots & (1 << i))) {
                    e.grace = 20;
                    Send(Json::array({ e.key, "pot", i }));
                }
            }
            e.pots = pots;
            break;
        }
        case Kind::Field: {
            auto* field = (ObjGrass*)a;
            std::vector<int> blades;
            EachBlade(field, [&](int index, const ObjGrassElement& blade) {
                if ((blade.flags & OBJ_GRASS_ELEM_REMOVED) && blades.size() < MAX_BLADES && e.mown.insert(index).second)
                    blades.push_back(index);
            });
            if (!blades.empty())
                Send(BladeRow(field, e, blades));
            break;
        }
        case Kind::Boulder: {
            auto* b = (EnGoroiwa*)a;
            if (BoulderGone(b)) {
                MarkBroken(e);
                Send(Json::array({ e.key, "break" }));
            } else if (e.before && (b->actionFunc == func_80941F10 || b->actionFunc == func_80941E28)) {
                // What the room master sent before it knew must not take it back.
                e.grace = 20;
                e.received = 0;
                Send(Json::array({ e.key, "hit", b->unk_1D6, b->unk_1D8, b->unk_1DA }));
            } else if (Following(e)) {
                // Predict along the current segment only. At the end the boulder
                // may shatter or restart, so wait for the master's next segment.
                const Vec3s& end = b->pathPoints[b->unk_1D8];
                bool rolling = BoulderRolls(b) && SQ(e.latest.x - end.x) + SQ(e.latest.z - end.z) > SQ(50.0f);
                a->world.pos = e.motion.Position(a->world.pos, e.latest, RemoteMotion::Now(), rolling ? e.travelMs : 0);
            }
            break;
        }
        case Kind::Trap:
            if (e.before && ((EnTuboTrap*)a)->actionFunc != EnTuboTrap_Idle)
                Send(Json::array({ e.key, "lift", ((EnTuboTrap*)a)->targetHeight }));
            if (Following(e)) {
                a->world.pos = e.motion.Position(a->world.pos, e.latest, RemoteMotion::Now());
                Collider_UpdateCylinder(a, &((EnTuboTrap*)a)->collider);
            }
            break;
        case Kind::Boat:
            if (!e.before && ((ObjBoat*)a)->timer == 60) {
                Send(Json::array({ e.key, "board" }));
                e.grace = 6;
                e.received = 0;
            }
            [[fallthrough]];
        case Kind::Ice:
            if (Following(e))
                a->world.pos = e.motion.Position(a->world.pos, e.latest, RemoteMotion::Now());
            break;
        case Kind::Sign: {
            auto* s = (EnKanban*)a;
            if (s->partFlags == 0xffff) {
                if (e.repairing || !e.cuts.empty())
                    e.grace = 10;
                e.cuts.clear();
                e.repairing = false;
            } else if (e.before & ~s->partFlags) {
                e.cuts.push_back(s->cutType);
                if (!e.replay) {
                    e.grace = 20;
                    Send(Json::array({ e.key, "cut", s->cutType }));
                }
            }
            break;
        }
        case Kind::Piece: {
            if (((EnKanban*)a)->actionState == ENKANBAN_REPAIR) {
                auto parent = entries.find(a->parent);
                if (parent != entries.end() && !parent->second.repairing) {
                    Repair(a->parent, parent->second);
                    Send(Json::array({ parent->second.key, "repair" }));
                }
            } else if (Following(e))
                a->world.pos = e.motion.Position(a->world.pos, e.latest, RemoteMotion::Now());
            break;
        }
        case Kind::Soil: {
            auto* b = (ObjBean*)a;
            if (b->unk_1FF && !e.before && (b->unk_1FE & 4))
                Send(Json::array({ e.key, "sprout" }));
            if (b->unk_1FF && b->unk_1E4 == 6 && b->unk_1B2 == 73)
                Send(Json::array({ e.key, "water" }));
            break;
        }
        case Kind::Platform: {
            auto* b = (ObjBean*)a;
            if (e.ridePending && Phase(b) == 2) {
                e.ridePending = false;
                func_80938874(b);
            }
            if (Phase(b) == 1 && !e.before && b->unk_200)
                Send(Json::array({ e.key, "grow" }));
            if (Phase(b) == 3 && e.before == 2) {
                e.grace = 8;
                e.received = 0;
                Send(Json::array({ e.key, "ride" }));
            } else if (Phase(b) >= 2 && Following(e)) {
                b->unk_1BC = e.motion.Position(b->unk_1BC, e.latest, RemoteMotion::Now());
                a->world.pos = b->unk_1BC;
                a->world.pos.x += b->unk_1CC;
                a->world.pos.z += b->unk_1D0;
                Collider_UpdateCylinder(a, &b->collider);
            }
            break;
        }
        default:
            break;
    }
}

// These actors normally read the switch only on entry or after a local hit.
// Let the room change their collision without taking over the local camera.
static // The way a section slides: the one of the game that punched it (func_80A9CE1C).
    s16 SectionYaw(Actor* post, int switchFlag) {
    const auto& clients = MMOnline::Instance->clients;
    const auto client = clients.find(WorldSync::RemoteSwitchClient(switchFlag));
    if (client == clients.end() || client->second.puppet == nullptr) {
        return post->yawTowardsPlayer + 0x8000;
    }
    const Actor* puncher = client->second.puppet;
    const s16 side = Actor_WorldYawTowardActor(post, (Actor*)puncher) + 0x58F0;
    return (s16)(puncher->shape.rot.y - side) / 3 + side;
}

void ApplySwitch(Actor* a, Kind kind) {
    if (kind == Kind::Waterfall) {
        auto* w = (BgDblueWaterfall*)a;
        bool frozen = (Flags_GetSwitch(gPlayState, BGDBLUEWATERFALL_GET_SWITCH_FLAG(a)) != 0) !=
                      (BGDBLUEWATERFALL_GET_100(a) != 0);
        if (w->actionFunc == func_80B84928 && frozen != (w->unk_19F == 255)) {
            if (frozen)
                func_80B84B9C(w, gPlayState);
            else
                func_80B84EF0(w, gPlayState);
        }
    } else if (kind == Kind::Flower) {
        auto* flower = (BgNumaHana*)a;
        if (flower->actionFunc == BgNumaHana_ClosedIdle && a->child && a->child->update &&
            Flags_GetSwitch(gPlayState, BG_NUMA_HANA_SWITCH_FLAG(a))) {
            DynaPoly_EnableCollision(gPlayState, &gPlayState->colCtx.dyna, ((DynaPolyActor*)a->child)->bgId);
            BgNumaHana_Open(flower, gPlayState);
            BgNumaHana_UpdatePetalPosRots(flower);
        }
    } else if (kind == Kind::SnowPost) {
        auto* post = (BgHakuginPost*)a;
        const int down = BGHAKUGINPOST_GET_SWITCH_FLAG(a);
        // A remote switch should not queue another camera behind a local cutscene.
        if (post->actionFunc == func_80A9D260 &&
            ((post->unkFunc == func_80A9CD00 && WorldSync::RemoteSwitchOn(down + 1)) ||
             (post->unkFunc == func_80A9D0A0 && WorldSync::RemoteSwitchOn(down)))) {
            post->csLength = -1;
            post->unkFunc(post);
        }
        if (!Flags_GetSwitch(gPlayState, down + 1))
            return;
        // The pillar went down and up again while this game stood still, for example in the pause menu.
        // The room has the sections back, so put them back here too.
        if (post->actionFunc == func_80A9CE1C && !Flags_GetSwitch(gPlayState, down)) {
            const bool isOnTop = OwnPlayerOn(post->dyna);
            const f32 lift = BgHakuginPost_RestoreSections(post, gPlayState);
            if (lift > 0.0f) {
                MMO_DEBUG_LOG("[MMOnline] The pillar gets its sections back, {:.0f} higher", lift);
                if (isOnTop) {
                    Actor& player = GET_PLAYER(gPlayState)->actor;
                    player.world.pos.y += lift;
                    player.prevPos.y += lift;
                }
            }
        }
        // Each breakable section has its own collider and switch. Use the normal slide and shatter states.
        for (int i = 0; i < D_80A9E028.count; ++i) {
            auto& part = D_80A9E028.unk_0000[i];
            if (part.collider && part.unk_34 == 1 && Flags_GetSwitch(gPlayState, part.switchFlag)) {
                part.unk_20 = 20.0f;
                part.unk_28 = SectionYaw(a, part.switchFlag);
                part.unk_34 = 2;
            }
        }
    }
}

void Update() {
    if (!gPlayState || !MMOnline::Instance->IsSaveLoaded())
        return;
    int mode = CVarGetInteger(DebugTest, 0);
    if (mode && gSaveContext.fileNum >= 0xFE)
        TestStep(mode);
    if (entries.empty())
        return;
    CheckRoom();
    for (auto& [a, e] : entries) {
        if (!Active(a))
            continue;
        if ((e.kind == Kind::Waterfall || e.kind == Kind::Flower || e.kind == Kind::SnowPost) &&
            MMOnline::Instance->isConnected && MMOnline_SharesWorld())
            ApplySwitch(a, e.kind);
        if (e.kind == Kind::Obstacle) {
            const Obstacle* obstacle = FindObstacle(a->id);
            const int flag = obstacle->whole(a);
            if (flag >= 0 && MMOnline::Instance->isConnected && Flags_GetSwitch(gPlayState, flag)) {
                MMO_DEBUG_LOG("[MMOnline] Another player removed the obstacle {}", Json(e.key).dump());
                a->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
                if (!obstacle->breakUp(a, gPlayState)) {
                    Actor_Kill(a);
                }
            }
            continue;
        }
        if (e.kind == Kind::Soil && Flags_GetSwitch(gPlayState, OBJBEAN_GET_SWITCH_FLAG_2(a, 0))) {
            Sprout((ObjBean*)a, Flags_GetSwitch(gPlayState, OBJBEAN_GET_SWITCH_FLAG_2(a, 1)));
        } else if (e.kind == Kind::Platform && !OBJBEAN_GET_80(a) &&
                   Flags_GetSwitch(gPlayState, OBJBEAN_GET_SWITCH_FLAG_1(a, 1))) {
            Grow((ObjBean*)a);
        } else if (e.kind == Kind::Wood && Panel(a) && Flags_GetSwitch(gPlayState, OBJ_TARU_GET_SWITCH_FLAG(a))) {
            Break(a, e, false);
        }
        if ((e.kind == Kind::Boat && (e.ridePending || Following(e) || RemoteNear(a, 2500.0f))) ||
            (e.kind == Kind::Lily && RemoteNear(a, 1000.0f)) || !e.pending.empty() || e.kind == Kind::Piece ||
            (e.kind == Kind::Sign && !e.cuts.empty()) ||
            (e.kind == Kind::Icicle && e.awakeUntil > RemoteMotion::Now()) ||
            (e.kind == Kind::Mine && (e.awakeUntil > RemoteMotion::Now() || Following(e) || RemoteNear(a, 2000.0f))) ||
            (e.kind == Kind::Platform && RemoteNear(a, 1500.0f)))
            a->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
    }
}

int TakeCut(Actor* a) {
    auto it = entries.find(a);
    if (it == entries.end() || it->second.pending.empty())
        return -1;
    auto& e = it->second;
    int cut = e.pending.front();
    e.pending.pop_front();
    e.replay = true;
    return cut;
}

bool KillSpider(Actor* a, bool dies) {
    auto it = entries.find(a);
    if (it == entries.end() || it->second.kind != Kind::Spider)
        return false;
    if (dies && Active(a))
        Break(a, it->second, true);
    return true;
}

} // namespace EnvironmentSync

// Grog and all ten chicks must agree on one trail when two players march.
extern "C" Player* MMOnline_MarchLeader(Player* local) {
    auto* online = MMOnline::Instance;
    if (!online || !online->isConnected || !online->ownClientId)
        return local;
    const bool marching = local->stateFlags3 & PLAYER_STATE3_20000000;
    for (auto& [id, client] : online->clients) {
        if (marching && id >= online->ownClientId)
            break;
        if (EnvironmentSync::Here(id) && client.puppet && client.puppet->update &&
            (client.pose.flags3 & PLAYER_STATE3_20000000) && client.currentMask == PLAYER_MASK_BREMEN &&
            RemoteMotion::Now() - client.cutsceneTimeMs < 1000)
            return (Player*)client.puppet;
    }
    return local;
}

extern "C" int MMOnline_FollowsFlock(Actor* actor) {
    auto& entries = EnvironmentSync::entries;
    auto it = entries.find(actor);
    return it != entries.end() && EnvironmentSync::Following(it->second);
}

extern "C" int MMOnline_TakeSignCut(Actor* a) {
    return EnvironmentSync::TakeCut(a);
}
extern "C" int MMOnline_SignPlayerNear(Actor* a) {
    return EnvironmentSync::RemoteNear(a, 500.0f);
}
