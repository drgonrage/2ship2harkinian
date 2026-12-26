#include "MMOnline.h"
#include "BossSync.h"

extern "C" void CutsceneManager_ClearWaitingFor(s16 csId);

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <set>

namespace {

constexpr s16 ODOLWA = 0;
constexpr s16 ODOLWA_BUG = 10;

struct Miniboss {
    s16 id;
    s32 (*getStage)(Actor*);
    s32 (*isCutsceneAction)(const void*);
    s32 (*startStage)(Actor*, PlayState*, s32);
    void (*skipIntro)(Actor*, PlayState*);    // null: no intro
    s32 (*isFighter)(const Actor*) = nullptr; // null: all of them are
    void (*getGoneParts)(Actor*, PlayState*, u32*) = nullptr;
    void (*removeParts)(Actor*, PlayState*, const u32*) = nullptr;
    bool actsAlone = false; // only its stage is shared
    s32 (*beforeState)(Actor*, PlayState*, const void*, const void*) = nullptr;
    void (*afterState)(Actor*, PlayState*) = nullptr;
    void (*loseAllHealth)(Actor*, PlayState*) = nullptr; // null: it dies
    void (*skipToDead)(Actor*, PlayState*) = nullptr;    // null: it plays its death
};

#define MINIBOSS(id, name) id, name##_GetStage, name##_IsCutsceneAction, name##_StartStage

// The Poe sisters are not here: they have no cutscene, so they are plain enemies.
const Miniboss sMinibosses[] = {
    { MINIBOSS(ACTOR_EN_DINOFOS, EnDinofos), EnDinofos_SkipIntro },
    { MINIBOSS(ACTOR_EN_WIZ, EnWiz), EnWiz_SkipIntro },
    { MINIBOSS(ACTOR_EN_JSO2, EnJso2), EnJso2_SkipIntro },
    { MINIBOSS(ACTOR_EN_EGOL, EnEgol), nullptr },
    { MINIBOSS(ACTOR_EN_IK, EnIk), nullptr },
    { MINIBOSS(ACTOR_EN_DEATH, EnDeath), EnDeath_SkipIntro },
    { MINIBOSS(ACTOR_EN_BIGPO, EnBigpo), EnBigpo_SkipIntro, EnBigpo_IsFighter },
    { MINIBOSS(ACTOR_BOSS_04, Boss04), Boss04_SkipIntro, nullptr, Boss04_GetGoneParts, Boss04_RemoveParts },
    { MINIBOSS(ACTOR_EN_PAMETFROG, EnPametfrog), nullptr },
    { MINIBOSS(ACTOR_EN_BIGOKUTA, EnBigokuta), nullptr },
    { MINIBOSS(ACTOR_EN_BIGSLIME, EnBigslime), EnBigslime_SkipIntro, nullptr, EnBigslime_GetGoneParts,
      EnBigslime_RemoveParts, false, EnBigslime_BeforeState, EnBigslime_AfterState },
    { MINIBOSS(ACTOR_EN_KNIGHT, EnKnight), EnKnight_SkipIntro, EnKnight_IsFighter, nullptr, nullptr, false, nullptr,
      EnKnight_AfterState, EnKnight_LoseAllHealth },
    { MINIBOSS(ACTOR_EN_BSB, EnBsb), EnBsb_SkipIntro, EnBsb_IsFighter, nullptr, nullptr, false, nullptr,
      EnBsb_AfterState },
    { MINIBOSS(ACTOR_EN_JSO, EnJso), EnJso_SkipIntro, nullptr, nullptr, nullptr, false, nullptr, EnJso_AfterState },
    { MINIBOSS(ACTOR_EN_KAIZOKU, EnKaizoku), EnKaizoku_SkipIntro },
    { MINIBOSS(ACTOR_BOSS_06, Boss06), nullptr, nullptr, Boss06_GetGoneParts, Boss06_RemoveParts, true },
    { MINIBOSS(ACTOR_BOSS_HAKUGIN, BossHakugin), BossHakugin_SkipIntro, nullptr, nullptr, nullptr, false, nullptr,
      nullptr, nullptr, BossHakugin_SkipToDead },
    { MINIBOSS(ACTOR_BOSS_03, Boss03), Boss03_SkipIntro, Boss03_IsFighter, nullptr, nullptr, false, nullptr, nullptr,
      nullptr, Boss03_SkipToDead },
    { MINIBOSS(ACTOR_BOSS_02, Boss02), Boss02_SkipIntro, Boss02_IsFighter, nullptr, nullptr, false, nullptr,
      Boss02_AfterState, nullptr, Boss02_SkipToDead },
    // Each form comes from the cutscene of the one before, see Boss07_SyncPhase.
    { MINIBOSS(ACTOR_BOSS_07, Boss07), Boss07_SkipIntro, Boss07_IsFighter },
};

const Miniboss* FindMiniboss(s16 id) {
    for (const Miniboss& miniboss : sMinibosses) {
        if (miniboss.id == id) {
            return &miniboss;
        }
    }
    return nullptr;
}

const Miniboss* FindMiniboss(const Actor* actor) {
    const Miniboss* miniboss = FindMiniboss(actor->id);
    return (miniboss == nullptr || miniboss->isFighter == nullptr || miniboss->isFighter(actor)) ? miniboss : nullptr;
}

// The minibosses of this room whose own copy is still there although another
// player saw them die.
std::set<Actor*> sBeatenByOthers;
// Somebody else is in this room.
bool sHasCompany = false;
// The time of the first update in this scene, 0 before it.
int64_t sSceneStartMs = 0;

// The warp of the boss on this machine.
bool sHasWarp = false;
f32 sWarpX = 0.0f;
f32 sWarpZ = 0.0f;

// What the boss made on this machine since the last packet.
struct OwnEffect {
    s32 kind;
    Vec3f pos;
};
std::vector<OwnEffect> sOwnEffects;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Online, in the fight of this player and not silent for a while.
bool IsInRoom(uint32_t clientId, const MMOnlineClientState& client) {
    constexpr int64_t LOST_MS = 1500;
    return !client.self && clientId != MMOnline::Instance->ownClientId && client.online && client.isSaveLoaded &&
           client.sceneNum == gPlayState->sceneId && client.roomNum == gPlayState->roomCtx.curRoom.num &&
           NowMs() - client.boss.timeMs < LOST_MS;
}

bool AnyInStage(s32 stage) {
    return std::any_of(
        MMOnline::Instance->clients.begin(), MMOnline::Instance->clients.end(),
        [stage](const auto& entry) { return IsInRoom(entry.first, entry.second) && entry.second.boss.stage == stage; });
}

// The copy of this miniboss on the machine of another player, or null.
const MMOnlineMinibossState* FindCopy(Actor* actor, const MMOnlineClientState& client) {
    constexpr f32 SAME_HOME_DIST = 80.0f;
    const Vec3f& home = MMOnline_HomeOf(actor);
    s16 params = BossSync::SyncParams(actor);
    for (const MMOnlineMinibossState& copy : client.minibosses) {
        if (copy.id == actor->id && copy.params == params &&
            SQ(copy.home.x - home.x) + SQ(copy.home.z - home.z) <= SQ(SAME_HOME_DIST)) {
            return &copy;
        }
    }
    return nullptr;
}

bool AnyCopyInStage(Actor* actor, s32 stage) {
    return std::any_of(MMOnline::Instance->clients.begin(), MMOnline::Instance->clients.end(),
                       [actor, stage](const auto& entry) {
                           if (!IsInRoom(entry.first, entry.second)) {
                               return false;
                           }
                           const MMOnlineMinibossState* copy = FindCopy(actor, entry.second);
                           return copy != nullptr && copy->stage == stage;
                       });
}

std::vector<Actor*> OwnMinibosses() {
    std::vector<Actor*> found;
    // Captain Keeta is a prop while he sleeps. He and the Garo are NPCs after the fight.
    for (u8 category : { ACTORCAT_ENEMY, ACTORCAT_BOSS, ACTORCAT_PROP, ACTORCAT_NPC }) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update != nullptr && actor->init == nullptr && FindMiniboss(actor) != nullptr) {
                found.push_back(actor);
            }
        }
    }
    return found;
}

