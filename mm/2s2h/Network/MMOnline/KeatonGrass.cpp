#include "MMOnline.h"
#include "KeatonGrass.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <libultraship/bridge/consolevariablebridge.h>

#include "2s2h/GameInteractor/GameInteractor.h"

extern "C" {
#include "overlays/actors/ovl_En_Kitan/z_en_kitan.h"
#include "overlays/actors/ovl_En_Kusa2/z_en_kusa2.h"
extern PlayState* gPlayState;
void EnKusa2_Cut(EnKusa2*, PlayState*, s32 spin, s32 drop);
void func_80A5B160(EnKusa2*, PlayState*); // spawn the nine bushes
void func_80A5BF84(EnKusa2*, PlayState*); // register collision
void func_80A5D7C4(EnKusa2*, PlayState*); // idle
void func_80A5DC98(EnKusa2*, PlayState*); // jumping
void func_80A5DEB4(EnKusa2*, PlayState*); // running
void func_80A5E210(EnKusa2*, PlayState*); // hiding
void func_80A5E4BC(EnKusa2*, PlayState*); // sinking
void func_80A5EA48(Actor*, PlayState*);   // moving bush draw
}

namespace KeatonGrass {
namespace {
using Json = nlohmann::json;
constexpr int Count = 9;
constexpr const char* DebugGrassTest = "gMMOnline.DebugGrassTest";
constexpr int64_t FollowTimeoutMs = 750;
constexpr float DropRadius = 600.0f; // same radius as the idle bush's hit collider
constexpr EnKusa2ActionFunc Actions[] = { func_80A5DC98, func_80A5DEB4, func_80A5E210, func_80A5E4BC };

// The controller clears its child pointers as soon as the first bush is
// disturbed. The attachment index stays the same on every client.
struct Ring {
    std::array<EnKusa2*, Count> bushes{};
    struct Track {
        RemoteMotion motion;
        Vec3f latest;
        bool moving = false;
    };
    std::array<Track, Count> tracks{};
    std::array<int64_t, Count> requested{};
    uint32_t owner = 0;
    int64_t received = 0;
    int64_t waitForOwnerUntil = 0;
    int age = 0;
    int testFrame = 0;
    int testCut = -1;
    bool testSpin = false;
};
std::map<EnKusa2*, Ring> rings;
bool testingDrop = false;

bool Alive(EnKusa2* bush) {
    return bush && bush->actor.update;
}

bool Here(uint32_t id) {
    auto& online = *MMOnline::Instance;
    if (id == online.ownClientId) {
        return id != 0;
    }
    auto it = online.clients.find(id);
    return it != online.clients.end() && it->second.online && it->second.isSaveLoaded &&
           it->second.sceneNum == gPlayState->sceneId && it->second.roomNum == gPlayState->roomCtx.curRoom.num;
}

bool Controls(const Ring& ring) {
    auto& online = *MMOnline::Instance;
    if (Here(ring.owner)) {
        return ring.owner == online.ownClientId;
    }
    return online.IsEnemyRoomMaster() && ring.waitForOwnerUntil >= 0 && RemoteMotion::Now() >= ring.waitForOwnerUntil;
}

Json Key(const EnKusa2* parent) {
    const auto& home = parent->actor.home.pos;
    return Json::array({ home.x, home.y, home.z, parent->actor.params });
}

EnKusa2* Find(const Json& key) {
    for (auto& [parent, ring] : rings) {
        if (Alive(parent) && parent->actor.room == gPlayState->roomCtx.curRoom.num && Key(parent) == key) {
            // The room master can be outside the camera-based spawn radius.
            if (!parent->unk_1BE && !Alive(ring.bushes[0])) {
                func_80A5B160(parent, gPlayState);
            }
            return parent;
        }
    }
    return nullptr;
}

bool CanCut(EnKusa2* bush) {
    return Alive(bush) && !bush->actor.parent &&
           (bush->actionFunc == func_80A5D7C4 || bush->actionFunc == Actions[0] || bush->actionFunc == Actions[1]);
}

// A request goes to the room master. Only its confirmation breaks the bush.
// TCP orders this event before the next movement snapshot for every viewer.
void Hit(EnKusa2* parent, Ring& ring, int slot, bool spin, uint32_t cutter, bool confirmed) {
    auto& online = *MMOnline::Instance;
    auto* bush = ring.bushes[slot];
    if (!CanCut(bush)) {
        return;
    }
    if (!confirmed) {
        bool accept = Controls(ring);
        if (!accept) {
            int64_t now = RemoteMotion::Now();
            if (cutter != online.ownClientId || now - ring.requested[slot] < 250) {
                return;
            }
            ring.requested[slot] = now;
        }
        online.SendJsonToRemote({ { "type", MMOnline::ENEMY_HIT },
                                  { "sceneNum", gPlayState->sceneId },
                                  { "roomNum", gPlayState->roomCtx.curRoom.num },
                                  { "grass", Key(parent) },
                                  { "slot", slot },
                                  { "spin", spin },
                                  { "cutter", accept ? cutter : 0u } });
        if (!accept) {
            return;
        }
        ring.owner = online.ownClientId;
    }

    // Rupees are personal. Award one local drop to the hitter and to each
    // nearby player. A dead slot or a late snapshot cannot grant another.
    bool drop = cutter == online.ownClientId ||
                Actor_WorldDistXYZToActor(&bush->actor, &GET_PLAYER(gPlayState)->actor) <= DropRadius;
    MMO_DEBUG_LOG("[MMOnline] Grass cut slot {} by {} drop {} spin count {}", slot, cutter, (int)drop, parent->unk_1BC);
    testingDrop = ring.testFrame != 0;
    EnKusa2_Cut(bush, gPlayState, spin, drop);
    testingDrop = false;
}

void BeforeUpdate(EnKusa2* bush, bool* should) {
    auto& online = *MMOnline::Instance;
    auto it = rings.find(bush->unk_1C0);
    if (!*should || it == rings.end() || !online.isConnected || !online.IsSaveLoaded() ||
        !online.clients.contains(online.ownClientId)) {
        return;
    }
    Ring& ring = it->second;
    auto slot = std::find(ring.bushes.begin(), ring.bushes.end(), bush);
    if (slot == ring.bushes.end()) {
        return;
    }
    int index = (int)(slot - ring.bushes.begin());
    if (ring.testCut == index) {
        static ColliderElement sword{};
        sword.atDmgInfo.dmgFlags = ring.testSpin ? DMG_SPIN_ATTACK : DMG_SWORD;
        bush->collider.elem.acHitElem = &sword;
        bush->collider.base.acFlags |= AC_HIT;
        ring.testCut = -1;
    }
    if ((bush->collider.base.acFlags & AC_HIT) && CanCut(bush) && bush->collider.elem.acHitElem) {
        bool spin = bush->collider.elem.acHitElem->atDmgInfo.dmgFlags & DMG_SPIN_ATTACK;
        bush->collider.base.acFlags &= ~AC_HIT;
        Hit(it->first, ring, index, spin, online.ownClientId, false);
        if (!Alive(bush)) {
            *should = false;
            return;
        }
    }
    // A follower still needs collision so its sword can hit a moving bush.
    // Resume native simulation on a handoff or a prolonged network stall.
    if (ring.received && RemoteMotion::Now() - ring.received < FollowTimeoutMs && !Controls(ring) &&
        !bush->actor.parent && bush->actor.draw == func_80A5EA48) {
        if (CanCut(bush)) {
            func_80A5BF84(bush, gPlayState);
        }
        *should = false;
    }
}

Json Motion(EnKusa2* bush) {
    if (!Alive(bush)) {
        return nullptr;
    }
    auto action = std::find(std::begin(Actions), std::end(Actions), bush->actionFunc);
    if (action == std::end(Actions)) {
        return false; // still idle or in a player's hands
    }
    Actor& a = bush->actor;
    return Json::array({ action - Actions, a.world.pos.x, a.world.pos.y, a.world.pos.z, a.shape.rot.x, a.shape.rot.y,
                         a.scale.x, a.scale.y, bush->unk_1CF, a.home.rot.y, a.world.rot.y, a.speed, a.velocity.y,
                         a.gravity, bush->unk_1C4, bush->unk_1C8, bush->unk_1CA, bush->unk_1CC });
}

void ReadMotion(EnKusa2* bush, Ring::Track& track, const Json& data, int64_t now) {
    track.moving = false;
    if (!Alive(bush) || bush->actor.parent) {
        return;
    }
    if (data.is_null()) {
        Actor_Kill(&bush->actor);
        return;
    }
    if (!data.is_array() || data.size() != 18 || !std::all_of(data.begin(), data.end(), [](const Json& n) {
            return n.is_number() && std::abs(n.get<double>()) <= 32768;
        })) {
        return;
    }
    int action = data[0].get<int>();
    Vec3f pos = { data[1], data[2], data[3] };
    if (action < 0 || action >= (int)std::size(Actions)) {
        return;
    }
    Actor& a = bush->actor;
    track.motion.Push(pos, now);
    track.latest = pos;
    track.moving = true;
    a.shape.rot.x = data[4];
    a.shape.rot.y = data[5];
    a.scale.x = a.scale.z = std::clamp(data[6].get<float>(), 0.0f, 1.0f);
    a.scale.y = std::clamp(data[7].get<float>(), 0.0f, 1.0f);
    bush->unk_1CF = data[8];
    // Keep enough of the native movement state to take over mid-jump.
    a.home.rot.y = data[9];
    a.world.rot.y = data[10];
    a.speed = std::clamp(data[11].get<float>(), -30.0f, 30.0f);
    a.velocity.y = std::clamp(data[12].get<float>(), -30.0f, 30.0f);
    a.gravity = std::clamp(data[13].get<float>(), -10.0f, 0.0f);
    bush->unk_1C4 = data[14];
    bush->unk_1C8 = data[15];
    bush->unk_1CA = data[16];
    bush->unk_1CC = data[17];
    bush->actionFunc = Actions[action];
    a.draw = func_80A5EA48;
    a.shape.shadowDraw = ActorShadow_DrawCircle;
    a.shape.shadowAlpha = 60;
}

void DebugStep(EnKusa2* parent, Ring& ring, int mode) {
    auto& online = *MMOnline::Instance;
    bool together = std::any_of(online.clients.begin(), online.clients.end(), [&](const auto& entry) {
        return entry.first != online.ownClientId && Here(entry.first);
    });
    if (!together && !(mode & 4) && !ring.testFrame) {
        return;
    }
    ++ring.testFrame;
    if (mode & 8) {
        GET_PLAYER(gPlayState)->currentMask = PLAYER_MASK_KEATON;
    }
    if ((mode & 32) && ring.testFrame >= 40 && ring.testFrame < 40 + Count * 2 && !(ring.testFrame % 2)) {
        ring.testCut = (ring.testFrame - 40) / 2;
        ring.testSpin = true;
    }
    if ((mode & 64) && ring.testFrame == 85) {
        CVarSetInteger(DebugGrassTest, 2);
        gPlayState->nextEntrance = gSaveContext.save.entrance;
        gPlayState->transitionType = TRANS_TYPE_FADE_BLACK;
        gSaveContext.nextTransitionType = TRANS_TYPE_FADE_BLACK;
        gPlayState->transitionTrigger = TRANS_TRIGGER_START;
        SPDLOG_INFO("[MMOnline] Grass test reloading scene");
    }
    if ((mode & 1) && ring.testFrame == 40) {
        ring.testCut = 0;
    }
    if ((mode & 16) && ring.testFrame == 75) {
        ring.testCut = 1;
    }
    if (ring.testFrame % 10 == 0) {
        int mask = 0;
        for (size_t i = 0; i < ring.bushes.size(); ++i) {
            if (Alive(ring.bushes[i])) {
                mask |= 1 << i;
            }
        }
        Vec3f pos = Alive(ring.bushes[1]) ? ring.bushes[1]->actor.world.pos : Vec3f{};
        SPDLOG_INFO("[MMOnline] Grass test frame {} active {} live {} bush1 ({:.0f},{:.0f},{:.0f})", ring.testFrame,
                    (int)parent->unk_1BE, mask, pos.x, pos.y, pos.z);
    }
}
} // namespace

void RegisterHooks() {
    CVarRegisterInteger(DebugGrassTest, 0);
    COND_ID_HOOK(OnActorInit, ACTOR_EN_ITEM00, true, [](Actor* actor) {
        if (testingDrop && actor->update) {
            SPDLOG_INFO("[MMOnline] Grass test collectible {}", actor->params);
        }
    });
    COND_ID_HOOK(OnActorInit, ACTOR_EN_KUSA2, true, [](Actor* actor) {
        if (!ENKUSA2_GET_1(actor)) {
            rings.try_emplace((EnKusa2*)actor);
        }
    });
    COND_VB_SHOULD(VB_KEATON_GRASS_ATTACH_CHILD, true, {
        auto* bush = va_arg(args, EnKusa2*);
        int index = va_arg(args, int);
        rings[bush->unk_1C0].bushes[index] = bush;
    });
    COND_ID_HOOK(OnActorDestroy, ACTOR_EN_KUSA2, true, [](Actor* actor) {
        auto* bush = (EnKusa2*)actor;
        rings.erase(bush);
        for (auto& [parent, ring] : rings) {
            for (auto& slot : ring.bushes) {
                if (slot == bush) {
                    slot = nullptr;
                }
            }
        }
    });
    COND_ID_HOOK(ShouldActorUpdate, ACTOR_EN_KUSA2, true, [](Actor* actor, bool* should) {
        if (ENKUSA2_GET_1(actor)) {
            BeforeUpdate((EnKusa2*)actor, should);
        }
    });
    COND_ID_HOOK(OnActorInit, ACTOR_EN_KITAN, true, [](Actor* actor) {
        // Keep the game's mask and collectible checks. A late viewer should
        // only wait out the remaining part of Keaton's 120-frame delay.
        if (!actor->update || !MMOnline::Instance->isConnected) {
            return;
        }
        for (auto& [parent, ring] : rings) {
            if (parent->unk_1BE && parent->actor.home.pos.x == actor->home.pos.x &&
                parent->actor.home.pos.z == actor->home.pos.z) {
                auto* keaton = (EnKitan*)actor;
                keaton->timer = std::min<int>(keaton->timer, std::max(0, 120 - ring.age));
                MMO_DEBUG_LOG("[MMOnline] Grass Keaton delay {}", keaton->timer);
            }
        }
    });
}

void Disconnect() {
    for (auto& [parent, ring] : rings) {
        ring.owner = 0;
        ring.received = 0;
        // The other players may take over during a disconnect. Let their
        // first snapshot arrive before reclaiming a running patch.
        ring.waitForOwnerUntil = parent->unk_1BE ? -1 : 0;
        ring.requested = {};
        ring.tracks = {};
    }
}

void Update() {
    if (rings.empty() || !MMOnline::Instance->IsSaveLoaded()) {
        return;
    }
    int mode = CVarGetInteger(DebugGrassTest, 0);
    int64_t now = RemoteMotion::Now();
    for (auto& [parent, ring] : rings) {
        if (!Alive(parent)) {
            continue;
        }
        if (ring.waitForOwnerUntil < 0 && MMOnline::Instance->clients.contains(MMOnline::Instance->ownClientId)) {
            ring.waitForOwnerUntil = now + FollowTimeoutMs;
        }
        // Interpolate once per game frame even if several packets arrived
        // together, or none arrived since the previous tick.
        if (ring.received && now - ring.received < FollowTimeoutMs && !Controls(ring)) {
            for (int i = 0; i < Count; ++i) {
                auto* bush = ring.bushes[i];
                auto& track = ring.tracks[i];
                if (track.moving && Alive(bush) && !bush->actor.parent) {
                    auto& pos = bush->actor.world.pos;
                    pos = track.motion.Position(pos, track.latest, now);
                }
            }
        }
        if (mode) {
            DebugStep(parent, ring, mode);
        }
        if (parent->unk_1BE) {
            ring.age = std::min(120, ring.age + 1);
            if (!Here(ring.owner) && Controls(ring)) {
                ring.owner = MMOnline::Instance->ownClientId;
                ring.received = 0;
                ring.tracks = {};
                MMO_DEBUG_LOG("[MMOnline] Grass owner {}", ring.owner);
            }
        }
    }
}

void ReadHit(const Json& payload, uint32_t sender) {
    auto& online = *MMOnline::Instance;
    int slot = payload.value("slot", -1);
    uint32_t cutter = payload.value("cutter", 0u);
    if (!sender || !Here(sender) || sender == online.ownClientId || slot < 0 || slot >= Count) {
        return;
    }
    auto* parent = Find(payload.at("grass"));
    if (!parent) {
        return;
    }
    Ring& ring = rings.at(parent);
    if (cutter) {
        if (Here(ring.owner) ? sender != ring.owner : Controls(ring)) {
            return;
        }
        ring.owner = sender;
    }
    Hit(parent, ring, slot, payload.value("spin", false), cutter ? cutter : sender, cutter != 0);
}

// A complete ring fits in a player snapshot. Even when movement samples get
// coalesced, the next one still identifies every missing bush. The owner
// stays with this patch when a lower-numbered player enters the room.
void AddToPayload(Json& payload) {
    for (auto& [parent, ring] : rings) {
        if (!Alive(parent) || !parent->unk_1BE || ring.owner != MMOnline::Instance->ownClientId ||
            parent->actor.room != gPlayState->roomCtx.curRoom.num) {
            continue;
        }
        Json bushes = Json::array();
        for (auto* bush : ring.bushes) {
            bushes.push_back(Motion(bush));
        }
        payload["grass"].push_back({ { "home", Key(parent) },
                                     { "age", ring.age },
                                     { "spin", parent->unk_1BC },
                                     { "bushes", std::move(bushes) } });
    }
}

void ReadSnapshot(const Json& patches, uint32_t sender) {
    auto& online = *MMOnline::Instance;
    if (!online.IsSaveLoaded() || sender == online.ownClientId || !Here(sender) || !patches.is_array() ||
        patches.size() > rings.size()) {
        return;
    }
    for (const auto& patch : patches) {
        const auto& bushes = patch.at("bushes");
        if (!bushes.is_array() || bushes.size() != Count) {
            continue;
        }
        auto* parent = Find(patch.at("home"));
        if (!parent) {
            continue;
        }
        Ring& ring = rings.at(parent);
        if (Here(ring.owner) && sender > ring.owner) {
            continue;
        }
        if (sender != ring.owner) {
            ring.tracks = {};
        }
        ring.owner = sender;
        ring.waitForOwnerUntil = 0;
        ring.received = RemoteMotion::Now();
        ring.age = std::clamp(patch.value("age", 0), 0, 120);
        parent->unk_1BE = 1;
        parent->unk_1BC = std::clamp(patch.value("spin", 0), 0, Count);
        for (int i = 0; i < Count; ++i) {
            ReadMotion(ring.bushes[i], ring.tracks[i], bushes[i], ring.received);
        }
    }
}
} // namespace KeatonGrass
