#include "MMOnline.h"
#include "EnvironmentSync.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <set>
#include <libultraship/bridge/consolevariablebridge.h>
#include "2s2h/GameInteractor/GameInteractor.h"
#include "2s2h/ObjectExtension/ActorListIndex.h"

extern "C" {
#include "overlays/actors/ovl_Bg_Astr_Bombwall/z_bg_astr_bombwall.h"
#include "overlays/actors/ovl_Bg_Dkjail_Ivy/z_bg_dkjail_ivy.h"
#include "overlays/actors/ovl_Bg_Haka_Bombwall/z_bg_haka_bombwall.h"
#include "overlays/actors/ovl_Bg_Hakugin_Bombwall/z_bg_hakugin_bombwall.h"
#include "overlays/actors/ovl_Bg_Ikana_Bombwall/z_bg_ikana_bombwall.h"
#include "overlays/actors/ovl_Bg_Ikninside/z_bg_ikninside.h"
#include "overlays/actors/ovl_Bg_Kin2_Bombwall/z_bg_kin2_bombwall.h"
#include "overlays/actors/ovl_Bg_Kin2_Fence/z_bg_kin2_fence.h"
#include "overlays/actors/ovl_Bg_Last_Bwall/z_bg_last_bwall.h"
#include "overlays/actors/ovl_Bg_Spdweb/z_bg_spdweb.h"
#include "overlays/actors/ovl_En_Arrow/z_en_arrow.h"
#include "overlays/actors/ovl_En_Ge2/z_en_ge2.h"
#include "overlays/actors/ovl_En_Hidden_Nuts/z_en_hidden_nuts.h"
#include "overlays/actors/ovl_En_Kanban/z_en_kanban.h"
#include "overlays/actors/ovl_En_Raf/z_en_raf.h"
#include "overlays/actors/ovl_Obj_Bean/z_obj_bean.h"
#include "overlays/actors/ovl_Obj_Bigicicle/z_obj_bigicicle.h"
#include "overlays/actors/ovl_Obj_Hakaisi/z_obj_hakaisi.h"
#include "overlays/actors/ovl_Obj_Kibako2/z_obj_kibako2.h"
#include "overlays/actors/ovl_Obj_Lightblock/z_obj_lightblock.h"
#include "overlays/actors/ovl_Obj_Mine/z_obj_mine.h"
#include "overlays/actors/ovl_Obj_Spidertent/z_obj_spidertent.h"
#include "overlays/actors/ovl_Obj_Taru/z_obj_taru.h"
extern PlayState* gPlayState;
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
}

namespace EnvironmentSync {
namespace {
using Json = nlohmann::json;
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
enum class Kind { None, Guard, Sign, Piece, Mine, Wood, Soil, Platform, Obstacle };
Kind Classify(Actor* a) {
    switch (a->category) {
        case ACTORCAT_NPC:
            if (a->id == ACTOR_EN_GE2 && GERUDO_PURPLE_GET_TYPE(a) == GERUDO_PURPLE_TYPE_FORTRESS)
                return Kind::Guard;
            break;
        case ACTORCAT_PROP:
            if (a->id == ACTOR_EN_KANBAN)
                return a->params == ENKANBAN_PIECE ? Kind::Piece : Kind::Sign;
            if (a->id == ACTOR_OBJ_MINE && OBJMINE_GET_TYPE(a) == OBJMINE_TYPE_WATER)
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

using Key = std::array<int, 6>;
struct Entry {
    Kind kind;
    Key key;
    bool broken = false;
    int before = 0;
    // Allow already in-flight patrol, ride and sign snapshots to drain.
    int grace = 0;
    bool ridePending = false;
    int64_t received = 0;
    int64_t awakeUntil = 0;
    unsigned owner = 0;
    RemoteMotion motion;
    Vec3f latest{};
    std::vector<int> cuts;
    std::deque<int> pending;
    bool replay = false;
    bool repairing = false;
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
    entries.insert_or_assign(a,
                             Entry{ kind, { a->id, a->params, GetActorListIndex(a), (int)p.x, (int)p.y, (int)p.z } });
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

// Only live breaks award nearby players their own contents. A snapshot
// removes collision and graphics without replaying drops or cutscenes.
void Break(Actor* a, Entry& e, bool live) {
    if (e.broken)
        return;
    MarkBroken(e);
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

void Receive(Actor* a, Entry& e, const Json& row, unsigned sender, bool snapshot) {
    const auto& op = row[1];
    if (e.broken)
        return;
    if (e.kind == Kind::Guard) {
        ReceiveGuard(a, e, row, snapshot);
    } else if (op == "break" && (e.kind == Kind::Mine || e.kind == Kind::Wood)) {
        Break(a, e, !snapshot);
    } else if (e.kind == Kind::Mine && row.size() == 3 && OBJMINE_GET_LINK_COUNT(a)) {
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
void TestStep(int mode) {
    auto& online = *MMOnline::Instance;
    if (std::none_of(online.clients.begin(), online.clients.end(), [](const auto& c) { return Here(c.first); }))
        return;
    if (++testFrame % 100 == 0)
        SPDLOG_INFO("[MMOnline] Test frame {}", testFrame);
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
    COND_HOOK(OnActorInit, true, [](Actor* a) { Track(a); });
    COND_HOOK(OnActorDestroy, true, [](Actor* a) {
        if (testFrame && entries.contains(a) && entries.at(a).broken)
            SPDLOG_INFO("[MMOnline] Test removed {}", Json(entries.at(a).key).dump());
        entries.erase(a);
    });
    COND_HOOK(OnSceneInit, true, [](s8, s8) {
        room = -1;
        testFrame = 0;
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
    for (const auto& row : rows)
        Read(row, sender, true);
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
        if (e.kind == Kind::Guard && GuardState((EnGe2*)a)) {
            rows.push_back(GuardRow(a, e));
        } else if (e.kind == Kind::Mine && OBJMINE_GET_LINK_COUNT(a)) {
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
        case Kind::Platform:
            e.before = Phase((ObjBean*)a);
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
    if (it == entries.end() || !Active(a) || it->second.broken)
        return;
    auto& e = it->second;
    switch (e.kind) {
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
            } else if (e.before && OBJMINE_GET_LINK_COUNT(a)) {
                e.awakeUntil = RemoteMotion::Now() + 4000;
                Send(Json::array({ e.key, "push", Position(m->chain.water.knockbackDir) }));
            } else if (Following(e))
                FollowMine(m, e);
            break;
        }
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
        if (!e.pending.empty() || e.kind == Kind::Piece || (e.kind == Kind::Sign && !e.cuts.empty()) ||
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

} // namespace EnvironmentSync

extern "C" int MMOnline_TakeSignCut(Actor* a) {
    return EnvironmentSync::TakeCut(a);
}
extern "C" int MMOnline_SignPlayerNear(Actor* a) {
    return EnvironmentSync::RemoteNear(a, 500.0f);
}