// This player came into the scene a moment ago.
bool IsNewInScene() {
    constexpr int64_t NEW_MS = 2000;
    return sSceneStartMs == 0 || NowMs() - sSceneStartMs < NEW_MS;
}

bool SkipIntro(Actor* actor, const Miniboss* miniboss) {
    if (miniboss->skipIntro == nullptr) {
        return false;
    }
    MMO_DEBUG_LOG("[MMOnline] Miniboss {}: the fight already runs", actor->id);
    // It waits for its cutscene. Nothing else would start while it is in the queue.
    CutsceneManager_ClearWaitingFor(actor->csId);
    miniboss->skipIntro(actor, gPlayState);
    return true;
}

// Logs every change of stage, for the debug log and the boss tests.
void LogStages(const std::vector<Actor*>& own) {
    static std::map<Actor*, std::pair<s16, s32>> sLastStage;
    std::map<Actor*, std::pair<s16, s32>> now;
    for (Actor* actor : own) {
        s32 stage = FindMiniboss(actor)->getStage(actor);
        auto last = sLastStage.find(actor);
        if (last == sLastStage.end() || last->second.first != actor->id || last->second.second != stage) {
            MMO_DEBUG_LOG("[MMOnline] Miniboss stage: id {} params {} stage {} -> {} health {}", actor->id,
                          (int)BossSync::SyncParams(actor),
                          (last == sLastStage.end() || last->second.first != actor->id) ? -1 : last->second.second,
                          stage, (int)actor->colChkInfo.health);
        }
        now[actor] = { actor->id, stage };
    }
    sLastStage.swap(now);
}

void UpdateMinibosses() {
    std::vector<Actor*> own = OwnMinibosses();
    LogStages(own);
    for (auto it = sBeatenByOthers.begin(); it != sBeatenByOthers.end();) {
        it = (std::find(own.begin(), own.end(), *it) == own.end()) ? sBeatenByOthers.erase(it) : std::next(it);
    }
    if (gPlayState->transitionTrigger == TRANS_TRIGGER_START) {
        return;
    }
    // The screen still fades in. An intro can start in that time, so it has to be skipped in it.
    bool isArriving = gPlayState->transitionTrigger != TRANS_TRIGGER_OFF;

    for (Actor* actor : own) {
        const Miniboss* miniboss = FindMiniboss(actor);
        bool othersDone = AnyCopyInStage(actor, BOSS_STAGE_DEAD);
        if (othersDone || AnyCopyInStage(actor, BOSS_STAGE_DEATH)) {
            sBeatenByOthers.insert(actor);
        }
        bool beaten = sBeatenByOthers.find(actor) != sBeatenByOthers.end();
        s32 stage = miniboss->getStage(actor);

        // The others beat it before this player came in. Its death would be a
        // cutscene for this player alone, and its intro too.
        if (othersDone && miniboss->skipToDead != nullptr &&
            (stage == BOSS_STAGE_INTRO_WAIT || (stage == BOSS_STAGE_NONE && IsNewInScene()))) {
            MMO_DEBUG_LOG("[MMOnline] Miniboss {}: the others beat it already", actor->id);
            CutsceneManager_ClearWaitingFor(actor->csId);
            miniboss->skipToDead(actor, gPlayState);
            continue;
        }

        if (miniboss->removeParts != nullptr &&
            (stage == BOSS_STAGE_NONE || stage == BOSS_STAGE_INTRO_WAIT || stage == BOSS_STAGE_HOLD)) {
            u32 gone[3] = {};
            for (const auto& [clientId, client] : MMOnline::Instance->clients) {
                const MMOnlineMinibossState* copy = IsInRoom(clientId, client) ? FindCopy(actor, client) : nullptr;
                for (size_t i = 0; copy != nullptr && copy->stage == BOSS_STAGE_NONE && i < ARRAY_COUNT(gone); i++) {
                    gone[i] |= copy->goneParts[i];
                }
            }
            miniboss->removeParts(actor, gPlayState, gone);
        }

        // Some start their intro in the first frame, before the next enemy packet.
        if (stage == BOSS_STAGE_INTRO_WAIT && (beaten || AnyCopyInStage(actor, BOSS_STAGE_NONE))) {
            SkipIntro(actor, miniboss);
            continue;
        }
        if (stage != BOSS_STAGE_NONE || isArriving) {
            continue;
        }
        if (!beaten && miniboss->loseAllHealth != nullptr) {
            if (actor->colChkInfo.health == 0 && sHasCompany) {
                miniboss->loseAllHealth(actor, gPlayState);
            }
        } else if (beaten || (actor->colChkInfo.health == 0 && sHasCompany)) {
            if (miniboss->startStage(actor, gPlayState, BOSS_STAGE_DEATH)) {
                MMO_DEBUG_LOG("[MMOnline] Miniboss {}: dies here too", actor->id);
            }
            continue;
        }
        for (s32 next : { BOSS_STAGE_SUMMON, BOSS_STAGE_SUMMON_2, BOSS_STAGE_HOLD }) {
            if (AnyCopyInStage(actor, next) && miniboss->startStage(actor, gPlayState, next)) {
                MMO_DEBUG_LOG("[MMOnline] Miniboss {}: goes to stage {} too", actor->id, next);
                break;
            }
        }
    }
}

bool IsReady() {
    return MMOnline::Instance != nullptr && MMOnline::Instance->isConnected && gPlayState != nullptr &&
           MMOnline::Instance->IsSaveLoaded();
}

} // namespace

namespace BossSync {

static bool IsOdolwa(const Actor* actor) {
    return actor->id == ACTOR_BOSS_01 && actor->params == ODOLWA;
}

bool IsMiniboss(const Actor* actor) {
    return FindMiniboss(actor) != nullptr;
}

void OnSceneInit() {
    sSceneStartMs = 0;
}

// The players of a scene send their state only to each other, so it takes a moment
// after the start of the scene until it is here. A miniboss whose intro starts at once
// would play it although the others are in the middle of the fight.
bool HoldsIntro(Actor* actor) {
    constexpr int64_t MAX_HOLD_MS = 1000;
    if (sSceneStartMs == 0) {
        sSceneStartMs = NowMs();
    }
    if (NowMs() - sSceneStartMs > MAX_HOLD_MS) {
        return false;
    }
    const Miniboss* miniboss = FindMiniboss(actor);
    if (miniboss == nullptr || miniboss->skipIntro == nullptr || miniboss->getStage(actor) != BOSS_STAGE_INTRO_WAIT) {
        return false;
    }
    return std::any_of(MMOnline::Instance->clients.begin(), MMOnline::Instance->clients.end(), [](const auto& entry) {
        const MMOnlineClientState& client = entry.second;
        return !client.self && entry.first != MMOnline::Instance->ownClientId && client.online && client.isSaveLoaded &&
               client.sceneNum == gPlayState->sceneId && client.boss.timeMs < sSceneStartMs;
    });
}

bool IsBoss(const Actor* actor) {
    return IsOdolwa(actor) || IsMiniboss(actor);
}

bool IsMinion(const Actor* actor) {
    return actor->id == ACTOR_EN_MINIDEATH || actor->id == ACTOR_EN_BIGPAMET || actor->id == ACTOR_EN_MINISLIME;
}

// It comes up where its boss stands at that moment, so that place does not name it.
bool HasMovingHome(const Actor* actor) {
    // Majora's later forms come up where the form before them stood.
    return actor->id == ACTOR_EN_MINISLIME || (actor->id == ACTOR_EN_KNIGHT && EnKnight_HasMovingHome(actor)) ||
           (actor->id == ACTOR_BOSS_07 && Boss07_IsFighter(actor));
}

bool BeforeState(Actor* actor, const void* actionFunc, const void* draw) {
    const Miniboss* miniboss = FindMiniboss(actor);
    return miniboss == nullptr || miniboss->beforeState == nullptr ||
           miniboss->beforeState(actor, gPlayState, actionFunc, draw);
}

void AfterState(Actor* actor) {
    const Miniboss* miniboss = FindMiniboss(actor);
    if (miniboss != nullptr && miniboss->afterState != nullptr) {
        miniboss->afterState(actor, gPlayState);
    }
}

bool IsSynced(const Actor* actor) {
    const Miniboss* miniboss = FindMiniboss(actor);
    if (miniboss != nullptr && miniboss->actsAlone) {
        return false;
    }
    return IsBoss(actor) || IsMinion(actor) || IsHelper(actor->id, actor->params);
}

bool IsNeverSpawned(s16 id, s16 params) {
    if (id == ACTOR_EN_TUBO_TRAP)
        return true;
    if (id == ACTOR_BOSS_01) {
        // The bugs of Odolwa need him.
        return !IsHelper(id, params) || Find() == nullptr;
    }
    // The owner of the Ghost Hut makes the Poe sisters on every machine, and Meg her clones.
    // A Bio Deku Baba head comes from its lily pad on every machine.
    if (id == ACTOR_BOSS_05) {
        return Boss05_IsLooseHead(params) || Boss05_IsFragment(params);
    }
    // A Deep Python comes from its wall in Pinnacle Rock on every machine, and needs it:
    // a copy without the wall as parent would crash.
    if (id == ACTOR_EN_DRAGON) {
        return true;
    }
    // Attacks that an enemy makes on every machine, with its own code: the fire of a
    // Wizrobe on the same frame of its synced attack, the small fish of Gyorg in its
    // cutscene. A sent copy would come twice. The Cuccos that a hurt Cucco calls only
    // go after the player who hurt it: that machine sends them as carried.
    if (id == ACTOR_EN_WIZ_FIRE || id == ACTOR_EN_TANRON3 || id == ACTOR_EN_ATTACK_NIW) {
        return true;
    }
    // The patrolling Gibdos come from the scene on every machine. A copy spawned
    // alone would start a whole new group of them on its path.
    if (id == ACTOR_EN_RAILGIBUD || id == ACTOR_EN_TALK_GIBUD) {
        return true;
    }
    return FindMiniboss(id) != nullptr || id == ACTOR_EN_MINIDEATH || id == ACTOR_EN_BIGPAMET ||
           id == ACTOR_EN_MINISLIME || id == ACTOR_EN_PO_SISTERS;
}

bool IsLocalOnly(const Actor* actor) {
    // The player that it deals with runs it, not the room master (FollowsGibdo in Packets.cpp).
    // A completed trade reaches everyone through the door switch.
    if (actor->id == ACTOR_EN_TALK_GIBUD)
        return true;
    // EnvironmentSync owns the same flying pot before and after its category changes.
    if (actor->id == ACTOR_EN_TUBO_TRAP)
        return true;
    // The ring of fire around a Garo. Every machine has its own one. The Cuccos that
    // a hurt Cucco calls are the machine's of the player they go after (carried).
    if (actor->id == ACTOR_EN_ENCOUNT3 || actor->id == ACTOR_EN_ATTACK_NIW) {
        return true;
    }
    // The owner of the Ghost Hut runs the game with the Poe sisters, for every player their own one.
    if (actor->id == ACTOR_EN_GB2 && gPlayState->sceneId == SCENE_TOUGITES && gPlayState->curSpawn == 1) {
        return true;
    }
    // The pieces of a beaten Bio Deku Baba head, and what Majora throws or shoots.
    if ((actor->id == ACTOR_BOSS_05 && Boss05_IsFragment(actor->params)) ||
        (actor->id == ACTOR_BOSS_07 && !Boss07_IsFighter(actor))) {
        return true;
    }
    // The fires that Dampé digs up.
    return actor->id == ACTOR_EN_BIGPO && !EnBigpo_IsFighter(actor);
}

s16 SyncParams(const Actor* actor) {
    switch (actor->id) {
        case ACTOR_EN_MINIDEATH:
            return (s16)EnMinideath_GetSyncParams(actor);
        case ACTOR_EN_MINISLIME:
            return (s16)EnMinislime_GetSyncParams(actor);
        case ACTOR_EN_PO_SISTERS:
            return (s16)EnPoSisters_GetSyncParams(actor);
        case ACTOR_EN_DEATH:
        case ACTOR_EN_PAMETFROG:
        case ACTOR_EN_BIGPAMET:
        case ACTOR_BOSS_04:
            return 0; // there is one, and its params are its state
        default:
            return actor->params;
    }
}

bool IsCutsceneAction(const Actor* actor, const void* actionFunc) {
    if (actor->id == ACTOR_BOSS_01) {
        return Boss01_IsCutsceneAction(actionFunc);
    }
    const Miniboss* miniboss = FindMiniboss(actor);
    return miniboss != nullptr && miniboss->isCutsceneAction(actionFunc);
}

bool IsHelper(s16 id, s16 params) {
    return id == ACTOR_BOSS_01 && params == ODOLWA_BUG;
}

Actor* Find() {
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first; actor != nullptr; actor = actor->next) {
        if (IsOdolwa(actor) && actor->update != nullptr && actor->init == nullptr) {
            return actor;
        }
    }
    return nullptr;
}

s32 Stage(Actor* actor) {
    if (IsOdolwa(actor)) {
        return Boss01_GetStage(actor);
    }
    const Miniboss* miniboss = FindMiniboss(actor);
    if (miniboss == nullptr) {
        return BOSS_STAGE_NONE;
    }
    // Not ready for the state of another copy.
    return actor->init != nullptr ? (s32)BOSS_STAGE_INTRO : miniboss->getStage(actor);
}

static bool CanFollowMiniboss(Actor* actor, const MMOnlineClientState& master) {
    const MMOnlineMinibossState* copy = FindCopy(actor, master);
    if (copy == nullptr || copy->stage != BOSS_STAGE_NONE) {
        return false;
    }
    s32 stage = Stage(actor);
    return stage == BOSS_STAGE_NONE ||
           (stage == BOSS_STAGE_INTRO_WAIT && SkipIntro(actor, FindMiniboss(actor)) && Stage(actor) == BOSS_STAGE_NONE);
}

bool CanFollow(Actor* actor, uint32_t masterId) {
    if (IsMinion(actor)) {
        return actor->init == nullptr && actor->parent != nullptr && actor->parent->update != nullptr &&
               IsMiniboss(actor->parent) && CanFollow(actor->parent, masterId);
    }
    if (!IsBoss(actor)) {
        return true;
    }
    auto master = MMOnline::Instance->clients.find(masterId);
    if (IsMiniboss(actor)) {
        return master != MMOnline::Instance->clients.end() && CanFollowMiniboss(actor, master->second);
    }
    if (master == MMOnline::Instance->clients.end() || master->second.boss.stage != BOSS_STAGE_NONE ||
        master->second.boss.actorId != actor->id) {
        return false;
    }

    s32 stage = Boss01_GetStage(actor);
    if (stage == BOSS_STAGE_INTRO_WAIT) {
        // The others are in the middle of the fight already.
        MMO_DEBUG_LOG("[MMOnline] Boss {}: the fight already runs", actor->id);
        Boss01_SkipIntro(actor, gPlayState);
        return true;
    }
    return stage == BOSS_STAGE_NONE;
}

void Update() {
    static u32 sLastFrame = 0;
    static s16 sLastScene = -1;
    if (!IsReady()) {
        sHasWarp = false;
        sOwnEffects.clear();
        return;
    }
    if (gPlayState->state.frames < sLastFrame || gPlayState->sceneId != sLastScene) {
        sHasWarp = false;
        sOwnEffects.clear();
    }
    sLastFrame = gPlayState->state.frames;
    sLastScene = gPlayState->sceneId;
    sHasCompany = std::any_of(MMOnline::Instance->clients.begin(), MMOnline::Instance->clients.end(),
                              [](const auto& entry) { return IsInRoom(entry.first, entry.second); });
    if (!sHasCompany) {
        // Nobody gets them, also not somebody who comes in later.
        sOwnEffects.clear();
    }

    // The boss guards against a player who attacks. A puppet has no attack of its
    // own.
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (client.puppet != nullptr && MMOnline_IsPuppetActor(client.puppet)) {
            Player* puppet = (Player*)client.puppet;
            puppet->unk_ADC = client.boss.swing;
            puppet->unk_D57 = client.boss.shoot;
        }
    }

    UpdateMinibosses();

    Actor* actor = Find();
    if (actor == nullptr || gPlayState->transitionTrigger != TRANS_TRIGGER_OFF) {
        return;
    }

    // A player who comes in after the fight does not have to see its end.
    constexpr u32 JUST_ARRIVED_FRAMES = 60;
    s32 stage = Boss01_GetStage(actor);
    if (stage != BOSS_STAGE_NONE && stage != BOSS_STAGE_INTRO_WAIT) {
        return;
    }

    bool arrived = stage == BOSS_STAGE_INTRO_WAIT || gPlayState->state.frames < JUST_ARRIVED_FRAMES;
    if (arrived && AnyInStage(BOSS_STAGE_DEAD)) {
        MMO_DEBUG_LOG("[MMOnline] Boss {}: the others beat it already", actor->id);
        Boss01_SkipToDead(actor, gPlayState);
    } else if (actor->colChkInfo.health == 0 || AnyInStage(BOSS_STAGE_DEATH) || AnyInStage(BOSS_STAGE_DEAD)) {
        MMO_DEBUG_LOG("[MMOnline] Boss {}: dies here too", actor->id);
        Boss01_StartStage(actor, gPlayState, BOSS_STAGE_DEATH);
    } else if (stage == BOSS_STAGE_NONE && !Boss01_HasSummonedBugs(actor) && AnyInStage(BOSS_STAGE_SUMMON)) {
        MMO_DEBUG_LOG("[MMOnline] Boss {}: summons here too", actor->id);
        Boss01_StartStage(actor, gPlayState, BOSS_STAGE_SUMMON);
    }
}

void AddToPayload(nlohmann::json& payload) {
    for (Actor* actor : OwnMinibosses()) {
        const Miniboss* miniboss = FindMiniboss(actor);
        const Vec3f& home = MMOnline_HomeOf(actor);
        nlohmann::json entry = nlohmann::json::array(
            { (int)actor->id, (int)SyncParams(actor), home.x, home.z, miniboss->getStage(actor) });
        if (miniboss->getGoneParts != nullptr) {
            u32 gone[3] = {};
            miniboss->getGoneParts(actor, gPlayState, gone);
            entry.push_back(nlohmann::json::array({ gone[0], gone[1], gone[2] }));
        }
        payload["minibosses"].push_back(std::move(entry));
    }

    Player* player = GET_PLAYER(gPlayState);
    Actor* actor = Find();
    if (actor == nullptr) {
        return;
    }
    payload["boss"] = nlohmann::json{
        { "id", (int)actor->id },
        { "stage", (int)Stage(actor) },
        { "swing", (int)player->unk_ADC },
        { "shoot", (int)player->unk_D57 },
    };
    if (sHasWarp) {
        payload["boss"]["warp"] = nlohmann::json::array({ sWarpX, sWarpZ });
    }
}

void SkipIntro(Actor* actor) {
    const Miniboss* miniboss = FindMiniboss(actor);
    if (miniboss != nullptr && miniboss->skipIntro != nullptr) {
        miniboss->skipIntro(actor, gPlayState);
    }
}

Actor* DebugStep(bool skipIntro, bool damage) {
    constexpr int64_t INTRO_WAIT_MS = 6000;
    constexpr u8 DAMAGE = 10;
    static std::map<Actor*, int64_t> sWaitingSinceMs;
    if (!IsReady()) {
        return nullptr;
    }

    std::vector<Actor*> own = OwnMinibosses();
    for (auto it = sWaitingSinceMs.begin(); it != sWaitingSinceMs.end();) {
        it = (std::find(own.begin(), own.end(), it->first) == own.end()) ? sWaitingSinceMs.erase(it) : std::next(it);
    }

    Player* player = GET_PLAYER(gPlayState);
    Actor* nearest = nullptr;
    f32 nearestDistSq = 0.0f;
    for (Actor* actor : own) {
        const Miniboss* miniboss = FindMiniboss(actor);
        s32 stage = miniboss->getStage(actor);
        if (stage == BOSS_STAGE_INTRO_WAIT && skipIntro && miniboss->skipIntro != nullptr) {
            auto since = sWaitingSinceMs.try_emplace(actor, NowMs()).first;
            if (NowMs() - since->second > INTRO_WAIT_MS) {
                MMO_DEBUG_LOG("[MMOnline] Debug boss test: skip the intro of id {}", actor->id);
                SkipIntro(actor, miniboss);
                sWaitingSinceMs.erase(since);
            }
            continue;
        }
        if (stage != BOSS_STAGE_NONE || actor->colChkInfo.health == 0) {
            continue;
        }
        f32 distSq = SQ(actor->world.pos.x - player->actor.world.pos.x) +
                     SQ(actor->world.pos.y - player->actor.world.pos.y) +
                     SQ(actor->world.pos.z - player->actor.world.pos.z);
        if (nearest == nullptr || distSq < nearestDistSq) {
            nearest = actor;
            nearestDistSq = distSq;
        }
    }
    if (!damage || nearest == nullptr) {
        return nullptr;
    }
    // As from a hit of this player: the room master starts the death from no health
    // (UpdateMinibosses), another player reports the hit (AfterActorUpdate).
    u8 health = nearest->colChkInfo.health;
    nearest->colChkInfo.health = health > DAMAGE ? (u8)(health - DAMAGE) : 0;
    MMO_DEBUG_LOG("[MMOnline] Debug boss test: hit id {} params {} health {} -> {}", nearest->id,
                  (int)SyncParams(nearest), (int)health, (int)nearest->colChkInfo.health);
    return nearest;
}

void ReadFromPayload(const nlohmann::json& payload, MMOnlineClientState& client) {
    client.boss = MMOnlineBossState{};
    client.boss.timeMs = NowMs();
    client.minibosses.clear();
    if (payload.contains("minibosses") && payload["minibosses"].is_array()) {
        constexpr size_t MAX_MINIBOSSES = 16;
        for (const auto& entry : payload["minibosses"]) {
            if (!entry.is_array() || entry.size() < 5 || client.minibosses.size() >= MAX_MINIBOSSES ||
                !std::all_of(entry.begin(), entry.begin() + 5, [](const auto& value) { return value.is_number(); })) {
                continue;
            }
            MMOnlineMinibossState copy;
            copy.id = (s16)entry[0].get<int>();
            copy.params = (s16)entry[1].get<int>();
            copy.home = { entry[2].get<f32>(), 0.0f, entry[3].get<f32>() };
            copy.stage = (u8)std::clamp(entry[4].get<int>(), 0, BOSS_STAGE_MAX - 1);
            if (entry.size() >= 6 && entry[5].is_array() && entry[5].size() == ARRAY_COUNT(copy.goneParts)) {
                for (size_t i = 0; i < ARRAY_COUNT(copy.goneParts); i++) {
                    copy.goneParts[i] = entry[5][i].is_number_unsigned() ? entry[5][i].get<u32>() : 0;
                }
            }
            client.minibosses.push_back(copy);
        }
    }
    if (!payload.contains("boss") || !payload["boss"].is_object()) {
        return;
    }
    const auto& entry = payload["boss"];
    int stage = entry.value("stage", 0);
    if (stage < 0 || stage >= BOSS_STAGE_MAX) {
        return;
    }
    client.boss.actorId = (s16)entry.value("id", -1);
    client.boss.stage = (u8)stage;
    client.boss.swing = (s8)std::clamp(entry.value("swing", 0), -100, 100);
    client.boss.shoot = (u8)std::clamp(entry.value("shoot", 0), 0, 100);
    if (entry.contains("warp") && entry["warp"].is_array() && entry["warp"].size() >= 2 &&
        entry["warp"][0].is_number() && entry["warp"][1].is_number()) {
        f32 x = entry["warp"][0].get<f32>();
        f32 z = entry["warp"][1].get<f32>();
        if (std::isfinite(x) && std::isfinite(z) && fabsf(x) < 1000.0f && fabsf(z) < 1000.0f) {
            client.boss.hasWarp = true;
            client.boss.warpX = x;
            client.boss.warpZ = z;
        }
    }
}

void AddEffects(nlohmann::json& payload) {
    if (sOwnEffects.empty()) {
        return;
    }
    payload["bossEffects"] = nlohmann::json::array();
    for (const OwnEffect& effect : sOwnEffects) {
        payload["bossEffects"].push_back(
            nlohmann::json::array({ effect.kind, effect.pos.x, effect.pos.y, effect.pos.z }));
    }
    sOwnEffects.clear();
}

void ReadEffects(const nlohmann::json& payload) {
    constexpr size_t MAX_EFFECTS = 32;
    if (!payload.contains("bossEffects") || !payload["bossEffects"].is_array() ||
        gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }
    Actor* actor = Find();
    if (actor == nullptr || Stage(actor) != BOSS_STAGE_NONE) {
        return;
    }
    size_t count = 0;
    for (const auto& entry : payload["bossEffects"]) {
        if (!entry.is_array() || entry.size() < 4 || ++count > MAX_EFFECTS ||
            !std::all_of(entry.begin(), entry.begin() + 4, [](const auto& value) { return value.is_number(); })) {
            continue;
        }
        int kind = entry[0].get<int>();
        Vec3f pos = { entry[1].get<f32>(), entry[2].get<f32>(), entry[3].get<f32>() };
        if (kind >= 0 && kind < BOSS_EFFECT_MAX && std::isfinite(pos.x) && std::isfinite(pos.y) &&
            std::isfinite(pos.z)) {
            MMO_DEBUG_LOG("[MMOnline] Boss effect {} at ({:.0f},{:.0f})", kind, pos.x, pos.z);
            Boss01_SpawnRemoteEffect(gPlayState, kind, &pos);
        }
    }
}

} // namespace BossSync

// MARK: - Called by the bosses

extern "C" void MMOnline_NotifyBossEffect(s32 effect, Vec3f* pos) {
    constexpr size_t MAX_WAITING = 32;
    if (IsReady() && sOwnEffects.size() < MAX_WAITING && MMOnline::Instance->IsEnemyRoomMaster()) {
        sOwnEffects.push_back(OwnEffect{ effect, *pos });
    }
}

// Not in the middle of walking in or of something else.
static bool CanJoinIntro(PlayState* play) {
    if (!IsReady()) {
        return false;
    }
    Player* player = GET_PLAYER(play);
    if (play->transitionTrigger != TRANS_TRIGGER_OFF || play->transitionMode != TRANS_MODE_OFF ||
        player->csAction != PLAYER_CSACTION_NONE ||
        (player->stateFlags1 &
         (PLAYER_STATE1_1 | PLAYER_STATE1_DEAD | PLAYER_STATE1_TALKING | PLAYER_STATE1_20000000))) {
        return false;
    }
    return true;
}

extern "C" s32 MMOnline_JoinsBossIntro(PlayState* play) {
    return CanJoinIntro(play) && AnyInStage(BOSS_STAGE_INTRO);
}

extern "C" Player* MMOnline_FindHeldPlayer(Actor* actor) {
    if (!IsReady()) {
        return nullptr;
    }
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (!IsInRoom(clientId, client) || client.puppet == nullptr || !MMOnline_IsPuppetActor(client.puppet)) {
            continue;
        }
        const MMOnlineMinibossState* copy = FindCopy(actor, client);
        if (copy != nullptr && copy->stage == BOSS_STAGE_HOLD) {
            return (Player*)client.puppet;
        }
    }
    return nullptr;
}

extern "C" s32 MMOnline_IsFoughtByOthers(s16 id, const Vec3f* home, f32 radius) {
    constexpr f32 SAME_HOME_DIST_SQ = 10.0f * 10.0f;
    if (!IsReady()) {
        return false;
    }
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        const Vec3f& pos = client.posRot.pos;
        if (!IsInRoom(clientId, client) || SQ(pos.x - home->x) + SQ(pos.z - home->z) > SQ(radius)) {
            continue;
        }
        for (const MMOnlineMinibossState& copy : client.minibosses) {
            if (copy.id == id && SQ(copy.home.x - home->x) + SQ(copy.home.z - home->z) < SAME_HOME_DIST_SQ &&
                copy.stage != BOSS_STAGE_INTRO_WAIT && copy.stage != BOSS_STAGE_DEATH) {
                return true;
            }
        }
    }
    return false;
}

extern "C" s32 MMOnline_HoldsIntro(Actor* actor) {
    return IsReady() && actor != nullptr && BossSync::HoldsIntro(actor);
}

extern "C" s32 MMOnline_HasCopyOf(s16 id, s16 params) {
    if (!IsReady()) {
        return false;
    }
    return std::any_of(MMOnline::Instance->clients.begin(), MMOnline::Instance->clients.end(),
                       [id, params](const auto& entry) {
                           return IsInRoom(entry.first, entry.second) &&
                                  std::any_of(entry.second.minibosses.begin(), entry.second.minibosses.end(),
                                              [id, params](const MMOnlineMinibossState& copy) {
                                                  return copy.id == id && copy.params == params;
                                              });
                       });
}

extern "C" s32 MMOnline_JoinsIntroOf(Actor* actor, PlayState* play) {
    return CanJoinIntro(play) && AnyCopyInStage(actor, BOSS_STAGE_INTRO);
}

extern "C" f32 MMOnline_BossCutsceneOffsetX(void) {
    constexpr f32 SPACE = 45.0f;
    constexpr int MAX_STEPS = 2;
    if (!IsReady()) {
        return 0.0f;
    }
    // Sorted by id, so every client counts the same way.
    int rank = 0;
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (clientId >= MMOnline::Instance->ownClientId) {
            break;
        }
        rank += IsInRoom(clientId, client) ? 1 : 0;
    }
    int step = std::min((rank + 1) / 2, MAX_STEPS);
    return (rank % 2 != 0 ? SPACE : -SPACE) * (f32)step;
}

extern "C" s32 MMOnline_FindRemoteBomb(Vec3f* from, f32 maxDist, Vec3f* pos) {
    if (!IsReady()) {
        return false;
    }
    f32 bestSq = maxDist > 0.0f ? SQ(maxDist) : SQ(10000.0f);
    bool found = false;
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (!IsInRoom(clientId, client)) {
            continue;
        }
        for (const MMOnlineShotState& shot : client.shots) {
            if (shot.hidden || shot.kind == MMOnlineShotKind::Arrow) {
                continue;
            }
            f32 distSq = Math3D_Vec3fDistSq(from, (Vec3f*)&shot.pos);
            if (distSq < bestSq) {
                bestSq = distSq;
                *pos = shot.pos;
                found = true;
            }
        }
    }
    return found;
}

// The players beat the boss at almost the same time, so "the first one decides" is
// not enough: everybody names a place some seconds before, or the place that somebody
// else named already. In the end the one of the lowest client id counts.
static bool FindBossWarp(bool withOwn, f32* x, f32* z) {
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (withOwn && sHasWarp && clientId >= MMOnline::Instance->ownClientId) {
            break;
        }
        if (IsInRoom(clientId, client) && client.boss.hasWarp) {
            *x = client.boss.warpX;
            *z = client.boss.warpZ;
            return true;
        }
    }
    if (withOwn && sHasWarp) {
        *x = sWarpX;
        *z = sWarpZ;
        return true;
    }
    return false;
}

extern "C" void MMOnline_ProposeBossWarp(f32 x, f32 z) {
    if (!IsReady()) {
        return;
    }
    FindBossWarp(false, &x, &z);
    sHasWarp = true;
    sWarpX = x;
    sWarpZ = z;
}

extern "C" s32 MMOnline_IsRemotePlayerNear(f32 x, f32 z, f32 dist) {
    if (!IsReady()) {
        return false;
    }
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (IsInRoom(clientId, client) && client.puppet != nullptr && MMOnline_IsPuppetActor(client.puppet) &&
            fabsf(x - client.puppet->world.pos.x) < dist && fabsf(z - client.puppet->world.pos.z) < dist) {
            return true;
        }
    }
    return false;
}

extern "C" void MMOnline_PlaceBossWarp(f32* x, f32* z) {
    if (!IsReady()) {
        return;
    }
    FindBossWarp(true, x, z);
    sHasWarp = true;
    sWarpX = *x;
    sWarpZ = *z;
}
