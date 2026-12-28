#include "MMOnline.h"
#include "BossSync.h"
#include "Chat.h"
#include "EnvironmentSync.h"
#include "2s2h/ObjectExtension/ActorListIndex.h"
#include "KeatonGrass.h"
#include "MenuPause.h"
#include "EnemyStateTable.h"
#include "WorldSync.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <vector>

#include <libultraship/bridge/consolevariablebridge.h>
#include <spdlog/spdlog.h>

#include "2s2h/BenGui/Notification.h"
#include "2s2h/NameTag/NameTag.h"
#include "2s2h/BenPort.h"

extern "C" {
#include "z64.h"
extern PlayState* gPlayState;
extern s32 gHorseIsMounted;
// The pull of a block, in z_player.c.
void Player_Action_47(Player* thisx, PlayState* play);
void MMOnline_StartSongOfDoubleTimePrompt(PlayState* play);
void MMOnline_StartInvertedSongOfTimePrompt(PlayState* play);
s32 Player_TryCsAction(PlayState* play, Player* player, PlayerCsAction csAction);
bool MMOnline_IsPuppetActor(Actor* actor);
extern ActorOverlay gActorOverlayTable[ACTOR_ID_MAX];
#include "overlays/actors/ovl_Bg_Ingate/z_bg_ingate.h"
#include "overlays/actors/ovl_En_Bomjimb/z_en_bomjimb.h"
#include "overlays/actors/ovl_En_Kakasi/z_en_kakasi.h"
#include "overlays/gamestates/ovl_title/z_title.h"
#include "overlays/actors/ovl_En_Elf/z_en_elf.h"
#include "overlays/actors/ovl_En_Horse/z_en_horse.h"
#include "overlays/actors/ovl_En_Stop_heishi/z_en_stop_heishi.h"
#include "overlays/actors/ovl_En_Talk_Gibud/z_en_talk_gibud.h"
#include "overlays/actors/ovl_En_Look_Nuts/z_en_look_nuts.h"
#include "overlays/actors/ovl_En_Ge2/z_en_ge2.h"
#include "overlays/actors/ovl_Obj_Oshihiki/z_obj_oshihiki.h"
#include "overlays/actors/ovl_En_Niw/z_en_niw.h"
#include "overlays/actors/ovl_En_Tanron5/z_en_tanron5.h"
#include "overlays/actors/ovl_En_M_Thunder/z_en_m_thunder.h"
#include "overlays/actors/ovl_En_Arrow/z_en_arrow.h"
#include "overlays/actors/ovl_En_Boom/z_en_boom.h"
#include "overlays/actors/ovl_En_Bom/z_en_bom.h"
#include "overlays/actors/ovl_En_Bom_Chu/z_en_bom_chu.h"
#include "overlays/actors/ovl_En_Bombf/z_en_bombf.h"
#include "overlays/actors/ovl_Arrow_Fire/z_arrow_fire.h"
#include "overlays/actors/ovl_Arrow_Ice/z_arrow_ice.h"
#include "overlays/actors/ovl_Arrow_Light/z_arrow_light.h"
#include "overlays/actors/ovl_En_Az/z_en_az.h"
#include "overlays/actors/ovl_En_Baba/z_en_baba.h"
#include "overlays/actors/ovl_En_Bom_Bowl_Man/z_en_bom_bowl_man.h"
#include "overlays/actors/ovl_En_Go/z_en_go.h"
#include "overlays/actors/ovl_En_Invadepoh/z_en_invadepoh.h"
#include "overlays/actors/ovl_En_Pamera/z_en_pamera.h"
#include "overlays/actors/ovl_En_Po_Composer/z_en_po_composer.h"
#include "overlays/actors/ovl_En_Tru/z_en_tru.h"
void EnBomBowlMan_Draw(Actor* thisx, PlayState* play);
void EnSellnuts_Draw(Actor* thisx, PlayState* play);
s32 EnTalkGibud_IsTrading(EnTalkGibud* gibdo, PlayState* play);
s32 EnTalkGibud_IsPrivate(EnTalkGibud* gibdo);
s32 EnTalkGibud_IsActive(EnTalkGibud* gibdo);
void EnTalkGibud_ShowRedead(EnTalkGibud* gibdo, PlayState* play);
void EnTalkGibud_SetupIdle(EnTalkGibud* gibdo);
void EnTalkGibud_SetupWalkToHome(EnTalkGibud* gibdo);
s32 EnTalkGibud_PlayerInRangeWithCorrectState(EnTalkGibud* gibdo, PlayState* play);
s32 CutsceneManager_GetStartMethod(void);
void CutsceneManager_ReleasePlayer(void);
Actor* CutsceneManager_GetTargetActor(void);
s16 CutsceneManager_GetSceneCsCount(void);
void CutsceneManager_SetTargetToPlayer(void);
s32 CutsceneManager_HasNextSceneCs(void);
}

static bool FollowsInCutscene(const Actor* actor);

namespace {
// A player has one spin attack, or a few sword beams in the air.
constexpr size_t MAX_THUNDER = 4;
// One in front of the mouth and those in flight.
constexpr size_t MAX_BUBBLES = 4;
constexpr size_t MAX_SHOTS = 12;
constexpr size_t MAX_SHOT_EVENTS = 16;

// A whole number field. A wrong type counts as the fallback.
int IntOf(const nlohmann::json& value, int fallback) {
    return value.is_number_integer() ? (int)value.get<s64>() : fallback;
}

// True when the packet comes from the scene and the room that this machine
// shows. Enemies live in one room, so a packet from another room must not move
// an enemy here.
bool SameRoom(const nlohmann::json& payload) {
    if (gPlayState == nullptr) {
        return false;
    }

    if (IntOf(payload.contains("sceneNum") ? payload["sceneNum"] : nlohmann::json(), -1) != (int)gPlayState->sceneId) {
        return false;
    }

    return IntOf(payload.contains("roomNum") ? payload["roomNum"] : nlohmann::json(), -1) ==
           (int)gPlayState->roomCtx.curRoom.num;
}

// A position from a packet as [x, y, z].
bool JsonVec3(const nlohmann::json& payload, const char* key, Vec3f& out) {
    if (!payload.contains(key) || !payload[key].is_array() || payload[key].size() < 3) {
        return false;
    }

    const auto& list = payload[key];
    if (!list[0].is_number() || !list[1].is_number() || !list[2].is_number()) {
        return false;
    }

    out.x = list[0].get<f32>();
    out.y = list[1].get<f32>();
    out.z = list[2].get<f32>();

    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

nlohmann::json Vec3fToJson(const Vec3f& v) {
    return nlohmann::json::array({ v.x, v.y, v.z });
}

nlohmann::json Vec3sToJson(const Vec3s& v) {
    return nlohmann::json::array({ v.x, v.y, v.z });
}

Vec3f JsonToVec3f(const nlohmann::json& j, const Vec3f& fallback) {
    if (!j.is_array() || j.size() < 3) {
        return fallback;
    }

    return Vec3f{ j[0].get<f32>(), j[1].get<f32>(), j[2].get<f32>() };
}

Vec3s JsonToVec3s(const nlohmann::json& j, const Vec3s& fallback) {
    if (!j.is_array() || j.size() < 3) {
        return fallback;
    }

    return Vec3s{ (s16)j[0].get<s32>(), (s16)j[1].get<s32>(), (s16)j[2].get<s32>() };
}

const char* CVarName() {
    // MMSteamLink gives the Steam name of the player.
    const char* steamName = getenv("MMO_NAME");
    if (steamName != nullptr && steamName[0] != '\0') {
        return steamName;
    }
    return CVarGetString(MMOnlineCVar::Name, "Link");
}

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// A server clock older than this is not trusted.
constexpr int64_t SERVER_TIME_MAX_AGE_MS = 2000;

// An NPC list older than this is not used. A stopped client must not hold the
// NPCs in place.
constexpr int64_t NPC_DATA_MAX_AGE_MS = 1000;

// Bookkeeping for the NPC sync log. It is file state, so ApplyRemoteNpcs has
// no static local variables.
struct NpcSyncState {
    uint32_t lastAuthority = 0;
    int64_t lastLogMs = 0;
};
NpcSyncState sNpcSync;

// Bookkeeping for the enemy sync log.
struct EnemySyncState {
    uint32_t lastMaster = 0;
    int64_t lastLogMs = 0;
};
EnemySyncState sEnemySync;

// The actors that this machine does not update (MMOnlineFrozenActors), and until
// when that holds, for the enemies and for the NPCs.
u8 sOwnFrozenActors = 0;
int64_t sFrozenUntilMs[2] = {};

// The enemy sync moves home.pos, because many enemy updates rebuild world.pos
// from home.pos every frame. The sort must keep using the home position from
// scene load, or the variant numbers would change and no longer match the
// authority.
struct EnemyHome {
    s16 id = 0;
    s16 params = 0;
    Vec3f pos = Vec3f{ 0.0f, 0.0f, 0.0f };
};
std::map<Actor*, EnemyHome> sEnemyHome;

// True while this machine kills an enemy because of a death packet. The kill
// must not go back to the other clients.
bool sApplyingRemoteDeath = false;

// Lowest health that this machine has seen or reported for each local enemy.
// The value only goes down. A follower compares its local health with this
// value to see a local hit, and reports that hit to the room master.
std::map<Actor*, u8> sEnemySyncedHealth;

// Enemies whose spawn this machine already sent, with the time of the last
// send. The room master repeats a spawn while a listener is near, because the
// server drops a spawn for a client that is not ready and the sender gets no
// answer. A pointer must leave the map with its actor, because a new actor can
// get the same address.
std::map<Actor*, int64_t> sSpawnSentMs;

// A local actor that follows the authority client. The state is a copy, so it
// stays valid when the next packet replaces the list.
struct FollowedEnemy {
    s16 id = 0;
    MMOnlineEnemyState state;
    bool updated = false;
    bool posed = false; // the pose was set in this frame
    // A player carries it, so it does not follow the room master.
    bool carried = false;
    bool wasHit = false;
    const void* actionBefore = nullptr; // before the update
};
std::map<Actor*, FollowedEnemy> sFollowedEnemies;
std::map<Actor*, FollowedEnemy> sFollowedNpcs;
// Since when a character waits to hear whether the others have it (WaitsForOthers).
std::map<Actor*, int64_t> sWaitsForOthersMs;
// The one of them that may start in this update.
Actor* sStartingNpc = nullptr;
constexpr int64_t WAIT_MS = 1500;

// A character that the scene only places for a player who came through one entrance, here
// for the others too (UpdateGuests).
struct Guest {
    s16 id = 0;
    uint32_t clientId = 0;
    s32 entrance = 0; // of the player who has the real one
    bool started = false;
    MMOnlineEnemyState state;
};
std::map<Actor*, Guest> sGuests;

// One such character of another player.
struct RemoteArrival {
    MMOnlineEnemyState state;
    bool isVisible = true;
    std::string look; // see ArrivalToJson
};
struct RemoteArrivals {
    s8 roomNum = -1;
    s32 entrance = 0;
    std::vector<RemoteArrival> list;
};
std::map<uint32_t, RemoteArrivals> sRemoteArrivals;
bool sSentArrivals = false;

// The entrance of this player, while a guest starts with the one of the other player.
bool sHasGuestEntrance = false;
s32 sOwnEntrance = 0;

void EndGuestEntrance() {
    if (sHasGuestEntrance) {
        gSaveContext.save.entrance = sOwnEntrance;
        sHasGuestEntrance = false;
    }
}

void BeginGuestEntrance(s32 entrance) {
    EndGuestEntrance();
    sOwnEntrance = gSaveContext.save.entrance;
    gSaveContext.save.entrance = entrance;
    sHasGuestEntrance = true;
}
constexpr int64_t WAIT_FROZEN_MS = 10000;
// Actors of the last frame whose update did not run, for example because they
// are out of view. They still have to move.
std::set<Actor*> sUpdatedActors;

// Enemies that this machine has just hit, with the time when the local reaction
// ends. Until then the local copy wins. The state of the room master does not
// know about the hit yet, and it would cancel the reaction.
std::map<Actor*, int64_t> sLocalHitUntilMs;
constexpr int64_t LOCAL_HIT_MS = 500;
// Enemies that this machine killed. They finish their own death, with the
// animation and the item, when the death packet comes back.
std::set<Actor*> sLocalKills;

// The other players that the actors of this machine can notice. Made again every
// frame. The puppet is null when it is not shown.
struct RemoteTarget {
    uint32_t clientId = 0;
    Vec3f pos{};
    bool sameRoom = false;
    // In a menu, a cutscene or a conversation. Enemies leave the player alone.
    bool frozen = false;
    Actor* puppet = nullptr;
};
std::vector<RemoteTarget> sRemoteTargets;
// True when this machine runs the enemy AI and other players are in the room.
bool sRunsEnemiesForOthers = false;
// The remote player that each enemy is after. Enemies after the local player are
// not in the map.
std::map<Actor*, uint32_t> sEnemyTargets;
// The puppet that the next actor update sees as the player, or null.
Actor* sUpdateTarget = nullptr;
Actor* sSavedPlayer = nullptr;
// The actor whose update runs now, and the freeze timer that the puppet had before.
// A scream must not stop the puppet: only the copy of that player stuns them.
Actor* sUpdatingActor = nullptr;
s16 sTargetFreezeTimer = 0;
// The speed that the puppet had before the update, when it was given one for it.
bool sRestoreTargetSpeed = false;
f32 sTargetSpeed = 0.0f;
// The enemy that grabbed the player of this machine (MMOnline_NotifyPlayerGrabbed).
Actor* sGrabbedBy = nullptr;
// Enemies that did something to the player of this machine that the others must
// not undo, such as Takkuri after a theft, and until when (MMOnline_NotifyEnemyEngaged).
std::map<Actor*, int64_t> sEngagedEnemies;
// While a boss hurts the player of this machine (MMOnline_PauseActorTarget).
Actor* sPausedTarget = nullptr;
bool sPausedDistances = false;
f32 sPausedXzDist = 0.0f;
s16 sPausedYaw = 0;
// The boss that took a hit in this update (MMOnline_NotifyBossHit).
Actor* sReportedHit = nullptr;
// The enemy whose hit in this update only the room master may carry out, and the
// reaction (MMOnline_NotifyEnemyPartHit).
Actor* sReportedPartActor = nullptr;
s32 sReportedPart = 0;
// The spawn points of the Bio Deku Babas in this room whose head is off. Every
// player sends them, so a player who comes in later, or who missed the packet,
// loses the same heads. The room loads them again with a head after a change of
// room, so the list is cleared then (ResetEnemySyncState).
std::vector<Vec3f> sGoneHeads;
constexpr f32 SAME_HEAD_DIST = 2.0f;

constexpr f32 ENEMY_SYNC_DIST_SQ = 4000.0f * 4000.0f;
constexpr f32 NPC_SYNC_DIST_SQ = 2000.0f * 2000.0f;

f32 DistSqXZ(const Vec3f& a, const Vec3f& b) {
    return SQ(a.x - b.x) + SQ(a.z - b.z);
}

// Counts for the debug log: how many drawn poses were the authority's pose.
uint32_t sPoseChecked = 0;
uint32_t sPoseMatched = 0;
uint32_t sNpcPoseChecked = 0;
uint32_t sNpcPoseMatched = 0;
uint32_t sBehaviorApplied = 0;
uint32_t sNpcStateReceived = 0;
uint32_t sNpcStateApplied = 0;
// NPCs whose last packet had an AI state that fitted the local copy.
std::set<Actor*> sNpcAiSynced;

// True while this player talks to the actor. Player.talkActor alone is not
// enough: it is also set when the player only stands next to an NPC.
bool IsTalkingTo(Actor* actor) {
    Player* player = GET_PLAYER(gPlayState);
    return (actor == gPlayState->msgCtx.talkActor && gPlayState->msgCtx.msgMode != MSGMODE_NONE) ||
           ((player->stateFlags1 & PLAYER_STATE1_TALKING) && actor == player->talkActor);
}

// NPCs that are busy with the player of this machine: they talk, play a cutscene
// or hand over an item. The value is the time when that ends. Meanwhile the other
// machines only show the NPC, so its text, its cutscene and its item stay here.
std::map<Actor*, int64_t> sBusyNpcs;
constexpr int64_t NPC_BUSY_MS = 500;
// The NPC whose update runs now, or null.
Actor* sUpdatingNpc = nullptr;

// The NPC that the open textbox belongs to, or null.
Actor* sTextNpc = nullptr;
// The player whose textbox this machine showed last, in which frame, and for how
// many frames already.
struct ShownText {
    uint32_t clientId = 0;
    u32 lastFrame = 0;
    s32 frames = 0;
};
ShownText sShownText;

// The Gibdos under the well are enemies, but they talk.
bool IsTalkingGibdo(const Actor* actor) {
    return actor->id == ACTOR_EN_TALK_GIBUD;
}

// The NPC that talks to this player now. A textbox without an NPC, for example for
// a found item, is private.
Actor* TalkingNpc() {
    if (sTextNpc == nullptr || gPlayState->msgCtx.msgMode == MSGMODE_NONE) {
        return nullptr;
    }
    // The NPC can be gone before its text is.
    for (u8 category : { ACTORCAT_NPC, ACTORCAT_ENEMY }) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor == sTextNpc) {
                return actor->update != nullptr && (category == ACTORCAT_NPC || IsTalkingGibdo(actor)) ? actor
                                                                                                       : nullptr;
            }
        }
    }
    return nullptr;
}

// True while the game shows something to this player that an NPC can wait for.
bool IsLocalPlayerOccupied() {
    Player* player = GET_PLAYER(gPlayState);
    return gPlayState->msgCtx.msgMode != MSGMODE_NONE || gPlayState->csCtx.state != CS_STATE_IDLE ||
           CutsceneManager_GetCurrentCsId() != CS_ID_NONE || player->csAction != PLAYER_CSACTION_NONE ||
           (player->stateFlags1 & (PLAYER_STATE1_TALKING | PLAYER_STATE1_400 | PLAYER_STATE1_20000000));
}

bool IsBusyWithLocalPlayer(Actor* actor) {
    return actor->category == ACTORCAT_NPC && (IsTalkingTo(actor) || sBusyNpcs.find(actor) != sBusyNpcs.end());
}

// The NPCs near this player while it talks or watches a cutscene, until when they
// stay this game's. A conversation can have more than one NPC (the mayor's meeting:
// the mayor, Mutoh and Viscen hand the text to each other), and each of them must
// run as the conversation needs, not as in the game of the room master. The others
// still see them as the room master has them.
std::map<Actor*, int64_t> sSceneNpcs;
constexpr f32 SCENE_NPC_DIST = 800.0f;
constexpr int64_t SCENE_NPC_RELEASE_MS = 1000;

// Some characters wait for a player who comes back from a game or a scene, and speak at once.
// That talk is this player's. Until it is over, the idle copy of another game must not take
// its place. The others see it from here.
struct ArrivalTalk {
    s16 id = 0;
    int64_t sinceMs = 0;
    int64_t talkedMs = 0;
    bool isDone = false;
};
std::map<Actor*, ArrivalTalk> sArrivalTalks;

bool SpeaksOnArrival(const Actor* actor) {
    s32 entrance = gSaveContext.save.entrance;
    switch (actor->id) {
        case ACTOR_EN_DNH:
            return entrance == ENTRANCE(TOURIST_INFORMATION, 1);
        case ACTOR_EN_SHN:
            return entrance == ENTRANCE(TOURIST_INFORMATION, 2);
        case ACTOR_EN_BJI_01:
            return entrance == ENTRANCE(ASTRAL_OBSERVATORY, 2);
        case ACTOR_EN_TAKARAYA:
            return entrance == ENTRANCE(TREASURE_CHEST_SHOP, 1);
        case ACTOR_EN_JGAME_TSN:
            return entrance == ENTRANCE(GREAT_BAY_COAST, 13);
        case ACTOR_EN_HS:
            return gPlayState->curSpawn == 1;
        case ACTOR_EN_OSN:
            return entrance == ENTRANCE(CLOCK_TOWER_INTERIOR, 2) || entrance == ENTRANCE(CLOCK_TOWER_INTERIOR, 3) ||
                   entrance == ENTRANCE(CLOCK_TOWER_INTERIOR, 6);
        case ACTOR_EN_BABA:
            return entrance == ENTRANCE(NORTH_CLOCK_TOWN, 7) &&
                   BOMB_SHOP_LADY_GET_TYPE(actor) == BOMB_SHOP_LADY_TYPE_IDLE;
        case ACTOR_EN_AZ:
            return entrance == ENTRANCE(WATERFALL_RAPIDS, 2);
        case ACTOR_EN_INVADEPOH:
            return entrance == ENTRANCE(ROMANI_RANCH, 6) &&
                   EN_INVADEPOH_GET_TYPE(actor) == EN_INVADEPOH_TYPE_ROMANI_REWARD;
        default:
            return false;
    }
}

bool IsArrivalTalk(Actor* actor) {
    auto it = sArrivalTalks.find(actor);
    return it != sArrivalTalks.end() && it->second.id == actor->id && !it->second.isDone;
}

void UpdateArrivalTalks() {
    // It speaks as soon as the screen is clear. When it never does, it is a normal NPC again.
    constexpr int64_t START_MS = 20000;
    constexpr int64_t END_MS = 1500;
    int64_t now = NowMs();
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr || sGuests.count(actor) != 0 || !SpeaksOnArrival(actor)) {
            continue;
        }
        ArrivalTalk& talk = sArrivalTalks[actor];
        if (talk.id != actor->id) {
            talk = ArrivalTalk{ actor->id, now };
        }
        if (IsBusyWithLocalPlayer(actor) || (talk.talkedMs != 0 && Play_InCsMode(gPlayState))) {
            talk.talkedMs = now;
        }
        talk.isDone = talk.isDone || (talk.talkedMs != 0 ? now - talk.talkedMs > END_MS
                                                         : now - talk.sinceMs > START_MS && !Play_InCsMode(gPlayState));
    }
}

bool RunsForLocalScene(Actor* actor) {
    auto it = sSceneNpcs.find(actor);
    return (it != sSceneNpcs.end() && NowMs() < it->second) || IsArrivalTalk(actor);
}

// An enemy holds the player of this machine: it grabbed, swallowed or carries them
// away. This machine runs it until it lets go, and the others follow. A puppet can
// not be grabbed (Player_GrabPlayer), so this is only true on one machine.
bool IsGrabberCategory(const Actor* actor);

bool HoldsLocalPlayer(Actor* actor) {
    if (gPlayState == nullptr || !IsGrabberCategory(actor)) {
        return false;
    }
    Player* player = MMOnline_LocalPlayer(gPlayState);
    if (player == nullptr) {
        return false;
    }
    if (player->actor.parent == actor || (player->csActor == actor && player->csAction != PLAYER_CSACTION_NONE)) {
        return true;
    }
    if (sGrabbedBy == actor) {
        if (player->stateFlags2 & PLAYER_STATE2_80) {
            return true;
        }
        sGrabbedBy = nullptr;
    }
    auto engaged = sEngagedEnemies.find(actor);
    if (engaged != sEngagedEnemies.end()) {
        if (NowMs() < engaged->second && actor->update != nullptr) {
            return true;
        }
        sEngagedEnemies.erase(engaged);
    }
    return false;
}

// Logs when an enemy starts or stops to hold a player, here or on another machine.
void LogHold(std::set<Actor*>& logged, Actor* actor, bool holds, const char* who) {
    if (holds && logged.insert(actor).second) {
        MMO_DEBUG_LOG("[MMOnline] Enemy {} holds {}", actor->id, who);
    } else if (!holds && logged.erase(actor) != 0) {
        MMO_DEBUG_LOG("[MMOnline] Enemy {} let go of {}", actor->id, who);
    }
}
std::set<Actor*> sLoggedOwnHolds;
// Rescue hits from other players on an enemy that holds the local player, for its
// next update, with the client that hit it.
struct PendingRescue {
    ActorSync::RescueHit hit;
    uint32_t clientId = 0;
};
std::map<Actor*, PendingRescue> sPendingRescues;
// The enemy that a hit of another player made let go of this one, and until when it does not
// grab them again. A hit ends the pause that the enemies have after a grab, so the next one
// would come with the end of their hurt animation, which takes about a second.
Actor* sRescuedFrom = nullptr;
int64_t sRescuedUntilMs = 0;
constexpr int64_t RESCUE_PAUSE_MS = 2500;
// The last rescue hit sent for an enemy. A sword stays in the collider for a few
// frames, and that is one hit.
std::map<Actor*, int64_t> sRescueSentMs;
constexpr int64_t RESCUE_REPEAT_MS = 400;
// A sword swing hits a ruin of the Twinmold arena on a few frames; it counts once.
constexpr int64_t RUIN_HIT_REPEAT_MS = 250;
// Test aid (DebugEnemyStep).
bool sDebugNoise = false;
bool sDebugEnemyNear = false;
std::set<Actor*> sLoggedOtherHolds;

// The enemies that grab the player. Most of them grab within a few frames of a
// jump or a drop, which a copy that follows packets would miss.
bool IsGrabber(s16 id) {
    switch (id) {
        case ACTOR_EN_RD:
        case ACTOR_EN_RAILGIBUD:
        case ACTOR_EN_TALK_GIBUD:
        case ACTOR_EN_RR:
        case ACTOR_EN_FLOORMAS:
        case ACTOR_EN_WALLMAS:
        case ACTOR_EN_WDHAND:
        case ACTOR_EN_DRAGON:
        case ACTOR_EN_BIGOKUTA: // a boss, sucks the player in and spits them out
            return true;
        default:
            return false;
    }
}

// The enemies that grab are enemies, and Big Octo, which is a boss.
bool IsGrabberCategory(const Actor* actor) {
    return actor->category == ACTORCAT_ENEMY || (actor->category == ACTORCAT_BOSS && IsGrabber(actor->id));
}

// The machine of the player that is nearest to an enemy that grabs runs it, so it
// goes after that player and grabs them in the right frame. The margin keeps it
// from going back and forth between two players at the same distance.
// The dogs of Clock Town bite a Deku Scrub. The bite is the dog's AT collider, and
// only the local player of a machine has a collider for it: a puppet takes no hit.
// So the machine of the Deku player that is nearest to the dog runs it, and the dog
// goes after that player and bites them there. The others follow that copy. The room
// master keeps it when its own player is that Deku, or when there is none.
bool RunsDogHere(Actor* actor, bool runsNow) {
    // The distance from which the dog notices a Deku Scrub (EnDg_ShouldReactToNonHumanPlayer),
    // and a longer one to keep it while it runs after this player.
    constexpr f32 NOTICE_DIST = 250.0f;
    constexpr f32 KEEP_DIST = 400.0f;
    constexpr f32 MARGIN = 40.0f;
    if (actor->id != ACTOR_EN_DG || MMOnline::Instance == nullptr || MMOnline::Instance->IsEnemyRoomMaster()) {
        return false;
    }
    Player* player = GET_PLAYER(gPlayState);
    if (player->transformation != PLAYER_FORM_DEKU || IsLocalPlayerOccupied()) {
        return false;
    }
    f32 own = std::sqrt(DistSqXZ(actor->world.pos, player->actor.world.pos));
    if (own > (runsNow ? KEEP_DIST : NOTICE_DIST)) {
        return false;
    }
    for (const RemoteTarget& target : sRemoteTargets) {
        if (!target.sameRoom || target.frozen || !MMOnline_IsPuppetActor(target.puppet) ||
            ((Player*)target.puppet)->transformation != PLAYER_FORM_DEKU) {
            continue;
        }
        f32 other = std::sqrt(DistSqXZ(actor->world.pos, target.pos));
        if (runsNow ? (other < own - MARGIN) : (other < own + MARGIN)) {
            return false;
        }
    }
    return true;
}

bool RunsGrabberHere(Actor* actor, bool runsNow) {
    constexpr f32 MAX_DIST = 600.0f;
    constexpr f32 MARGIN = 40.0f;
    if (!IsGrabber(actor->id) || MMOnline::Instance == nullptr || MMOnline::Instance->IsEnemyRoomMaster()) {
        return false;
    }
    Player* player = GET_PLAYER(gPlayState);
    f32 own = Math_Vec3f_DistXYZ(&player->actor.world.pos, &actor->world.pos);
    if (own > MAX_DIST || IsLocalPlayerOccupied()) {
        return false;
    }
    for (const RemoteTarget& target : sRemoteTargets) {
        if (!target.sameRoom || target.frozen) {
            continue;
        }
        f32 other = Math_Vec3f_DistXYZ((Vec3f*)&target.pos, &actor->world.pos);
        if (runsNow ? (other < own - MARGIN) : (other < own + MARGIN)) {
            return false;
        }
    }
    return true;
}

// Another player hit the enemy that holds the local player. The player leaves
// the grab as by mashing the buttons (Player_Action_72), and every enemy that
// grabs lets go when it sees that. A Wallmaster lifts the player in a cutscene
// instead, which ends here, so the player falls.
void FreeLocalPlayer(Actor* holder) {
    Player* player = GET_PLAYER(gPlayState);
    if (player->stateFlags2 & PLAYER_STATE2_80) {
        player->av2.actionVar2 = 100;
    } else if (holder->id == ACTOR_EN_WALLMAS && player->csActor == holder) {
        Player_SetCsAction(gPlayState, holder, PLAYER_CSACTION_END);
    }
    sGrabbedBy = nullptr;
    sEngagedEnemies.erase(holder);
    sRescuedFrom = holder;
    sRescuedUntilMs = NowMs() + RESCUE_PAUSE_MS;
}

bool IsHeldCarry(u8 carry) {
    return carry == MMONLINE_CARRY_HELD || carry == MMONLINE_CARRY_HOLDS_PLAYER;
}

// MARK: - Guards

// Guards that stop or catch a player by what that player is: the form, a mask, a
// flag. Each machine decides that for its own player, by the guard's own code.
// Everybody sees the same guard: the one of the player that it deals with, or else
// the one of the room master, whose state the others also take while it is idle.
bool IsGuard(const Actor* actor) {
    switch (actor->id) {
        case ACTOR_EN_STOP_HEISHI: // the gates of Clock Town
        case ACTOR_EN_GUARD_NUTS:  // the entrance of the Deku Palace
        case ACTOR_EN_LOOK_NUTS:   // the garden of the Deku Palace
        case ACTOR_EN_GE2:         // the patrols of the Pirates' Fortress
            return true;
        default:
            return false;
    }
}

// The guard on this machine deals with its player: it talks to them, has them in
// its cutscene, blocks the way or has seen them.
bool GuardBusyWithLocal(Actor* actor) {
    Player* player = GET_PLAYER(gPlayState);
    if (IsBusyWithLocalPlayer(actor) || player->csActor == actor) {
        return true;
    }
    switch (actor->id) {
        case ACTOR_EN_STOP_HEISHI: {
            // SOLDIER_ANIM_4 to 6 are the steps to block, and it walks home after.
            EnStopheishi* guard = (EnStopheishi*)actor;
            return (guard->animIndex >= 4 && guard->animIndex <= 6) ||
                   Math_Vec3f_DistXZ(&actor->world.pos, &actor->home.pos) > 3.0f;
        }
        case ACTOR_EN_LOOK_NUTS:
            return ((EnLookNuts*)actor)->isPlayerDetected != 0;
        case ACTOR_EN_GE2:
            return ((EnGe2*)actor)->detectedStatus != 0;
        default:
            return false;
    }
}

// MARK: - Cucco swarms

// The Cuccos that a hurt Cucco calls go after the player of the machine where it was
// hurt (its hit counter is local). That machine sends them as carried, and the others
// show copies of them that only follow those places and hurt nobody.
struct SwarmCopy {
    uint32_t clientId = 0;
    Vec3f home{};
    int64_t ms = 0;
};
std::map<Actor*, SwarmCopy> sSwarmCopies;
constexpr int64_t SWARM_COPY_MS = 400;
constexpr size_t MAX_SWARM_COPIES = 24;

bool IsSwarmCopy(Actor* actor) {
    return sSwarmCopies.count(actor) != 0;
}

// MARK: - Blocks

// Blocks that a player pushes or pulls. The machine of that player runs one while
// it moves, and the others take its place and state (layouts in EnemyStateTable.c).
// The room master sends the blocks that were moved, for a player who comes later.
bool IsBlockId(s16 id) {
    switch (id) {
        case ACTOR_OBJ_OSHIHIKI:   // the push blocks of the dungeons
        case ACTOR_OBJ_PZLBLOCK:   // puzzle blocks
        case ACTOR_OBJ_SKATEBLOCK: // ice blocks that slide
        case ACTOR_BG_IKANA_BLOCK: // the blocks of Ikana Castle and the Stone Tower
        case ACTOR_OBJ_ARMOS:      // the Armos statues
        case ACTOR_OBJ_GHAKA:      // Darmani's grave
        case ACTOR_BG_KIN2_SHELF:  // the shelves of the Oceanside Spider House
            return true;
        default:
            return false;
    }
}

bool IsBlock(const Actor* actor) {
    return (actor->category == ACTORCAT_PROP || actor->category == ACTORCAT_BG) && IsBlockId(actor->id);
}

constexpr u8 BLOCK_CATEGORIES[] = { ACTORCAT_PROP, ACTORCAT_BG };

// The local player pushes or pulls this block now.
bool IsPushedByLocal(Actor* actor) {
    Player* player = GET_PLAYER(gPlayState);
    return (player->stateFlags2 & PLAYER_STATE2_10) && player->rightHandActor == actor;
}

bool HasMovedThisFrame(const Actor* actor) {
    return Math_Vec3f_DistXYZ((Vec3f*)&actor->world.pos, (Vec3f*)&actor->prevPos) > 0.01f;
}

// Stacked blocks share a spawn point in x and z, so this compares the height too.
Actor* FindBlockByHome(s16 id, s16 params, const Vec3f& home) {
    constexpr f32 SAME_BLOCK_DIST = 5.0f;
    Actor* best = nullptr;
    f32 bestDistSq = SQ(SAME_BLOCK_DIST);
    for (u8 category : BLOCK_CATEGORIES) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || actor->id != id || actor->params != params) {
                continue;
            }
            auto it = sEnemyHome.find(actor);
            const Vec3f spawn = (it != sEnemyHome.end()) ? it->second.pos : actor->home.pos;
            f32 distSq = Math_Vec3f_DistXYZ((Vec3f*)&spawn, (Vec3f*)&home);
            distSq *= distSq;
            if (distSq <= bestDistSq) {
                best = actor;
                bestDistSq = distSq;
            }
        }
    }
    return best;
}

// The blocks that another machine moves, with the time of its last state. Their
// own update waits meanwhile.
std::map<Actor*, int64_t> sFollowedBlocksMs;
constexpr int64_t BLOCK_FOLLOW_MS = 250;

bool IsFollowedBlock(Actor* actor) {
    auto it = sFollowedBlocksMs.find(actor);
    return it != sFollowedBlocksMs.end() && NowMs() - it->second < BLOCK_FOLLOW_MS;
}

// The moved blocks of the room master, from its last player update.
struct BlockSnapshot {
    nlohmann::json list;
    bool sameTable = false;
    bool applied = true;
};
std::map<uint32_t, BlockSnapshot> sBlockSnapshots;
constexpr int64_t BLOCK_SNAPSHOT_MS = 2000;

// MARK: Players at one block

// The block that another player pushes or pulls, and which way it goes for them.
struct RemotePush {
    s16 id = 0;
    s16 params = 0;
    Vec3f home{};
    s16 dir = 0;
    int sceneNum = -1;
    int64_t ms = 0;
};
std::map<uint32_t, RemotePush> sRemotePushes;
constexpr int64_t REMOTE_PUSH_MS = 300;

// One player pushes at the normal speed. Each player more who pushes the same way
// adds half of it, up to twice the normal speed, however many players there are.
constexpr f32 BLOCK_SPEED_PER_HELPER = 0.5f;
constexpr f32 BLOCK_MAX_SPEED = 2.0f;
// The part of an extra block update that is not done yet, by block.
std::map<Actor*, f32> sBlockExtraSteps;
// When the local player started to push each block, for BLOCK_START_GRACE_MS.
std::map<Actor*, int64_t> sLocalPushStartMs;
constexpr int64_t BLOCK_START_GRACE_MS = 200;
// The block of this update, and its speed (BeforeActorUpdate to AfterActorUpdate).
Actor* sSpedBlock = nullptr;
f32 sBlockSpeed = 1.0f;

// The way the block goes for a player: away from the player when pushed, toward
// the player when pulled. The player faces the block in both.
s16 PushDir(s16 playerYaw, f32 force) {
    return force >= 0.0f ? playerYaw : (s16)(playerYaw + 0x8000);
}

// The local player's push of the block, or false.
bool LocalPush(Actor* actor, s16& dir) {
    Player* player = GET_PLAYER(gPlayState);
    if (!IsPushedByLocal(actor)) {
        return false;
    }
    bool pulls = player->actionFunc == Player_Action_47;
    dir = PushDir(player->actor.world.rot.y, pulls ? -1.0f : 1.0f);
    return true;
}

// The other players who push or pull this block now.
std::vector<std::pair<uint32_t, s16>> RemotePushersOf(Actor* actor) {
    std::vector<std::pair<uint32_t, s16>> pushers;
    int64_t now = NowMs();
    for (const auto& [clientId, push] : sRemotePushes) {
        if (now - push.ms >= REMOTE_PUSH_MS || push.sceneNum != gPlayState->sceneId || push.id != actor->id ||
            FindBlockByHome(push.id, push.params, push.home) != actor) {
            continue;
        }
        pushers.push_back({ clientId, push.dir });
    }
    return pushers;
}

// Of all the players at one block, the one with the lowest client id runs it.
bool LocalRunsBlock(Actor* actor, uint32_t ownClientId) {
    s16 dir;
    if (!LocalPush(actor, dir)) {
        return false;
    }
    for (const auto& [clientId, remoteDir] : RemotePushersOf(actor)) {
        if (clientId < ownClientId) {
            return false;
        }
    }
    return true;
}

// The local player pushes this block, and another player's machine runs it.
bool LocalHelpsBlock(Actor* actor, uint32_t ownClientId) {
    s16 dir;
    return LocalPush(actor, dir) && !LocalRunsBlock(actor, ownClientId);
}

// Adds the pushes of the other players to the block, as the game adds the push of
// each player to pushForce. Pushes the other way cancel, and the block stays. The
// block goes along one of its sides, so the sum is turned to the nearest one.
// Returns how fast the block goes.
f32 AddRemotePushes(Actor* actor, bool otherPlayerHere) {
    DynaPolyActor* dyna = (DynaPolyActor*)actor;
    s16 localDir;
    if (!LocalPush(actor, localDir)) {
        sLocalPushStartMs.erase(actor);
        return 1.0f;
    }
    if (fabsf(dyna->pushForce) < 0.001f) {
        return 1.0f;
    }
    // A push that starts cannot be stopped before the block is one step on. A block
    // at rest waits a moment, so the push of a player on the other side can come.
    auto started = sLocalPushStartMs.try_emplace(actor, NowMs()).first;
    if (otherPlayerHere && !HasMovedThisFrame(actor) && NowMs() - started->second < BLOCK_START_GRACE_MS) {
        dyna->pushForce = 0.0f;
        return 1.0f;
    }
    auto pushers = RemotePushersOf(actor);
    if (pushers.empty()) {
        return 1.0f;
    }
    f32 x = Math_SinS(localDir);
    f32 z = Math_CosS(localDir);
    for (const auto& [clientId, dir] : pushers) {
        x += Math_SinS(dir);
        z += Math_CosS(dir);
    }
    if (sqrtf(SQ(x) + SQ(z)) < 0.5f) {
        dyna->pushForce = 0.0f;
        return 1.0f;
    }
    s16 side = actor->shape.rot.y;
    s16 netDir = Math_Atan2S(x, z);
    s16 turned = (s16)(side + (s16)(((s32)(s16)(netDir - side) + 0x2000) & ~0x3FFF));
    // The force keeps its sign: + pushes along yRotation, - pulls against it.
    f32 force = fabsf(dyna->pushForce);
    s16 pushYaw = dyna->yRotation;
    if (std::abs((s16)(turned - pushYaw)) < 0x2000) {
        dyna->pushForce = force;
    } else if (std::abs((s16)(turned - (s16)(pushYaw + 0x8000))) < 0x2000) {
        dyna->pushForce = -force;
    } else {
        // Across the local player's push: the block goes the way of the others.
        dyna->yRotation = turned;
        dyna->pushForce = force;
    }
    static int64_t sNextPushLogMs = 0;
    if (NowMs() >= sNextPushLogMs) {
        sNextPushLogMs = NowMs() + 500;
        MMO_DEBUG_LOG("[MMOnline] Block {} pushed by {} more players, net {:.2f} force {:.1f}", actor->id,
                      pushers.size(), sqrtf(SQ(x) + SQ(z)), dyna->pushForce);
    }
    int along = 0;
    for (const auto& [clientId, dir] : pushers) {
        along += std::abs((s16)(dir - turned)) < 0x2000 ? 1 : 0;
    }
    along += std::abs((s16)(localDir - turned)) < 0x2000 ? 1 : 0;
    return std::min(1.0f + BLOCK_SPEED_PER_HELPER * std::max(along - 1, 0), BLOCK_MAX_SPEED);
}

void ApplyBlockState(Actor* actor, MMOnlineEnemyState& state);

void ApplySwarmCopy(uint32_t clientId, MMOnlineEnemyState& state) {
    Actor* copy = nullptr;
    for (auto& [actor, swarm] : sSwarmCopies) {
        if (swarm.clientId == clientId && Math_Vec3f_DistXYZ(&swarm.home, &state.home) < 1.0f) {
            copy = actor;
        }
    }
    if (copy == nullptr) {
        if (sSwarmCopies.size() >= MAX_SWARM_COPIES) {
            return;
        }
        copy = Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_EN_ATTACK_NIW, state.pos.x, state.pos.y,
                           state.pos.z, state.shapeRotX, state.shapeRotY, state.shapeRotZ, state.params);
        if (copy == nullptr) {
            return;
        }
        state.fresh = true;
    }
    sSwarmCopies[copy] = SwarmCopy{ clientId, state.home, NowMs() };
    ApplyBlockState(copy, state);
}

void ApplyBlockState(Actor* actor, MMOnlineEnemyState& state) {
    actor->world.pos = state.pos;
    actor->world.rot = { state.worldRotX, state.worldRotY, state.worldRotZ };
    actor->shape.rot = { state.shapeRotX, state.shapeRotY, state.shapeRotZ };
    if (state.fresh) {
        bool behavior = ActorSync::ApplyBehavior(actor, state.behavior, state.skeletons);
        ActorSync::ApplySkeletons(actor, state.skeletons, behavior);
        state.fresh = false;
    }
    // A push block moves from home and makes its rest place the new home. Without
    // that the next push here would start from the old place.
    if (actor->id == ACTOR_OBJ_OSHIHIKI && !(((ObjOshihiki*)actor)->stateFlags & PUSHBLOCK_PUSH)) {
        actor->home.pos.x = actor->world.pos.x;
        actor->home.pos.z = actor->world.pos.z;
    }
}

// The guards of other machines that deal with their players, by client, and the
// guards of the room master. Only drawn here.
struct GuardLook {
    MMOnlineEnemyState state;
    uint32_t clientId = 0;
    int64_t ms = 0;
};
std::map<Actor*, GuardLook> sGuardLooks;
constexpr int64_t GUARD_LOOK_MS = 500;

void KeepGuardLook(Actor* actor, const MMOnlineEnemyState& state, uint32_t clientId) {
    int64_t now = NowMs();
    auto it = sGuardLooks.find(actor);
    // Two players at one guard: the lower client id shows.
    if (it != sGuardLooks.end() && now - it->second.ms <= GUARD_LOOK_MS && it->second.clientId < clientId) {
        return;
    }
    GuardLook& look = sGuardLooks[actor];
    look.state = state;
    look.clientId = clientId;
    look.ms = now;
}

// A guard drawn as the one of another machine. The bytes of the actor are back
// after the draw, but its place only after its shadow, at the next draw, update or
// tick, so that no code of the game and no packet sees the other place.
struct GuardDraw {
    Actor* actor = nullptr;
    std::vector<u8> bytes;
    bool placeOnly = false;
    Vec3f pos;
    Vec3s worldRot;
    Vec3s shapeRot;
    f32 yOffset = 0.0f;
};
GuardDraw sGuardDraw;
// Test aid: where each guard was drawn last, and if as the one of another machine.
std::map<Actor*, std::pair<Vec3f, bool>> sGuardDrawnAt;

void RestoreGuardDraw() {
    Actor* actor = sGuardDraw.actor;
    if (actor == nullptr) {
        return;
    }
    if (!sGuardDraw.placeOnly) {
        memcpy((void*)actor, sGuardDraw.bytes.data(), sGuardDraw.bytes.size());
    }
    actor->world.pos = sGuardDraw.pos;
    actor->world.rot = sGuardDraw.worldRot;
    actor->shape.rot = sGuardDraw.shapeRot;
    actor->shape.yOffset = sGuardDraw.yOffset;
    sGuardDraw.actor = nullptr;
}

// The actors that this player carries or has just let go of, and until when this
// machine controls them.
std::map<Actor*, int64_t> sOwnCarried;
// The last packet had carried actors, so the others still follow them.
bool sSentCarried = false;
// A dog sits this long after a throw before it walks off.
constexpr int64_t CARRY_RELEASE_MS = 5000;

bool IsHeldByLocalPlayer(Actor* actor) {
    Player* player = GET_PLAYER(gPlayState);
    return player != nullptr && (player->heldActor == actor || actor->parent == &player->actor);
}

bool IsOwnCarried(Actor* actor) {
    return IsHeldByLocalPlayer(actor) || HoldsLocalPlayer(actor) || sOwnCarried.find(actor) != sOwnCarried.end();
}

// The categories with synced actors. NPCs and props have their own lists in the
// game, but the spawn point names them in the same way.
constexpr u8 SYNC_CATEGORIES[] = { ACTORCAT_ENEMY, ACTORCAT_NPC, ACTORCAT_PROP, ACTORCAT_BOSS };

bool IsCarryProp(const Actor* actor) {
    if (actor->category != ACTORCAT_PROP) {
        return false;
    }
    const PropLayout* layout = PropTable_Find(actor->id);
    return layout != nullptr && layout->canCarry;
}

// Cuccos walk around, so the room master drives them like enemies. Their health
// and their death stay local.
bool IsEnemyOrCucco(const Actor* actor) {
    return MMOnline_IsSyncedEnemy(actor) || (actor->category == ACTORCAT_PROP && actor->id == ACTOR_EN_NIW);
}

// Where each NPC was last seen, and since when it stands there.
struct NpcStand {
    Vec3f pos{};
    int64_t sinceMs = 0;
};
std::map<Actor*, NpcStand> sNpcStand;
// NPCs that another player talks to, with the time of that news.
std::map<Actor*, int64_t> sHeldByOthersMs;

// An NPC that stands still looks at the nearest player and speaks to it. The
// client of that player controls it. An NPC that walks belongs to the authority,
// because every client has it at another point of its path.
bool IsNearestToStandingNpc(Actor* actor, int64_t now) {
    constexpr f32 NEAR_DIST_SQ = 200.0f * 200.0f;
    constexpr int64_t STAND_MS = 1000;

    auto [stand, added] = sNpcStand.try_emplace(actor, NpcStand{ actor->world.pos, now });
    if (!added && DistSqXZ(stand->second.pos, actor->world.pos) > SQ(2.0f)) {
        stand->second = NpcStand{ actor->world.pos, now };
    }
    if (now - stand->second.sinceMs < STAND_MS) {
        return false;
    }

    f32 ownDistSq = DistSqXZ(GET_PLAYER(gPlayState)->actor.world.pos, actor->world.pos);
    return ownDistSq < NEAR_DIST_SQ && std::none_of(
                                           sRemoteTargets.begin(), sRemoteTargets.end(),
                                           [actor, ownDistSq](const RemoteTarget& target) {
                                               return DistSqXZ(target.pos, actor->world.pos) < ownDistSq;
                                           });
}

// MARK: - Gibdos of the well

// Every machine has its own Gibdo, which notices only the player there. The machine of the
// player that it goes after, or that hit it last, runs it until it is back home, and the
// others follow that copy. A trade only shares the pose, because its actions hold the player.

// Until when this machine takes the Gibdo from the one that ran it before.
std::map<Actor*, int64_t> sGibdoClaims;
constexpr int64_t GIBDO_CLAIM_MS = 400;
// When this machine last followed the Gibdo of another one. The list of followed enemies
// is made again every frame, after the packets are sent. The other game can hang for a
// moment, so this one waits before it goes on with the Gibdo of a player who left.
std::map<Actor*, int64_t> sGibdoFollowedMs;
constexpr int64_t GIBDO_FOLLOW_MS = 2000;
// It went after somebody before this update.
bool sWasGibdoActive = false;
constexpr int64_t GIBDO_RELEASE_MS = 300;

bool IsAwayFromHome(Actor* actor) {
    constexpr f32 HOME_DIST = 8.0f;
    return DistSqXZ(actor->world.pos, actor->home.pos) > SQ(HOME_DIST);
}

bool IsTradingGibdo(Actor* actor) {
    return IsTalkingGibdo(actor) && EnTalkGibud_IsTrading((EnTalkGibud*)actor, gPlayState);
}

bool IsBusyGibdo(Actor* actor) {
    return EnTalkGibud_IsActive((EnTalkGibud*)actor) || IsTradingGibdo(actor) || IsAwayFromHome(actor);
}

bool HasGibdoClaim(Actor* actor) {
    auto claim = sGibdoClaims.find(actor);
    return claim != sGibdoClaims.end() && NowMs() < claim->second;
}

bool HasFollowedGibdo(Actor* actor) {
    auto followed = sGibdoFollowedMs.find(actor);
    return followed != sGibdoFollowedMs.end() && NowMs() - followed->second < GIBDO_FOLLOW_MS;
}

void ClaimGibdo(Actor* actor) {
    MMO_DEBUG_LOG("[MMOnline] Gibdo {} goes after this player", actor->params);
    sGibdoClaims[actor] = NowMs() + GIBDO_CLAIM_MS;
    sOwnCarried[actor] = NowMs() + GIBDO_RELEASE_MS;
    sFollowedEnemies.erase(actor);
    sGibdoFollowedMs.erase(actor);
}

// True when this machine must follow the Gibdo of another player.
bool FollowsGibdo(Actor* actor, const MMOnlineEnemyState& state, uint32_t clientId) {
    if (IsTradingGibdo(actor) || HoldsLocalPlayer(actor)) {
        return false;
    }
    // One that holds a player counts most, and one that only stands there least.
    auto rank = [](const MMOnlineEnemyState& of) {
        return of.carry == MMONLINE_CARRY_HOLDS_PLAYER ? 2 : of.behavior.valid ? 1 : 0;
    };
    int theirs = rank(state);
    auto other = sFollowedEnemies.find(actor);
    if (other != sFollowedEnemies.end() && other->second.id == actor->id && rank(other->second.state) > theirs) {
        return false;
    }
    if (sOwnCarried.count(actor) == 0) {
        return true;
    }
    int own = EnTalkGibud_IsPrivate((EnTalkGibud*)actor) ? 0 : 1;
    bool isClaimed = HasGibdoClaim(actor);
    bool theyClaim = state.carry == MMONLINE_CARRY_HELD;
    bool yields = theirs != own            ? theirs > own
                  : isClaimed != theyClaim ? theyClaim
                                           : clientId < MMOnline::Instance->ownClientId;
    if (yields) {
        MMO_DEBUG_LOG("[MMOnline] Gibdo {} goes after client {}", actor->params, clientId);
        sOwnCarried.erase(actor);
        sGibdoClaims.erase(actor);
    }
    return yields;
}

void UpdateOwnCarried() {
    const uint32_t ownClientId = MMOnline::Instance->ownClientId;
    constexpr int64_t PROP_RELEASE_MS = 300;
    constexpr int64_t CUCCO_RELEASE_MS = 2000;
    constexpr int64_t TALK_RELEASE_MS = 1000;
    constexpr int64_t HELD_BY_OTHERS_MS = 500;
    constexpr int64_t HOLD_RELEASE_MS = 1500;
    constexpr int64_t GRABBER_RELEASE_MS = 300;
    constexpr int64_t GUARD_RELEASE_MS = 300;
    constexpr int64_t BLOCK_RELEASE_MS = 500;

    int64_t now = NowMs();
    bool occupied = IsLocalPlayerOccupied();
    std::set<Actor*> live;
    // A block that the local player pushes, the blocks that move with it, and a
    // block that still slides after the push.
    Actor* pushed = GET_PLAYER(gPlayState)->rightHandActor;
    bool pushing = (GET_PLAYER(gPlayState)->stateFlags2 & PLAYER_STATE2_10) && pushed != nullptr &&
                   pushed->update != nullptr && IsBlock(pushed) && LocalRunsBlock(pushed, ownClientId);
    for (u8 category : BLOCK_CATEGORIES) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || !IsBlock(actor)) {
                continue;
            }
            live.insert(actor);
            bool moving = HasMovedThisFrame(actor);
            // A helper at a block that another machine runs only sends its push.
            if (LocalHelpsBlock(actor, ownClientId)) {
                sOwnCarried.erase(actor);
                continue;
            }
            if (IsPushedByLocal(actor) || (pushing && moving && !IsFollowedBlock(actor)) ||
                (moving && sOwnCarried.count(actor) != 0)) {
                sOwnCarried[actor] = now + BLOCK_RELEASE_MS;
            }
        }
    }
    for (u8 category : SYNC_CATEGORIES) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || MMOnline_IsPuppetActor(actor)) {
                continue;
            }
            if (IsBlock(actor)) {
                continue;
            }
            live.insert(actor);

            if (actor->id == ACTOR_EN_ATTACK_NIW) {
                if (!IsSwarmCopy(actor)) {
                    sOwnCarried[actor] = now + GUARD_RELEASE_MS;
                }
                continue;
            }

            if (IsGuard(actor)) {
                // A guard that deals with this player: the others see this one.
                if (GuardBusyWithLocal(actor)) {
                    sOwnCarried[actor] = now + GUARD_RELEASE_MS;
                }
                continue;
            }
            if (IsTalkingGibdo(actor) && !HoldsLocalPlayer(actor)) {
                // A trade is always this machine's own.
                if (IsTradingGibdo(actor) || (!HasFollowedGibdo(actor) && IsBusyGibdo(actor))) {
                    sOwnCarried[actor] = now + GRABBER_RELEASE_MS;
                }
                continue;
            }
            if (category == ACTORCAT_NPC) {
                if (CartSync::Owns(actor)) {
                    sOwnCarried.erase(actor);
                    continue;
                }
                if (sGuests.count(actor) != 0) {
                    continue; // the player who has the real one sends it
                }
                auto held = sHeldByOthersMs.find(actor);
                bool heldByOther = held != sHeldByOthersMs.end() && now - held->second < HELD_BY_OTHERS_MS;
                bool nearest = IsNearestToStandingNpc(actor, now);
                // What a conversation started can go on after the text is closed.
                auto busy = sBusyNpcs.find(actor);
                if (IsTalkingTo(actor) || (busy != sBusyNpcs.end() && occupied)) {
                    sBusyNpcs[actor] = now + NPC_BUSY_MS;
                } else if (busy != sBusyNpcs.end() && now >= busy->second) {
                    sBusyNpcs.erase(busy);
                }
                if (occupied && !FollowsInCutscene(actor)) {
                    Player* player = GET_PLAYER(gPlayState);
                    bool sameRoom = actor->room < 0 || actor->room == gPlayState->roomCtx.curRoom.num;
                    if (sameRoom && Actor_WorldDistXYZToActor(actor, &player->actor) < SCENE_NPC_DIST) {
                        if (!RunsForLocalScene(actor)) {
                            MMO_DEBUG_LOG("[MMOnline] NPC {} runs here for this player's scene", actor->id);
                        }
                        sSceneNpcs[actor] = now + SCENE_NPC_RELEASE_MS;
                    }
                }
                if (IsBusyWithLocalPlayer(actor) || IsArrivalTalk(actor)) {
                    sOwnCarried[actor] = now + TALK_RELEASE_MS;
                } else if (nearest && !heldByOther && !(sOwnFrozenActors & MMONLINE_FROZEN_NPCS)) {
                    auto until = sOwnCarried.try_emplace(actor, 0).first;
                    until->second = std::max(until->second, now + 1);
                }
            } else if (HoldsLocalPlayer(actor)) {
                // What it does after it lets go comes from here too, until it is
                // back to its usual moves.
                sOwnCarried[actor] = now + HOLD_RELEASE_MS;
                LogHold(sLoggedOwnHolds, actor, true, "this player");
            } else if (IsGrabberCategory(actor) && RunsGrabberHere(actor, sOwnCarried.count(actor) != 0)) {
                sOwnCarried[actor] = now + GRABBER_RELEASE_MS;
            } else if (RunsDogHere(actor, sOwnCarried.count(actor) != 0)) {
                sOwnCarried[actor] = now + GRABBER_RELEASE_MS;
            } else if (category == ACTORCAT_ENEMY && IsTalkingTo(actor)) {
                // The patrolling Gibdos talk too. The text stays with this player.
                sOwnCarried[actor] = now + TALK_RELEASE_MS;
            } else if (IsHeldByLocalPlayer(actor)) {
                if (category == ACTORCAT_ENEMY) {
                    sOwnCarried[actor] = now + CARRY_RELEASE_MS;
                } else if (IsCarryProp(actor)) {
                    sOwnCarried[actor] = now + (actor->id == ACTOR_EN_NIW ? CUCCO_RELEASE_MS : PROP_RELEASE_MS);
                }
            }
        }
    }

    for (auto it = sOwnCarried.begin(); it != sOwnCarried.end();) {
        it = (now >= it->second || live.find(it->first) == live.end()) ? sOwnCarried.erase(it) : std::next(it);
    }
    for (auto it = sGibdoClaims.begin(); it != sGibdoClaims.end();) {
        it = (now >= it->second || live.find(it->first) == live.end()) ? sGibdoClaims.erase(it) : std::next(it);
    }
    for (auto it = sGibdoFollowedMs.begin(); it != sGibdoFollowedMs.end();) {
        it = (live.find(it->first) == live.end()) ? sGibdoFollowedMs.erase(it) : std::next(it);
    }
    for (auto it = sLoggedOwnHolds.begin(); it != sLoggedOwnHolds.end();) {
        Actor* actor = *it++;
        if (live.find(actor) == live.end() || !HoldsLocalPlayer(actor)) {
            LogHold(sLoggedOwnHolds, actor, false, "this player");
        }
    }
    for (auto it = sNpcStand.begin(); it != sNpcStand.end();) {
        it = (live.find(it->first) == live.end()) ? sNpcStand.erase(it) : std::next(it);
    }
    for (auto it = sSceneNpcs.begin(); it != sSceneNpcs.end();) {
        it = (live.find(it->first) == live.end() || now >= it->second) ? sSceneNpcs.erase(it) : std::next(it);
    }
    for (auto it = sBusyNpcs.begin(); it != sBusyNpcs.end();) {
        it = (live.find(it->first) == live.end()) ? sBusyNpcs.erase(it) : std::next(it);
    }
    for (auto it = sHeldByOthersMs.begin(); it != sHeldByOthersMs.end();) {
        it = (live.find(it->first) == live.end()) ? sHeldByOthersMs.erase(it) : std::next(it);
    }
}

// The hands of all remote players. A copy of a prop only checks that it has a
// parent: it is lifted while it has one, and thrown when it has none any more.
Actor sRemoteHands{};

// A prop in the hands of another player, or on its flight after that.
struct RemoteProp {
    s16 id = 0;
    uint32_t clientId = 0;
    bool held = false;
    bool seen = false;
    // The flight must not hurt an enemy a second time on this machine.
    bool noAttack = false;
    int64_t awakeUntilMs = 0;
};
std::map<Actor*, RemoteProp> sRemoteProps;

Collider* PropCollider(Actor* actor) {
    const PropLayout* layout = PropTable_Find(actor->id);
    return (Collider*)((u8*)actor + layout->collider);
}

ColliderElement* PropColliderElement(Actor* actor) {
    const PropLayout* layout = PropTable_Find(actor->id);
    if (layout->shape == PROP_JNTSPH) {
        ColliderJntSph* collider = (ColliderJntSph*)PropCollider(actor);
        return collider->elements != nullptr ? &collider->elements[0].base : nullptr;
    }
    if (layout->shape == PROP_TRIS) {
        // Only the one that was hit knows by what.
        ColliderTris* collider = (ColliderTris*)PropCollider(actor);
        for (int i = 0; collider->elements != nullptr && i < collider->count; i++) {
            if (collider->elements[i].base.acHitElem != nullptr) {
                return &collider->elements[i].base;
            }
        }
        return collider->elements != nullptr ? &collider->elements[0].base : nullptr;
    }
    return &((ColliderCylinder*)PropCollider(actor))->elem;
}

void ReleaseRemoteProp(Actor* actor, RemoteProp& prop) {
    constexpr int64_t FLIGHT_MS = 5000;

    prop.held = false;
    prop.awakeUntilMs = NowMs() + FLIGHT_MS;
    if (actor->parent == &sRemoteHands) {
        actor->parent = nullptr;
    }
    Collider* collider = PropCollider(actor);
    if (collider->atFlags & AT_ON) {
        collider->atFlags &= ~AT_ON;
        prop.noAttack = true;
    }
}

// Hits that other players made, for the props of this machine. A prop reads the
// damage type through this pointer, also some frames later.
ColliderElement sRemoteHits[32];
size_t sNextRemoteHit = 0;

bool IsRemoteHit(const ColliderElement* element) {
    return element >= &sRemoteHits[0] && element < &sRemoteHits[ARRAY_COUNT(sRemoteHits)];
}

// Some actors of the enemy category offer something to the player next to them:
// a dog can be carried, the undead talk to the right mask, and a dead enemy can
// be taken. They need the distance to the player of this machine, also when the
// room master is somewhere else.
bool OffersInteraction(Actor* actor) {
    switch (actor->id) {
        case ACTOR_EN_DG:
        case ACTOR_EN_NIW:
            return true;
        case ACTOR_EN_TALK_GIBUD:
        case ACTOR_EN_RAILGIBUD:
            return Player_GetMask(gPlayState) == PLAYER_MASK_GIBDO;
        case ACTOR_EN_RAIL_SKB:
            return Player_GetMask(gPlayState) == PLAYER_MASK_CAPTAIN;
        default:
            return actor->colChkInfo.health == 0;
    }
}

void MoveActorToward(Actor* actor, const Vec3f& from, const MMOnlineEnemyState& state) {
    Vec3f pos = state.motion.Position(from, state.pos, NowMs());

    // The focus point is above the feet, so it moves by the same distance.
    actor->focus.pos.x += pos.x - actor->world.pos.x;
    actor->focus.pos.y += pos.y - actor->world.pos.y;
    actor->focus.pos.z += pos.z - actor->world.pos.z;
    actor->world.pos = pos;
}

// Like Pierre, the NPC shows the whole encounter to everyone, but only the
// initiator advances the dialogue. Never install an active script as idle AI.
// Romani's own counter, countdown and result must run on each rider's game.
bool IsPoseOnlyNpc(Actor* actor) {
    return actor->id == ACTOR_EN_MA4 || actor->id == ACTOR_EN_HS ||
           (actor->category == ACTORCAT_NPC && (IsBusyWithLocalPlayer(actor) || RunsForLocalScene(actor) ||
                                                (actor->flags & ACTOR_FLAG_TALK_OFFER_AUTO_ACCEPTED))) ||
           actor->id == ACTOR_EN_BOMJIMA || actor->id == ACTOR_EN_BOMJIMB || actor->id == ACTOR_EN_BOMBERS ||
           actor->id == ACTOR_EN_BOMBERS2 || actor->id == ACTOR_EN_BOM_BOWL_MAN || actor->id == ACTOR_EN_DT ||
           actor->id == ACTOR_EN_MUTO || actor->id == ACTOR_EN_BAISEN;
}

// Sets the transform, the pose and the AI state.
void ApplyNpcState(Actor* actor, MMOnlineEnemyState& npc, const Vec3f& from) {
    MoveActorToward(actor, from, npc);

    actor->world.rot.x = npc.worldRotX;
    actor->world.rot.y = npc.worldRotY;
    actor->world.rot.z = npc.worldRotZ;
    actor->shape.rot.x = npc.shapeRotX;
    actor->shape.rot.y = npc.shapeRotY;
    actor->shape.rot.z = npc.shapeRotZ;

    if (std::isfinite(npc.velocity.x) && std::isfinite(npc.velocity.y) && std::isfinite(npc.velocity.z)) {
        actor->velocity = npc.velocity;
    }
    if (std::isfinite(npc.speed)) {
        actor->speed = npc.speed;
    }
    if (std::isfinite(npc.shapeYOffset)) {
        actor->shape.yOffset = npc.shapeYOffset;
    }

    // The business scrub hides in the air until a player startles him. Who talks to him has seen him.
    if (actor->id == ACTOR_EN_SELLNUTS && (actor->params & 1) && actor->init == nullptr && actor->draw == nullptr &&
        npc.carry == MMONLINE_CARRY_HELD) {
        actor->draw = EnSellnuts_Draw;
    }

    // Between two packets an NPC with synced AI goes on by itself.
    bool behavior = npc.fresh && npc.carry != MMONLINE_CARRY_HELD && !IsPoseOnlyNpc(actor) &&
                    ActorSync::ApplyBehavior(actor, npc.behavior, npc.skeletons);
    if (npc.fresh) {
        sNpcStateReceived++;
        sNpcStateApplied += behavior ? 1 : 0;
        if (behavior) {
            sNpcAiSynced.insert(actor);
        } else {
            sNpcAiSynced.erase(actor);
        }
    }
    if (npc.fresh || sNpcAiSynced.find(actor) == sNpcAiSynced.end()) {
        ActorSync::ApplySkeletons(actor, npc.skeletons, behavior);
    }
    npc.fresh = false;
}

// The part of an enemy that does not depend on where it stands: pose, AI state,
// speed and hit flash. Returns true when the AI state was set too.
bool ApplyEnemyAction(Actor* actor, const MMOnlineEnemyState& enemy) {
    s16 gibdoType = IsTalkingGibdo(actor) ? ((EnTalkGibud*)actor)->type : (s16)0;
    bool behavior = enemy.fresh && ActorSync::ApplyBehavior(actor, enemy.behavior, enemy.skeletons);
    if (IsTalkingGibdo(actor) && gibdoType != ((EnTalkGibud*)actor)->type) {
        EnTalkGibud_ShowRedead((EnTalkGibud*)actor, gPlayState);
    }
    // Between two packets, an enemy with synced AI goes on by itself. All other
    // enemies keep the last pose, because their own AI does something else.
    if (enemy.fresh || !enemy.behavior.valid) {
        ActorSync::ApplySkeletons(actor, enemy.skeletons, behavior);
    }

    if (std::isfinite(enemy.velocity.x) && std::isfinite(enemy.velocity.y) && std::isfinite(enemy.velocity.z)) {
        actor->velocity = enemy.velocity;
    }
    if (std::isfinite(enemy.speed)) {
        actor->speed = enemy.speed;
    }
    if (std::isfinite(enemy.gravity)) {
        actor->gravity = enemy.gravity;
    }
    if (enemy.fresh) {
        actor->freezeTimer = enemy.freezeTimer;
        actor->colorFilterParams = enemy.colorFilterParams;
        actor->colorFilterTimer = enemy.colorFilterTimer;
    }
    return behavior;
}

void ApplyEnemyState(Actor* actor, MMOnlineEnemyState& enemy, const Vec3f& from) {
    MoveActorToward(actor, from, enemy);

    actor->world.rot.x = enemy.worldRotX;
    actor->world.rot.y = enemy.worldRotY;
    actor->world.rot.z = enemy.worldRotZ;
    actor->shape.rot.x = enemy.shapeRotX;
    actor->shape.rot.y = enemy.shapeRotY;
    actor->shape.rot.z = enemy.shapeRotZ;

    if (std::isfinite(enemy.scale.x) && std::isfinite(enemy.scale.y) && std::isfinite(enemy.scale.z)) {
        actor->scale = enemy.scale;
    }
    actor->bgCheckFlags = enemy.bgCheckFlags;
    if (std::isfinite(enemy.shapeYOffset)) {
        actor->shape.yOffset = enemy.shapeYOffset;
    }
    if (std::isfinite(enemy.shadowScale)) {
        actor->shape.shadowScale = enemy.shadowScale;
    }
    actor->shape.shadowAlpha = enemy.shadowAlpha;

    if (ApplyEnemyAction(actor, enemy)) {
        sBehaviorApplied++;
    }
    enemy.fresh = false;
}

// Health only goes down, and the lower value of the two machines wins.
void SyncEnemyHealth(Actor* actor, const MMOnlineEnemyState& enemy) {
    // A miniboss can get new health for the second half of the fight.
    if (BossSync::IsMiniboss(actor) && enemy.hasHealth && sLocalHitUntilMs.find(actor) == sLocalHitUntilMs.end()) {
        actor->colChkInfo.health = enemy.health;
        sEnemySyncedHealth[actor] = enemy.health;
        return;
    }
    auto it = sEnemySyncedHealth.find(actor);
    u8 lowest = (it != sEnemySyncedHealth.end()) ? it->second : actor->colChkInfo.health;

    lowest = std::min(lowest, actor->colChkInfo.health);
    if (enemy.hasHealth) {
        lowest = std::min(lowest, enemy.health);
    }
    actor->colChkInfo.health = lowest;
    sEnemySyncedHealth[actor] = lowest;
}

// Two enemies with the same id and params are the same enemy when their spawn
// points are this close. The spawn point comes from scene load, so it is the
// same on every client.
constexpr f32 SAME_HOME_DIST = 80.0f;

// The spawn point from scene load names an enemy. It does not change when the
// enemy walks, so every client picks the same actor. A variant number would
// change as soon as two clients have a different number of enemies. An actor
// with no saved point has not moved yet, so its live home position is still the
// spawn point.
// Takes the nearest spawn point, because pots and NPCs can stand close together.
// The spawn point that names an actor before RecordHomes saved it.
Vec3f SpawnPointOf(const Actor* actor) {
    return BossSync::HasMovingHome(actor) ? Vec3f{ 0.0f, 0.0f, 0.0f } : actor->home.pos;
}

Actor* FindByHome(s16 id, s16 params, const Vec3f& home, u8 category, f32 maxDist) {
    Actor* best = nullptr;
    f32 bestDistSq = SQ(maxDist);

    for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr || actor->id != id || BossSync::SyncParams(actor) != params ||
            MMOnline_IsPuppetActor(actor) || sGuests.count(actor) != 0) {
            continue;
        }

        auto it = sEnemyHome.find(actor);
        const Vec3f spawn =
            (it != sEnemyHome.end() && it->second.id == actor->id) ? it->second.pos : SpawnPointOf(actor);
        f32 distSq = DistSqXZ(spawn, home);
        if (distSq <= bestDistSq && (best == nullptr || distSq < bestDistSq)) {
            best = actor;
            bestDistSq = distSq;
        }
    }

    return best;
}

Actor* FindEnemyByHome(s16 id, s16 params, const Vec3f& home) {
    if (id == ACTOR_BOSS_01) {
        // The bugs of Odolwa do not come from the scene. They can fall down close
        // together, and their spawn point arrives in the spawn packet.
        constexpr f32 SAME_BUG_DIST = 2.0f;
        return FindByHome(id, params, home, ACTORCAT_BOSS,
                          BossSync::IsHelper(id, params) ? SAME_BUG_DIST : SAME_HOME_DIST);
    }
    Actor* actor = FindByHome(id, params, home, ACTORCAT_ENEMY, SAME_HOME_DIST);
    return actor != nullptr ? actor : FindByHome(id, params, home, ACTORCAT_BOSS, SAME_HOME_DIST);
}

// The same for every synced actor: enemies, cuccos, NPCs and props.
Actor* FindSyncedByHome(s16 id, s16 params, const Vec3f& home) {
    // Props do not move before somebody takes them.
    constexpr f32 SAME_PROP_DIST = 5.0f;

    if (IsBlockId(id)) {
        return FindBlockByHome(id, params, home);
    }
    Actor* actor = FindEnemyByHome(id, params, home);
    if (actor == nullptr) {
        actor = FindByHome(id, params, home, ACTORCAT_NPC, SAME_HOME_DIST);
    }
    if (actor == nullptr && PropTable_Find(id) != nullptr) {
        actor = FindByHome(id, params, home, ACTORCAT_PROP, id == ACTOR_EN_NIW ? SAME_HOME_DIST : SAME_PROP_DIST);
    }
    return actor;
}

const Vec3f& HomeOf(Actor* actor) {
    auto home = sEnemyHome.find(actor);
    return home != sEnemyHome.end() ? home->second.pos : actor->home.pos;
}

// The enemies here that came as a spawn from the room master, not from the scene.
struct SpawnedCopy {
    s16 id = 0;
    s16 params = 0;
    int index = -1;
    Vec3f home{};
};
std::map<Actor*, SpawnedCopy> sSpawnedCopies;

// The place in the list of the scene names an actor better than its params. Many enemies
// change those: some when they start, and a Guay when it grows.
Actor* FindByListIndex(s16 id, int index) {
    if (index < 0) {
        return nullptr;
    }
    for (u8 category : { ACTORCAT_ENEMY, ACTORCAT_BOSS, ACTORCAT_NPC }) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update != nullptr && actor->id == id && actor->room == gPlayState->roomCtx.curRoom.num &&
                GetActorListIndex(actor) == index && sSpawnedCopies.find(actor) == sSpawnedCopies.end()) {
                return actor;
            }
        }
    }
    return nullptr;
}

// The scene places its actors at the start and again at every dawn and dusk. That is not
// at the same moment for every player: the game waits for the end of a talk, a menu or a
// cutscene. So the room master can tell about an enemy that comes here later, and the
// copy made for it goes away when the scene places the real one.
void RemoveDoubleCopies() {
    for (auto it = sSpawnedCopies.begin(); it != sSpawnedCopies.end();) {
        auto [copy, spawned] = *it;
        auto known = sEnemyHome.find(copy);
        if (known == sEnemyHome.end() || known->second.id != spawned.id) {
            it = sSpawnedCopies.erase(it); // it is gone
            continue;
        }
        Actor* real = FindByListIndex(spawned.id, spawned.index);
        if (real == nullptr && spawned.index < 0) {
            // It has no place in the list. One that something in the scene made here too, for
            // example a big snowball, has exactly the same spawn point.
            for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr;
                 actor = actor->next) {
                auto home = sEnemyHome.find(actor);
                if (actor->update != nullptr && actor->id == spawned.id && home != sEnemyHome.end() &&
                    BossSync::SyncParams(actor) == spawned.params && DistSqXZ(home->second.pos, spawned.home) < 1.0f &&
                    sSpawnedCopies.find(actor) == sSpawnedCopies.end()) {
                    real = actor;
                    break;
                }
            }
        }
        if (real == nullptr) {
            ++it;
            continue;
        }
        MMO_DEBUG_LOG("[MMOnline] Enemy spawn: the scene placed id {} itself, its copy goes", spawned.id);
        it = sSpawnedCopies.erase(it);
        sEnemyHome.erase(copy);
        sApplyingRemoteDeath = true;
        Actor_Kill(copy);
        sApplyingRemoteDeath = false;
    }
}

// Saves the spawn point of every new actor, before its AI can change home.pos,
// and forgets the actors that are gone.
void RecordHomes() {
    std::set<Actor*> live;
    for (u8 category : BLOCK_CATEGORIES) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || !IsBlock(actor)) {
                continue;
            }
            live.insert(actor);
            auto it = sEnemyHome.find(actor);
            if (it == sEnemyHome.end() || it->second.id != actor->id) {
                sEnemyHome[actor] = EnemyHome{ actor->id, actor->params, actor->home.pos };
            }
        }
    }
    for (u8 category : SYNC_CATEGORIES) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || MMOnline_IsPuppetActor(actor) ||
                (category == ACTORCAT_PROP && PropTable_Find(actor->id) == nullptr) ||
                (category == ACTORCAT_BOSS && !BossSync::IsSynced(actor))) {
                continue;
            }
            live.insert(actor);
            auto it = sEnemyHome.find(actor);
            if (it == sEnemyHome.end() || it->second.id != actor->id) {
                sEnemyHome[actor] = EnemyHome{ actor->id, actor->params, SpawnPointOf(actor) };
            }
        }
    }
    for (auto it = sEnemyHome.begin(); it != sEnemyHome.end();) {
        it = (live.find(it->first) == live.end()) ? sEnemyHome.erase(it) : std::next(it);
    }
    for (auto it = sEnemySyncedHealth.begin(); it != sEnemySyncedHealth.end();) {
        it = (live.find(it->first) == live.end()) ? sEnemySyncedHealth.erase(it) : std::next(it);
    }
    RemoveDoubleCopies();
}

// One enemy with every detail that the other clients need.
nlohmann::json EnemyToJson(Actor* actor, const Vec3f& homePos, bool withBehavior = false) {
    // The packets hold the normal arena of Twinmold.
    bool isWorm = actor->id == ACTOR_BOSS_02 && Boss02_IsFighter(actor);
    if (isWorm) {
        Boss02_BeginShare(actor);
    }
    nlohmann::json item = nlohmann::json::array({ (int)actor->id,
                                                  (int)BossSync::SyncParams(actor),
                                                  homePos.x,
                                                  homePos.y,
                                                  homePos.z,
                                                  actor->world.pos.x,
                                                  actor->world.pos.y,
                                                  actor->world.pos.z,
                                                  (int)actor->world.rot.x,
                                                  (int)actor->world.rot.y,
                                                  (int)actor->world.rot.z,
                                                  (int)actor->shape.rot.x,
                                                  (int)actor->shape.rot.y,
                                                  (int)actor->shape.rot.z,
                                                  actor->velocity.x,
                                                  actor->velocity.y,
                                                  actor->velocity.z,
                                                  actor->speed,
                                                  actor->gravity,
                                                  actor->scale.x,
                                                  actor->scale.y,
                                                  actor->scale.z,
                                                  (int)actor->colChkInfo.health,
                                                  (int)actor->colorFilterParams,
                                                  (int)actor->colorFilterTimer,
                                                  (int)actor->freezeTimer,
                                                  (int)actor->bgCheckFlags,
                                                  actor->shape.yOffset,
                                                  actor->shape.shadowScale,
                                                  (int)actor->shape.shadowAlpha });

    bool isPoseOnly = IsPoseOnlyNpc(actor) || (IsTalkingGibdo(actor) && EnTalkGibud_IsPrivate((EnTalkGibud*)actor));
    nlohmann::json behavior = isPoseOnly && !withBehavior ? nlohmann::json() : ActorSync::BehaviorToJson(actor);
    item.push_back(ActorSync::SkeletonsToJson(actor, !behavior.is_null()));
    auto target = sEnemyTargets.find(actor);
    uint32_t targetId = (target != sEnemyTargets.end()) ? target->second : MMOnline::Instance->ownClientId;
    item.push_back(nlohmann::json::array(
        { actor->xzDistToPlayer, actor->playerHeightRel, (int)actor->yawTowardsPlayer, targetId }));
    item.push_back(std::move(behavior));
    int carry = MMONLINE_CARRY_NONE;
    if (HoldsLocalPlayer(actor)) {
        carry = MMONLINE_CARRY_HOLDS_PLAYER;
    } else if (IsTalkingGibdo(actor)) {
        carry = HasGibdoClaim(actor) ? MMONLINE_CARRY_HELD : MMONLINE_CARRY_RELEASED;
    } else if (IsHeldByLocalPlayer(actor) || IsBusyWithLocalPlayer(actor) ||
               (actor->category == ACTORCAT_ENEMY && IsTalkingTo(actor)) ||
               (IsGuard(actor) && GuardBusyWithLocal(actor)) || (IsBlock(actor) && sOwnCarried.count(actor) != 0)) {
        carry = MMONLINE_CARRY_HELD;
    } else if (sOwnCarried.find(actor) != sOwnCarried.end()) {
        carry = MMONLINE_CARRY_RELEASED;
    }
    item.push_back(carry);
    if (isWorm) {
        Boss02_EndShare(actor);
    }
    return item;
}

// Reads what EnemyToJson wrote. The AI state is only used when the sender runs
// the same version of the game, see ActorSync::TableId.
bool EnemyFromJson(const nlohmann::json& entry, bool sameTable, MMOnlineEnemyState& enemy) {
    if (!entry.is_array() || entry.size() < 30) {
        return false;
    }

    enemy.id = (s16)entry[0].get<int>();
    enemy.params = (s16)entry[1].get<int>();
    enemy.home.x = entry[2].get<f32>();
    enemy.home.y = entry[3].get<f32>();
    enemy.home.z = entry[4].get<f32>();
    enemy.pos.x = entry[5].get<f32>();
    enemy.pos.y = entry[6].get<f32>();
    enemy.pos.z = entry[7].get<f32>();
    enemy.worldRotX = (s16)entry[8].get<int>();
    enemy.worldRotY = (s16)entry[9].get<int>();
    enemy.worldRotZ = (s16)entry[10].get<int>();
    enemy.shapeRotX = (s16)entry[11].get<int>();
    enemy.shapeRotY = (s16)entry[12].get<int>();
    enemy.shapeRotZ = (s16)entry[13].get<int>();
    enemy.velocity.x = entry[14].get<f32>();
    enemy.velocity.y = entry[15].get<f32>();
    enemy.velocity.z = entry[16].get<f32>();
    enemy.speed = entry[17].get<f32>();
    enemy.gravity = entry[18].get<f32>();
    enemy.scale.x = entry[19].get<f32>();
    enemy.scale.y = entry[20].get<f32>();
    enemy.scale.z = entry[21].get<f32>();
    enemy.health = (u8)entry[22].get<int>();
    enemy.colorFilterParams = (u16)entry[23].get<int>();
    enemy.colorFilterTimer = (u8)entry[24].get<int>();
    enemy.hasHealth = true;
    enemy.freezeTimer = (u16)entry[25].get<int>();
    enemy.bgCheckFlags = (u16)entry[26].get<int>();
    enemy.shapeYOffset = entry[27].get<f32>();
    enemy.shadowScale = entry[28].get<f32>();
    enemy.shadowAlpha = (u8)entry[29].get<int>();

    if (entry.size() >= 33) {
        enemy.skeletons = ActorSync::SkeletonsFromJson(entry[30]);
        if (entry[31].is_array() && entry[31].size() >= 3) {
            enemy.hasTarget = true;
            enemy.xzDistToPlayer = entry[31][0].get<f32>();
            enemy.playerHeightRel = entry[31][1].get<f32>();
            enemy.yawTowardsPlayer = (s16)entry[31][2].get<int>();
            if (entry[31].size() >= 4) {
                enemy.targetClientId = entry[31][3].get<uint32_t>();
            }
        }
        if (sameTable) {
            enemy.behavior = ActorSync::BehaviorFromJson(entry[32], enemy.id);
        }
        if (entry.size() >= 34) {
            enemy.carry = (u8)entry[33].get<int>();
        }
    }
    if (enemy.id == ACTOR_BOSS_02) {
        Boss02_FromSharedState(enemy.params, &enemy.pos, &enemy.velocity, &enemy.speed, &enemy.gravity, &enemy.scale);
    }
    return true;
}

// Builds the enemy list of the room master. The list holds every detail that
// the followers need: transform, animation pose and effects.
nlohmann::json BuildSyncListJson(u8 category, const std::vector<Vec3f>& origins, f32 maxDistSq, int maxCount) {
    nlohmann::json list = nlohmann::json::array();

    for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
        if ((int)list.size() >= maxCount) {
            break;
        }
        if (actor->update == nullptr || MMOnline_IsPuppetActor(actor) || sGuests.count(actor) != 0 ||
            (category == ACTORCAT_PROP && !IsEnemyOrCucco(actor)) || BossSync::IsLocalOnly(actor) ||
            // After its fight it talks to every player on their own machine.
            (category == ACTORCAT_NPC && (BossSync::IsMiniboss(actor) || CartSync::Owns(actor))) ||
            (category == ACTORCAT_BOSS && !BossSync::IsSynced(actor))) {
            continue;
        }
        if (std::none_of(origins.begin(), origins.end(), [actor, maxDistSq](const Vec3f& origin) {
                return DistSqXZ(actor->world.pos, origin) <= maxDistSq;
            })) {
            continue;
        }
        list.push_back(EnemyToJson(actor, HomeOf(actor)));
    }

    return list;
}

// MARK: - Characters of one entrance

// The scene places these only for a player who came through one entrance, so another player
// in the same scene did not have them.
bool IsArrival(const Actor* actor) {
    switch (actor->id) {
        case ACTOR_EN_TRU:
        case ACTOR_EN_RG:
            return true;
        case ACTOR_EN_PAMERA:
            return PAMELA_GET_F000(actor) == 0;
        case ACTOR_EN_AZ: {
            // The brothers of a race and after it. The ones that wait for a player are 0, 1 and 6.
            int type = BEAVER_GET_PARAM_F00(actor);
            return type >= 2 && type <= 5;
        }
        case ACTOR_EN_GO:
            return ENGO_GET_TYPE(actor) == ENGO_SPECTATOR;
        case ACTOR_EN_BABA:
            return gPlayState->sceneId == SCENE_BACKTOWN && BOMB_SHOP_LADY_GET_TYPE(actor) == BOMB_SHOP_LADY_TYPE_IDLE;
        case ACTOR_EN_BOM_BOWL_MAN:
            return ENBOMBOWLMAN_GET_F0(actor) != 0;
        case ACTOR_EN_PO_COMPOSER:
            return !POE_COMPOSER_IS_FLAT(actor) && POE_COMPOSER_SHARP_HEALED(actor);
        default:
            return false;
    }
}

// Koume and Pamela stay a normal NPC for everybody: each player can talk to them, and they
// go on when the player leaves for whom the scene placed them. The others are in the middle
// of something with one player, so the others only watch them.
bool StaysWithEverybody(s16 id) {
    return id == ACTOR_EN_TRU || id == ACTOR_EN_PAMERA;
}

constexpr u8 ARRIVAL_CATEGORIES[] = { ACTORCAT_NPC, ACTORCAT_ITEMACTION };

// What its draw function uses and the list of an NPC does not hold.
std::string LookOf(Actor* actor) {
    if (actor->id == ACTOR_EN_PO_COMPOSER) {
        EnPoComposer* sharp = (EnPoComposer*)actor;
        Color_RGBA8 colors[2] = { sharp->mainAlpha, sharp->lightColor };
        return ActorSync::EncodeBytes(colors, sizeof(colors));
    }
    return "";
}

nlohmann::json ArrivalsToJson() {
    nlohmann::json list = nlohmann::json::array();
    for (u8 category : ARRIVAL_CATEGORIES) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || actor->init != nullptr || !IsArrival(actor) || sGuests.count(actor) != 0 ||
                !ActorSync::HasSkeleton(actor)) {
                continue;
            }
            list.push_back(nlohmann::json::array(
                { EnemyToJson(actor, HomeOf(actor), true), actor->draw != nullptr, LookOf(actor) }));
        }
    }
    return list;
}
} // namespace

const Vec3f& MMOnline_HomeOf(Actor* actor) {
    return HomeOf(actor);
}

// MARK: - Outgoing

nlohmann::json MMOnline::PrepClientState() {
    nlohmann::json state;

    state["name"] = CVarName();
    state["room"] = CVarGetString(MMOnlineCVar::Room, "default");
    state["version"] = ClientVersion;
    state["online"] = true;

    if (IsSaveLoaded()) {
        state["isSaveLoaded"] = true;
        state["sceneNum"] = (int)gPlayState->sceneId;
        state["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
        state["entranceIndex"] = gSaveContext.save.entrance;
        state["form"] = (int)gSaveContext.save.playerForm;
    } else {
        state["isSaveLoaded"] = false;
        state["sceneNum"] = -1;
        state["roomNum"] = -1;
        state["entranceIndex"] = 0;
        state["form"] = (int)PLAYER_FORM_HUMAN;
    }

    return state;
}

void MMOnline::SendPacket_Handshake() {
    nlohmann::json payload;
    payload["type"] = HANDSHAKE;
    payload["clientId"] = ownClientId;
    if (!sessionKey.empty()) {
        payload["session"] = sessionKey;
    }
    payload["room"] = CVarGetString(MMOnlineCVar::Room, "default");
    // The game of the host, started by MMSteamLink. With --one-room the server puts
    // everybody into the room of this game.
    const char* roomOwner = getenv("MMO_ROOM_OWNER");
    if (roomOwner != nullptr && roomOwner[0] == '1') {
        payload["roomOwner"] = true;
        // The server got the same key from MMSteamLink. No other player has it.
        if (const char* key = getenv("MMO_ROOM_KEY"); key != nullptr) {
            payload["roomKey"] = key;
        }
    }
    if (MMOnline_IsRoomChosen()) {
        payload["roomChosen"] = true;
    }
    payload["state"] = PrepClientState();

    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_UpdateClientState() {
    nlohmann::json payload;
    payload["type"] = UPDATE_CLIENT_STATE;
    payload["clientId"] = ownClientId;
    payload["state"] = PrepClientState();

    SendJsonToRemote(payload);
}

// Tatl, and the spin attack light and sword beams of the local player.
// MARK: - Arrows, nuts and bombs

// The shots of the local player by their actor. An enemy can have the same actors,
// so the first frame decides who a shot belongs to.
struct KnownShot {
    u32 id = 0;
    bool own = false;
    bool done = false; // its explosion was sent
    bool seen = false;
};
static std::map<const Actor*, KnownShot> sKnownShots;
static std::vector<MMOnlineShotState> sOwnShots;
static std::vector<MMOnlineShotEvent> sOwnShotEvents;

static bool IsShotSfx(int sfxId) {
    return sfxId == NA_SE_IT_BOMB_EXPLOSION || sfxId == NA_SE_IT_BOMB_UNEXPLOSION || sfxId == NA_SE_IT_DEKU ||
           sfxId == NA_SE_IT_SLING_REFLECT || sfxId == NA_SE_IT_DEKUNUTS_BUBLE_VANISH;
}

static void PushShotEvent(MMOnlineShotEffect effect, const Vec3f& pos, u16 sfxId) {
    if (sOwnShotEvents.size() < MAX_SHOT_EVENTS) {
        sOwnShotEvents.push_back(MMOnlineShotEvent{ effect, pos, sfxId });
    }
}

bool MMOnline_IsOwnShot(const Actor* actor) {
    auto it = sKnownShots.find(actor);
    return it != sKnownShots.end() && it->second.own;
}

// Nuts, seeds and bubbles burst where they hit. A shot that only runs out of time
// hits nothing.
void MMOnline_OnShotKilled(const Actor* actor) {
    if (actor->id != ACTOR_EN_ARROW || actor->params < ARROW_TYPE_SLINGSHOT || !MMOnline_IsOwnShot(actor)) {
        return;
    }
    const EnArrow* arrow = (const EnArrow*)actor;
    if (arrow->unk_262 == 0 && !(arrow->collider.base.atFlags & AT_HIT)) {
        return;
    }
    u16 sfxId = actor->params == ARROW_TYPE_DEKU_NUT    ? NA_SE_IT_DEKU
                : actor->params == ARROW_TYPE_SLINGSHOT ? NA_SE_IT_SLING_REFLECT
                                                        : NA_SE_IT_DEKUNUTS_BUBLE_VANISH;
    PushShotEvent(MMOnlineShotEffect::Flash, actor->world.pos, sfxId);
}

// The copies that this machine spawns for another player must not go out again.
bool gMMOnlineSpawnsRemoteShot = false;

// An ice arrow makes a platform on the water.
void MMOnline_OnIceFloeSpawned(const Actor* actor) {
    if (actor != nullptr && actor->id == ACTOR_BG_ICEFLOE && !gMMOnlineSpawnsRemoteShot) {
        PushShotEvent(MMOnlineShotEffect::IceFloe, actor->home.pos, 0);
    }
}

static bool ReadMagicArrow(const Actor* arrow, MMOnlineShotState& shot) {
    const Actor* effect = arrow->child;
    if (effect == nullptr || effect->update == nullptr) {
        return false;
    }
    auto copy = [&shot](const auto* it) {
        shot.magicRadius = it->radius;
        shot.magicHeight = it->height;
        shot.magicAlpha = it->alpha;
        shot.magicTimer = it->timer;
    };
    if (effect->id == ACTOR_ARROW_FIRE) {
        copy((const ArrowFire*)effect);
    } else if (effect->id == ACTOR_ARROW_ICE) {
        copy((const ArrowIce*)effect);
    } else if (effect->id == ACTOR_ARROW_LIGHT) {
        copy((const ArrowLight*)effect);
    } else {
        return false;
    }
    shot.magicPos = effect->world.pos;
    shot.magicRot = effect->shape.rot;
    return true;
}

static bool IsNewShotOwn(const Actor* actor, const Player* player) {
    if (actor->parent == &player->actor) {
        return true;
    }
    f32 distSq = Math3D_Vec3fDistSq((Vec3f*)&actor->world.pos, (Vec3f*)&player->actor.world.pos);
    if (actor->id == ACTOR_EN_ARROW) {
        return actor->params >= ARROW_TYPE_NORMAL_LIT && distSq < SQ(200.0f);
    }
    // The blast mask: a bomb at the head that goes off at once.
    return actor->id == ACTOR_EN_BOM && (actor->params != BOMB_TYPE_BODY || ((const EnBom*)actor)->timer == 0) &&
           player->currentMask == PLAYER_MASK_BLAST && distSq < SQ(80.0f);
}

void MMOnline::UpdateOwnShots() {
    static u32 nextId = 1;

    sOwnShots.clear();
    if (!IsSaveLoaded() || GET_PLAYER(gPlayState) == nullptr) {
        sKnownShots.clear();
        sOwnShotEvents.clear();
        return;
    }

    Player* player = GET_PLAYER(gPlayState);
    for (u8 category : { ACTORCAT_ITEMACTION, ACTORCAT_EXPLOSIVES }) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            bool isArrow = actor->id == ACTOR_EN_ARROW;
            bool isBomb = actor->id == ACTOR_EN_BOM;
            bool isChu = actor->id == ACTOR_EN_BOM_CHU;
            bool isFlower = actor->id == ACTOR_EN_BOMBF;
            if (actor->update == nullptr || actor->init != nullptr || !(isArrow || isBomb || isChu || isFlower)) {
                continue;
            }

            auto [it, isNew] = sKnownShots.try_emplace(actor);
            KnownShot& known = it->second;
            known.seen = true;
            if (isNew) {
                known.id = nextId++;
                known.own = IsNewShotOwn(actor, player);
            } else if (!known.own && actor->parent == &player->actor) {
                known.own = true; // taken from the ground
            }
            if (!known.own) {
                continue;
            }

            MMOnlineShotState shot;
            shot.id = known.id;
            shot.pos = actor->world.pos;
            shot.pos.y += actor->shape.yOffset * actor->scale.y;
            shot.rot = actor->shape.rot;
            shot.scale = actor->scale.x;
            shot.speed = actor->speed;
            shot.velocityY = actor->velocity.y;

            if (isArrow) {
                const EnArrow* arrow = (const EnArrow*)actor;
                if (actor->params < ARROW_TYPE_NORMAL_LIT || actor->params == ARROW_TYPE_DEKU_BUBBLE) {
                    continue; // the bubble has its own list
                }
                shot.kind = MMOnlineShotKind::Arrow;
                shot.type = (u8)actor->params;
                shot.hidden = actor->draw == nullptr;
                shot.hit = (arrow->unk_261 & 1) != 0;
                shot.bounced = (arrow->unk_261 & 2) != 0;
                shot.timer = arrow->unk_260;
                shot.magic = ARROW_IS_MAGICAL(actor->params) && ReadMagicArrow(actor, shot);
            } else if (isBomb) {
                const EnBom* bomb = (const EnBom*)actor;
                // The fizzle of a bomb in the water and the explosion have no bomb.
                if (bomb->unk_1FC != 0 || actor->params != BOMB_TYPE_BODY) {
                    if (!known.done) {
                        known.done = true;
                        Vec3f pos = actor->world.pos;
                        if (bomb->unk_1FC != 0) {
                            pos.y += actor->depthInWater;
                            PushShotEvent(MMOnlineShotEffect::WetBomb, pos, NA_SE_IT_BOMB_UNEXPLOSION);
                        } else {
                            pos.y += actor->parent != nullptr ? 30.0f : 0.0f;
                            // The sound of a bomb that is known goes out with the other sounds.
                            PushShotEvent(bomb->isPowderKeg ? MMOnlineShotEffect::BigExplosion
                                                            : MMOnlineShotEffect::Explosion,
                                          pos, isNew ? NA_SE_IT_BOMB_EXPLOSION : 0);
                        }
                    }
                    if (actor->params != BOMB_TYPE_BODY) {
                        continue;
                    }
                }
                shot.kind = MMOnlineShotKind::Bomb;
                shot.type = bomb->isPowderKeg ? 1 : 0;
                shot.timer = bomb->timer;
                shot.glow = bomb->unk_1F4;
                shot.roll = bomb->unk_1FA;
                shot.yaw = actor->world.rot.y;
                shot.hit = bomb->unk_1FC != 0;
            } else if (isChu) {
                const EnBomChu* chu = (const EnBomChu*)actor;
                if (actor->draw == nullptr) {
                    if (!known.done) {
                        known.done = true;
                        PushShotEvent(MMOnlineShotEffect::Explosion, actor->world.pos, NA_SE_IT_BOMB_EXPLOSION);
                    }
                    continue;
                }
                shot.kind = MMOnlineShotKind::Bombchu;
                shot.timer = chu->timer;
                shot.hit = !chu->isMoving;
            } else {
                const EnBombf* flower = (const EnBombf*)actor;
                if (ENBOMBF_GET(actor) != ENBOMBF_0) {
                    if (ENBOMBF_GET(actor) == ENBOMBF_1 && !known.done) {
                        known.done = true;
                        PushShotEvent(MMOnlineShotEffect::Explosion, actor->world.pos, 0);
                    }
                    continue;
                }
                shot.kind = MMOnlineShotKind::BombFlower;
                shot.timer = flower->timer;
                shot.glow = flower->unk_200;
            }
            if (sOwnShots.size() < MAX_SHOTS) {
                sOwnShots.push_back(shot);
            }
        }
    }

    // The memory of a dead actor can become the next one.
    for (auto it = sKnownShots.begin(); it != sKnownShots.end();) {
        if (!it->second.seen) {
            it = sKnownShots.erase(it);
        } else {
            it->second.seen = false;
            ++it;
        }
    }
}

// They are for one packet, also when nobody is there to get it.
void MMOnline_ClearShotEvents() {
    sOwnShotEvents.clear();
}

static void AddOwnShots(nlohmann::json& payload) {
    if (!sOwnShots.empty()) {
        nlohmann::json list = nlohmann::json::array();
        for (const MMOnlineShotState& shot : sOwnShots) {
            nlohmann::json entry = {
                { "id", shot.id },
                { "kind", (int)shot.kind },
                { "type", (int)shot.type },
                { "hidden", shot.hidden },
                { "hit", shot.hit },
                { "bounced", shot.bounced },
                { "pos", Vec3fToJson(shot.pos) },
                { "rot", Vec3sToJson(shot.rot) },
                { "scale", shot.scale },
                { "speed", shot.speed },
                { "vy", shot.velocityY },
                { "timer", (int)shot.timer },
            };
            if (shot.kind != MMOnlineShotKind::Arrow) {
                entry["glow"] = shot.glow;
                entry["roll"] = (int)shot.roll;
                entry["yaw"] = (int)shot.yaw;
            }
            if (shot.magic) {
                entry["magic"] = nlohmann::json{
                    { "pos", Vec3fToJson(shot.magicPos) }, { "rot", Vec3sToJson(shot.magicRot) },
                    { "radius", (int)shot.magicRadius },   { "height", shot.magicHeight },
                    { "alpha", (int)shot.magicAlpha },     { "timer", (int)shot.magicTimer },
                };
            }
            list.push_back(std::move(entry));
        }
        payload["shots"] = std::move(list);
    }

    if (!sOwnShotEvents.empty()) {
        nlohmann::json list = nlohmann::json::array();
        for (const MMOnlineShotEvent& event : sOwnShotEvents) {
            list.push_back(nlohmann::json{
                { "effect", (int)event.effect },
                { "pos", Vec3fToJson(event.pos) },
                { "sfx", (int)event.sfxId },
            });
        }
        payload["shotEvents"] = std::move(list);
    }
}

// Epona after the player of this machine got on her in this scene, or null. She
// stays where they got off, so the others see her there too.
static EnHorse* OwnEpona(Player* player) {
    static Actor* sEpona = nullptr;
    static s16 sScene = -1;
    if (sScene != gPlayState->sceneId) {
        sEpona = nullptr;
        sScene = gPlayState->sceneId;
    }
    Actor* ride = player->rideActor;
    if (ride != nullptr && ride->id == ACTOR_EN_HORSE && ((EnHorse*)ride)->type == HORSE_TYPE_2) {
        sEpona = ride;
    }
    if (sEpona == nullptr) {
        return nullptr;
    }
    // The address only counts while that actor is still in the list.
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BG].first; actor != nullptr; actor = actor->next) {
        if (actor == sEpona) {
            EnHorse* horse = (EnHorse*)actor;
            bool shown = actor->update != nullptr && actor->id == ACTOR_EN_HORSE && horse->type == HORSE_TYPE_2 &&
                         !(horse->stateFlags & ENHORSE_INACTIVE) && actor->draw != nullptr;
            return shown ? horse : nullptr;
        }
    }
    sEpona = nullptr;
    return nullptr;
}

static void AddBlockSnapshot(nlohmann::json& payload) {
    static int64_t sNextMs = 0;
    int64_t now = NowMs();
    if (MMOnline::Instance == nullptr || !MMOnline::Instance->IsEnemyRoomMaster() || now < sNextMs) {
        return;
    }
    sNextMs = now + BLOCK_SNAPSHOT_MS;
    nlohmann::json list = nlohmann::json::array();
    for (u8 category : BLOCK_CATEGORIES) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || !IsBlock(actor) || sOwnCarried.count(actor) != 0 ||
                IsFollowedBlock(actor) || HasMovedThisFrame(actor)) {
                continue;
            }
            const Vec3f& home = HomeOf(actor);
            if (Math_Vec3f_DistXYZ(&actor->world.pos, (Vec3f*)&home) > 1.0f) {
                list.push_back(EnemyToJson(actor, home));
            }
        }
    }
    if (!list.empty()) {
        payload["blocks"] = std::move(list);
        payload["blocksTable"] = ActorSync::TableId();
    }
}

static void ReadBlockSnapshot(const nlohmann::json& payload, uint32_t clientId) {
    if (!payload.contains("blocks") || !payload["blocks"].is_array()) {
        return;
    }
    BlockSnapshot& snapshot = sBlockSnapshots[clientId];
    snapshot.list = payload["blocks"];
    snapshot.sameTable = payload.value("blocksTable", 0u) == ActorSync::TableId();
    snapshot.applied = false;
}

// The ruins of the Twinmold arena break on the room master's machine only (see
// BeforeActorUpdate). It sends how often each ruin was hit, and the other machines
// give their ruin the hits it is missing, so everyone sees the same ruins break.
// A ruin is known by its type and home; the spawn handler places them the same way
// on every machine.
static bool IsRuin(Actor* actor) {
    return actor->id == ACTOR_EN_TANRON5 && actor->params >= TWINMOLD_PROP_TYPE_RUIN_PILLAR_1 &&
           actor->params <= TWINMOLD_PROP_TYPE_RUIN_PYRAMID_8;
}

static uint64_t RuinKey(Actor* actor) {
    return ((uint64_t)(uint16_t)actor->params << 32) | ((uint64_t)(uint16_t)(s16)actor->home.pos.x << 16) |
           (uint64_t)(uint16_t)(s16)actor->home.pos.z;
}

constexpr int64_t RUIN_SNAPSHOT_MS = 500;
constexpr u8 RUIN_BROKEN = 3;
// Hits of each ruin in this scene: on the room master what its game did, elsewhere
// what the room master sent.
std::map<uint64_t, u8> sRuinHits;
s16 sRuinScene = -1;

static void ForgetRuinsOfOtherScene() {
    if (sRuinScene != gPlayState->sceneId) {
        sRuinHits.clear();
        sRuinScene = gPlayState->sceneId;
    }
}

// Twinmold comes out of the sand in its opening cutscene. That cutscene plays on every
// machine and breaks its ruin on every machine.
static bool InTwinmoldOpening() {
    if (!Play_InCsMode(gPlayState)) {
        return false;
    }
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first; actor != nullptr; actor = actor->next) {
        if (actor->id == ACTOR_BOSS_02 && actor->update != nullptr) {
            s32 stage = BossSync::Stage(actor);
            if (stage == BOSS_STAGE_INTRO || stage == BOSS_STAGE_INTRO_WAIT) {
                return true;
            }
        }
    }
    return false;
}

static void AddRuinSnapshot(nlohmann::json& payload) {
    if (MMOnline::Instance == nullptr || !MMOnline::Instance->IsEnemyRoomMaster()) {
        return;
    }
    ForgetRuinsOfOtherScene();
    // A broken ruin leaves the list a second later, so look every time.
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first; actor != nullptr; actor = actor->next) {
        if (actor->update != nullptr && IsRuin(actor)) {
            u8 hits = std::min(((EnTanron5*)actor)->hitCount, RUIN_BROKEN);
            u8& known = sRuinHits[RuinKey(actor)];
            known = std::max(known, hits);
        }
    }
    static int64_t sNextMs = 0;
    int64_t now = NowMs();
    if (now < sNextMs) {
        return;
    }
    sNextMs = now + RUIN_SNAPSHOT_MS;
    nlohmann::json list = nlohmann::json::array();
    for (const auto& [key, hits] : sRuinHits) {
        if (hits > 0) {
            list.push_back(nlohmann::json::array({ key, hits }));
        }
    }
    if (!list.empty()) {
        payload["ruins"] = std::move(list);
    }
}

static void ReadRuinSnapshot(const nlohmann::json& payload, bool fromRoomMaster) {
    auto it = payload.find("ruins");
    if (it == payload.end() || !it->is_array() || !fromRoomMaster ||
        IntOf(payload.contains("sceneNum") ? payload["sceneNum"] : nlohmann::json(), -1) != (int)gPlayState->sceneId) {
        return;
    }
    ForgetRuinsOfOtherScene();
    for (const nlohmann::json& ruin : *it) {
        if (ruin.is_array() && ruin.size() == 2 && ruin[0].is_number_unsigned() && ruin[1].is_number()) {
            u8& known = sRuinHits[ruin[0].get<uint64_t>()];
            known = std::max(known, (u8)std::clamp(ruin[1].get<int>(), 0, (int)RUIN_BROKEN));
        }
    }
}

static void AddOwnPush(nlohmann::json& payload, Player* player) {
    Actor* block = player->rightHandActor;
    s16 dir;
    if (block == nullptr || block->update == nullptr || !IsBlock(block) || !LocalPush(block, dir)) {
        return;
    }
    const Vec3f& home = HomeOf(block);
    payload["push"] = nlohmann::json::array({ (int)block->id, (int)block->params, home.x, home.y, home.z, (int)dir });
    if (CVarGetInteger(MMOnlineCVar::DebugBlockTest, 0) != 0) {
        MMO_DEBUG_LOG("[MMOnline] Debug block test: sent push of block {} dir {}", block->id, dir);
    }
}

static void ReadRemotePush(const nlohmann::json& payload, uint32_t clientId) {
    auto it = payload.find("push");
    if (it == payload.end() || !it->is_array() || it->size() != 6) {
        sRemotePushes.erase(clientId);
        return;
    }
    const nlohmann::json& push = *it;
    RemotePush& remote = sRemotePushes[clientId];
    remote.id = (s16)push[0].get<int>();
    remote.params = (s16)push[1].get<int>();
    remote.home = { push[2].get<f32>(), push[3].get<f32>(), push[4].get<f32>() };
    remote.dir = (s16)push[5].get<int>();
    remote.sceneNum = IntOf(payload.contains("sceneNum") ? payload["sceneNum"] : nlohmann::json(), -1);
    remote.ms = NowMs();
    if (CVarGetInteger(MMOnlineCVar::DebugBlockTest, 0) != 0) {
        MMO_DEBUG_LOG("[MMOnline] Debug block test: client {} pushes block {} dir {} found {}", clientId, remote.id,
                      remote.dir, FindBlockByHome(remote.id, remote.params, remote.home) != nullptr);
    }
}

static void AddPlayerEffects(nlohmann::json& payload, Player* player) {
    AddBlockSnapshot(payload);
    AddRuinSnapshot(payload);
    AddOwnPush(payload, player);
    EnHorse* epona = OwnEpona(player);
    if (epona != nullptr && epona->skin.skelAnime.jointTable != nullptr &&
        epona->skin.skelAnime.limbCount <= MMOnlineHorseState::MAX_LIMBS) {
        const SkelAnime& skel = epona->skin.skelAnime;
        payload["horse"] = nlohmann::json{
            { "pos", Vec3fToJson(epona->actor.world.pos) },
            { "rot", Vec3sToJson(epona->actor.shape.rot) },
            { "scale", epona->actor.scale.x },
            { "jumping", (epona->stateFlags & ENHORSE_JUMPING) != 0 },
            { "limbs", (int)skel.limbCount },
            { "joints", ActorSync::EncodeBytes(skel.jointTable, skel.limbCount * sizeof(Vec3s)) },
        };
    }

    EnElf* tatl = (EnElf*)player->tatlActor;
    // 8: the fairy is hidden.
    if (tatl != nullptr && tatl->actor.id == ACTOR_EN_ELF && tatl->actor.update != nullptr && !(tatl->fairyFlags & 8)) {
        // She leaves sparkles when she is fast, returns to the player (2) or
        // flies in or out of the hat (modes 5 and 9).
        bool sparkles = tatl->actor.speed >= 5.0f || (tatl->fairyFlags & 2) || tatl->unk_244 == 5 || tatl->unk_244 == 9;
        payload["fairy"] = nlohmann::json{
            { "pos", Vec3fToJson(tatl->actor.world.pos) },
            { "yaw", (int)tatl->actor.shape.rot.y },
            { "scale", tatl->actor.scale.x },
            { "glow", (int)tatl->lightInfoGlow.params.point.radius },
            { "sparkles", sparkles },
            { "inner", { (int)tatl->innerColor.r, (int)tatl->innerColor.g, (int)tatl->innerColor.b } },
            { "outer", { (int)tatl->outerColor.r, (int)tatl->outerColor.g, (int)tatl->outerColor.b } },
        };
    }

    nlohmann::json thunder = nlohmann::json::array();
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ITEMACTION].first; actor != nullptr;
         actor = actor->next) {
        if (actor->id != ACTOR_EN_M_THUNDER || actor->update == nullptr || actor->draw == nullptr ||
            thunder.size() >= MAX_THUNDER) {
            continue;
        }
        EnMThunder* effect = (EnMThunder*)actor;
        // Other enemies make their own light with this type.
        if (effect->type == ENMTHUNDER_TYPE_UNK) {
            continue;
        }
        thunder.push_back(nlohmann::json{
            { "pos", Vec3fToJson(actor->world.pos) },
            { "rot", Vec3sToJson(actor->shape.rot) },
            { "scale", actor->scale.x },
            { "scroll", effect->scroll },
            { "alpha", effect->alphaFrac },
            { "charge", effect->unk1B0 },
            { "chargeAlpha", (int)effect->chargingAlpha },
            { "subtype", (int)effect->subtype },
            { "type", (int)effect->type },
        });
    }
    if (!thunder.empty()) {
        payload["thunder"] = thunder;
    }

    nlohmann::json bubbles = nlohmann::json::array();
    nlohmann::json fins = nlohmann::json::array();
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ITEMACTION].first; actor != nullptr;
         actor = actor->next) {
        if (actor->update == nullptr) {
            continue;
        }
        if (actor->id == ACTOR_EN_ARROW && actor->params == ARROW_TYPE_DEKU_BUBBLE && bubbles.size() < MAX_BUBBLES) {
            bubbles.push_back(nlohmann::json{
                { "pos", Vec3fToJson(actor->world.pos) },
                { "rot", Vec3sToJson(actor->shape.rot) },
                { "size", ((EnArrow*)actor)->bubble.unk_144 },
                { "speed", actor->speed },
            });
        } else if (actor->id == ACTOR_EN_BOOM && fins.size() < 2) {
            fins.push_back(nlohmann::json{
                { "side", (int)actor->params },
                { "pos", Vec3fToJson(actor->world.pos) },
                { "rot", Vec3sToJson(actor->world.rot) },
                { "spin", (int)((EnBoom*)actor)->unk_1CD },
            });
        }
    }
    if (!bubbles.empty()) {
        payload["bubbles"] = bubbles;
    }
    if (!fins.empty()) {
        payload["fins"] = fins;
    }
    AddOwnShots(payload);
}

static void ReadShots(const nlohmann::json& payload, MMOnlineClientState& client) {
    constexpr s16 MAX_KEG_TIMER = 3000; // the fuse has 16 parts of 240 frames

    client.shots.clear();
    if (payload.contains("shots") && payload["shots"].is_array()) {
        for (const auto& entry : payload["shots"]) {
            int kind = entry.value("kind", -1);
            int type = entry.value("type", -1);
            if (client.shots.size() >= MAX_SHOTS || kind < 0 || kind >= (int)MMOnlineShotKind::Max || type < 0 ||
                type > ARROW_TYPE_DEKU_NUT) {
                continue;
            }
            MMOnlineShotState shot;
            shot.id = entry.value("id", 0u);
            shot.kind = (MMOnlineShotKind)kind;
            shot.type = (u8)type;
            shot.hidden = entry.value("hidden", false);
            shot.hit = entry.value("hit", false);
            shot.bounced = entry.value("bounced", false);
            shot.pos = JsonToVec3f(entry.at("pos"), client.posRot.pos);
            shot.rot = JsonToVec3s(entry.at("rot"), Vec3s{});
            shot.scale = std::clamp(entry.value("scale", 0.0f), 0.0f, 0.1f);
            shot.speed = entry.value("speed", 0.0f);
            shot.velocityY = entry.value("vy", 0.0f);
            shot.timer = (s16)std::clamp(entry.value("timer", 0), 0, (int)MAX_KEG_TIMER);
            shot.glow = std::clamp(entry.value("glow", 0.0f), 0.0f, 255.0f);
            shot.roll = (s16)entry.value("roll", 0);
            shot.yaw = (s16)entry.value("yaw", 0);
            if (entry.contains("magic") && entry["magic"].is_object()) {
                const auto& magic = entry["magic"];
                shot.magic = true;
                shot.magicPos = JsonToVec3f(magic.at("pos"), shot.pos);
                shot.magicRot = JsonToVec3s(magic.at("rot"), Vec3s{});
                shot.magicRadius = (s16)std::clamp(magic.value("radius", 0), 0, 400);
                shot.magicHeight = std::clamp(magic.value("height", 0.0f), 0.0f, 400.0f);
                shot.magicAlpha = (u8)magic.value("alpha", 0);
                shot.magicTimer = (u16)magic.value("timer", 0);
            }
            client.shots.push_back(shot);
        }
    }

    if (client.puppet == nullptr) {
        client.shotEvents.clear();
        return;
    }
    if (payload.contains("shotEvents") && payload["shotEvents"].is_array()) {
        for (const auto& entry : payload["shotEvents"]) {
            int effect = entry.value("effect", -1);
            if (client.shotEvents.size() >= MAX_SHOT_EVENTS || effect < 0 || effect >= (int)MMOnlineShotEffect::Max) {
                continue;
            }
            MMOnlineShotEvent event;
            event.effect = (MMOnlineShotEffect)effect;
            event.pos = JsonToVec3f(entry.at("pos"), client.posRot.pos);
            int sfxId = entry.value("sfx", 0);
            event.sfxId = IsShotSfx(sfxId) ? (u16)sfxId : 0;
            client.shotEvents.push_back(event);
        }
    }
}

static Color_RGB8 JsonToColor(const nlohmann::json& j) {
    Vec3s color = JsonToVec3s(j, Vec3s{ 255, 255, 255 });
    return Color_RGB8{ (u8)color.x, (u8)color.y, (u8)color.z };
}

static void ReadFloats(const nlohmann::json& object, const char* key, f32 (&out)[6]) {
    auto it = object.find(key);
    if (it == object.end() || !it->is_array() || it->size() != std::size(out)) {
        return;
    }
    for (size_t i = 0; i < std::size(out); i++) {
        out[i] = (*it)[i].get<f32>();
    }
}

static void ReadPlayerEffects(const nlohmann::json& payload, MMOnlineClientState& client) {
    client.fairy.visible = false;
    client.horse.visible = false;
    client.thunder.clear();

    if (payload.contains("horse") && payload["horse"].is_object()) {
        const auto& horse = payload["horse"];
        int limbs = horse.value("limbs", 0);
        if (limbs > 0 && limbs <= MMOnlineHorseState::MAX_LIMBS && horse.contains("joints")) {
            client.horse.joints.resize(limbs);
            if (ActorSync::DecodeBytes(horse["joints"], client.horse.joints.data(), limbs * sizeof(Vec3s))) {
                client.horse.pos = JsonToVec3f(horse.at("pos"), client.posRot.pos);
                client.horse.rot = JsonToVec3s(horse.at("rot"), Vec3s{});
                client.horse.scale = std::clamp(horse.value("scale", 0.01f), 0.001f, 0.05f);
                client.horse.jumping = horse.value("jumping", false);
                client.horse.visible = true;
            }
        }
    }

    if (payload.contains("fairy") && payload["fairy"].is_object()) {
        const auto& fairy = payload["fairy"];
        client.fairy.pos = JsonToVec3f(fairy.at("pos"), client.posRot.pos);
        client.fairy.yaw = (s16)fairy.value("yaw", 0);
        client.fairy.scale = std::clamp(fairy.value("scale", 0.0f), 0.0f, 0.05f);
        client.fairy.glowRadius = (s16)std::clamp(fairy.value("glow", 0), 0, 200);
        client.fairy.sparkles = fairy.value("sparkles", false);
        client.fairy.inner = JsonToColor(fairy.at("inner"));
        client.fairy.outer = JsonToColor(fairy.at("outer"));
        client.fairy.visible = true;
    }

    if (payload.contains("thunder") && payload["thunder"].is_array()) {
        for (const auto& entry : payload["thunder"]) {
            if (client.thunder.size() >= MAX_THUNDER) {
                break;
            }
            MMOnlineThunderState state;
            state.pos = JsonToVec3f(entry.at("pos"), client.posRot.pos);
            state.rot = JsonToVec3s(entry.at("rot"), Vec3s{});
            state.scale = std::clamp(entry.value("scale", 0.0f), 0.0f, 20.0f);
            state.scroll = std::clamp(entry.value("scroll", 0.0f), 0.0f, 1000.0f);
            state.alpha = std::clamp(entry.value("alpha", 0.0f), 0.0f, 1.0f);
            state.charge = entry.value("charge", 0.0f);
            state.chargeAlpha = (u8)entry.value("chargeAlpha", 0);
            state.subtype = (u8)entry.value("subtype", 0);
            state.type = (u8)entry.value("type", 0);
            client.thunder.push_back(state);
        }
    }

    client.bubbles.clear();
    if (payload.contains("bubbles") && payload["bubbles"].is_array()) {
        for (const auto& entry : payload["bubbles"]) {
            if (client.bubbles.size() >= MAX_BUBBLES) {
                break;
            }
            MMOnlineBubbleState state;
            state.pos = JsonToVec3f(entry.at("pos"), client.posRot.pos);
            state.rot = JsonToVec3s(entry.at("rot"), Vec3s{});
            state.size = std::clamp(entry.value("size", 0.0f), 0.0f, 16.0f);
            state.speed = std::clamp(entry.value("speed", 0.0f), 0.0f, 80.0f);
            client.bubbles.push_back(state);
        }
    }

    for (MMOnlineFinState& fin : client.fins) {
        fin.active = false;
    }
    if (payload.contains("fins") && payload["fins"].is_array()) {
        for (const auto& entry : payload["fins"]) {
            int side = entry.value("side", -1);
            if (side != ZORA_BOOMERANG_LEFT && side != ZORA_BOOMERANG_RIGHT) {
                continue;
            }
            MMOnlineFinState& fin = client.fins[side];
            fin.pos = JsonToVec3f(entry.at("pos"), client.posRot.pos);
            fin.rot = JsonToVec3s(entry.at("rot"), Vec3s{});
            fin.spin = (u8)entry.value("spin", 0);
            fin.active = true;
        }
    }
    ReadShots(payload, client);
}

// MARK: - Cutscenes

// The cutscene that the local player started. The players nearby join it.
static MMOnlineCutsceneState sOwnCutscene;
static s16 sLastCsId = CS_ID_NONE;
static u32 sCutsceneSerial = 0;
// The last scene cutscene that ran here, and when. Two players can start the same
// one, so nobody joins a cutscene that they have just seen.
static s16 sSeenCsId = CS_ID_NONE;
static int64_t sSeenCsMs = 0;

// The cutscene of another player that runs here.
struct JoinedCutscene {
    uint32_t clientId = 0; // 0: none
    u32 serial = 0;
    s16 csId = CS_ID_NONE;
    bool scripted = false;
    int64_t startMs = 0;
    u8 startMethod = 0; // How its actor started it there: 0 does not hold the player
    bool hasRun = false;
};
static JoinedCutscene sJoined;
// The last one that was joined until its end.
static s16 sEndedCsId = CS_ID_NONE;
static int64_t sEndedMs = 0;
// Its actor here, if it is not the player. The game keeps a pointer to it until the
// end of the cutscene.
static Actor* sJoinedActor = nullptr;
static s16 sJoinedActorCsId = CS_ID_NONE;

// The camera follows this actor because another player started its cutscene. It moves as in the game of that one.
static bool FollowsInCutscene(const Actor* actor) {
    return sJoined.clientId != 0 && !sJoined.scripted && actor == sJoinedActor;
}

// Per client: the last cutscene that this player joined or let pass.
struct CutsceneOffer {
    u32 serial = 0;
    int64_t firstSeenMs = 0;
    bool done = false;
};
static std::map<uint32_t, CutsceneOffer> sCutsceneOffers;

static u32 NextCutsceneSerial() {
    if (sCutsceneSerial == 0) {
        // Not 1 after each start of the game, or the others would take the first
        // cutscene for an old one.
        sCutsceneSerial = (u32)NowMs();
    }
    sCutsceneSerial = std::max(sCutsceneSerial + 1, 1u);
    return sCutsceneSerial;
}

static bool IsScriptedCutscene(s16 csId) {
    return CutsceneManager_GetCutsceneScriptIndex(csId) != CS_SCRIPT_ID_NONE;
}

// Cutscenes of the scene. The global ones are the camera of a talk or a door, and
// those of the player are about one player: to get an item, to change the mask.
static bool IsSceneCutscene(s16 csId) {
    if (csId <= CS_ID_NONE || csId >= CS_ID_GLOBAL_78 || csId >= CutsceneManager_GetSceneCsCount()) {
        return false;
    }
    return std::find(std::begin(gPlayState->playerCsIds), std::end(gPlayState->playerCsIds), csId) ==
           std::end(gPlayState->playerCsIds);
}

// The cutscenes that each save file of this machine has seen in this cycle. They play again in the next one, as
// everything they are about starts again. The save itself only remembers a few of them, so they have their own file.
struct SeenInCycle {
    int cycle = 0; // of the server, or 0 when it is not known
    std::set<std::string> names;
};
static std::map<std::string, SeenInCycle> sSeenCutscenes;
static bool sSeenCutscenesLoaded = false;

static std::string SeenCutscenesPath() {
    return Ship::Context::GetPathRelativeToAppDirectory("mmonline_seen_cutscenes.json", appShortName);
}

static void LoadSeenCutscenes() {
    std::ifstream file(SeenCutscenesPath());
    auto stored = nlohmann::json::parse(file, nullptr, false);
    if (!stored.is_object()) {
        return;
    }
    for (const auto& [save, entry] : stored.items()) {
        // An older file has a list without the cycle. It can be from any of them, so it does not count.
        if (!entry.is_object() || !entry.contains("names") || !entry["names"].is_array() || !entry.contains("cycle") ||
            !entry["cycle"].is_number_integer()) {
            continue;
        }
        SeenInCycle& seen = sSeenCutscenes[save];
        seen.cycle = entry["cycle"].get<int>();
        for (const auto& name : entry["names"]) {
            if (name.is_string()) {
                seen.names.insert(name.get<std::string>());
            }
        }
    }
}

static void SaveSeenCutscenes() {
    nlohmann::json stored = nlohmann::json::object();
    for (const auto& [save, seen] : sSeenCutscenes) {
        stored[save] = { { "cycle", seen.cycle }, { "names", seen.names } };
    }
    std::ofstream file(SeenCutscenesPath());
    file << stored.dump();
}

static std::set<std::string>& SeenCutscenes() {
    if (!sSeenCutscenesLoaded) {
        sSeenCutscenesLoaded = true;
        LoadSeenCutscenes();
    }
    // A new file in the same slot has seen nothing yet.
    SeenInCycle& seen = sSeenCutscenes[std::to_string(gSaveContext.save.shipSaveInfo.fileCreatedAt)];
    int cycle = WorldSync::CurrentCycle();
    if (cycle != 0 && cycle != seen.cycle) {
        seen = SeenInCycle{ cycle, {} };
    }
    return seen.names;
}

static std::string CutsceneName(s16 csId) {
    return std::to_string(gPlayState->sceneId) + ":" + std::to_string(gSaveContext.sceneLayer) + ":" +
           std::to_string(csId);
}

// The script of a cutscene that shows a place at the first visit, or nullptr. The save has a flag for these.
static const CutsceneScriptEntry* FirstVisitScript(s16 csId) {
    s16 script = CutsceneManager_GetCutsceneScriptIndex(csId);
    if (script == CS_SCRIPT_ID_NONE || script >= gPlayState->csCtx.scriptListCount) {
        return nullptr;
    }
    const CutsceneScriptEntry* entry = &gPlayState->csCtx.scriptList[script];
    return entry->spawnFlags != CS_SPAWN_FLAG_NONE && entry->spawnFlags != CS_SPAWN_FLAG_ALWAYS ? entry : nullptr;
}

static bool HasSeenCutscene(s16 csId) {
    const CutsceneScriptEntry* visit = FirstVisitScript(csId);
    return (visit != nullptr && CHECK_CS_SPAWN_FLAG_WEEKEVENTREG(visit->spawnFlags)) ||
           SeenCutscenes().contains(CutsceneName(csId));
}

static void RememberCutscene(s16 csId) {
    const CutsceneScriptEntry* visit = FirstVisitScript(csId);
    if (visit != nullptr) {
        // It was the first visit of another player, but it must not play again here.
        SET_CS_SPAWN_FLAG_WEEKEVENTREG(visit->spawnFlags);
    }
    if (!SeenCutscenes().insert(CutsceneName(csId)).second) {
        return;
    }
    SaveSeenCutscenes();
}

// The numbers of the cutscenes belong to one scene.
static void ForgetCutscenesOfOldScene() {
    static u32 lastFrame = 0;
    static s16 lastScene = -1;
    if (gPlayState->state.frames < lastFrame || gPlayState->sceneId != lastScene) {
        sOwnCutscene = MMOnlineCutsceneState{};
        sLastCsId = CS_ID_NONE;
        sSeenCsId = CS_ID_NONE;
        sEndedCsId = CS_ID_NONE;
        sJoined = JoinedCutscene{};
        sJoinedActor = nullptr;
    }
    lastFrame = gPlayState->state.frames;
    lastScene = gPlayState->sceneId;
}

extern "C" int MMOnline_IsBombersCutscene(s16 csId);

// The valves, wheels and geysers of the Great Bay Temple and the switches and pillars of the Snowhead
// Temple show what they do now. That is only for the player who used them: the others go on.
static bool IsMachineCamera(s16 actorId) {
    return actorId == ACTOR_BG_DBLUE_MOVEBG || actorId == ACTOR_BG_DBLUE_BALANCE || actorId == ACTOR_OBJ_HUNSUI ||
           actorId == ACTOR_BG_HAKUGIN_SWITCH || actorId == ACTOR_BG_HAKUGIN_POST ||
           actorId == ACTOR_BG_HAKUGIN_ELVPOLE;
}

void MMOnline::UpdateOwnCutscene() {
    s16 csId = IsSaveLoaded() ? CutsceneManager_GetCurrentCsId() : (s16)CS_ID_NONE;
    bool isNew = csId != sLastCsId;
    sLastCsId = csId;

    if (csId != CS_ID_NONE && IsSceneCutscene(csId)) {
        sSeenCsId = csId;
        sSeenCsMs = NowMs();
    }
    if (!isNew) {
        return;
    }
    if (IsSceneCutscene(csId)) {
        RememberCutscene(csId);
    }

    sOwnCutscene = MMOnlineCutsceneState{};
    if (!IsSceneCutscene(csId) || (sJoined.clientId != 0 && sJoined.csId == csId)) {
        return;
    }
    // Everybody has these at the same time without help.
    Actor* target = CutsceneManager_GetTargetActor();
    if (moonCrash != MoonCrash::None || timeSong != TimeSong::None ||
        (target != nullptr && target->id == ACTOR_EN_TEST4)) {
        return;
    }
    // In a shop or a conversation this is only a camera angle. It can last for
    // minutes.
    Player* player = GET_PLAYER(gPlayState);
    if (!IsScriptedCutscene(csId) &&
        (gPlayState->msgCtx.msgMode != MSGMODE_NONE || (player->stateFlags1 & PLAYER_STATE1_TALKING))) {
        return;
    }
    // The players near play the start of the Bombers' game in their own game (WorldSync).
    // So do the players on Cremia's cart.
    if (MMOnline_IsBombersCutscene(csId) ||
        (target != nullptr && (IsMachineCamera(target->id) || target->id == ACTOR_OBJ_UM))) {
        return;
    }

    sOwnCutscene.serial = NextCutsceneSerial();
    sOwnCutscene.csId = csId;
    sOwnCutscene.sceneLayer = (s16)gSaveContext.sceneLayer;
    sOwnCutscene.roomNum = gPlayState->roomCtx.curRoom.num;
    sOwnCutscene.startMethod = (u8)CutsceneManager_GetStartMethod();
    sOwnCutscene.pos = player->actor.world.pos;
    if (target != nullptr && target->id != ACTOR_PLAYER) {
        sOwnCutscene.actorId = target->id;
        sOwnCutscene.actorParams = target->params;
        sOwnCutscene.actorCategory = target->category;
        sOwnCutscene.actorHome = target->home.pos;
    }
    MMO_DEBUG_LOG("[MMOnline] Cutscene {} started here", csId);
}

// How far a player can be from another one to see the same cutscenes.
static bool IsNearCutscene(const Vec3f& pos, s16 sceneLayer, s8 roomNum) {
    constexpr f32 JOIN_DIST_SQ = 1000.0f * 1000.0f;
    return sceneLayer == (s16)gSaveContext.sceneLayer && roomNum == gPlayState->roomCtx.curRoom.num &&
           Math3D_Vec3fDistSq(&GET_PLAYER(gPlayState)->actor.world.pos, (Vec3f*)&pos) <= JOIN_DIST_SQ;
}

static MMOnlineCutsceneExitState sOwnExit;
// The scene change of another player that this one follows. It is not sent again.
static bool sFollowsExit = false;
static int sRanchFollowUp = -1;

// Only the initiator receives the forced conversation on returning to the ranch.
extern "C" int MMOnline_RanchSpectator(int entrance) {
    if (sRanchFollowUp != entrance)
        return false;
    sRanchFollowUp = -1;
    return true;
}

// A short round trip like Pierre's proximity check. A recent form from before
// the question is insufficient when someone has just put on a mask.
struct PracticeCheck {
    u32 serial = 0;
    int64_t started = 0;
    std::set<uint32_t> confirmed;
};
static PracticeCheck sPractice;
static std::map<uint32_t, u32> sPracticeReplies;

static bool HumanRider() {
    const Player* p = GET_PLAYER(gPlayState);
    return GET_PLAYER_FORM == PLAYER_FORM_HUMAN && p->transformation == PLAYER_FORM_HUMAN &&
           !(p->stateFlags1 & (PLAYER_STATE1_DEAD | PLAYER_STATE1_100));
}

static void ReadPractice(const nlohmann::json& payload, uint32_t sender) {
    if (!gPlayState || gPlayState->sceneId != SCENE_F01)
        return;
    const u32 request = payload.value("practiceCheck", 0u);
    if (request)
        sPracticeReplies[sender] = request;
    else
        sPracticeReplies.erase(sender);
    if (!sPractice.serial)
        return;
    const auto replies = payload.find("practiceReady");
    const auto key = std::to_string(MMOnline::Instance->ownClientId);
    if (replies != payload.end() && replies->contains(key) && replies->at(key) == sPractice.serial)
        sPractice.confirmed.insert(sender);
    else
        sPractice.confirmed.erase(sender);
}

// 0 waits for a fresh response, -1 returns Romani to idle, 1 starts practice.
extern "C" int MMOnline_CanStartPractice() {
    auto* online = MMOnline::Instance;
    if (!online || !online->isConnected)
        return 1;
    sRanchFollowUp = -1;
    if (!sPractice.serial)
        sPractice = { NextCutsceneSerial(), NowMs(), {} };
    bool human = HumanRider();
    bool waiting = false;
    for (const auto& [id, c] : online->clients) {
        if (c.self || id == online->ownClientId || !c.online || !c.isSaveLoaded || c.sceneNum != gPlayState->sceneId ||
            c.roomNum != gPlayState->roomCtx.curRoom.num)
            continue;
        if (c.pose.sceneLayer < 0) {
            waiting = true;
        } else if (IsNearCutscene(c.posRot.pos, c.pose.sceneLayer, c.roomNum)) {
            human &= c.form == PLAYER_FORM_HUMAN;
            waiting |= NowMs() - c.cutsceneTimeMs > 1000 || !sPractice.confirmed.contains(id);
        }
    }
    if (human && waiting && NowMs() - sPractice.started < 5000)
        return 0;
    sPractice = {};
    if (human && !waiting)
        return 1;
    SPDLOG_INFO("[MMOnline] Practice blocked, human {} waiting {}", human, waiting);
    Notification::Emit({ .message = human ? "Could not confirm every nearby rider. Try again."
                                          : "Everyone nearby must be human to start Romani's practice.",
                         .remainingTime = 5.0f });
    return -1;
}

// Scene changes that everybody does without help, and those of one player alone.
static bool IsSharedExit(u16 entrance, u16 cutsceneIndex) {
    if (cutsceneIndex < 0xFFF0 || cutsceneIndex == 0xFFFD || gSaveContext.save.day >= 4) {
        return false;
    }
    switch (entrance >> 9) {
        case ENTR_SCENE_CUTSCENE:
            // The Song of Time and the moon crash.
            return cutsceneIndex != 0xFFF7 && cutsceneIndex != 0xFFF8;
        case ENTR_SCENE_SOUTH_CLOCK_TOWN:
        case ENTR_SCENE_TERMINA_FIELD:
            // The midnight of the carnival.
            return cutsceneIndex != 0xFFF1;
        case ENTR_SCENE_GORON_RACETRACK:
            return false;
        case ENTR_SCENE_ROMANI_RANCH:
            return cutsceneIndex != 0xFFF0 ||
                   (gPlayState->sceneId == SCENE_F01 && entrance == ENTRANCE(ROMANI_RANCH, 0) && HumanRider() &&
                    Cutscene_GetSceneLayer(gPlayState) == 0);
        default:
            return true;
    }
}

void MMOnline::UpdateOwnCutsceneExit() {
    bool leaves = IsSaveLoaded() && (gPlayState->transitionTrigger == TRANS_TRIGGER_START ||
                                     (gPlayState->transitionMode != TRANS_MODE_OFF && sOwnExit.serial != 0));
    if (!leaves) {
        sOwnExit = MMOnlineCutsceneExitState{};
        if (!IsSaveLoaded() || gPlayState->transitionMode == TRANS_MODE_OFF) {
            sFollowsExit = false;
        }
        return;
    }
    if (sOwnExit.serial != 0 || sFollowsExit || moonCrash != MoonCrash::None || timeSong != TimeSong::None ||
        !IsSharedExit(gPlayState->nextEntrance, gSaveContext.nextCutsceneIndex)) {
        return;
    }

    sOwnExit.serial = NextCutsceneSerial();
    sOwnExit.entrance = gPlayState->nextEntrance;
    sOwnExit.cutsceneIndex = gSaveContext.nextCutsceneIndex;
    sOwnExit.transitionType = (u8)gPlayState->transitionType;
    sOwnExit.nextTransitionType = (u8)gSaveContext.nextTransitionType;
    sOwnExit.bossWarpScene = gDungeonBossWarpSceneId;
    sOwnExit.sceneLayer = (s16)gSaveContext.sceneLayer;
    sOwnExit.roomNum = gPlayState->roomCtx.curRoom.num;
    sOwnExit.pos = GET_PLAYER(gPlayState)->actor.world.pos;
    MMO_DEBUG_LOG("[MMOnline] Leaves for a cutscene: entrance {:#x}, index {:#x}", sOwnExit.entrance,
                  sOwnExit.cutsceneIndex);
}

static void AddOwnCutsceneExit(nlohmann::json& payload) {
    if (sOwnExit.serial == 0) {
        return;
    }
    payload["cutsceneExit"] = nlohmann::json{
        { "serial", sOwnExit.serial },
        { "entrance", (int)sOwnExit.entrance },
        { "index", (int)sOwnExit.cutsceneIndex },
        { "type", (int)sOwnExit.transitionType },
        { "nextType", (int)sOwnExit.nextTransitionType },
        { "boss", (int)sOwnExit.bossWarpScene },
        { "layer", (int)sOwnExit.sceneLayer },
        { "room", (int)sOwnExit.roomNum },
        { "pos", Vec3fToJson(sOwnExit.pos) },
    };
}

static void ReadCutsceneExit(const nlohmann::json& payload, MMOnlineClientState& client) {
    client.cutsceneExit = MMOnlineCutsceneExitState{};
    if (!payload.contains("cutsceneExit") || !payload["cutsceneExit"].is_object()) {
        return;
    }
    const auto& entry = payload["cutsceneExit"];
    int entrance = entry.value("entrance", -1);
    if (entrance < 0 || (entrance >> 9) >= ENTR_SCENE_MAX) {
        return;
    }
    client.cutsceneExit.serial = entry.value("serial", 0u);
    client.cutsceneExit.entrance = (u16)entrance;
    client.cutsceneExit.cutsceneIndex = (u16)entry.value("index", 0);
    client.cutsceneExit.transitionType = (u8)entry.value("type", (int)TRANS_TYPE_FADE_BLACK);
    client.cutsceneExit.nextTransitionType = (u8)entry.value("nextType", (int)TRANS_NEXT_TYPE_DEFAULT);
    client.cutsceneExit.bossWarpScene = (s16)entry.value("boss", 0);
    client.cutsceneExit.sceneLayer = (s16)entry.value("layer", -1);
    client.cutsceneExit.roomNum = (s8)entry.value("room", -1);
    client.cutsceneExit.pos = JsonToVec3f(entry.at("pos"), client.posRot.pos);
}

static void AddOwnCutscene(nlohmann::json& payload) {
    if (sOwnCutscene.serial == 0) {
        return;
    }
    payload["cutscene"] = nlohmann::json{
        { "serial", sOwnCutscene.serial },
        { "id", (int)sOwnCutscene.csId },
        { "layer", (int)sOwnCutscene.sceneLayer },
        { "room", (int)sOwnCutscene.roomNum },
        { "method", (int)sOwnCutscene.startMethod },
        { "pos", Vec3fToJson(sOwnCutscene.pos) },
        { "actor", (int)sOwnCutscene.actorId },
        { "params", (int)sOwnCutscene.actorParams },
        { "category", (int)sOwnCutscene.actorCategory },
        { "home", Vec3fToJson(sOwnCutscene.actorHome) },
    };
}

static void ReadCutscene(const nlohmann::json& payload, MMOnlineClientState& client) {
    client.cutscene = MMOnlineCutsceneState{};
    client.cutsceneTimeMs = NowMs();
    if (!payload.contains("cutscene") || !payload["cutscene"].is_object()) {
        return;
    }
    const auto& entry = payload["cutscene"];
    client.cutscene.serial = entry.value("serial", 0u);
    client.cutscene.csId = (s16)entry.value("id", -1);
    client.cutscene.sceneLayer = (s16)entry.value("layer", -1);
    client.cutscene.roomNum = (s8)entry.value("room", -1);
    client.cutscene.startMethod = (u8)entry.value("method", 0);
    client.cutscene.pos = JsonToVec3f(entry.at("pos"), client.posRot.pos);
    client.cutscene.actorId = (s16)entry.value("actor", -1);
    client.cutscene.actorParams = (s16)entry.value("params", 0);
    client.cutscene.actorCategory = (u8)entry.value("category", 0);
    client.cutscene.actorHome = JsonToVec3f(entry.at("home"), Vec3f{});
}

static Actor* FindCutsceneActor(const MMOnlineCutsceneState& state) {
    if (state.actorId < 0 || state.actorCategory >= ACTORCAT_MAX) {
        return nullptr;
    }
    Actor* best = nullptr;
    f32 bestDistSq = SQ(100.0f);
    for (Actor* actor = gPlayState->actorCtx.actorLists[state.actorCategory].first; actor != nullptr;
         actor = actor->next) {
        if (actor->id != state.actorId || actor->params != state.actorParams || actor->update == nullptr) {
            continue;
        }
        f32 distSq = Math3D_Vec3fDistSq(&actor->home.pos, (Vec3f*)&state.actorHome);
        if (distSq < bestDistSq) {
            best = actor;
            bestDistSq = distSq;
        }
    }
    return best;
}

// The player can be put into a cutscene now.
static bool CanJoinCutscene() {
    Player* player = GET_PLAYER(gPlayState);
    return CutsceneManager_GetCurrentCsId() == CS_ID_NONE && !CutsceneManager_HasNextSceneCs() &&
           !Play_InCsMode(gPlayState) && gPlayState->msgCtx.msgMode == MSGMODE_NONE &&
           gPlayState->pauseCtx.state == PAUSE_STATE_OFF && !gPlayState->pauseCtx.bombersNotebookOpen &&
           gPlayState->transitionTrigger == TRANS_TRIGGER_OFF && gPlayState->transitionMode == TRANS_MODE_OFF &&
           gSaveContext.save.cutsceneIndex < 0xFFF0 && gSaveContext.cutsceneTrigger == 0 &&
           !(player->stateFlags1 & (PLAYER_STATE1_DEAD | PLAYER_STATE1_TALKING | PLAYER_STATE1_400));
}

static void JoinCutscene(uint32_t clientId, const MMOnlineCutsceneState& state) {
    bool scripted = IsScriptedCutscene(state.csId);
    Actor* actor = FindCutsceneActor(state);
    // The end of the cutscene reads the actor, so there has to be one.
    Actor* target = actor != nullptr ? actor : &GET_PLAYER(gPlayState)->actor;

    // Set first: the cutscene must not count as one of this player.
    sJoined = JoinedCutscene{ clientId, state.serial, state.csId, scripted, NowMs(), state.startMethod };
    sJoinedActor = actor;
    sJoinedActorCsId = state.csId;

    if (scripted && state.startMethod == 0) {
        CutsceneManager_Start(state.csId, target);
    } else if (actor != nullptr && !(actor->flags & ACTOR_FLAG_FREEZE_EXCEPTION)) {
        // Only the actor of the cutscene goes on, all others stand still.
        CutsceneManager_StartWithPlayerCsAndSetFlag(state.csId, actor);
    } else {
        CutsceneManager_StartWithPlayerCs(state.csId, target);
    }

    if (CutsceneManager_GetCurrentCsId() != state.csId) {
        // An enhancement skips it.
        sJoined = JoinedCutscene{};
        sJoinedActor = nullptr;
        return;
    }
    sJoined.hasRun = true;
    sEndedCsId = CS_ID_NONE;
    MMO_DEBUG_LOG("[MMOnline] Joined cutscene {} of client {} (scripted {}, actor {})", state.csId, clientId, scripted,
                  actor != nullptr ? (int)actor->id : -1);
}

void MMOnline::UpdateRemoteCutscene() {
    // The player can be in a conversation or a menu when the cutscene starts.
    constexpr int64_t JOIN_WAIT_MS = 3000;
    constexpr int64_t SEEN_MS = 3000;
    constexpr int64_t LOST_MS = 1500;
    // No camera cutscene takes this long. It must never hold the player for good.
    constexpr int64_t MAX_CAMERA_MS = 60000;

    if (!IsSaveLoaded()) {
        sJoined = JoinedCutscene{};
        return;
    }
    ForgetCutscenesOfOldScene();

    int64_t now = NowMs();

    if (sJoined.clientId != 0) {
        if (CutsceneManager_GetCurrentCsId() != sJoined.csId) {
            sEndedCsId = sJoined.csId;
            sEndedMs = now;
            sJoined = JoinedCutscene{};
        } else if (!sJoined.scripted) {
            // The actor of the other player ends it. A script ends by itself.
            auto it = clients.find(sJoined.clientId);
            bool runs = isConnected && it != clients.end() && it->second.online &&
                        it->second.cutscene.serial == sJoined.serial && it->second.sceneNum == gPlayState->sceneId &&
                        now - it->second.cutsceneTimeMs < LOST_MS && now - sJoined.startMs < MAX_CAMERA_MS;
            if (!runs) {
                // Refuses until the minimum length is over.
                CutsceneManager_Stop(sJoined.csId);
            }
        }
    }

    if (!isConnected) {
        return;
    }

    for (const auto& [clientId, client] : clients) {
        const MMOnlineCutsceneState& state = client.cutscene;
        if (client.self || clientId == ownClientId || !client.online || state.serial == 0 ||
            client.sceneNum != gPlayState->sceneId || now - client.cutsceneTimeMs > LOST_MS) {
            continue;
        }

        CutsceneOffer& offer = sCutsceneOffers[clientId];
        if (offer.serial != state.serial) {
            offer = CutsceneOffer{ state.serial, now, false };
            // Decided once, so nobody walks into a cutscene that runs already.
            offer.done = !IsNearCutscene(state.pos, state.sceneLayer, state.roomNum) || !IsSceneCutscene(state.csId) ||
                         HasSeenCutscene(state.csId) || IsMachineCamera(state.actorId);
        }
        if (offer.done) {
            continue;
        }
        if ((state.csId == sSeenCsId && now - sSeenCsMs < SEEN_MS) || now - offer.firstSeenMs > JOIN_WAIT_MS ||
            moonCrash != MoonCrash::None || timeSong != TimeSong::None) {
            offer.done = true;
            continue;
        }
        if (Actor* actor = FindCutsceneActor(state); actor != nullptr && SceneSync::StartsHere(actor)) {
            continue;
        }
        if (CanJoinCutscene()) {
            offer.done = true;
            JoinCutscene(clientId, state);
        }
    }
}

void MMOnline::UpdateRemoteCutsceneExit() {
    constexpr int64_t FOLLOW_WAIT_MS = 5000;
    // Kept here, because the other player is gone soon.
    static MMOnlineCutsceneExitState sExit;
    static std::map<uint32_t, u32> sSeenExits;
    static int64_t sExitMs = 0;
    static s16 sExitScene = 0;
    static u32 sExitFrame = 0;

    if (!isConnected || (IsSaveLoaded() && gPlayState->sceneId != SCENE_F01))
        sRanchFollowUp = -1;
    if (!isConnected || !IsSaveLoaded() || gPlayState->sceneId != SCENE_F01 || Cutscene_GetSceneLayer(gPlayState)) {
        sPractice = {};
        sPracticeReplies.clear();
    }
    if (!IsSaveLoaded() || !isConnected) {
        sExit.serial = 0;
        return;
    }

    int64_t now = NowMs();
    for (const auto& [clientId, client] : clients) {
        const MMOnlineCutsceneExitState& state = client.cutsceneExit;
        if (client.self || clientId == ownClientId || !client.online || state.serial == 0 ||
            client.sceneNum != gPlayState->sceneId || sSeenExits[clientId] == state.serial) {
            continue;
        }
        sSeenExits[clientId] = state.serial;
        if (IsSharedExit(state.entrance, state.cutsceneIndex) &&
            IsNearCutscene(state.pos, state.sceneLayer, state.roomNum)) {
            sExit = state;
            sExitMs = now;
            sExitScene = gPlayState->sceneId;
            sExitFrame = gPlayState->state.frames;
        }
    }

    if (sExit.serial == 0) {
        return;
    }
    // This player left too, or died, or a time song plays.
    if (now - sExitMs > FOLLOW_WAIT_MS || sExitScene != gPlayState->sceneId || gPlayState->state.frames < sExitFrame ||
        gPlayState->transitionTrigger != TRANS_TRIGGER_OFF || gPlayState->transitionMode != TRANS_MODE_OFF ||
        (GET_PLAYER(gPlayState)->stateFlags1 & PLAYER_STATE1_DEAD) || moonCrash != MoonCrash::None ||
        timeSong != TimeSong::None) {
        sExit.serial = 0;
        return;
    }
    // Not in the middle of a conversation or a menu. A cutscene does not hold it up:
    // it is the one that the new scene follows on.
    if (gPlayState->msgCtx.msgMode != MSGMODE_NONE || gPlayState->pauseCtx.state != PAUSE_STATE_OFF ||
        gPlayState->pauseCtx.bombersNotebookOpen) {
        return;
    }

    if ((sExit.entrance >> 9) == ENTR_SCENE_GIANTS_CHAMBER) {
        // Where the cutscene with the giant leads to.
        gDungeonBossWarpSceneId = sExit.bossWarpScene;
    }
    if (sExit.entrance == ENTRANCE(ROMANI_RANCH, 0)) {
        if (sExit.cutsceneIndex == 0xFFF0 && !HumanRider()) {
            sExit.serial = 0;
            return;
        }
        sRanchFollowUp = sExit.cutsceneIndex == 0xFFF0 ? 1 : sExit.cutsceneIndex == 0xFFF5 ? 10 : -1;
    }
    gPlayState->nextEntrance = sExit.entrance;
    gSaveContext.nextCutsceneIndex = sExit.cutsceneIndex;
    gPlayState->transitionTrigger = TRANS_TRIGGER_START;
    gPlayState->transitionType = sExit.transitionType;
    gSaveContext.nextTransitionType = sExit.nextTransitionType;
    sFollowsExit = true;
    MMO_DEBUG_LOG("[MMOnline] Follows to a cutscene: entrance {:#x}, index {:#x}", sExit.entrance, sExit.cutsceneIndex);
    sExit.serial = 0;
}

void MMOnline::OnCutsceneActorDestroy(Actor* actor) {
    if (actor == nullptr || actor != sJoinedActor) {
        return;
    }
    sJoinedActor = nullptr;
    if (gPlayState != nullptr && GET_PLAYER(gPlayState) != nullptr &&
        CutsceneManager_GetCurrentCsId() == sJoinedActorCsId && CutsceneManager_GetTargetActor() == actor) {
        CutsceneManager_SetTargetToPlayer();
    }
}

// A local actor wants the cutscene that runs because of another player. From now on
// it belongs to that actor, which also ends it.
extern "C" s32 MMOnline_TakeOverCutscene(s16 csId) {
    if (sJoined.clientId == 0 || sJoined.csId != csId) {
        return false;
    }
    // It was joined with the player held. This actor does not do that: Sakon and the lady of the Bomb Shop
    // would stand still here. The player has to be free first, because Sakon stops their updates.
    if (!sJoined.scripted && sJoined.startMethod == 0) {
        CutsceneManager_ReleasePlayer();
        if (Player_InCsMode(gPlayState)) {
            return false;
        }
    }
    MMO_DEBUG_LOG("[MMOnline] Cutscene {} taken over by its actor", csId);
    sJoined = JoinedCutscene{};
    return true;
}

// An actor that stood still during a joined cutscene only asks for it when it is over. True for a moment after that.
extern "C" s32 MMOnline_HasJustJoinedCutscene(s16 csId) {
    constexpr int64_t JUST_MS = 3000;
    return (sJoined.hasRun && sJoined.csId == csId) || (sEndedCsId == csId && NowMs() - sEndedMs < JUST_MS);
}

extern "C" void MMOnline_CountCutsceneAsPlayed(s16 csId) {
    MMO_DEBUG_LOG("[MMOnline] Cutscene {} does not play again for its actor", csId);
    sJoined = JoinedCutscene{};
    sEndedCsId = CS_ID_NONE;
}

// The last door that the player of this machine opened. It goes out with the
// player updates for a moment, so a lost packet does not lose it.
struct OwnDoor {
    u32 serial = 0;
    s16 id = 0;
    s16 params = 0;
    Vec3f pos{};
    s32 animIndex = 0;
    int64_t timeMs = 0;
};
static OwnDoor sOwnDoor;
constexpr int64_t DOOR_SEND_MS = 1000;

extern "C" void MMOnline_NotifyDoorOpened(Player* player, Actor* door, s32 animIndex) {
    if (MMOnline::Instance == nullptr || !MMOnline::Instance->isConnected || player == nullptr || door == nullptr ||
        MMOnline_IsPuppetActor(&player->actor)) {
        return;
    }
    sOwnDoor.serial++;
    sOwnDoor.id = door->id;
    sOwnDoor.params = door->params;
    sOwnDoor.pos = door->world.pos;
    sOwnDoor.animIndex = animIndex;
    sOwnDoor.timeMs = NowMs();
    MMO_DEBUG_LOG("[MMOnline] Door opened: id {} params {} at ({:.0f},{:.0f})", door->id, door->params,
                  door->world.pos.x, door->world.pos.z);
}

// Another player opened this door. Only the door moves here.
static void OpenRemoteDoor(uint32_t clientId, s16 id, s16 params, f32 x, f32 z, s32 animIndex) {
    constexpr f32 SAME_DOOR_DIST = 20.0f;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_DOOR].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr || actor->id != id || actor->params != params ||
            SQ(actor->world.pos.x - x) + SQ(actor->world.pos.z - z) > SQ(SAME_DOOR_DIST)) {
            continue;
        }
        s32 opened = false;
        switch (id) {
            case ACTOR_EN_DOOR:
                opened = EnDoor_OpenForOther(actor, gPlayState, animIndex);
                break;
            case ACTOR_DOOR_SHUTTER:
                opened = DoorShutter_OpenForOther(actor, gPlayState);
                break;
            case ACTOR_BG_OPEN_SHUTTER:
                opened = BgOpenShutter_OpenForOther(actor, gPlayState);
                break;
            default:
                break;
        }
        MMO_DEBUG_LOG("[MMOnline] Remote door: client {} id {} params {} opened {}", clientId, id, params, opened);
        return;
    }
    MMO_DEBUG_LOG("[MMOnline] Remote door: client {} id {} params {} not found", clientId, id, params);
}

// MARK: - The swamp tour boat

// The boat of Koume's tour and of her boat archery (Bg_Ingate) is a background actor,
// so no enemy or NPC sync moves it. It only goes along its path in the game of the
// player it carries: everyone else saw them glide over the water without it. That
// game sends where the boat is in PLAYER_UPDATE, and each other game in the scene puts
// its own boat there while it waits at the pier, and back at the pier after.
static Actor* FindSwampBoat() {
    if (gPlayState == nullptr) {
        return nullptr;
    }
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BG].first; actor != nullptr; actor = actor->next) {
        if (actor->id == ACTOR_BG_INGATE && actor->update != nullptr) {
            return actor;
        }
    }
    return nullptr;
}

struct ShownBoat {
    Actor* actor = nullptr;
    uint32_t clientId = 0;
    Vec3f homePos{};
    s16 homeYaw = 0;
};
static ShownBoat sShownBoat;

void MMOnline::ApplyRemoteBoat() {
    // A little more than the time between two packets, with some loss.
    constexpr int64_t BOAT_STALE_MS = 1000;
    Actor* boat = (isConnected && IsSaveLoaded()) ? FindSwampBoat() : nullptr;
    if (boat != sShownBoat.actor) {
        // A new scene, with its boat at the pier.
        sShownBoat = ShownBoat{};
        sShownBoat.actor = boat;
    }
    if (boat == nullptr || BgIngate_MMOnlineIsActive(boat)) {
        // This player's own ride.
        sShownBoat.clientId = 0;
        return;
    }

    // The rider it follows already, or else the one with the lowest id. Two players
    // on two tours at once each have their own boat, and the others see one of them.
    const MMOnlineClientState* rider = nullptr;
    int64_t now = NowMs();
    for (const auto& [id, client] : clients) {
        bool rides = !client.self && client.online && client.hasBoat && client.sceneNum == gPlayState->sceneId &&
                     now - client.boatTimeMs < BOAT_STALE_MS;
        if (!rides) {
            continue;
        }
        if (id == sShownBoat.clientId) {
            rider = &client;
            break;
        }
        if (rider == nullptr || id < rider->clientId) {
            rider = &client;
        }
    }

    if (rider == nullptr) {
        if (sShownBoat.clientId != 0) {
            boat->world.pos = sShownBoat.homePos;
            boat->world.rot.y = boat->shape.rot.y = sShownBoat.homeYaw;
            sShownBoat.clientId = 0;
            MMO_DEBUG_LOG("[MMOnline] The swamp boat is back at the pier");
        }
        return;
    }
    if (sShownBoat.clientId == 0) {
        sShownBoat.homePos = boat->world.pos;
        sShownBoat.homeYaw = boat->shape.rot.y;
        MMO_DEBUG_LOG("[MMOnline] The swamp boat goes with client {}", rider->clientId);
    }
    sShownBoat.clientId = rider->clientId;

    // Between two packets it glides on, as in the rider's game.
    Vec3f from = boat->world.pos;
    Math_ApproachF(&boat->world.pos.x, rider->boatPos.x, 0.5f, 20.0f);
    Math_ApproachF(&boat->world.pos.y, rider->boatPos.y, 0.5f, 20.0f);
    Math_ApproachF(&boat->world.pos.z, rider->boatPos.z, 0.5f, 20.0f);
    Math_SmoothStepToS(&boat->shape.rot.y, rider->boatYaw, 2, 0x800, 0x10);
    boat->world.rot.y = boat->shape.rot.y;
    if (Math_Vec3f_DistXZ(&from, &boat->world.pos) > 0.5f) {
        Actor_PlaySfx(boat, NA_SE_EV_CRUISER - SFX_FLAG);
    }
}

void MMOnline::SendPacket_PlayerUpdate() {
    const auto fx = MMOnline_TakePlayerEffects();
    if (!isConnected || !IsSaveLoaded()) {
        return;
    }

    Player* player = GET_PLAYER(gPlayState);
    if (player == nullptr) {
        return;
    }

    // Only send when somebody else can use the data.
    std::vector<uint32_t> targets;
    for (auto& [clientId, client] : clients) {
        if (client.self || !client.online || !client.isSaveLoaded) {
            continue;
        }
        if (client.sceneNum != gPlayState->sceneId) {
            continue;
        }
        targets.push_back(clientId);
    }

    if (targets.empty()) {
        return;
    }

    nlohmann::json payload;
    payload["type"] = PLAYER_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["entranceIndex"] = gSaveContext.save.entrance;
    payload["pos"] = Vec3fToJson(player->actor.world.pos);
    EnvironmentSync::AddRide(payload);
    if (Boss02_IsGiantSpace()) {
        payload["giantArena"] = true;
    }
    if (!sGoneHeads.empty()) {
        nlohmann::json heads = nlohmann::json::array();
        for (const Vec3f& home : sGoneHeads) {
            heads.push_back(nlohmann::json::array({ home.x, home.y, home.z }));
        }
        payload["goneHeads"] = std::move(heads);
    }
    if (sOwnDoor.serial != 0 && NowMs() - sOwnDoor.timeMs < DOOR_SEND_MS) {
        payload["door"] = nlohmann::json::array({ sOwnDoor.serial, (int)sOwnDoor.id, (int)sOwnDoor.params,
                                                  sOwnDoor.pos.x, sOwnDoor.pos.z, sOwnDoor.animIndex });
    }
    payload["rot"] = Vec3sToJson(player->actor.shape.rot);
    payload["form"] = (int)player->transformation;
    payload["modelGroup"] = (int)player->modelGroup;
    payload["mask"] = (int)player->currentMask;
    payload["sword"] = (int)GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SWORD);
    payload["shield"] = (int)player->currentShield;
    payload["prevTransl"] = Vec3sToJson(player->skelAnime.prevTransl);
    payload["frozen"] = (int)sOwnFrozenActors;
    if (MenuPause::IsPauseMenuOpen()) {
        payload["paused"] = true;
    }
    if (EnvironmentSync::DefendsRanch()) {
        payload["defendsRanch"] = true;
    }
    if (CHECK_WEEKEVENTREG(WEEKEVENTREG_31_80) || CartSync::IsRiding()) {
        payload["inCart"] = true;
    }
    CartSync::AddToPayload(payload);
    HideoutSync::AddToPayload(payload);
    RobberySync::AddToPayload(payload);
    SceneSync::AddToPayload(payload);
    if (Actor* boat = FindSwampBoat(); boat != nullptr && BgIngate_MMOnlineIsActive(boat)) {
        payload["boat"] = nlohmann::json::array(
            { boat->world.pos.x, boat->world.pos.y, boat->world.pos.z, (int)boat->shape.rot.y });
    }

    // The pose that Player_Draw reads for the form-specific visuals: the Deku
    // flower, the Goron roll (ball, charge aura, trail) and the Zora fins.
    // trail and spinPos come from the last frame before the draw, because the
    // draw changes them (see CaptureLocalDrawState).
    payload["pose"] = nlohmann::json{
        { "flags1", (u32)(player->stateFlags1 & MMOnline::DrawStateFlags1) },
        { "noise", (player->stateFlags2 & PLAYER_STATE2_8) != 0 || sDebugNoise },
        { "flags3", (u32)(player->stateFlags3 & MMOnline::DrawStateFlags3) },
        { "movement", player->skelAnime.movementFlags },
        { "layer", (int)gSaveContext.sceneLayer },
        { "trail", (int)capturedTrail },
        { "sink", player->unk_ABC },
        { "barrier", (int)player->unk_B62 },
        { "angle", (int)player->unk_B86[0] },
        { "spikes", (int)player->unk_B86[1] },
        { "axis", (int)player->unk_B28 },
        { "tilt", (int)player->unk_AAA },
        { "barrierRoll", (int)player->unk_B8E },
        { "charge", (int)player->av1.actionVar1 },
        { "anim", (int)DrawAnimIndex(player->skelAnime.animation) },
        { "frame", player->skelAnime.curFrame },
        { "scales", capturedScales },
        { "values", player->unk_B10 },
        { "twist", (int)player->unk_B8A },
        { "velY", player->actor.velocity.y },
        { "head", Vec3sToJson(player->headLimbRot) },
        { "upper", Vec3sToJson(player->upperLimbRot) },
        { "held", (int)player->heldItemAction },
        { "item", (int)player->itemAction },
        { "stretch", player->unk_B08 },
        { "length", player->unk_B0C },
    };

    auto& draw = payload["pose"];
    if (player->currentMask == PLAYER_MASK_BUNNY)
        draw["ears"] = Vec3sToJson(*MMOnline_BunnyEarRotation());
    if ((player->actor.bgCheckFlags & BGCHECKFLAG_WATER) || fx.splash || fx.ripple)
        draw["depth"] = player->actor.depthInWater;
    if (fx.foot || fx.dust || fx.bubbles || fx.ripple || fx.splash)
        draw["fx"] = { fx.foot, fx.dust, fx.bubbles, fx.ripple, fx.splash, fx.splashType };

    // The sword trail. The trail of a fast Zora swim has another colour and stays
    // longer, see Player_OverrideBlureColors.
    EffectBlure* blure = (EffectBlure*)Effect_GetByIndex(player->meleeWeaponEffectIndex[0]);
    if (blure != nullptr) {
        payload["pose"]["swing"] = player->meleeWeaponState != PLAYER_MELEE_WEAPON_STATE_0 ? 1 : 0;
        payload["pose"]["swingAnim"] = (int)player->meleeWeaponAnimation;
        payload["pose"]["combo"] = (int)capturedCombo;
        payload["pose"]["trailDuration"] = (int)blure->elemDuration;
    }

    AddPlayerEffects(payload, player);
    AddOwnCutscene(payload);
    AddOwnCutsceneExit(payload);
    if (gPlayState->sceneId == SCENE_F01) {
        if (sPractice.serial)
            payload["practiceCheck"] = sPractice.serial;
        if (HumanRider()) {
            for (const auto& [id, serial] : sPracticeReplies)
                if (clients.contains(id))
                    payload["practiceReady"][std::to_string(id)] = serial;
        }
    }
    KeatonGrass::AddToPayload(payload);
    BossSync::AddToPayload(payload);
    RemoteAudio::AddToPayload(payload);

    // The hookshot tip draws the chain on the puppets of the other clients.
    if (player->heldActor != nullptr && player->heldActor->id == ACTOR_ARMS_HOOK) {
        payload["hook"] = Vec3fToJson(player->heldActor->world.pos);
    }

    MMOnlineTextState text;
    Actor* talkingNpc = TalkingNpc();
    if (talkingNpc != nullptr && Message_CaptureText(gPlayState, &text)) {
        payload["text"] = nlohmann::json{
            { "table", ActorSync::TableId() },
            { "npc", Vec3fToJson(talkingNpc->world.pos) },
            { "state", ActorSync::EncodeBytes(&text, sizeof(text)) },
        };
    }

    nlohmann::json joints = nlohmann::json::array();
    int limbCount = player->skelAnime.jointTable != nullptr ? (int)player->skelAnime.limbCount : 0;
    limbCount = std::min(limbCount, (int)PLAYER_LIMB_MAX);
    for (int i = 0; i < limbCount; i++) {
        Vec3s& joint = player->skelAnime.jointTable[i];
        joints.push_back(joint.x);
        joints.push_back(joint.y);
        joints.push_back(joint.z);
    }
    payload["joints"] = joints;

    if (serverRelaysPlayers) {
        SendJsonToRemote(payload);
        return;
    }
    // An older server only passes it on to the player that it names.
    for (uint32_t targetId : targets) {
        payload["targetClientId"] = targetId;
        SendJsonToRemote(payload);
    }
}

void MMOnline::SendPacket_NpcUpdate() {
    if (!isConnected || !IsSaveLoaded()) {
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr) {
        return;
    }

    // Only send when another player is in the same scene, and only as the
    // authority. Nobody uses the list of another client.
    if (!HasOtherPlayerInScene() || AuthorityClientId() != ownClientId) {
        return;
    }

    constexpr int MAX_NPCS = 48;

    // The NPCs near every player in the scene, not only near this one.
    std::vector<Vec3f> points = { local->actor.world.pos };
    for (const RemoteTarget& target : sRemoteTargets) {
        points.push_back(target.pos);
    }
    nlohmann::json npcs = BuildSyncListJson(ACTORCAT_NPC, points, NPC_SYNC_DIST_SQ, MAX_NPCS);

    nlohmann::json payload;
    payload["type"] = NPC_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["table"] = ActorSync::TableId();
    payload["npcs"] = npcs;

    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_TimeState() {
    if (!isConnected) {
        return;
    }

    // The game only moves the clock in normal gameplay. A pause menu, a
    // message or a cutscene holds it, and this report tells the server so.
    bool loaded = IsSaveLoaded();
    bool paused = true;
    if (loaded) {
        // The intro of a new save (day 0) does not run the room clock either. See
        // ApplyServerTime.
        paused = (gPlayState->pauseCtx.state != PAUSE_STATE_OFF) || (gPlayState->msgCtx.msgMode != MSGMODE_NONE) ||
                 (gPlayState->csCtx.state != CS_STATE_IDLE) || gSaveContext.save.day == 0 ||
                 // Kafei stops the clock in Sakon's Hideout.
                 (gPlayState->sceneId == SCENE_SECOM && Environment_IsTimeStopped());
    }

    nlohmann::json payload;
    payload["type"] = TIME_STATE;
    payload["clientId"] = ownClientId;
    payload["isSaveLoaded"] = loaded;
    payload["paused"] = paused;
    // The world only stops when everybody is in a menu (MenuPause).
    payload["menu"] = loaded && MenuPause::IsInMenu();
    // Nobody is asked about a song of time then.
    payload["busy"] = BusyReason();
    payload["time"] = (int)gSaveContext.save.time;
    payload["day"] = (int)gSaveContext.save.day;
    // The server starts the room clock only when a client is in Clock Town.
    payload["sceneNum"] = gPlayState != nullptr ? (int)gPlayState->sceneId : -1;

    SendJsonToRemote(payload);
}

bool MMOnline::SendPacket_Chat(const std::string& text) {
    if (!isConnected || !isAccepted) {
        return false;
    }
    SendJsonToRemote(nlohmann::json{ { "type", CHAT }, { "text", text } });
    // The log is for bug reports, so what the players write stays out of it.
    MMO_DEBUG_LOG("[MMOnline] Chat: sent {} bytes", text.size());
    return true;
}

void MMOnline::SendPacket_SongRequest(const std::string& type) {
    if (!isConnected) {
        return;
    }

    SendJsonToRemote(nlohmann::json{ { "type", type }, { "clientId", ownClientId } });
}

void MMOnline::SendPacket_SongVote(const std::string& type, bool agree, const std::string& busy) {
    if (!isConnected) {
        return;
    }

    nlohmann::json payload{ { "type", type }, { "clientId", ownClientId }, { "agree", agree } };
    if (!busy.empty()) {
        payload["busy"] = busy;
    }
    SendJsonToRemote(payload);
}

// MARK: - Busy players

// A timed game runs, and not only its result.
static bool IsGameTimerRunning() {
    for (int timer : { TIMER_ID_POSTMAN, TIMER_ID_MINIGAME_1, TIMER_ID_MINIGAME_2 }) {
        switch (gSaveContext.timerStates[timer]) {
            case TIMER_STATE_OFF:
            case TIMER_STATE_STOP:
            case TIMER_STATE_6:
            case TIMER_STATE_7:
            case TIMER_STATE_POSTMAN_STOP:
            case TIMER_STATE_POSTMAN_END:
                break;
            default:
                return true;
        }
    }
    return false;
}

void MMOnline::UpdateBusy() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        m_heldSinceMs = 0;
        return;
    }
    Player* player = GET_PLAYER(gPlayState);
    // The own song and its question hold the player too.
    bool votes = false;
    for (const MMOnlineTimeVoteState* vote : { &sotVote, &sdtVote, &istVote }) {
        votes = votes || vote->localRequest || vote->promptOpen;
    }
    bool held = Play_InCsMode(gPlayState) || (player->stateFlags1 & PLAYER_STATE1_TALKING) ||
                gPlayState->msgCtx.msgMode != MSGMODE_NONE;
    // Between two scenes the player is held as well.
    bool loads = gPlayState->transitionTrigger != TRANS_TRIGGER_OFF || gPlayState->transitionMode != TRANS_MODE_OFF;
    if (!held || votes || loads || (player->stateFlags2 & PLAYER_STATE2_USING_OCARINA)) {
        m_heldSinceMs = 0;
    } else if (m_heldSinceMs == 0) {
        m_heldSinceMs = NowMs();
    }
}

std::string MMOnline::BusyReason() const {
    // A door, an item or a short text ends by itself. The question waits for that.
    constexpr int64_t HELD_MS = 2000;

    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return "";
    }
    Player* player = GET_PLAYER(gPlayState);
    if (CartSync::IsRiding()) {
        return "cart";
    }
    if (gSaveContext.minigameStatus == MINIGAME_STATUS_ACTIVE || gPlayState->bButtonAmmoPlusOne > 0 ||
        IsGameTimerRunning()) {
        return "game";
    }
    if (player->stateFlags1 & PLAYER_STATE1_800000) {
        return "horse";
    }
    if (EnvironmentSync::DefendsRanch()) {
        return "ranch";
    }
    if (gPlayState->sceneId == SCENE_SECOM && Environment_IsTimeStopped()) {
        return "hideout";
    }
    if (gPlayState->csCtx.state != CS_STATE_IDLE) {
        return "cutscene";
    }
    if (m_heldSinceMs != 0 && NowMs() - m_heldSinceMs >= HELD_MS) {
        bool talks = (player->stateFlags1 & PLAYER_STATE1_TALKING) || gPlayState->msgCtx.msgMode != MSGMODE_NONE;
        return talks ? "talk" : "cutscene";
    }
    return "";
}

// What the player of the song reads when the others are busy.
static void ShowBusyNotice(const nlohmann::json& payload, uint32_t ownId) {
    std::vector<std::string> names;
    std::string reason;
    bool own = false;
    if (auto busy = payload.find("busy"); busy != payload.end() && busy->is_array()) {
        for (const nlohmann::json& player : *busy) {
            if (!player.is_object()) {
                continue;
            }
            own = own || player.value("id", 0u) == ownId;
            names.push_back(player.value("name", std::string("Somebody")));
            reason = player.value("reason", std::string());
        }
    }

    Notification::Options notice;
    notice.remainingTime = 8.0f;
    if (names.size() == 1 && own) {
        notice.message = "You were too busy for the song. Time went on without you.";
    } else if (names.size() == 1) {
        static const std::unordered_map<std::string, const char*> MESSAGES = {
            { "horse", "is off riding. Not even time can catch that horse!" },
            { "cart", "is guarding Cremia's milk. Time waits for the delivery!" },
            { "game", "is in the middle of a game. Time wants to see the score first!" },
            { "ranch", "is fighting off Them. Time is hiding in the barn!" },
            { "hideout", "is sneaking around Sakon's Hideout. Time holds its breath!" },
            { "cutscene", "is having a dramatic moment. Time would not dare interrupt!" },
            { "talk", "is deep in conversation. Time is too polite to interrupt!" },
        };
        auto message = MESSAGES.find(reason);
        notice.prefix = names[0];
        notice.message = message != MESSAGES.end() ? message->second : "is busy. Time will have to wait!";
    } else if (names.empty()) {
        notice.message = "The others have their hands full. Time will have to wait!";
    } else {
        // The list can be long.
        std::string all = names[0];
        for (size_t i = 1; i < names.size() && i < 3; i++) {
            all += (i + 1 == names.size() ? " and " : ", ") + names[i];
        }
        if (names.size() > 3) {
            all += fmt::format(" and {} more", names.size() - 3);
        }
        notice.prefix = all;
        notice.message = "have their hands full. Time will have to wait!";
    }
    SPDLOG_INFO("[MMOnline] Notice: song refused, {} busy ({}): {} {}", names.size(), reason, notice.prefix,
                notice.message);
    Notification::Emit(notice);
}

void MMOnline::OnLocalSongPlayed(MMOnlineTimeVoteState& state, const std::string& requestType) {
    if (!isEnabled || !isConnected || !IsSaveLoaded()) {
        return;
    }

    if (state.localRequest || state.promptOpen) {
        return;
    }
    // Another player's vote waits for this one, whose prompt has not opened yet. The
    // prompt of the song just played answers it instead. Without this the yes of
    // that prompt made a new cycle of this game alone, and the vote waited for this
    // player for ever. On the roof of the Clock Tower at the end of the first cycle
    // every player holds the ocarina, and plays the song.
    if (state.promptQueued) {
        state.promptQueued = false;
        state.promptOpen = true;
        return;
    }

    state.localRequest = true;
    SendPacket_SongRequest(requestType);
}

void MMOnline::OnSongChoice(MMOnlineTimeVoteState& state, const std::string& voteType, bool agree) {
    if (!isEnabled || !isConnected) {
        return;
    }

    state.localRequest = false;
    state.promptOpen = false;
    SendPacket_SongVote(voteType, agree);
}

void MMOnline::HandleSongVotePrompt(MMOnlineTimeVoteState& state, const std::string& voteType) {
    if (!isEnabled || gPlayState == nullptr || !IsSaveLoaded()) {
        // This client cannot answer, so it must not hold the vote. A no vote
        // cancels the vote and closes the prompt of the other clients.
        SendPacket_SongVote(voteType, false);
        return;
    }

    state.promptQueued = true;
}

bool MMOnline::MayOpenVotePrompt(MMOnlineTimeVoteState& state, const std::string& voteType) {
    if (!state.promptQueued) {
        return false;
    }
    if (std::string busy = BusyReason(); !busy.empty()) {
        state.promptQueued = false;
        MMO_DEBUG_LOG("[MMOnline] No prompt for the song of another player, busy: {}", busy);
        SendPacket_SongVote(voteType, false, busy);
        return false;
    }
    return gPlayState->msgCtx.msgMode == MSGMODE_NONE && !Play_InCsMode(gPlayState) &&
           gPlayState->transitionTrigger == TRANS_TRIGGER_OFF;
}

void MMOnline::CloseSongVoteTextbox(u8 promptMode, u8 remotePromptMode) {
    if (gPlayState == nullptr) {
        return;
    }

    u8 mode = gPlayState->msgCtx.ocarinaMode;
    if ((mode == promptMode || mode == remotePromptMode) && gPlayState->msgCtx.msgMode != MSGMODE_NONE) {
        gPlayState->msgCtx.ocarinaMode = OCARINA_MODE_END;
        Message_CloseTextbox(gPlayState);
    }
}

void MMOnline::HandleSongVoteCancel(const nlohmann::json& payload, MMOnlineTimeVoteState& state, u8 promptMode,
                                    u8 remotePromptMode) {
    if (payload.value("reason", std::string()) == "timeout" && IsSaveLoaded()) {
        // Also for the players who said yes and wait for the others.
        SPDLOG_INFO("[MMOnline] Notice: vote timed out");
        Notification::Emit(
            { .message = "The song was not played: not every player answered in time.", .remainingTime = 6.0f });
    }

    if (payload.value("reason", std::string()) == "busy" && IsSaveLoaded() &&
        (payload.value("requesterId", 0u) == ownClientId || payload.value("agreed", false))) {
        ShowBusyNotice(payload, ownClientId);
    }

    bool involved = state.localRequest || state.promptOpen || state.promptQueued;
    state.Reset();

    if (!involved) {
        return;
    }

    CloseSongVoteTextbox(promptMode, remotePromptMode);
}

void MMOnline::HandleSongVoteApply(MMOnlineTimeVoteState& state, u8 promptMode, u8 remotePromptMode) {
    state.Reset();
    if (gSaveContext.gameMode != GAMEMODE_NORMAL) {
        // No game runs here. The next save that loads must not get the song.
        return;
    }
    state.applyPending = true;
    CloseSongVoteTextbox(promptMode, remotePromptMode);
}

void MMOnline::ResetSongVoteStates() {
    sotVote.Reset();
    sdtVote.Reset();
    istVote.Reset();
    ResetKakasiDance();
    timeSong = TimeSong::None;
}

void MMOnline::StartTimeSong(TimeSong song) {
    if (gSaveContext.gameMode != GAMEMODE_NORMAL) {
        return;
    }
    timeSong = song;
    m_timeSongStartMs = NowMs();
    m_sawNewCycle = false;
    m_savedNewCycle = false;
    m_newCycleIdleMs = 0;
}

void MMOnline::UpdateTimeSong() {
    // Longer than any cutscene. Only a lost transition takes this long.
    constexpr int64_t MAX_MS = 5 * 60 * 1000;

    if (timeSong == TimeSong::None) {
        return;
    }
    if (gSaveContext.gameMode != GAMEMODE_NORMAL || (NowMs() - m_timeSongStartMs) > MAX_MS) {
        timeSong = TimeSong::None;
        return;
    }

    s32 day = gSaveContext.save.day;
    if (timeSong == TimeSong::Reset) {
        // The cutscene sets day 0, and "Dawn of the First Day" makes it day 1.
        m_sawNewCycle = m_sawNewCycle || day == 0;
        if (m_sawNewCycle && day >= 1 && day <= 3 && IsSaveLoaded()) {
            timeSong = TimeSong::None;
        }
    } else if (timeSong == TimeSong::Settling && IsSaveLoaded() && !Play_InCsMode(gPlayState)) {
        if ((u16)(gSaveContext.save.time - m_timeSongTarget) >= CLOCK_TIME_MINUTE) {
            timeSong = TimeSong::None;
        }
    }

    if (timeSong == TimeSong::None) {
        MMO_DEBUG_LOG("[MMOnline] Time song done at 0x{:04X} day {}", gSaveContext.save.time, day);
    }
}

void MMOnline::RetryNewCycle() {
    constexpr int64_t IDLE_MS = 1000;

    MessageContext* msgCtx = &gPlayState->msgCtx;
    if (timeSong != TimeSong::Reset || m_sawNewCycle || sotVote.applyPending || msgCtx->msgMode != MSGMODE_NONE ||
        msgCtx->ocarinaMode == OCARINA_MODE_APPLY_SOT || gPlayState->transitionTrigger != TRANS_TRIGGER_OFF ||
        gPlayState->transitionMode != TRANS_MODE_OFF) {
        m_newCycleIdleMs = 0;
        return;
    }
    if (m_newCycleIdleMs == 0) {
        m_newCycleIdleMs = NowMs();
        return;
    }
    if (NowMs() - m_newCycleIdleMs < IDLE_MS) {
        return;
    }
    m_newCycleIdleMs = 0;
    SPDLOG_INFO("[MMOnline] The new cycle got lost, saved {}. Starting it again", m_savedNewCycle);
    if (m_savedNewCycle) {
        // Not twice: it counts the cycles and empties the ammo.
        msgCtx->ocarinaMode = OCARINA_MODE_APPLY_SOT;
    } else {
        sotVote.applyPending = true;
    }
}

void MMOnline::ApplySongOfTimeState() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    MessageContext* msgCtx = &gPlayState->msgCtx;
    RetryNewCycle();

    // The Song of Time new cycle sets ocarinaMode to APPLY_SOT. Run the
    // transition (cutscene and Clock Tower entrance) here, so it happens on
    // every client even though no one played the ocarina locally.
    if (msgCtx->ocarinaMode == OCARINA_MODE_APPLY_SOT && gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        if (gSaveContext.save.saveInfo.playerData.threeDayResetCount == 1) {
            gPlayState->nextEntrance = ENTRANCE(CUTSCENE, 1);
        } else {
            gPlayState->nextEntrance = ENTRANCE(CUTSCENE, 0);
        }
        gSaveContext.nextCutsceneIndex = 0xFFF7;
        gPlayState->transitionTrigger = TRANS_TRIGGER_START;
        // Nobody plays the song on a horse, so the game does not expect it. The player would sit on Epona
        // in Clock Town.
        gHorseIsMounted = false;
        msgCtx->ocarinaMode = OCARINA_MODE_END;
        msgCtx->msgMode = MSGMODE_NONE;
        msgCtx->msgLength = 0;
    }

    if (MayOpenVotePrompt(sotVote, SOT_VOTE)) {
        sotVote.promptQueued = false;
        sotVote.promptOpen = true;
        Message_StartTextbox(gPlayState, 0x1B8A, NULL);
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_SOT_MMO;
    }

    if (sotVote.applyPending && msgCtx->msgMode == MSGMODE_NONE && gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        sotVote.applyPending = false;
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_SOT;
        msgCtx->msgMode = MSGMODE_NEW_CYCLE_0;
        // Message_Update skips the mode switch when the text length is zero.
        // The prompt textbox is already closed here, so give it a value to
        // let the new cycle cases run.
        msgCtx->msgLength = 1;
    }
}

void MMOnline::ApplySongOfDoubleTimeState() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    MessageContext* msgCtx = &gPlayState->msgCtx;

    if (MayOpenVotePrompt(sdtVote, SDT_VOTE)) {
        sdtVote.promptQueued = false;
        sdtVote.promptOpen = true;
        MMOnline_StartSongOfDoubleTimePrompt(gPlayState);
    }

    if (sdtVote.applyPending && msgCtx->msgMode == MSGMODE_NONE && gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        sdtVote.applyPending = false;
        // As the base game does it: the clock stands at the new time during the
        // cutscene, and after it EnTest4 sees the dawn or the night.
        if (m_timeSongTarget != CLOCK_TIME(6, 0) && m_timeSongTarget != CLOCK_TIME(18, 0)) {
            u16 time = gSaveContext.save.time;
            bool isNight = time >= CLOCK_TIME(18, 0) || time < CLOCK_TIME(6, 0);
            m_timeSongTarget = isNight ? CLOCK_TIME(6, 0) : CLOCK_TIME(18, 0);
        }
        gSaveContext.save.time = (u16)m_timeSongTarget;
        timeSong = TimeSong::Settling;
        StartSongOfTimeEffect(OCARINA_MODE_APPLY_DOUBLE_SOT);
        msgCtx->ocarinaMode = OCARINA_MODE_END;
    }
}

void MMOnline::ApplyInvertedSongOfTimeState() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    MessageContext* msgCtx = &gPlayState->msgCtx;

    if (MayOpenVotePrompt(istVote, IST_VOTE)) {
        istVote.promptQueued = false;
        istVote.promptOpen = true;
        MMOnline_StartInvertedSongOfTimePrompt(gPlayState);
    }

    if (istVote.applyPending && msgCtx->msgMode == MSGMODE_NONE && gPlayState->transitionTrigger == TRANS_TRIGGER_OFF) {
        istVote.applyPending = false;
        u8 mode = (gSaveContext.save.timeSpeedOffset == -2) ? OCARINA_MODE_APPLY_INV_SOT_SLOW
                                                            : OCARINA_MODE_APPLY_INV_SOT_FAST;
        StartSongOfTimeEffect(mode);
        msgCtx->ocarinaMode = OCARINA_MODE_END;
    }
}

void MMOnline::StartSongOfTimeEffect(u8 ocarinaMode) {
    Player* player = GET_PLAYER(gPlayState);
    if (player == nullptr) {
        return;
    }

    gSaveContext.timerStates[TIMER_ID_MOON_CRASH] = TIMER_STATE_OFF;
    if (gPlayState->playerCsIds[PLAYER_CS_ID_SONG_WARP] == CS_ID_NONE) {
        // This scene has no camera for the effect. The effect actor removes
        // itself here, so nothing would release the player.
        return;
    }
    gPlayState->interfaceCtx.bButtonInterfaceDoActionActive = false;
    CutsceneManager_Stop(gPlayState->playerCsIds[PLAYER_CS_ID_ITEM_OCARINA]);
    player->actor.flags &= ~ACTOR_FLAG_OCARINA_INTERACTION;

    // Same spawn as the Song of Time branches of Player_Action_63. The local
    // player did not play the ocarina in multiplayer, so start the effect here
    // on every client.
    Actor* actor = Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_EN_TEST6, player->actor.world.pos.x,
                               player->actor.world.pos.y, player->actor.world.pos.z, 0, 0, 0, ocarinaMode);
    if (actor != NULL) {
        player->stateFlags1 &= ~PLAYER_STATE1_20000000;
        player->csAction = PLAYER_CSACTION_NONE;
        Player_TryCsAction(gPlayState, NULL, PLAYER_CSACTION_19);
        player->stateFlags1 |= PLAYER_STATE1_10000000 | PLAYER_STATE1_20000000;
    }
}

extern "C" void MMOnline_NotifySongOfDoubleTimePlayed(void) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnLocalSongPlayed(MMOnline::Instance->sdtVote, MMOnline::SDT_REQUEST);
    }
}

extern "C" int MMOnline_IsSongOfDoubleTimeRequest(void) {
    // The prompt of this player's own song, or of another player's vote.
    return (MMOnline::Instance != nullptr &&
            (MMOnline::Instance->sdtVote.localRequest || MMOnline::Instance->sdtVote.promptOpen))
               ? 1
               : 0;
}

extern "C" void MMOnline_NotifySongOfDoubleTimeChoice(int agree) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnSongChoice(MMOnline::Instance->sdtVote, MMOnline::SDT_VOTE, agree != 0);
    }
}

extern "C" void MMOnline_NotifyInvertedSongOfTimePlayed(void) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnLocalSongPlayed(MMOnline::Instance->istVote, MMOnline::IST_REQUEST);
    }
}

extern "C" int MMOnline_IsInvertedSongOfTimeRequest(void) {
    // The prompt of this player's own song, or of another player's vote.
    return (MMOnline::Instance != nullptr &&
            (MMOnline::Instance->istVote.localRequest || MMOnline::Instance->istVote.promptOpen))
               ? 1
               : 0;
}

extern "C" void MMOnline_NotifyInvertedSongOfTimeChoice(int agree) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnSongChoice(MMOnline::Instance->istVote, MMOnline::IST_VOTE, agree != 0);
    }
}

extern "C" void MMOnline_NotifySongOfTimePlayed(void) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnLocalSongPlayed(MMOnline::Instance->sotVote, MMOnline::SOT_REQUEST);
    }
}

extern "C" int MMOnline_IsSongOfTimeRequest(void) {
    // The prompt of this player's own song, or of another player's vote.
    return (MMOnline::Instance != nullptr &&
            (MMOnline::Instance->sotVote.localRequest || MMOnline::Instance->sotVote.promptOpen))
               ? 1
               : 0;
}

extern "C" void MMOnline_NotifySongOfTimeChoice(int agree) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->OnSongChoice(MMOnline::Instance->sotVote, MMOnline::SOT_VOTE, agree != 0);
    }
}

// MARK: - Pierre's dance

namespace {
// How close a player must stand to Pierre to count as being with him.
constexpr f32 KAKASI_NEAR_DIST = 400.0f;
// The player who asked gives up when the server does not answer.
constexpr int64_t KAKASI_WAIT_MS = 5000;
// Another player starts its Pierre only when it is free. A player who stays busy
// longer than this gets the Song of Double Time effect instead.
constexpr int64_t KAKASI_START_MS = 30000;
} // namespace

void MMOnline::ResetKakasiDance() {
    kakasiDance = KakasiDance::None;
    m_kakasiAgreed = false;
    m_kakasiStartPending = false;
    m_kakasiDig = false;
    m_kakasiForOther = false;
}

bool MMOnline::TakeKakasiTalks() {
    bool talks = !m_kakasiForOther;
    m_kakasiForOther = false;
    return talks;
}

bool MMOnline::OnKakasiDanceChosen(Actor* kakasi) {
    if (!isEnabled || !isConnected || !IsSaveLoaded() || gPlayState == nullptr) {
        return false;
    }

    nlohmann::json payload{ { "clientId", ownClientId },
                            { "sceneNum", (int)gPlayState->sceneId },
                            { "pos", Vec3fToJson(kakasi->home.pos) } };

    // The third night: Pierre only digs away, and the time stays. Nobody needs to
    // agree, but the players near him see it.
    if (gSaveContext.save.day == 3 && gSaveContext.save.isNight) {
        payload["type"] = KAKASI_DIG;
        SendJsonToRemote(payload);
        return false;
    }

    ResetKakasiDance();
    kakasiDance = KakasiDance::Waiting;
    m_kakasiRequestMs = NowMs();
    payload["type"] = KAKASI_REQUEST;
    SendJsonToRemote(payload);
    MMO_DEBUG_LOG("[MMOnline] Asked the room to dance with Pierre");
    return true;
}

int MMOnline::TakeKakasiDanceAnswer() {
    switch (kakasiDance) {
        case KakasiDance::Approved:
            kakasiDance = KakasiDance::None;
            return 1;
        case KakasiDance::Waiting:
            if (isConnected && NowMs() - m_kakasiRequestMs < KAKASI_WAIT_MS) {
                return 0;
            }
            // Ends the vote on the server too, if it is still open.
            SendPacket_SongVote(KAKASI_VOTE, false);
            Notification::Emit({ .message = "Pierre could not reach the other players.", .remainingTime = 6.0f });
            break;
        case KakasiDance::Refused:
            Notification::Emit({ .message = "Everyone in the room must stand near Pierre to dance the night away.",
                                 .remainingTime = 6.0f });
            break;
        default:
            // The connection was lost and the vote is gone.
            break;
    }
    kakasiDance = KakasiDance::None;
    return -1;
}

int MMOnline::TakeKakasiDanceTime() {
    if (timeSong != TimeSong::DoubleTime ||
        (m_timeSongTarget != CLOCK_TIME(6, 0) && m_timeSongTarget != CLOCK_TIME(18, 0))) {
        return -1;
    }
    // From here on as after the Song of Double Time: the clock stands at the new
    // time until the dawn or the night has come.
    timeSong = TimeSong::Settling;
    return m_timeSongTarget;
}

bool MMOnline::IsNearKakasi(const nlohmann::json& payload) {
    if (!isEnabled || gPlayState == nullptr || !IsSaveLoaded() || gSaveContext.gameMode != GAMEMODE_NORMAL ||
        gPlayState->transitionTrigger != TRANS_TRIGGER_OFF) {
        return false;
    }
    if (payload.value("sceneNum", -1) != (int)gPlayState->sceneId || !payload.contains("pos")) {
        return false;
    }
    Player* player = GET_PLAYER(gPlayState);
    if (player == nullptr) {
        return false;
    }

    Vec3f pos = JsonToVec3f(payload["pos"], { NAN, NAN, NAN });
    f32 dx = player->actor.world.pos.x - pos.x;
    f32 dy = player->actor.world.pos.y - pos.y;
    f32 dz = player->actor.world.pos.z - pos.z;
    // The comparison is false for NaN, so bad data counts as far.
    if (!(dx * dx + dy * dy + dz * dz <= KAKASI_NEAR_DIST * KAKASI_NEAR_DIST)) {
        return false;
    }

    m_kakasiScene = gPlayState->sceneId;
    m_kakasiPos = pos;
    return true;
}

void MMOnline::HandleKakasiPrompt(const nlohmann::json& payload) {
    // Standing near Pierre is the yes. There is no prompt.
    m_kakasiAgreed = IsNearKakasi(payload);
    MMO_DEBUG_LOG("[MMOnline] Client {} wants to dance with Pierre, near: {}", payload.value("requesterId", 0u),
                  m_kakasiAgreed);
    SendPacket_SongVote(KAKASI_VOTE, m_kakasiAgreed);
}

void MMOnline::HandleKakasiCancel() {
    m_kakasiAgreed = false;
    if (kakasiDance == KakasiDance::Waiting) {
        kakasiDance = KakasiDance::Refused;
    }
}

void MMOnline::HandleKakasiApply(const nlohmann::json& payload) {
    // Two players who asked at once both wait for this. Each has its own talk with Pierre.
    bool own = kakasiDance == KakasiDance::Waiting;
    bool agreed = m_kakasiAgreed;
    m_kakasiAgreed = false;

    if (gSaveContext.gameMode != GAMEMODE_NORMAL || !IsSaveLoaded()) {
        // No game runs here. The next save that loads takes the server clock.
        kakasiDance = KakasiDance::None;
        return;
    }

    m_timeSongTarget = payload.value("time", -1);
    StartTimeSong(TimeSong::DoubleTime);
    if (own) {
        kakasiDance = KakasiDance::Approved;
    } else if (agreed) {
        m_kakasiStartPending = true;
        m_kakasiDig = false;
        m_kakasiStartMs = NowMs();
    } else {
        // This player did not stand near Pierre, for example because its own wait
        // ran out. It still goes to the new time, with the effect of the song.
        sdtVote.applyPending = true;
    }
}

void MMOnline::HandleKakasiDig(const nlohmann::json& payload) {
    if (m_kakasiStartPending || !IsNearKakasi(payload)) {
        return;
    }
    m_kakasiStartPending = true;
    m_kakasiDig = true;
    m_kakasiStartMs = NowMs();
}

void MMOnline::ApplyKakasiDanceState() {
    if (!m_kakasiStartPending || gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    bool late = NowMs() - m_kakasiStartMs > KAKASI_START_MS;
    if (late || gPlayState->sceneId != m_kakasiScene) {
        // The player left Pierre or stays busy. The time still changes.
        m_kakasiStartPending = false;
        if (!m_kakasiDig) {
            sdtVote.applyPending = true;
        }
        return;
    }
    if (IsLocalPlayerOccupied() || gPlayState->transitionTrigger != TRANS_TRIGGER_OFF) {
        return;
    }
    m_kakasiStartPending = false;

    // The Pierre of the vote: the one that stands where the other player saw him.
    Actor* kakasi = nullptr;
    f32 bestSq = KAKASI_NEAR_DIST * KAKASI_NEAR_DIST;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->id != ACTOR_EN_KAKASI || actor->update == nullptr) {
            continue;
        }
        f32 dx = actor->home.pos.x - m_kakasiPos.x;
        f32 dy = actor->home.pos.y - m_kakasiPos.y;
        f32 dz = actor->home.pos.z - m_kakasiPos.z;
        f32 distSq = dx * dx + dy * dy + dz * dz;
        if (distSq <= bestSq) {
            bestSq = distSq;
            kakasi = actor;
        }
    }

    if (kakasi != nullptr && EnKakasi_MMOnlineStartDance(kakasi, gPlayState)) {
        // This Pierre runs here now, with its own camera. The other player's copy
        // of him must not hold it.
        sBusyNpcs[kakasi] = NowMs() + NPC_BUSY_MS;
        m_kakasiForOther = !m_kakasiDig;
        MMO_DEBUG_LOG("[MMOnline] Pierre {} here", m_kakasiDig ? "digs away" : "dances");
        return;
    }
    if (!m_kakasiDig) {
        sdtVote.applyPending = true;
    }
}

// After the dance the player who talked to Pierre gets his talk ("did you feel
// that?"). It holds the player until the talk starts, so the Pierre here must run
// here and not copy the Pierre of another player, or this player stays held.
extern "C" void MMOnline_KeepKakasiHere(Actor* kakasi) {
    if (MMOnline::Instance != nullptr && MMOnline::Instance->isConnected) {
        sBusyNpcs[kakasi] = NowMs() + NPC_BUSY_MS;
    }
}

extern "C" int MMOnline_KakasiDanceChosen(Actor* kakasi) {
    return (MMOnline::Instance != nullptr && MMOnline::Instance->OnKakasiDanceChosen(kakasi)) ? 1 : 0;
}

extern "C" int MMOnline_KakasiDanceAnswer(void) {
    return MMOnline::Instance != nullptr ? MMOnline::Instance->TakeKakasiDanceAnswer() : -1;
}

extern "C" int MMOnline_KakasiDanceTalks(void) {
    return (MMOnline::Instance == nullptr || MMOnline::Instance->TakeKakasiTalks()) ? 1 : 0;
}

extern "C" int MMOnline_KakasiDanceTime(void) {
    return MMOnline::Instance != nullptr ? MMOnline::Instance->TakeKakasiDanceTime() : -1;
}

// Offline a talk stops the clock, and with it the characters who walk by it. Here the clock goes on, so they have to
// go on too: the others see them as they are in this game. A cutscene still stops them.
extern "C" s32 MMOnline_KeepsSchedule(PlayState* play) {
    return MMOnline::Instance != nullptr && MMOnline::Instance->isConnected && play->csCtx.state == CS_STATE_IDLE &&
           GET_PLAYER(play)->csAction == PLAYER_CSACTION_NONE && !(GET_PLAYER(play)->stateFlags1 & PLAYER_STATE1_DEAD);
}

extern "C" int MMOnline_IsConnected(void) {
    return (MMOnline::Instance != nullptr && MMOnline::Instance->isConnected) ? 1 : 0;
}

extern "C" int MMOnline_GetServerDay(void) {
    // Only a clock from this server counts. Without one (the room clock has not
    // started) the game counts the day itself, as offline.
    if (MMOnline::Instance == nullptr || !MMOnline::Instance->isConnected || !MMOnline::Instance->hasServerTime) {
        return -1;
    }
    // Day 4 only means that the moon falls. It is not a day to play.
    int day = (int)MMOnline::Instance->serverDay;
    return day > 3 ? 0 : day;
}

// -1: no server clock, so the local clock decides. 0: it is still night on the
// server. 1: the server has started the new day.
extern "C" int MMOnline_GetDawnState(void) {
    MMOnline* mmo = MMOnline::Instance;
    if (mmo == nullptr || !mmo->isConnected || !mmo->hasServerTime || mmo->serverDay > 3) {
        return -1;
    }
    if (mmo->serverTime >= CLOCK_TIME(6, 0) && mmo->serverTime < CLOCK_TIME(18, 0)) {
        return 1;
    }
    // Do not wait for a server that no longer sends the clock.
    return (NowMs() - mmo->serverTimeMs) > SERVER_TIME_MAX_AGE_MS ? -1 : 0;
}

// The cutscene of a time song is next, so the dawn and the night have to wait.
extern "C" int MMOnline_IsTimeSongStarting(void) {
    MMOnline* mmo = MMOnline::Instance;
    return (mmo != nullptr &&
            (mmo->timeSong == MMOnline::TimeSong::Reset || mmo->timeSong == MMOnline::TimeSong::DoubleTime))
               ? 1
               : 0;
}

extern "C" int MMOnline_IsMoonCrashPending(void) {
    MMOnline* mmo = MMOnline::Instance;
    return (mmo != nullptr && mmo->isConnected && mmo->moonCrash == MMOnline::MoonCrash::Pending) ? 1 : 0;
}

void MMOnline::OnMoonCrashStart() {
    moonCrash = MoonCrash::Falling;
}

// The cutscenes after the moon crash use the day for their own state: 4 while
// the moon falls, then 0 or 9 from the old save. The new cycle starts on day 1.
void MMOnline::UpdateMoonCrash() {
    s32 day = gSaveContext.save.day;
    bool inMenu = gSaveContext.gameMode == GAMEMODE_TITLE_SCREEN || gSaveContext.gameMode == GAMEMODE_FILE_SELECT;

    if (inMenu || (moonCrash == MoonCrash::Falling && day >= 1 && day <= 3)) {
        moonCrash = MoonCrash::None;
    }
}

// The room master for enemies is the lowest client id in this scene and room.
// Every client computes it from the same client list, so all clients agree.
bool MMOnline::IsEnemyRoomMaster() const {
    if (gPlayState == nullptr || ownClientId == 0) {
        return false;
    }
    return RoomAuthorityClientId() == ownClientId;
}

void MMOnline::SendPacket_EnemyUpdate() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || ownClientId == 0) {
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr || !HasOtherPlayerInScene()) {
        return;
    }

    // Only the room master sends enemy state. The other clients only show
    // what it sends.
    if (!IsEnemyRoomMaster()) {
        return;
    }

    // Send the enemies near this player and near every other player in the same
    // scene and room. A follower far from the room master still gets the
    // enemies near itself.
    constexpr size_t MAX_POINTS = 8;
    std::vector<Vec3f> points;
    points.push_back(local->actor.world.pos);
    for (const auto& [clientId, client] : clients) {
        if (client.self || clientId == ownClientId || !client.online || !client.isSaveLoaded) {
            continue;
        }
        if (client.sceneNum != (s16)gPlayState->sceneId || client.roomNum != (s8)gPlayState->roomCtx.curRoom.num) {
            continue;
        }
        if (points.size() >= MAX_POINTS) {
            break;
        }
        points.push_back(client.posRot.pos);
    }

    constexpr int MAX_ENEMIES = 64;

    nlohmann::json enemies = BuildSyncListJson(ACTORCAT_ENEMY, points, ENEMY_SYNC_DIST_SQ, MAX_ENEMIES);
    for (auto& boss : BuildSyncListJson(ACTORCAT_BOSS, points, ENEMY_SYNC_DIST_SQ, MAX_ENEMIES)) {
        enemies.push_back(std::move(boss));
    }
    constexpr int MAX_CUCCOS = 16;
    for (auto& cucco : BuildSyncListJson(ACTORCAT_PROP, points, ENEMY_SYNC_DIST_SQ, MAX_CUCCOS)) {
        enemies.push_back(std::move(cucco));
    }

    nlohmann::json payload;
    payload["type"] = ENEMY_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["table"] = ActorSync::TableId();
    payload["enemies"] = enemies;
    EnvironmentSync::AddToPayload(payload);
    BossSync::AddEffects(payload);

    SendJsonToRemote(payload);
}

// Sends the actors that this client controls in place of the authority: in the
// hands of its player, in a conversation with it, or looking at it.
void MMOnline::SendPacket_Carried() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || ownClientId == 0 || !HasOtherPlayerInScene()) {
        return;
    }

    // The last list is empty, so the others know that the player is done.
    UpdateOwnCarried();
    nlohmann::json arrivals = ArrivalsToJson();
    if (sOwnCarried.empty() && !sSentCarried && arrivals.empty() && !sSentArrivals) {
        return;
    }
    sSentCarried = !sOwnCarried.empty();
    sSentArrivals = !arrivals.empty();

    nlohmann::json payload;
    payload["type"] = ENEMY_UPDATE;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["table"] = ActorSync::TableId();
    payload["carried"] = true;
    payload["enemies"] = nlohmann::json::array();
    for (const auto& [actor, until] : sOwnCarried) {
        payload["enemies"].push_back(EnemyToJson(actor, HomeOf(actor)));
    }
    payload["entrance"] = gSaveContext.save.entrance;
    payload["arrivals"] = std::move(arrivals);
    SendJsonToRemote(payload);
}

void MMOnline::SendEnemySpawns() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || ownClientId == 0) {
        return;
    }

    // Only the room master sends enemy spawns. The other clients only show
    // what it sends.
    if (!IsEnemyRoomMaster()) {
        return;
    }

    // The enemies of this frame, with the spawn point of each one. Every client
    // needs the spawn point: it names the enemy in every packet. A dead actor
    // must leave the maps, because a new actor can get the same address.
    std::set<Actor*> current;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr || BossSync::IsNeverSpawned(actor->id, BossSync::SyncParams(actor))) {
            continue;
        }
        current.insert(actor);
    }
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first; actor != nullptr; actor = actor->next) {
        // A boss is always there from the start, or this player beat it before.
        if (actor->update != nullptr && BossSync::IsHelper(actor->id, actor->params)) {
            current.insert(actor);
        }
    }

    for (auto it = sSpawnSentMs.begin(); it != sSpawnSentMs.end();) {
        it = (current.find(it->first) == current.end()) ? sSpawnSentMs.erase(it) : std::next(it);
    }

    // With no other player in the scene the spawns are not needed. Forget the
    // actors, so the next player who joins gets the enemies that are here now.
    if (!HasOtherPlayerInScene()) {
        sSpawnSentMs.clear();
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr) {
        return;
    }

    // The reference points are the other players in this room, not this player.
    // The other player can stand next to an enemy while this machine is far
    // away. Only the other player needs that spawn.
    constexpr size_t MAX_POINTS = 8;
    Vec3f points[MAX_POINTS];
    size_t pointCount = 0;
    for (const auto& [clientId, client] : clients) {
        if (client.self || clientId == ownClientId || !client.online || !client.isSaveLoaded) {
            continue;
        }
        if (client.sceneNum != (s16)gPlayState->sceneId || client.roomNum != (s8)gPlayState->roomCtx.curRoom.num) {
            continue;
        }
        if (pointCount >= MAX_POINTS) {
            break;
        }
        points[pointCount++] = client.posRot.pos;
    }
    // No position from the other player yet. Use this player, so a spawn near
    // this machine is not lost.
    if (pointCount == 0) {
        points[pointCount++] = local->actor.world.pos;
    }

    constexpr f32 MAX_DIST_SQ = 2000.0f * 2000.0f;
    constexpr int MAX_SPAWNS_PER_TICK = 8;
    // A spawn is repeated until it is this old. A single send can be lost: the
    // server drops it for a client that has no scene yet, and a follower drops
    // it during a cutscene.
    constexpr int64_t RESEND_MS = 3000;
    int64_t nowMs = NowMs();
    int sent = 0;

    for (Actor* actor : current) {
        auto known = sSpawnSentMs.find(actor);
        if (known != sSpawnSentMs.end() && (nowMs - known->second) < RESEND_MS) {
            continue;
        }

        // Not sent, so the actor stays unmarked. A later tick sends it.
        bool isNear = false;
        for (size_t i = 0; i < pointCount; i++) {
            f32 dx = actor->world.pos.x - points[i].x;
            f32 dz = actor->world.pos.z - points[i].z;
            if ((dx * dx) + (dz * dz) <= MAX_DIST_SQ) {
                isNear = true;
                break;
            }
        }
        if (!isNear) {
            continue;
        }
        // The rest waits for the next tick, so no enemy is passed over.
        if (sent >= MAX_SPAWNS_PER_TICK) {
            break;
        }

        SendPacket_EnemySpawn(actor);
        sSpawnSentMs[actor] = nowMs;
        sent++;
    }
}

void MMOnline::SendPacket_EnemySpawn(Actor* actor) {
    nlohmann::json payload;
    payload["type"] = ENEMY_SPAWN;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)actor->params;
    // Its place in the list of the scene, or -1 when it comes from another actor.
    payload["index"] = (int)GetActorListIndex(actor);
    // The spawn point from scene load names the enemy. The live home position
    // moves with the enemy, so it must not go out here: the receiver would
    // save it as the name of the enemy and then report it back as a new one.
    auto homeIt = sEnemyHome.find(actor);
    payload["home"] = Vec3fToJson(homeIt != sEnemyHome.end() ? homeIt->second.pos : actor->home.pos);
    payload["pos"] = Vec3fToJson(actor->world.pos);
    payload["rot"] =
        nlohmann::json::array({ (int)actor->shape.rot.x, (int)actor->shape.rot.y, (int)actor->shape.rot.z });
    payload["health"] = (int)actor->colChkInfo.health;

    MMO_DEBUG_LOG("[MMOnline] Enemy spawn sent: id {} at ({:.0f},{:.0f},{:.0f})", actor->id, actor->world.pos.x,
                  actor->world.pos.y, actor->world.pos.z);
    SendJsonToRemote(payload);
}

// MARK: - Incoming

void MMOnline::HandlePacket_AllClientState(nlohmann::json& payload) {
    if (!payload.contains("state") || !payload["state"].is_array()) {
        return;
    }

    std::map<uint32_t, MMOnlineClientState> updated;

    for (auto& entry : payload["state"]) {
        uint32_t clientId = entry.value("clientId", 0u);
        if (clientId == 0) {
            continue;
        }

        MMOnlineClientState& client = updated[clientId];
        client.clientId = clientId;
        client.name = entry.value("name", std::string("Player"));
        client.room = entry.value("room", std::string("default"));
        client.version = entry.value("version", std::string(""));
        client.online = entry.value("online", false);
        client.self = entry.value("self", false);
        client.isSaveLoaded = entry.value("isSaveLoaded", false);
        client.sceneNum = (s16)entry.value("sceneNum", -1);
        client.roomNum = (s8)entry.value("roomNum", -1);
        client.entranceIndex = entry.value("entranceIndex", 0);
        client.form = (u8)entry.value("form", (int)PLAYER_FORM_HUMAN);

        if (client.self) {
            if (ownClientId != 0 && ownClientId != clientId) {
                // A new client id means a new session. The enemy home
                // positions of the old session must not be used.
                ResetEnemySyncState();
            }
            ownClientId = clientId;
            isAccepted = true;
        }

        auto existing = clients.find(clientId);
        if (existing != clients.end()) {
            // Keep the realtime fields that ALL_CLIENT_STATE does not carry.
            const auto& old = existing->second;
            client.posRot = old.posRot;
            if (client.sceneNum == old.sceneNum && client.roomNum == old.roomNum && client.form == old.form &&
                client.isSaveLoaded && old.isSaveLoaded) {
                client.motion = old.motion;
                client.pose = old.pose;
                client.inGiantArena = old.inGiantArena;
            }
            std::copy(std::begin(existing->second.joints), std::end(existing->second.joints),
                      std::begin(client.joints));
            client.puppet = existing->second.puppet;
            client.hookTip = existing->second.hookTip;
            client.hookActive = existing->second.hookActive;
            client.frozenActors = existing->second.frozenActors;
            client.isPaused = existing->second.isPaused;
            client.nameTagHeight = existing->second.nameTagHeight;
            client.defendsRanch = existing->second.defendsRanch;
            client.boss = existing->second.boss;
            client.shots = existing->second.shots;
            client.shotEvents = existing->second.shotEvents;
            client.cutscene = existing->second.cutscene;
            client.cutsceneExit = existing->second.cutsceneExit;
            client.cutsceneTimeMs = existing->second.cutsceneTimeMs;
        }
    }

    // The first list after a connection names everybody who was there already.
    // After that, a new entry joined and a missing one left.
    if (!clients.empty()) {
        for (const auto& [clientId, client] : updated) {
            if (!client.self && clients.find(clientId) == clients.end()) {
                SPDLOG_INFO("[MMOnline] Notice: {} joined", client.name);
                Notification::Emit({ .prefix = client.name, .message = "joined the room", .remainingTime = 5.0f });
            }
        }
        for (const auto& [clientId, client] : clients) {
            if (!client.self && clientId != ownClientId && updated.find(clientId) == updated.end()) {
                SPDLOG_INFO("[MMOnline] Notice: {} left", client.name);
                Notification::Emit({ .prefix = client.name, .message = "left the room", .remainingTime = 5.0f });
            }
        }
    }

    // Any client that the server no longer lists is gone. Kill its puppet
    // before the map is replaced, or the actor would stay in the scene and
    // look like a duplicate of the player after a reconnect.
    for (auto& [clientId, client] : clients) {
        if (updated.find(clientId) == updated.end()) {
            KillPuppetForClient(clientId);
            remoteNpcs.erase(clientId);
            remoteEnemies.erase(clientId);
            remoteCarried.erase(clientId);
            remoteNpcTimeMs.erase(clientId);
            remoteEnemyTimeMs.erase(clientId);
            remoteCarriedTimeMs.erase(clientId);
        }
    }

    // Mark this machine's own entry as self, even if the server flag says
    // otherwise. This keeps a local puppet of yourself from spawning.
    if (ownClientId != 0) {
        auto self = updated.find(ownClientId);
        if (self != updated.end()) {
            self->second.self = true;
        } else {
            ownClientId = 0;
        }
    }

    clients = std::move(updated);

    // Always refresh. This also brings puppets back after a reconnect, when
    // neither the scene nor the client set changes from this side.
    RefreshPuppets();
}

void MMOnline::HandlePacket_UpdateClientState(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || !payload.contains("state")) {
        return;
    }

    auto& state = payload["state"];
    MMOnlineClientState& client = clients[clientId];
    client.clientId = clientId;
    client.name = state.value("name", client.name);
    client.room = state.value("room", client.room);
    client.version = state.value("version", client.version);
    client.online = state.value("online", client.online);
    if (clientId == ownClientId && !client.online) {
        FollowAfterSilence();
    }
    client.isSaveLoaded = state.value("isSaveLoaded", false);

    s16 previousScene = client.sceneNum;
    s8 previousRoom = client.roomNum;
    u8 previousForm = client.form;
    client.sceneNum = (s16)state.value("sceneNum", -1);
    client.roomNum = (s8)state.value("roomNum", -1);
    client.entranceIndex = state.value("entranceIndex", 0);
    client.form = (u8)state.value("form", (int)PLAYER_FORM_HUMAN);
    if (!client.isSaveLoaded || previousScene != client.sceneNum || previousRoom != client.roomNum ||
        previousForm != client.form) {
        client.motion = {};
    }

    if (previousScene != client.sceneNum) {
        RefreshPuppets();
    }
}

void MMOnline::HandlePacket_PlayerUpdate(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    uint32_t targetId = payload.value("targetClientId", 0u);

    // The server routes per target. Ignore anything else.
    if (targetId != 0 && ownClientId != 0 && targetId != ownClientId) {
        return;
    }

    if (clientId == 0) {
        return;
    }

    MMOnlineClientState& client = clients[clientId];
    client.clientId = clientId;

    s16 previousScene = client.sceneNum;
    s8 previousRoom = client.roomNum;
    u8 previousForm = client.form;
    client.sceneNum = (s16)payload.value("sceneNum", client.sceneNum);
    client.roomNum = (s8)payload.value("roomNum", client.roomNum);
    client.entranceIndex = payload.value("entranceIndex", client.entranceIndex);
    client.form = (u8)payload.value("form", (int)client.form);
    client.modelGroup = (u8)payload.value("modelGroup", 0);
    client.currentMask = (u8)payload.value("mask", 0);
    client.frozenActors = (u8)payload.value("frozen", 0);
    if (const bool isPaused = payload.value("paused", false); isPaused != client.isPaused) {
        client.isPaused = isPaused;
        if (client.puppet != nullptr) {
            NameTag_SetTextColorForActor(client.puppet, NameTagColor(client));
        }
        MMO_DEBUG_LOG("[MMOnline] Client {} {} the pause menu", clientId, isPaused ? "opened" : "closed");
    }
    client.defendsRanch = payload.value("defendsRanch", false);
    client.isInCart = payload.value("inCart", false);
    CartSync::ReadPayload(payload, client);
    HideoutSync::ReadPayload(payload, client);
    RobberySync::ReadPayload(payload, client);
    SceneSync::ReadPayload(payload, client);
    client.hasBoat = payload.contains("boat") && payload["boat"].is_array() && payload["boat"].size() >= 4;
    if (client.hasBoat) {
        const auto& boat = payload["boat"];
        client.boatPos = { boat[0].get<f32>(), boat[1].get<f32>(), boat[2].get<f32>() };
        client.boatYaw = (s16)boat[3].get<int>();
        client.boatTimeMs = NowMs();
    }
    client.sword = (u8)payload.value("sword", (int)client.sword);
    client.shield = (u8)payload.value("shield", (int)client.shield);
    if (payload.contains("hook") && payload["hook"].is_array()) {
        client.hookTip = JsonToVec3f(payload["hook"], client.hookTip);
        client.hookActive = true;
    } else {
        client.hookActive = false;
    }

    if (payload.contains("pos")) {
        client.posRot.pos = JsonToVec3f(payload["pos"], client.posRot.pos);
        // Twinmold's arena has a small copy, for the Giant's Mask. Show the player
        // where they are in the arena of this machine.
        bool previousGiant = client.inGiantArena;
        client.inGiantArena = payload.value("giantArena", false) && client.sceneNum == SCENE_INISIE_BS;
        bool ownGiantArena = gPlayState != nullptr && Boss02_IsGiantSpace();
        if (client.inGiantArena && !ownGiantArena) {
            Boss02_ToNormalSpace(&client.posRot.pos);
        } else if (!client.inGiantArena && ownGiantArena && client.sceneNum == SCENE_INISIE_BS) {
            Boss02_ToGiantSpace(&client.posRot.pos);
        }
        if (previousScene != client.sceneNum || previousRoom != client.roomNum || previousForm != client.form ||
            previousGiant != client.inGiantArena) {
            client.motion = {};
        }
        client.motion.Push(client.posRot.pos, NowMs());
    }
    EnvironmentSync::ReadRide(payload, client);
    if (payload.contains("rot")) {
        client.posRot.rot = JsonToVec3s(payload["rot"], client.posRot.rot);
    }
    if (payload.contains("goneHeads") && payload["goneHeads"].is_array() && gPlayState != nullptr && IsSaveLoaded() &&
        client.sceneNum == gPlayState->sceneId && client.roomNum == (s8)gPlayState->roomCtx.curRoom.num) {
        for (const auto& entry : payload["goneHeads"]) {
            if (!entry.is_array() || entry.size() < 3 || !entry[0].is_number() || !entry[1].is_number() ||
                !entry[2].is_number()) {
                continue;
            }
            Vec3f home = JsonToVec3f(entry, Vec3f{ NAN, NAN, NAN });
            if (!std::isfinite(home.x) || !std::isfinite(home.y) || !std::isfinite(home.z)) {
                continue;
            }
            for (s16 padParams : { 0, 1 }) {
                Actor* pad = FindSyncedByHome(ACTOR_BOSS_05, padParams, home);
                if (pad == nullptr || !Boss05_HasHead(pad)) {
                    continue;
                }
                // It waits for its idle action. The list comes again with the next update.
                Boss05_RemoveHead(pad, gPlayState, BOSS05_REACTION_DETACH);
                if (!Boss05_HasHead(pad)) {
                    MMO_DEBUG_LOG("[MMOnline] Enemy part gone: client {} id {} home {:.0f} reaction {} (list)",
                                  clientId, pad->id, home.x, BOSS05_REACTION_DETACH);
                }
            }
        }
    }
    if (payload.contains("door") && payload["door"].is_array() && payload["door"].size() >= 6 &&
        std::all_of(payload["door"].begin(), payload["door"].end(), [](const auto& v) { return v.is_number(); })) {
        const auto& door = payload["door"];
        u32 serial = door[0].get<u32>();
        if (serial != client.doorSerial) {
            client.doorSerial = serial;
            if (gPlayState != nullptr && IsSaveLoaded() && client.sceneNum == gPlayState->sceneId) {
                OpenRemoteDoor(clientId, (s16)door[1].get<int>(), (s16)door[2].get<int>(), door[3].get<f32>(),
                               door[4].get<f32>(), door[5].get<int>());
            }
        }
    }
    if (payload.contains("prevTransl")) {
        client.prevTransl = JsonToVec3s(payload["prevTransl"], client.prevTransl);
    }

    if (payload.contains("pose") && payload["pose"].is_object()) {
        const auto& pose = payload["pose"];
        client.pose.flags1 = pose.value("flags1", 0u) & MMOnline::DrawStateFlags1;
        client.pose.noise = pose.value("noise", false);
        client.pose.movementFlags = pose.value("movement", 0) & (ANIM_FLAG_4 | ANIM_FLAG_1 | ANIM_FLAG_UPDATE_Y);
        client.pose.sceneLayer = pose.value("layer", -1);
        client.pose.bunnyEars = JsonToVec3s(pose.value("ears", nlohmann::json()), Vec3s{});
        float depth = pose.value("depth", -1.0f);
        client.pose.waterDepth = std::isfinite(depth) ? std::clamp(depth, -1.0f, 5000.0f) : -1.0f;
        // Several updates may arrive in one tick. Keep one of each cue until Puppet_Update.
        if (auto it = pose.find("fx");
            it != pose.end() && it->is_array() && it->size() == 6 &&
            std::all_of(it->begin(), it->end(), [](const auto& n) { return n.is_number_integer(); })) {
            auto& fx = client.pose.effects;
            const auto& row = *it;
            fx.foot |= row[0].get<int>() & 3;
            fx.dust = std::max<int>(fx.dust, std::clamp(row[1].get<int>(), 0, 2));
            fx.bubbles = std::max<int>(fx.bubbles, std::clamp(row[2].get<int>(), 0, 8));
            fx.ripple |= row[3] == 1;
            if (row[4] != 0) {
                fx.splash = std::clamp(row[4].get<int>(), -2000, 2000);
                fx.splashType = row[5] == 1;
            }
        }
        client.pose.flags3 = pose.value("flags3", 0u) & MMOnline::DrawStateFlags3;
        client.pose.trail = (u8)pose.value("trail", 0);
        client.pose.sink = pose.value("sink", 0.0f);
        client.pose.barrier = (s16)pose.value("barrier", 0);
        client.pose.rollAngle = (s16)pose.value("angle", 0);
        client.pose.spikes = (s16)pose.value("spikes", 0);
        client.pose.rollAxis = (s16)pose.value("axis", 0);
        client.pose.tilt = (s16)pose.value("tilt", 0);
        client.pose.barrierRoll = (s16)pose.value("barrierRoll", 0);
        client.pose.charge = (s16)pose.value("charge", 0);
        client.pose.anim = (u8)pose.value("anim", 0);
        client.pose.animFrame = pose.value("frame", 0.0f);
        ReadFloats(pose, "scales", client.pose.scales);
        ReadFloats(pose, "values", client.pose.values);
        client.pose.twist = (s16)pose.value("twist", 0);
        client.pose.velocityY = pose.value("velY", 0.0f);
        client.pose.headRot = JsonToVec3s(pose.value("head", nlohmann::json()), Vec3s{});
        client.pose.upperRot = JsonToVec3s(pose.value("upper", nlohmann::json()), Vec3s{});
        client.pose.heldItem = (s8)pose.value("held", 0);
        client.pose.item = (s8)pose.value("item", 0);
        client.pose.stretch = std::clamp(pose.value("stretch", 0.0f), -2.0f, 2.0f);
        client.pose.length = std::clamp(pose.value("length", 0.0f), -2.0f, 2.0f);
        client.pose.swing = (u8)pose.value("swing", 0);
        client.pose.swingAnim = (s8)pose.value("swingAnim", 0);
        client.pose.combo = (s8)pose.value("combo", 0);
        client.pose.trailDuration = (u8)pose.value("trailDuration", 0);
    }

    ReadPlayerEffects(payload, client);
    ReadBlockSnapshot(payload, clientId);
    if (payload.contains("grass") && SameRoom(payload)) {
        KeatonGrass::ReadSnapshot(payload.at("grass"), clientId);
    }
    ReadRuinSnapshot(payload, clientId == RoomAuthorityClientId());
    ReadRemotePush(payload, clientId);
    ReadCutscene(payload, client);
    ReadCutsceneExit(payload, client);
    ReadPractice(payload, clientId);
    BossSync::ReadFromPayload(payload, client);
    RemoteAudio::ReadFromPayload(payload, client);

    client.textActive = false;
    if (payload.contains("text") && payload["text"].is_object()) {
        const auto& text = payload["text"];
        if (text.value("table", 0u) == ActorSync::TableId() && text.contains("npc") && text.contains("state") &&
            ActorSync::DecodeBytes(text["state"], &client.text, sizeof(client.text))) {
            client.textNpcPos = JsonToVec3f(text["npc"], client.posRot.pos);
            client.textTimeMs = NowMs();
            client.textActive = true;
        }
    }

    if (payload.contains("joints") && payload["joints"].is_array()) {
        const auto& joints = payload["joints"];
        int count = std::min((int)joints.size() / 3, (int)PLAYER_LIMB_MAX);
        for (int i = 0; i < count; i++) {
            client.joints[i].x = (s16)joints[i * 3].get<s32>();
            client.joints[i].y = (s16)joints[i * 3 + 1].get<s32>();
            client.joints[i].z = (s16)joints[i * 3 + 2].get<s32>();
        }
    }

    if (previousScene != client.sceneNum) {
        RefreshPuppets();
    }
}

// Reads a list that EnemyToJson made.
static void ParseSyncList(const nlohmann::json& entries, bool sameTable, std::vector<MMOnlineEnemyState>& previous,
                          int64_t now, bool smooth) {
    std::vector<MMOnlineEnemyState> list;
    list.reserve(entries.size());
    for (const auto& entry : entries) {
        MMOnlineEnemyState state;
        try {
            if (EnemyFromJson(entry, sameTable, state)) {
                // Preserve every sample even when several packets arrive in one tick.
                // A spawn point stays the same when the list changes order.
                if (smooth && state.carry == MMONLINE_CARRY_NONE && !state.freezeTimer) {
                    auto found = std::find_if(previous.begin(), previous.end(), [&](const auto& old) {
                        return old.id == state.id && old.params == state.params && old.home.x == state.home.x &&
                               old.home.y == state.home.y && old.home.z == state.home.z;
                    });
                    if (found != previous.end()) {
                        state.motion = found->motion;
                    }
                    state.motion.Push(state.pos, now);
                }
                list.push_back(std::move(state));
            }
        } catch (const nlohmann::json::exception&) {
            // For example a NaN, which arrives as null. The other actors are
            // still good.
        }
    }
    previous = std::move(list);
}

void MMOnline::HandlePacket_NpcUpdate(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId || gPlayState == nullptr) {
        return;
    }

    // Drop the list when the sender is not in this scene any more.
    if (payload.value("sceneNum", -1) != (int)gPlayState->sceneId) {
        remoteNpcs.erase(clientId);
        return;
    }

    if (!payload.contains("npcs") || !payload["npcs"].is_array()) {
        return;
    }

    int64_t now = NowMs();
    remoteNpcTimeMs[clientId] = now;
    ParseSyncList(payload["npcs"], payload.value("table", 0u) == ActorSync::TableId(), remoteNpcs[clientId], now,
                  clientId == sNpcSync.lastAuthority);
}

// The lowest client id in this scene, or in this scene and room, that updates
// the actors. The lowest id wins, so all clients agree on one copy of each actor
// and do not fight over it. A client whose actors stand still is passed over,
// unless that is true for every client.
uint32_t MMOnline::LowestActiveClientId(bool sameRoom, u8 frozenMask) const {
    if (gPlayState == nullptr || ownClientId == 0) {
        // Without our own id we cannot tell if we are the authority, so never
        // follow anybody.
        return 0;
    }

    // The server must list us. When our own entry is missing, another client
    // would look like the lowest id by mistake, and we would follow positions
    // that are not ours to follow.
    if (clients.find(ownClientId) == clients.end()) {
        return 0;
    }

    // The map is sorted by id, so the first match is the lowest. Our own entry
    // is judged by the local game state, not by the state the server remembers
    // for us, because that copy can be old.
    uint32_t lowest = 0;
    for (const auto& [clientId, client] : clients) {
        bool usable;
        u8 frozen;
        if (clientId == ownClientId) {
            usable = IsSaveLoaded();
            frozen = sOwnFrozenActors;
        } else {
            usable = client.online && client.isSaveLoaded && client.sceneNum == gPlayState->sceneId &&
                     (!sameRoom || client.roomNum == gPlayState->roomCtx.curRoom.num);
            frozen = client.frozenActors;
        }

        if (!usable) {
            continue;
        }
        if (!(frozen & frozenMask)) {
            return clientId;
        }
        if (lowest == 0) {
            lowest = clientId;
        }
    }

    return lowest;
}

// The client that drives the NPCs of this scene.
uint32_t MMOnline::AuthorityClientId() const {
    return LowestActiveClientId(false, MMONLINE_FROZEN_NPCS);
}

// The room master for the enemies: it runs the enemy AI, sends their state,
// spawns and deaths. All other clients in the room only show what it sends.
uint32_t MMOnline::RoomAuthorityClientId() const {
    return LowestActiveClientId(true, MMONLINE_FROZEN_ENEMIES);
}

uint32_t MMOnline::LeaderClientId() const {
    uint32_t leader = SceneSync::LeaderId();
    return leader != 0 ? leader : RoomAuthorityClientId();
}

uint8_t MMOnline::NameTagIcons(uint32_t clientId) const {
    return (clientId == LeaderClientId() ? NAME_TAG_ICON_CROWN : 0) |
           (roomAdmins.contains(clientId) ? NAME_TAG_ICON_STAR : 0);
}

static void ForgetGuests();

void MMOnline::FollowAfterSilence() {
    // The server waits 500 ms before the others send their state to this client again.
    constexpr int64_t FOLLOW_MS = 2000;
    int64_t until = NowMs() + FOLLOW_MS;
    for (int64_t& frozenUntil : sFrozenUntilMs) {
        frozenUntil = std::max(frozenUntil, until);
    }
    // At once: the packets that wait to be handled come from the client that took over.
    sOwnFrozenActors |= MMONLINE_FROZEN_ENEMIES | MMONLINE_FROZEN_NPCS;
    MMO_DEBUG_LOG("[MMOnline] This client was silent, it follows the others first");
}

void MMOnline::UpdateActorAuthority() {
    // The same conditions that stop Actor_UpdateAll, and the player states that
    // freeze each category there (sCategoryFreezeMasks).
    constexpr u32 NPC_FREEZE = PLAYER_STATE1_2 | PLAYER_STATE1_DEAD | PLAYER_STATE1_200;
    constexpr u32 ENEMY_FREEZE = NPC_FREEZE | PLAYER_STATE1_TALKING | PLAYER_STATE1_10000000 | PLAYER_STATE1_20000000;
    // After a pause this machine follows for a little longer. Its actors are
    // then up to date before it runs them again.
    constexpr int64_t TAKE_BACK_MS = 400;

    u8 frozen = 0;
    if (IsSaveLoaded()) {
        u32 playerState = GET_PLAYER(gPlayState)->stateFlags1;
        bool all = MMOnline_IsWorldStopped(gPlayState) || gPlayState->csCtx.state != CS_STATE_IDLE ||
                   gPlayState->haltAllActors || gPlayState->soaringCsOrSoTCsPlaying;
        if (all || (playerState & ENEMY_FREEZE)) {
            frozen |= MMONLINE_FROZEN_ENEMIES;
        }
        if (all || (playerState & NPC_FREEZE)) {
            frozen |= MMONLINE_FROZEN_NPCS;
        }
        // Without the aliens this player cannot count the kills or tell how the defense ends.
        if (EnvironmentSync::FollowsInvasion()) {
            frozen |= MMONLINE_FROZEN_ENEMIES;
        }
    }

    int64_t now = NowMs();

    // Somebody who just came in has the enemies of the scene load. It follows the
    // others first, or a fight that already runs would start again.
    constexpr int64_t ARRIVED_MS = 1500;
    static u32 sLastFrame = 0;
    static s16 sLastScene = -1;
    static s8 sLastRoom = -1;
    if (IsSaveLoaded()) {
        s8 room = gPlayState->roomCtx.curRoom.num;
        if (gPlayState->state.frames < sLastFrame || gPlayState->sceneId != sLastScene || room != sLastRoom) {
            sFrozenUntilMs[0] = std::max(sFrozenUntilMs[0], now + ARRIVED_MS);
        }
        if (gPlayState->state.frames < sLastFrame || gPlayState->sceneId != sLastScene) {
            // From before this scene loaded: the characters can be gone by now.
            remoteNpcs.clear();
            sWaitsForOthersMs.clear();
            ForgetGuests();
            // The same for the NPCs. Else somebody with a lower id takes them over in the first
            // frame, and what they do for the others starts again.
            sFrozenUntilMs[1] = std::max(sFrozenUntilMs[1], now + ARRIVED_MS);
        }
        sLastFrame = gPlayState->state.frames;
        sLastScene = gPlayState->sceneId;
        sLastRoom = room;
    }

    // A character waits to hear from the others, so one of them has to run the NPCs and send them.
    std::erase_if(sWaitsForOthersMs, [now](const auto& entry) { return now - entry.second > 2 * WAIT_FROZEN_MS; });
    if (!sWaitsForOthersMs.empty()) {
        frozen |= MMONLINE_FROZEN_NPCS;
    }

    sOwnFrozenActors = 0;
    for (u8 bit : { MMONLINE_FROZEN_ENEMIES, MMONLINE_FROZEN_NPCS }) {
        int64_t& until = sFrozenUntilMs[bit == MMONLINE_FROZEN_NPCS];
        if (frozen & bit) {
            until = now + TAKE_BACK_MS;
        }
        if (now < until) {
            sOwnFrozenActors |= bit;
        }
    }
    if (!sWaitsForOthersMs.empty()) {
        sOwnFrozenActors |= MMONLINE_WAITS_FOR_OTHERS;
    }

    // A list that the new authority sent before its own pause is old. Applying
    // it would move the actors back.
    constexpr int64_t FRESH_MS = 200;
    uint32_t npcAuthority = AuthorityClientId();
    if (npcAuthority != sNpcSync.lastAuthority) {
        sNpcSync.lastAuthority = npcAuthority;
        MMO_DEBUG_LOG("[MMOnline] NPC authority is client {}", npcAuthority);
        auto stamp = remoteNpcTimeMs.find(npcAuthority);
        if (stamp != remoteNpcTimeMs.end() && (now - stamp->second) > FRESH_MS) {
            remoteNpcs.erase(npcAuthority);
        }
    }

    uint32_t master = RoomAuthorityClientId();
    if (master != sEnemySync.lastMaster) {
        sEnemySync.lastMaster = master;
        MMO_DEBUG_LOG("[MMOnline] Enemy master is client {}", master);
        auto stamp = remoteEnemyTimeMs.find(master);
        if (stamp != remoteEnemyTimeMs.end() && (now - stamp->second) > FRESH_MS) {
            remoteEnemies.erase(master);
        }
        if (master == ownClientId) {
            // These belong to a follower. Left over, they would report old
            // damage as a new hit the next time this machine follows.
            sEnemySyncedHealth.clear();
            sLocalHitUntilMs.clear();
            sLocalKills.clear();
        }
    }
}

// True when this client controls the actor, so it must not follow the packet. A
// player who holds the actor or talks to it keeps it. A player who only let go of
// it or stands next to it gives way to one who holds it.
static bool YieldsToOwnPlayer(Actor* actor, const MMOnlineEnemyState& state) {
    if (RobberySync::RunsHere(actor) || SceneSync::RunsHere(actor)) {
        return true;
    }
    if ((actor->id == ACTOR_EN_MA4 && Cutscene_GetSceneLayer(gPlayState) != 0) ||
        (actor->category == ACTORCAT_NPC && (actor->flags & ACTOR_FLAG_TALK_OFFER_AUTO_ACCEPTED)))
        return true;
    if (state.carry == MMONLINE_CARRY_HELD && actor->category == ACTORCAT_NPC) {
        sHeldByOthersMs[actor] = NowMs();
    }
    if (IsHeldByLocalPlayer(actor) || IsBusyWithLocalPlayer(actor) || HoldsLocalPlayer(actor) ||
        RunsForLocalScene(actor)) {
        return true;
    }
    if (sOwnCarried.find(actor) == sOwnCarried.end()) {
        return false;
    }
    if (!IsHeldCarry(state.carry)) {
        return true;
    }
    sOwnCarried.erase(actor);
    return false;
}

// MARK: - Characters that leave once they were seen

// The lady of the Bomb Shop, Sakon and Kotake set an event flag when they start. Each of them
// that loads after that goes away at once, also for a player who comes in while the scene
// still runs for another one.
static bool LeavesOnceSeen(s16 id) {
    return id == ACTOR_EN_BABA || id == ACTOR_EN_SUTTARI || id == ACTOR_EN_TRT2;
}

// What it does for another player in this scene, or nullptr.
static MMOnlineEnemyState* FindActiveForOthers(Actor* actor) {
    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected || gPlayState == nullptr) {
        return nullptr;
    }
    for (auto& [clientId, list] : online->remoteNpcs) {
        auto client = online->clients.find(clientId);
        if (clientId == online->ownClientId || client == online->clients.end() || !client->second.online ||
            client->second.sceneNum != gPlayState->sceneId) {
            continue;
        }
        for (MMOnlineEnemyState& state : list) {
            // Without a skeleton it has not started there either, and may leave.
            if (state.id == actor->id && !state.skeletons.empty() &&
                FindByHome(state.id, state.params, state.home, ACTORCAT_NPC, SAME_HOME_DIST) == actor) {
                return &state;
            }
        }
    }
    return nullptr;
}

extern "C" s32 MMOnline_IsActiveForOthers(Actor* actor) {
    return FindActiveForOthers(actor) != nullptr;
}

// It decides in its first update whether it stays. For somebody who just came in, that can be
// before the first list of the others is here, so it waits a moment for it.
static bool WaitsForOthers(Actor* actor) {
    if (!LeavesOnceSeen(actor->id)) {
        return false;
    }
    if (actor->init == nullptr && !ActorSync::HasSkeleton(actor) && !MMOnline_IsActiveForOthers(actor)) {
        // The others send nothing while they watch a scene, for example the one of this character.
        bool isAnybodyHere = false;
        bool canAnybodySend = false;
        for (const auto& [clientId, client] : MMOnline::Instance->clients) {
            // Not for somebody who waits too, or all who come in together would wait for each other.
            if (clientId != MMOnline::Instance->ownClientId && client.online && client.isSaveLoaded &&
                client.sceneNum == gPlayState->sceneId && !(client.frozenActors & MMONLINE_WAITS_FOR_OTHERS)) {
                isAnybodyHere = true;
                canAnybodySend = canAnybodySend || !(client.frozenActors & MMONLINE_FROZEN_NPCS);
            }
        }
        if (isAnybodyHere) {
            int64_t since = sWaitsForOthersMs.try_emplace(actor, NowMs()).first->second;
            if (NowMs() - since < (canAnybodySend ? WAIT_MS : WAIT_FROZEN_MS)) {
                return true;
            }
        }
    }
    sWaitsForOthersMs.erase(actor);
    return false;
}

void MMOnline::ApplyRemoteNpcs() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    // The authority can have a higher id than this client while this client is
    // paused.
    uint32_t authority = AuthorityClientId();
    if (authority == 0 || ownClientId == 0 || authority == ownClientId) {
        return;
    }

    auto list = remoteNpcs.find(authority);
    if (list == remoteNpcs.end()) {
        return;
    }

    auto stamp = remoteNpcTimeMs.find(authority);
    if (stamp == remoteNpcTimeMs.end() || (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS) {
        return;
    }

    // Do not move NPCs while a cutscene plays.
    if (gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    // Safety limits. Bad or old data must not throw an NPC across the map.
    constexpr f32 MAX_SYNC_DIST = 3000.0f; // skip targets further away than this
    constexpr f32 MAX_COORD = 20000.0f;    // anything bigger is junk

    // Counters for the one debug log line of this second.
    uint32_t matched = 0;
    uint32_t moved = 0;
    uint32_t skippedFar = 0;
    uint32_t skippedHome = 0;
    Actor* sample = nullptr;
    f32 targetX = 0;

    std::set<Actor*> taken;
    for (MMOnlineEnemyState& npc : list->second) {
        // The comparison is false for NaN, so it rejects that too.
        if (!(fabsf(npc.pos.x) <= MAX_COORD && fabsf(npc.pos.y) <= MAX_COORD && fabsf(npc.pos.z) <= MAX_COORD)) {
            continue;
        }

        // Pick the actor by its spawn point, like an enemy. Its position is not
        // a name: two NPCs can pass each other.
        Actor* best = FindByHome(npc.id, npc.params, npc.home, ACTORCAT_NPC, SAME_HOME_DIST);
        if (best == nullptr || CartSync::Owns(best) || !taken.insert(best).second) {
            skippedHome++;
            continue;
        }

        matched++;

        // A target further than the limit is treated as bad data, not as a
        // move. This also keeps a wrong actor match from a teleport.
        f32 distSq = DistSqXZ(best->world.pos, npc.pos) + SQ(best->world.pos.y - npc.pos.y);
        if (distSq > (MAX_SYNC_DIST * MAX_SYNC_DIST)) {
            skippedFar++;
            continue;
        }

        if (EnvironmentSync::GuardLocked(best)) {
            npc.motion = {};
            continue;
        }

        // A guard of the room master that deals with its player is only drawn. An
        // idle one is followed, unless the one here deals with this player.
        if (IsGuard(best) && (npc.carry == MMONLINE_CARRY_HELD || GuardBusyWithLocal(best))) {
            if (npc.carry == MMONLINE_CARRY_HELD) {
                KeepGuardLook(best, npc, authority);
            }
            continue;
        }

        if (!sample) {
            sample = best;
            targetX = npc.pos.x;
        }
        if (YieldsToOwnPlayer(best, npc)) {
            continue;
        }

        if (distSq > 0.0f) {
            moved++;
        }

        if (sUpdatedActors.find(best) == sUpdatedActors.end()) {
            ApplyNpcState(best, npc, best->world.pos);
        }
        FollowedEnemy followed;
        followed.id = best->id;
        followed.state = npc;
        sFollowedNpcs[best] = followed;
        npc.fresh = false;
    }

    int64_t nowMs = NowMs();
    if ((nowMs - sNpcSync.lastLogMs) < 1000 || matched == 0) {
        return;
    }

    sNpcSync.lastLogMs = nowMs;

    MMO_DEBUG_LOG("[MMOnline] NPC poses {}/{} ai {}/{}", sNpcPoseMatched, sNpcPoseChecked, sNpcStateApplied,
                  sNpcStateReceived);
    sNpcPoseMatched = sNpcPoseChecked = sNpcStateApplied = sNpcStateReceived = 0;
    MMO_DEBUG_LOG(
        "[MMOnline] NPC sync: client {} matched {} moved {} skippedFar {} skippedHome {} clock 0x{:04X} day {}"
        " first id {} x {:.0f} target {:.0f}",
        authority, matched, moved, skippedFar, skippedHome, gSaveContext.save.time, (int)gSaveContext.save.day,
        sample ? sample->id : -1, sample ? sample->world.pos.x : 0.0f, targetX);
}

static void ReadArrivals(const nlohmann::json& payload, uint32_t clientId, bool here) {
    if (!here || !payload.contains("arrivals") || !payload["arrivals"].is_array()) {
        sRemoteArrivals.erase(clientId);
        return;
    }
    bool sameTable = payload.value("table", 0u) == ActorSync::TableId();
    int64_t now = NowMs();
    RemoteArrivals arrivals;
    arrivals.roomNum = (s8)payload.value("roomNum", -1);
    arrivals.entrance = payload.value("entrance", 0);
    std::vector<RemoteArrival>& previous = sRemoteArrivals[clientId].list;
    for (const auto& entry : payload["arrivals"]) {
        RemoteArrival arrival;
        try {
            if (!entry.is_array() || entry.size() < 3 || !EnemyFromJson(entry[0], sameTable, arrival.state)) {
                continue;
            }
            arrival.isVisible = entry[1].get<bool>();
            arrival.look = entry[2].get<std::string>();
        } catch (const nlohmann::json::exception&) { continue; }
        for (RemoteArrival& old : previous) {
            if (old.state.id == arrival.state.id && old.state.params == arrival.state.params &&
                DistSqXZ(old.state.home, arrival.state.home) < 1.0f) {
                arrival.state.motion = old.state.motion;
                break;
            }
        }
        arrival.state.motion.Push(arrival.state.pos, now);
        arrivals.list.push_back(std::move(arrival));
    }
    sRemoteArrivals[clientId] = std::move(arrivals);
}

// MARK: - Guests

extern "C" s32 MMOnline_IsGuestStarting(void) {
    return sHasGuestEntrance;
}

// When the flag of Pamela waits for the others, or 0.
static int64_t sPamelaLoadedMs = 0;

extern "C" s32 MMOnline_LeavesPamelaFlag(void) {
    MMOnline* online = MMOnline::Instance;
    if (online == nullptr || !online->isConnected || gPlayState == nullptr) {
        return false;
    }
    for (const auto& [clientId, client] : online->clients) {
        if (clientId != online->ownClientId && client.online && client.isSaveLoaded &&
            client.sceneNum == gPlayState->sceneId) {
            sPamelaLoadedMs = NowMs();
            return true;
        }
    }
    return false;
}

// Nobody else has her after all, so she is inside.
static void CheckPamelaFlag() {
    constexpr int64_t CHECK_MS = 2500;
    if (sPamelaLoadedMs == 0 || NowMs() - sPamelaLoadedMs < CHECK_MS) {
        return;
    }
    sPamelaLoadedMs = 0;
    if (gPlayState->sceneId != SCENE_IKANA) {
        return;
    }
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->id == ACTOR_EN_PAMERA && MMOnline_IsActiveForOthers(actor)) {
            return;
        }
    }
    for (const auto& [clientId, arrivals] : sRemoteArrivals) {
        for (const RemoteArrival& arrival : arrivals.list) {
            if (arrival.state.id == ACTOR_EN_PAMERA) {
                return;
            }
        }
    }
    CLEAR_WEEKEVENTREG(WEEKEVENTREG_59_01);
}

static bool IsInScene(const Actor* wanted, s16 id) {
    // Every list: Romani changes hers while she starts.
    for (const ActorListEntry& list : gPlayState->actorCtx.actorLists) {
        for (Actor* actor = list.first; actor != nullptr; actor = actor->next) {
            if (actor == wanted) {
                return actor->id == id && actor->update != nullptr;
            }
        }
    }
    return false;
}

// The own one, not a guest.
static Actor* FindOwnArrival(const MMOnlineEnemyState& state) {
    for (u8 category : ARRIVAL_CATEGORIES) {
        Actor* actor = FindByHome(state.id, state.params, state.home, category, SAME_HOME_DIST);
        if (actor != nullptr) {
            return actor;
        }
    }
    return nullptr;
}

// Koume flew away in the game of the player who saved her. She only stops being drawn
// there, so the one here would hang in the air and still offer to talk.
static void HideSavedKoume(Actor* actor) {
    if (actor == nullptr || actor->draw == nullptr || actor->init != nullptr || IsBusyWithLocalPlayer(actor)) {
        return;
    }
    actor->draw = nullptr;
    actor->flags &= ~ACTOR_FLAG_ATTENTION_ENABLED;
    ((EnTru*)actor)->unk_34E = 0;
}

// The brothers of the race and the ones that wait at the rapids are different actors.
static bool IsYoungerBeaver(int type) {
    return type == 1 || type == 3 || type == 5 || type == 6;
}

// While a brother swims with another player he does not also stand here.
struct HiddenBeaver {
    ActorFunc draw = nullptr;
    u32 flags = 0;
};
static std::map<Actor*, HiddenBeaver> sHiddenBeavers;
// The one here that only shows because he talks to another player.
static Actor* sShownBomber = nullptr;

static Actor* FindOwnBeaver(int guestType) {
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->update != nullptr && actor->id == ACTOR_EN_AZ && sGuests.count(actor) == 0 &&
            IsYoungerBeaver(BEAVER_GET_PARAM_F00(actor)) == IsYoungerBeaver(guestType)) {
            return actor;
        }
    }
    return nullptr;
}

static void UpdateHiddenBeavers() {
    std::set<Actor*> hidden;
    for (const auto& [guest, info] : sGuests) {
        if (info.id == ACTOR_EN_AZ && info.started) {
            Actor* own = FindOwnBeaver(BEAVER_GET_PARAM_F00(guest));
            if (own != nullptr && !IsBusyWithLocalPlayer(own)) {
                hidden.insert(own);
            }
        }
    }
    for (auto it = sHiddenBeavers.begin(); it != sHiddenBeavers.end();) {
        if (hidden.count(it->first) != 0) {
            ++it;
            continue;
        }
        if (IsInScene(it->first, ACTOR_EN_AZ)) {
            it->first->draw = it->second.draw;
            it->first->flags = it->second.flags;
        }
        it = sHiddenBeavers.erase(it);
    }
    for (Actor* actor : hidden) {
        if (sHiddenBeavers.count(actor) == 0) {
            sHiddenBeavers[actor] = HiddenBeaver{ actor->draw, actor->flags };
        }
        actor->draw = nullptr;
        actor->flags &= ~(ACTOR_FLAG_ATTENTION_ENABLED | ACTOR_FLAG_TALK_OFFER_AUTO_ACCEPTED);
    }
}

static void KillGuest(Actor* actor) {
    MMO_DEBUG_LOG("[MMOnline] Guest: id {} leaves", actor->id);
    sApplyingRemoteDeath = true;
    Actor_Kill(actor);
    sApplyingRemoteDeath = false;
}

static void ForgetGuests() {
    EndGuestEntrance();
    sGuests.clear();
    sRemoteArrivals.clear();
    sHiddenBeavers.clear();
    sShownBomber = nullptr;
    sArrivalTalks.clear();
}

void MMOnline::RemoveGuests() {
    EndGuestEntrance();
    if (gPlayState != nullptr) {
        for (const auto& [actor, guest] : sGuests) {
            if (IsInScene(actor, guest.id)) {
                KillGuest(actor);
            }
        }
        sGuests.clear();
        UpdateHiddenBeavers();
    }
    ForgetGuests();
}

static void SpawnGuest(uint32_t clientId, const RemoteArrivals& arrivals, const RemoteArrival& arrival) {
    // One that went away here, or could not start, is not tried again at once.
    constexpr int64_t RETRY_MS = 3000;
    static std::map<std::pair<s16, s16>, int64_t> sTriedMs;
    const MMOnlineEnemyState& state = arrival.state;
    int64_t now = NowMs();
    int64_t& tried = sTriedMs[{ state.id, state.params }];
    // The Gorons of the race share their params, and all of them come at once.
    if (state.id != ACTOR_EN_GO && state.id != ACTOR_EN_RG && tried != 0 && now - tried < RETRY_MS) {
        return;
    }
    tried = now;
    if (state.id == ACTOR_EN_TRU && CHECK_WEEKEVENTREG(WEEKEVENTREG_SAVED_KOUME)) {
        return; // she is about to fly away
    }

    BeginGuestEntrance(arrivals.entrance);
    Actor* actor =
        Actor_Spawn(&gPlayState->actorCtx, gPlayState, state.id, state.home.x, state.home.y, state.home.z,
                    state.shapeRotX, state.shapeRotY, state.shapeRotZ, state.params);
    EndGuestEntrance();
    if (actor == nullptr || actor->update == nullptr) {
        MMO_DEBUG_LOG("[MMOnline] Guest: id {} of client {} did not start", state.id, clientId);
        return;
    }
    actor->home.pos = state.home;
    sEnemyHome[actor] = EnemyHome{ actor->id, actor->params, state.home };
    MMO_DEBUG_LOG("[MMOnline] Guest: id {} params 0x{:04X} of client {} comes", state.id, (u16)state.params, clientId);

    if (StaysWithEverybody(state.id)) {
        // From here it is an NPC like the others.
        MMOnlineEnemyState first = state;
        first.fresh = true;
        ApplyNpcState(actor, first, first.pos);
        return;
    }
    Guest guest;
    guest.id = state.id;
    guest.clientId = clientId;
    guest.entrance = arrivals.entrance;
    guest.state = state;
    guest.started = ActorSync::HasSkeleton(actor);
    actor->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
    sGuests[actor] = guest;
}

// Shows it as it is in the game of the player it belongs to. Its own update does not run.
static void ApplyGuest(Actor* actor, Guest& guest, RemoteArrival& arrival) {
    MMOnlineEnemyState& state = arrival.state;
    if (state.fresh) {
        ActorFunc draw = actor->draw;
        bool behavior = ActorSync::ApplyBehavior(actor, state.behavior, state.skeletons);
        ActorSync::ApplySkeletons(actor, state.skeletons, behavior);
        actor->scale = state.scale;
        actor->shape.shadowScale = state.shadowScale;
        actor->shape.shadowAlpha = state.shadowAlpha;
        actor->shape.yOffset = state.shapeYOffset;
        if (actor->draw == nullptr) {
            actor->draw = draw;
        }
        if (!arrival.isVisible) {
            actor->draw = nullptr;
        } else if (actor->draw == nullptr && actor->id == ACTOR_EN_BOM_BOWL_MAN) {
            actor->draw = EnBomBowlMan_Draw;
        }
        if (actor->id == ACTOR_EN_PO_COMPOSER) {
            Color_RGBA8 colors[2];
            if (ActorSync::DecodeBytes(arrival.look, colors, sizeof(colors))) {
                EnPoComposer* sharp = (EnPoComposer*)actor;
                sharp->mainAlpha = colors[0];
                sharp->lightColor = colors[1];
            }
        }
        state.fresh = false;
    }
    MoveActorToward(actor, actor->world.pos, state);
    actor->world.rot = { state.worldRotX, state.worldRotY, state.worldRotZ };
    actor->shape.rot = { state.shapeRotX, state.shapeRotY, state.shapeRotZ };
    // The talk is the other player's.
    actor->flags &= ~(ACTOR_FLAG_ATTENTION_ENABLED | ACTOR_FLAG_TALK_OFFER_AUTO_ACCEPTED | ACTOR_FLAG_TALK);
}

void MMOnline::UpdateGuests() {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || ownClientId == 0) {
        return;
    }
    UpdateArrivalTalks();
    CheckPamelaFlag();

    for (auto it = sRemoteArrivals.begin(); it != sRemoteArrivals.end();) {
        auto client = clients.find(it->first);
        bool here = client != clients.end() && client->second.online && client->second.isSaveLoaded &&
                    client->second.sceneNum == gPlayState->sceneId;
        it = here ? std::next(it) : sRemoteArrivals.erase(it);
    }

    // A new actor in the middle of a cutscene can break the scene change.
    bool canSpawn = gPlayState->csCtx.state == CS_STATE_IDLE && gPlayState->numSetupActors <= 0 &&
                    gPlayState->transitionTrigger == TRANS_TRIGGER_OFF;
    std::set<Actor*> seen;
    Actor* shownBomber = nullptr;
    for (auto& [clientId, arrivals] : sRemoteArrivals) {
        for (RemoteArrival& arrival : arrivals.list) {
            const MMOnlineEnemyState& state = arrival.state;
            // The leader of the Bombers is invisible until a player comes near him.
            if (state.id == ACTOR_EN_BOM_BOWL_MAN && arrival.isVisible) {
                Actor* own = FindOwnArrival(state);
                shownBomber = own != nullptr && !IsBusyWithLocalPlayer(own) ? own : shownBomber;
            }
            if (state.id == ACTOR_EN_TRU && !arrival.isVisible) {
                HideSavedKoume(FindOwnArrival(state));
            }
            constexpr f32 MAX_COORD = 20000.0f;
            if (!(fabsf(state.pos.x) <= MAX_COORD && fabsf(state.pos.y) <= MAX_COORD &&
                  fabsf(state.pos.z) <= MAX_COORD) ||
                FindOwnArrival(state) != nullptr) {
                continue;
            }
            auto guest = std::find_if(sGuests.begin(), sGuests.end(), [&](const auto& entry) {
                return entry.second.id == state.id && entry.second.state.params == state.params &&
                       DistSqXZ(entry.second.state.home, state.home) < 1.0f;
            });
            if (guest != sGuests.end()) {
                if (seen.insert(guest->first).second && IsInScene(guest->first, guest->second.id) &&
                    guest->second.started) {
                    ApplyGuest(guest->first, guest->second, arrival);
                }
                continue;
            }
            if (!canSpawn || arrivals.roomNum != (s8)gPlayState->roomCtx.curRoom.num) {
                continue;
            }
            Actor sent{};
            sent.id = state.id;
            sent.params = state.params;
            if (!IsArrival(&sent)) {
                continue;
            }
            if (state.id == ACTOR_EN_AZ) {
                // Not while this player races or talks with him.
                Actor* own = FindOwnBeaver(BEAVER_GET_PARAM_F00(&sent));
                if (own != nullptr && (IsArrival(own) || IsBusyWithLocalPlayer(own))) {
                    continue;
                }
            }
            SpawnGuest(clientId, arrivals, arrival);
        }
    }

    if (sShownBomber != nullptr && sShownBomber != shownBomber &&
        IsInScene(sShownBomber, ACTOR_EN_BOM_BOWL_MAN) && !IsBusyWithLocalPlayer(sShownBomber)) {
        sShownBomber->draw = nullptr;
        sShownBomber = nullptr;
    }
    if (shownBomber != nullptr && shownBomber->draw == nullptr) {
        shownBomber->draw = EnBomBowlMan_Draw;
        sShownBomber = shownBomber;
    }

    for (auto it = sGuests.begin(); it != sGuests.end();) {
        auto& [actor, guest] = *it;
        if (!IsInScene(actor, guest.id)) {
            it = sGuests.erase(it);
            continue;
        }
        // The one that was made in this pass is not in the set yet.
        bool isWanted = seen.count(actor) != 0 || !guest.started;
        if (!isWanted) {
            auto arrivals = sRemoteArrivals.find(guest.clientId);
            isWanted = arrivals != sRemoteArrivals.end() &&
                       std::any_of(arrivals->second.list.begin(), arrivals->second.list.end(),
                                   [&](const RemoteArrival& arrival) {
                                       return arrival.state.id == guest.id &&
                                              arrival.state.params == guest.state.params &&
                                              DistSqXZ(arrival.state.home, guest.state.home) < 1.0f;
                                   });
        }
        if (!isWanted || FindOwnArrival(guest.state) != nullptr) {
            KillGuest(actor);
            it = sGuests.erase(it);
            continue;
        }
        ++it;
    }
    UpdateHiddenBeavers();
}

void MMOnline::HandlePacket_EnemyUpdate(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId || gPlayState == nullptr) {
        return;
    }

    // Only the room master sends enemy state. Every other client may send the
    // actors that its player carries.
    bool carried = payload.value("carried", false);
    uint32_t master = RoomAuthorityClientId();
    if (!carried && (master == 0 || master == ownClientId || clientId != master)) {
        return;
    }

    std::map<uint32_t, std::vector<MMOnlineEnemyState>>& lists = carried ? remoteCarried : remoteEnemies;

    // Drop the list when the sender is not in this room any more. The saved
    // home positions are pruned against the local actors every frame, so they
    // need no reset here.
    // A carried actor can be in another room of the scene.
    bool here = carried ? payload.value("sceneNum", -1) == (int)gPlayState->sceneId : SameRoom(payload);
    if (carried) {
        ReadArrivals(payload, clientId, here);
    }
    if (!here) {
        lists.erase(clientId);
        return;
    }

    if (!payload.contains("enemies") || !payload["enemies"].is_array()) {
        return;
    }

    int64_t now = NowMs();
    (carried ? remoteCarriedTimeMs : remoteEnemyTimeMs)[clientId] = now;
    ParseSyncList(payload["enemies"], payload.value("table", 0u) == ActorSync::TableId(), lists[clientId], now,
                  !carried && clientId == sEnemySync.lastMaster);
    if (!carried) {
        if (payload.contains("environment")) {
            EnvironmentSync::ReadSnapshot(payload.at("environment"), clientId);
        }
        BossSync::ReadEffects(payload);
    }
}

// Lifts or throws the copy of a prop that another player carries. Returns true
// while the copy has to follow the packets.
static bool ApplyRemoteProp(Actor* actor, MMOnlineEnemyState& state, uint32_t clientId) {
    auto prop = sRemoteProps.find(actor);

    if (state.carry == MMONLINE_CARRY_HELD) {
        if (prop == sRemoteProps.end() || !prop->second.held) {
            if (actor->parent != nullptr) {
                return false;
            }
            MMO_DEBUG_LOG("[MMOnline] Prop lifted: id {} home ({:.0f},{:.0f})", actor->id, state.home.x, state.home.z);
            prop = sRemoteProps.try_emplace(actor).first;
            prop->second.id = actor->id;
            prop->second.clientId = clientId;
            prop->second.held = true;
            actor->parent = &sRemoteHands;
        }
        prop->second.seen = true;
        return true;
    }

    if (prop != sRemoteProps.end() && prop->second.held) {
        MMO_DEBUG_LOG("[MMOnline] Prop thrown: id {} at ({:.0f},{:.0f},{:.0f}) speed {:.1f}", actor->id, state.pos.x,
                      state.pos.y, state.pos.z, state.speed);
        // From here the copy flies and breaks by itself.
        ApplyEnemyState(actor, state, state.pos);
        ReleaseRemoteProp(actor, prop->second);
    }
    // A cucco walks on after the throw, so it keeps following.
    return actor->id == ACTOR_EN_NIW;
}

// The actors that another client controls. This runs on every client, also on the
// authority.
void MMOnline::ApplyRemoteCarried() {
    if (gPlayState == nullptr || !IsSaveLoaded() || gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    // The copies of a swarm that the other machine does not send any more.
    const int64_t passMs = NowMs();
    for (auto it = sSwarmCopies.begin(); it != sSwarmCopies.end();) {
        if (passMs - it->second.ms > SWARM_COPY_MS) {
            Actor_Kill(it->first);
            it = sSwarmCopies.erase(it);
        } else {
            ++it;
        }
    }

    for (auto it = sRemoteProps.begin(); it != sRemoteProps.end();) {
        auto home = sEnemyHome.find(it->first);
        if (home == sEnemyHome.end() || home->second.id != it->second.id) {
            it = sRemoteProps.erase(it);
            continue;
        }
        it->second.seen = false;
        ++it;
    }

    constexpr f32 MAX_COORD = 20000.0f;
    for (auto& [clientId, list] : remoteCarried) {
        auto stamp = remoteCarriedTimeMs.find(clientId);
        if (stamp == remoteCarriedTimeMs.end() || (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS) {
            continue;
        }

        for (MMOnlineEnemyState& state : list) {
            // The comparison is false for NaN, so it rejects that too.
            if (!(fabsf(state.pos.x) <= MAX_COORD && fabsf(state.pos.y) <= MAX_COORD &&
                  fabsf(state.pos.z) <= MAX_COORD)) {
                continue;
            }

            if (state.id == ACTOR_EN_ATTACK_NIW) {
                ApplySwarmCopy(clientId, state);
                continue;
            }
            Actor* actor = FindSyncedByHome(state.id, state.params, state.home);
            if (actor != nullptr && IsBlock(actor)) {
                // Two players at one block: the one who pushes here keeps it.
                if (sOwnCarried.count(actor) == 0) {
                    ApplyBlockState(actor, state);
                    sFollowedBlocksMs[actor] = NowMs();
                }
                continue;
            }
            if (actor != nullptr && IsGuard(actor)) {
                if (IsHeldCarry(state.carry)) {
                    KeepGuardLook(actor, state, clientId);
                }
                continue;
            }
            if (actor != nullptr && IsTalkingGibdo(actor)) {
                if (!FollowsGibdo(actor, state, clientId)) {
                    continue;
                }
                sGibdoFollowedMs[actor] = NowMs();
                if (state.hasHealth) {
                    actor->colChkInfo.health = state.health;
                }
            }
            if (actor == nullptr || CartSync::Owns(actor) || YieldsToOwnPlayer(actor, state)) {
                continue;
            }

            if (IsCarryProp(actor) && !ApplyRemoteProp(actor, state, clientId)) {
                continue;
            }

            bool isNpc = actor->category == ACTORCAT_NPC;
            if (sUpdatedActors.find(actor) == sUpdatedActors.end()) {
                if (isNpc) {
                    ApplyNpcState(actor, state, actor->world.pos);
                } else {
                    ApplyEnemyState(actor, state, actor->world.pos);
                }
            }
            FollowedEnemy followed;
            followed.id = actor->id;
            followed.state = state;
            followed.carried = true;
            (isNpc ? sFollowedNpcs : sFollowedEnemies)[actor] = followed;
            state.fresh = false;
        }
    }

    // A bird that is not in the list of its owner any more is gone there.
    for (auto it = sSwarmCopies.begin(); it != sSwarmCopies.end();) {
        auto stamp = remoteCarriedTimeMs.find(it->second.clientId);
        bool fresh = stamp != remoteCarriedTimeMs.end() && passMs - stamp->second <= NPC_DATA_MAX_AGE_MS;
        if (fresh && it->second.ms < passMs) {
            Actor_Kill(it->first);
            it = sSwarmCopies.erase(it);
        } else {
            ++it;
        }
    }

    // The blocks that the room master has moved, for a player who came later or
    // whose blocks are back at the start. A block that moves here is left alone.
    uint32_t authority = RoomAuthorityClientId();
    auto snapshot = sBlockSnapshots.find(authority);
    auto master = clients.find(authority);
    if (snapshot != sBlockSnapshots.end() && !snapshot->second.applied && authority != ownClientId &&
        master != clients.end() && master->second.sceneNum == gPlayState->sceneId) {
        snapshot->second.applied = true;
        for (const nlohmann::json& entry : snapshot->second.list) {
            MMOnlineEnemyState state;
            if (!EnemyFromJson(entry, snapshot->second.sameTable, state)) {
                continue;
            }
            Actor* actor = FindBlockByHome(state.id, state.params, state.home);
            if (actor == nullptr || sOwnCarried.count(actor) != 0 || IsFollowedBlock(actor) ||
                HasMovedThisFrame(actor) || Math_Vec3f_DistXYZ(&actor->world.pos, &state.pos) < 2.0f) {
                continue;
            }
            state.fresh = true;
            ApplyBlockState(actor, state);
            MMO_DEBUG_LOG("[MMOnline] Block {} moved to where the room master has it ({:.0f},{:.0f},{:.0f})", actor->id,
                          state.pos.x, state.pos.y, state.pos.z);
        }
    }

    // The prop broke on the other machine, or the player left. The copy falls from
    // where it is. A player whose game only hangs for a moment keeps the prop.
    for (auto& [actor, prop] : sRemoteProps) {
        if (!prop.held || prop.seen) {
            continue;
        }
        auto client = clients.find(prop.clientId);
        bool here = client != clients.end() && client->second.online && client->second.isSaveLoaded &&
                    client->second.sceneNum == gPlayState->sceneId;
        auto stamp = remoteCarriedTimeMs.find(prop.clientId);
        bool hangs = stamp != remoteCarriedTimeMs.end() && (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS;
        if (!here || !hangs) {
            MMO_DEBUG_LOG("[MMOnline] Prop dropped: id {}", actor->id);
            ReleaseRemoteProp(actor, prop);
        }
    }
}

// Kills the bugs that the room master does not have, for example because they died
// there while this player was in the menu.
static void RemoveStrayBossHelpers() {
    constexpr int64_t STRAY_MS = 1500;
    static std::map<Actor*, int64_t> sSinceMs;

    int64_t now = NowMs();
    std::set<Actor*> stray;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first; actor != nullptr; actor = actor->next) {
        if (actor->update != nullptr && BossSync::IsHelper(actor->id, actor->params) &&
            sFollowedEnemies.find(actor) == sFollowedEnemies.end() && sLocalKills.find(actor) == sLocalKills.end()) {
            stray.insert(actor);
        }
    }
    for (auto it = sSinceMs.begin(); it != sSinceMs.end();) {
        it = (stray.find(it->first) == stray.end()) ? sSinceMs.erase(it) : std::next(it);
    }
    for (Actor* actor : stray) {
        auto since = sSinceMs.try_emplace(actor, now).first;
        if (now - since->second > STRAY_MS) {
            sApplyingRemoteDeath = true;
            Actor_Kill(actor);
            sApplyingRemoteDeath = false;
            sSinceMs.erase(since);
        }
    }
}

void MMOnline::ApplyRemoteEnemies() {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    if (ownClientId == 0) {
        return;
    }

    // Only the room master drives the enemies. Its machine runs the enemy AI
    // from the local game, so there is nothing to apply there.
    uint32_t master = RoomAuthorityClientId();
    if (master == 0 || master == ownClientId) {
        return;
    }

    // Do not move enemies while a cutscene plays.
    if (gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    for (auto it = sLocalKills.begin(); it != sLocalKills.end();) {
        it = (sEnemyHome.find(*it) == sEnemyHome.end()) ? sLocalKills.erase(it) : std::next(it);
    }
    int64_t now = NowMs();
    for (auto it = sLocalHitUntilMs.begin(); it != sLocalHitUntilMs.end();) {
        it = (now >= it->second || sEnemyHome.find(it->first) == sEnemyHome.end()) ? sLocalHitUntilMs.erase(it)
                                                                                   : std::next(it);
    }

    auto list = remoteEnemies.find(master);
    auto stamp = remoteEnemyTimeMs.find(master);
    if (list == remoteEnemies.end() || stamp == remoteEnemyTimeMs.end() ||
        (NowMs() - stamp->second) > NPC_DATA_MAX_AGE_MS) {
        return;
    }

    // Same safety limits as the NPC sync. Bad data must not teleport an enemy.
    constexpr f32 MAX_SYNC_DIST = 3000.0f; // skip targets further away than this
    constexpr f32 MAX_COORD = 20000.0f;    // anything bigger is junk

    uint32_t matched = 0;
    uint32_t moved = 0;
    uint32_t skippedFar = 0;
    uint32_t skippedMatch = 0;

    // The first enemy that this machine applied, for the log.
    Actor* firstActor = nullptr;
    const MMOnlineEnemyState* firstEnemy = nullptr;

    for (MMOnlineEnemyState& enemy : list->second) {
        if (!std::isfinite(enemy.pos.x) || !std::isfinite(enemy.pos.y) || !std::isfinite(enemy.pos.z)) {
            continue;
        }
        if ((fabsf(enemy.pos.x) > MAX_COORD) || (fabsf(enemy.pos.y) > MAX_COORD) || (fabsf(enemy.pos.z) > MAX_COORD)) {
            continue;
        }
        if (!std::isfinite(enemy.home.x) || !std::isfinite(enemy.home.y) || !std::isfinite(enemy.home.z)) {
            skippedMatch++;
            continue;
        }

        // Pick the actor by its spawn point, never by its position or by a
        // number in a list. Two clients that have a different set of enemies
        // still agree on the spawn points that both of them have.
        Actor* best = FindSyncedByHome(enemy.id, enemy.params, enemy.home);
        if (best == nullptr && enemy.id == ACTOR_BOSS_05 && Boss05_IsLooseHead(enemy.params)) {
            // The head of the room master is off. The packet about it did not come.
            for (s16 padParams : { 0, 1 }) {
                Actor* pad = FindSyncedByHome(ACTOR_BOSS_05, padParams, enemy.home);
                if (pad != nullptr && Boss05_HasHead(pad)) {
                    Boss05_RemoveHead(pad, gPlayState, BOSS05_REACTION_DETACH);
                }
            }
        }
        if (best == nullptr) {
            skippedMatch++;
            continue;
        }

        if (!BossSync::CanFollow(best, master)) {
            continue;
        }

        f32 cdx = best->world.pos.x - enemy.pos.x;
        f32 cdy = best->world.pos.y - enemy.pos.y;
        f32 cdz = best->world.pos.z - enemy.pos.z;
        f32 bestDist = (cdx * cdx) + (cdy * cdy) + (cdz * cdz);

        matched++;

        // A boss arena is bigger, and a copy of a boss can be far from the other one.
        if (bestDist > (MAX_SYNC_DIST * MAX_SYNC_DIST) && !BossSync::IsBoss(best)) {
            skippedFar++;
            continue;
        }

        if (firstActor == nullptr) {
            firstActor = best;
            firstEnemy = &enemy;
        }

        if (bestDist > 0.0f) {
            moved++;
        }

        if (YieldsToOwnPlayer(best, enemy)) {
            continue;
        }

        // The update did not run in the last frame, so do its part here.
        bool localHit = sLocalHitUntilMs.find(best) != sLocalHitUntilMs.end();
        if (!localHit && best->update != nullptr && sUpdatedActors.find(best) == sUpdatedActors.end()) {
            if (MMOnline_IsSyncedEnemy(best)) {
                SyncEnemyHealth(best, enemy);
            }
            ApplyEnemyState(best, enemy, best->world.pos);
        }

        sFollowedEnemies[best] = FollowedEnemy{ best->id, enemy };
        enemy.fresh = false;
    }

    RemoveStrayBossHelpers();

    int64_t nowMs = NowMs();
    if ((nowMs - sEnemySync.lastLogMs) < 1000 || matched == 0) {
        return;
    }

    sEnemySync.lastLogMs = nowMs;

    if (firstActor == nullptr || firstEnemy == nullptr) {
        MMO_DEBUG_LOG("[MMOnline] Enemy sync: master {} matched {} moved {} skippedFar {} skippedHome {}", master,
                      matched, moved, skippedFar, skippedMatch);
        return;
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy sync: master {} matched {} moved {} skippedFar {} skippedHome {} first id {} home "
                  "{:.0f} hp {} poses {}/{} ai {} at ({:.0f},{:.0f},{:.0f}) target ({:.0f},{:.0f},{:.0f})",
                  master, matched, moved, skippedFar, skippedMatch, firstEnemy->id, firstEnemy->home.x,
                  (int)firstActor->colChkInfo.health, sPoseMatched, sPoseChecked, sBehaviorApplied,
                  firstActor->world.pos.x, firstActor->world.pos.y, firstActor->world.pos.z, firstEnemy->pos.x,
                  firstEnemy->pos.y, firstEnemy->pos.z);
    sPoseMatched = sPoseChecked = sBehaviorApplied = 0;
}

void MMOnline::BeginActorSyncFrame() {
    // The draw of this frame is done, so the pose of an actor is now the one
    // that was on the screen.
    bool debug = DebugLogsEnabled() && gPlayState != nullptr;

    sUpdatedActors.clear();
    for (auto& [actor, followed] : sFollowedEnemies) {
        if (!followed.updated) {
            continue;
        }
        sUpdatedActors.insert(actor);
        if (debug && followed.posed && actor->update != nullptr && !followed.state.skeletons.empty()) {
            sPoseChecked++;
            sPoseMatched += ActorSync::HasPose(actor, followed.state.skeletons) ? 1 : 0;
        }
    }
    for (auto& [actor, followed] : sFollowedNpcs) {
        if (!followed.updated) {
            continue;
        }
        sUpdatedActors.insert(actor);
        if (debug && followed.posed && actor->update != nullptr && !followed.state.skeletons.empty()) {
            sNpcPoseChecked++;
            sNpcPoseMatched += ActorSync::HasPose(actor, followed.state.skeletons) ? 1 : 0;
        }
    }
    // The matches are made again every frame, so no actor stays in the list
    // after it is gone or after the connection is lost.
    sFollowedEnemies.clear();
    sFollowedNpcs.clear();
    sRunsEnemiesForOthers = false;
    if (gPlayState != nullptr && MMOnline::Instance != nullptr && MMOnline::Instance->isConnected) {
        RecordHomes();
    }
}

void MMOnline::WakeActorsNearRemotePlayers() {
    sRemoteTargets.clear();
    sRunsEnemiesForOthers = false;
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    // A prop that another player lifts, throws or hits has to react, also when
    // this camera does not see it.
    for (auto it = sRemoteProps.begin(); it != sRemoteProps.end();) {
        auto& [actor, prop] = *it;
        auto home = sEnemyHome.find(actor);
        if (home == sEnemyHome.end() || home->second.id != prop.id) {
            it = sRemoteProps.erase(it);
        } else if (prop.held || NowMs() < prop.awakeUntilMs) {
            actor->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
            ++it;
        } else {
            if (prop.noAttack) {
                PropCollider(actor)->atFlags |= AT_ON;
            }
            it = sRemoteProps.erase(it);
        }
    }

    for (const auto& [clientId, client] : clients) {
        if (client.self || clientId == ownClientId || !client.online || !client.isSaveLoaded ||
            client.sceneNum != gPlayState->sceneId) {
            continue;
        }
        const Vec3f& pos = client.posRot.pos;
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) {
            continue;
        }
        bool sameRoom = client.roomNum == gPlayState->roomCtx.curRoom.num;
        sRemoteTargets.push_back(RemoteTarget{ clientId, pos, sameRoom,
                                               (client.frozenActors & MMONLINE_FROZEN_ENEMIES) != 0, client.puppet });
        sRunsEnemiesForOthers = sRunsEnemiesForOthers || sameRoom;
    }
    sRunsEnemiesForOthers = sRunsEnemiesForOthers && IsEnemyRoomMaster();

    // The draw of this frame has set the flag for this camera. The next update
    // reads it, and the next draw sets it again.
    auto wake = [](u8 category, bool onlySameRoom, f32 maxDistSq) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            for (const RemoteTarget& target : sRemoteTargets) {
                if ((target.sameRoom || !onlySameRoom) && DistSqXZ(actor->world.pos, target.pos) <= maxDistSq) {
                    actor->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
                    break;
                }
            }
        }
    };
    if (sRunsEnemiesForOthers) {
        wake(ACTORCAT_ENEMY, true, ENEMY_SYNC_DIST_SQ);
        wake(ACTORCAT_BOSS, true, ENEMY_SYNC_DIST_SQ);
        for (const auto& [actor, home] : sEnemyHome) {
            if (actor->category == ACTORCAT_PROP && IsEnemyOrCucco(actor)) {
                actor->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
            }
        }
    }
    if (!sRemoteTargets.empty() && AuthorityClientId() == ownClientId) {
        wake(ACTORCAT_NPC, false, NPC_SYNC_DIST_SQ);
    } else if (!sRemoteTargets.empty()) {
        // It starts at once and takes over what it does there. Later, when this player comes near,
        // this machine may run the NPCs, and it would start again from the beginning for everybody.
        for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr;
             actor = actor->next) {
            if (LeavesOnceSeen(actor->id) && actor->init == nullptr && actor->update != nullptr &&
                !ActorSync::HasSkeleton(actor) && MMOnline_IsActiveForOthers(actor)) {
                actor->flags |= ACTOR_FLAG_INSIDE_CULLING_VOLUME;
            }
        }
    }
}

// While an enemy updates, the player it is after takes the place of the local
// player, so GET_PLAYER in its AI gives the right one.
bool MMOnline_IsSyncedEnemy(const Actor* actor) {
    return (actor->category == ACTORCAT_ENEMY && !BossSync::IsLocalOnly(actor)) ||
           (actor->category == ACTORCAT_BOSS && BossSync::IsSynced(actor));
}

extern "C" void MMOnline_BeginActorTarget(PlayState* play) {
    if (sUpdateTarget != nullptr) {
        sSavedPlayer = play->actorCtx.actorLists[ACTORCAT_PLAYER].first;
        play->actorCtx.actorLists[ACTORCAT_PLAYER].first = sUpdateTarget;
        sTargetFreezeTimer = sUpdateTarget->freezeTimer;
    }
}

extern "C" void MMOnline_EndActorTarget(PlayState* play) {
    if (sSavedPlayer != nullptr) {
        play->actorCtx.actorLists[ACTORCAT_PLAYER].first = sSavedPlayer;
        sSavedPlayer = nullptr;
    }
    if (sUpdateTarget != nullptr) {
        sUpdateTarget->freezeTimer = sTargetFreezeTimer;
        if (sRestoreTargetSpeed) {
            sUpdateTarget->speed = sTargetSpeed;
        }
    }
    sRestoreTargetSpeed = false;
    sUpdateTarget = nullptr;
    sUpdatingNpc = nullptr;
    sUpdatingActor = nullptr;
}

// True while the enemy that updates now must leave the player that it lost to a rescue alone.
extern "C" s32 MMOnline_IsRescuedPlayer(void) {
    return sUpdatingActor != nullptr && sUpdatingActor == sRescuedFrom && NowMs() < sRescuedUntilMs;
}

// Player_GrabPlayer took the player of this machine.
extern "C" void MMOnline_NotifyPlayerGrabbed(void) {
    if (sUpdatingActor != nullptr && sUpdatingActor->category == ACTORCAT_ENEMY) {
        sGrabbedBy = sUpdatingActor;
    }
}

extern "C" void MMOnline_NotifyEnemyEngaged(Actor* actor, s32 ms) {
    if (MMOnline::Instance != nullptr && MMOnline::Instance->isConnected) {
        sEngagedEnemies[actor] = NowMs() + ms;
    }
}

extern "C" void MMOnline_PauseActorTarget(PlayState* play, Actor* actor) {
    sPausedTarget = nullptr;
    sPausedDistances = false;
    if (MMOnline::Instance == nullptr || !MMOnline::Instance->isConnected || sRemoteTargets.empty()) {
        return;
    }
    if (sSavedPlayer != nullptr) {
        sPausedTarget = play->actorCtx.actorLists[ACTORCAT_PLAYER].first;
        play->actorCtx.actorLists[ACTORCAT_PLAYER].first = sSavedPlayer;
        sSavedPlayer = nullptr;
    }
    sPausedDistances = true;
    sPausedXzDist = actor->xzDistToPlayer;
    sPausedYaw = actor->yawTowardsPlayer;
    actor->xzDistToPlayer = Actor_WorldDistXZToActor(actor, &GET_PLAYER(play)->actor);
    actor->yawTowardsPlayer = Actor_WorldYawTowardActor(actor, &GET_PLAYER(play)->actor);
}

extern "C" Player* MMOnline_LocalPlayer(PlayState* play) {
    return sSavedPlayer != nullptr ? (Player*)sSavedPlayer : GET_PLAYER(play);
}

extern "C" void MMOnline_ResumeActorTarget(PlayState* play, Actor* actor) {
    if (sPausedTarget != nullptr) {
        sSavedPlayer = play->actorCtx.actorLists[ACTORCAT_PLAYER].first;
        play->actorCtx.actorLists[ACTORCAT_PLAYER].first = sPausedTarget;
        sPausedTarget = nullptr;
    }
    if (sPausedDistances) {
        actor->xzDistToPlayer = sPausedXzDist;
        actor->yawTowardsPlayer = sPausedYaw;
        sPausedDistances = false;
    }
}

extern "C" void MMOnline_NotifyBossHit(Actor* actor) {
    sReportedHit = actor;
}

extern "C" void MMOnline_NotifyEnemyPartHit(Actor* actor, s32 reaction) {
    sReportedHit = actor;
    sReportedPartActor = actor;
    sReportedPart = reaction;
}

extern "C" void MMOnline_NotifyEnemyPartGone(Actor* actor, s32 reaction) {
    if (actor->id == ACTOR_BOSS_05) {
        const Vec3f& home = HomeOf(actor);
        bool known = std::any_of(sGoneHeads.begin(), sGoneHeads.end(), [&](const Vec3f& gone) {
            return SQ(gone.x - home.x) + SQ(gone.y - home.y) + SQ(gone.z - home.z) < SQ(SAME_HEAD_DIST);
        });
        if (!known) {
            sGoneHeads.push_back(home);
        }
    }
    if (MMOnline::Instance != nullptr && MMOnline::Instance->isConnected && MMOnline::Instance->IsEnemyRoomMaster()) {
        MMOnline::Instance->SendPacket_EnemyDeath(actor, reaction);
    }
}

extern "C" s32 MMOnline_IsFollowedActor(Actor* actor) {
    auto followed = sFollowedEnemies.find(actor);
    return followed != sFollowedEnemies.end() && followed->second.id == actor->id;
}

// An NPC starts a text, a cutscene or a player action, or offers an item. From now
// on it belongs to this player.
extern "C" void MMOnline_NotifyNpcBusy(void) {
    if (sUpdatingNpc != nullptr) {
        sBusyNpcs[sUpdatingNpc] = NowMs() + NPC_BUSY_MS;
    }
}

// A textbox opens. It belongs to the actor that talks, or to the NPC that opened
// it in its own update.
extern "C" void MMOnline_NotifyTextbox(Actor* actor) {
    MMOnline_NotifyNpcBusy();
    if (actor != nullptr && actor->category == ACTORCAT_PLAYER && gPlayState != nullptr) {
        // The answer to an item that the player shows belongs to the player.
        Actor* talkActor = GET_PLAYER(gPlayState)->talkActor;
        if (talkActor != nullptr && IsTalkingGibdo(talkActor)) {
            actor = talkActor;
        }
    }
    sTextNpc = (actor != nullptr && (actor->category == ACTORCAT_NPC || IsTalkingGibdo(actor))) ? actor : sUpdatingNpc;
}

extern "C" void MMOnline_DrawRemoteText(PlayState* play, Gfx** gfxP) {
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->DrawRemoteText(play, gfxP);
    }
}

void MMOnline::DrawRemoteText(PlayState* play, Gfx** gfxP) {
    // This player must be this close to the NPC and to the player who talks to it.
    constexpr f32 TEXT_DIST_SQ = 500.0f * 500.0f;

    if (!isConnected || play != gPlayState || !IsSaveLoaded() || play->msgCtx.msgMode != MSGMODE_NONE ||
        play->pauseCtx.state != PAUSE_STATE_OFF || play->pauseCtx.bombersNotebookOpen ||
        play->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    auto distSq = [](const Vec3f& a, const Vec3f& b) { return SQ(a.x - b.x) + SQ(a.y - b.y) + SQ(a.z - b.z); };
    const Vec3f& own = GET_PLAYER(play)->actor.world.pos;
    const MMOnlineClientState* nearest = nullptr;
    f32 nearestSq = TEXT_DIST_SQ;
    for (const auto& [clientId, client] : clients) {
        if (client.self || clientId == ownClientId || !client.online || !client.isSaveLoaded || !client.textActive ||
            client.sceneNum != play->sceneId || (NowMs() - client.textTimeMs) > NPC_DATA_MAX_AGE_MS ||
            !(distSq(own, client.posRot.pos) <= TEXT_DIST_SQ)) {
            continue;
        }
        f32 npcSq = distSq(own, client.textNpcPos);
        if (npcSq <= nearestSq) {
            nearest = &client;
            nearestSq = npcSq;
        }
    }
    if (nearest == nullptr) {
        return;
    }

    u32 frame = play->state.frames;
    if (sShownText.clientId != nearest->clientId || frame - sShownText.lastFrame > 1) {
        sShownText.clientId = nearest->clientId;
        sShownText.frames = 0;
        MMO_DEBUG_LOG("[MMOnline] Showing the conversation of client {}", nearest->clientId);
    }
    sShownText.lastFrame = frame;
    Message_DrawCapturedText(play, gfxP, &nearest->text, sShownText.frames++);
}

// The hidden Bombers run from the nearest player, not only from the player of this
// machine. Their AI only knows one player, so it gets the distance and the direction
// of the nearest one, and sees that player in place of the local one. A player of this machine within reach stays the one: only the
// machine of a player catches a Bomber for them.
// The dogs of Clock Town go after a Deku Scrub. With more players, the nearest one in
// Deku form, not only the player of this machine. The machine of that player runs
// its copy of the dog with its own player, so the bite reaches them there. Returns
// true when the dog goes after another player.
static bool TargetNearestDeku(Actor* actor) {
    // The distance from which the dog notices a Deku Scrub (EnDg_ShouldReactToNonHumanPlayer).
    constexpr f32 NOTICE_DIST = 250.0f;
    Player* local = GET_PLAYER(gPlayState);
    f32 bestSq = (local->transformation == PLAYER_FORM_DEKU) ? SQ(actor->xzDistToPlayer) : SQ(NOTICE_DIST);
    const RemoteTarget* nearest = nullptr;
    for (const RemoteTarget& target : sRemoteTargets) {
        if (!target.sameRoom || target.frozen || !MMOnline_IsPuppetActor(target.puppet) ||
            ((Player*)target.puppet)->transformation != PLAYER_FORM_DEKU) {
            continue;
        }
        f32 distSq = DistSqXZ(actor->world.pos, target.pos);
        if (distSq < bestSq) {
            nearest = &target;
            bestSq = distSq;
        }
    }
    if (nearest == nullptr) {
        return false;
    }

    sEnemyTargets[actor] = nearest->clientId;
    actor->xzDistToPlayer = std::sqrt(bestSq);
    actor->playerHeightRel = nearest->pos.y - actor->world.pos.y;
    actor->xyzDistToPlayerSq = bestSq + SQ(actor->playerHeightRel);
    actor->yawTowardsPlayer = Math_Vec3f_Yaw(&actor->world.pos, (Vec3f*)&nearest->pos);
    sUpdateTarget = nearest->puppet;
    // The dog only starts to run at a Deku Scrub that moves. A puppet is put where
    // the other player is, so its speed comes from how far it went since the last
    // frame.
    Actor* puppet = nearest->puppet;
    sTargetSpeed = puppet->speed;
    sRestoreTargetSpeed = true;
    puppet->speed = std::sqrt(DistSqXZ(puppet->world.pos, puppet->prevPos));
    return true;
}

static void FleeFromNearestPlayer(Actor* actor) {
    constexpr f32 OWN_REACH = 60.0f;
    // A little more than the reach of a catch (40), so this machine never catches a
    // Bomber for another player.
    constexpr f32 MIN_OTHER_DIST = 41.0f;
    if (!EnBomjimb_IsFleeing(actor) || actor->xzDistToPlayer < OWN_REACH) {
        return;
    }
    const RemoteTarget* nearest = nullptr;
    f32 nearestSq = SQ(actor->xzDistToPlayer);
    for (const RemoteTarget& target : sRemoteTargets) {
        f32 distSq = DistSqXZ(actor->world.pos, target.pos);
        if (target.sameRoom && distSq < nearestSq) {
            nearest = &target;
            nearestSq = distSq;
        }
    }
    if (nearest == nullptr) {
        return;
    }
    actor->xzDistToPlayer = std::max(std::sqrt(nearestSq), MIN_OTHER_DIST);
    actor->playerHeightRel = nearest->pos.y - actor->world.pos.y;
    actor->xyzDistToPlayerSq = SQ(actor->xzDistToPlayer) + SQ(actor->playerHeightRel);
    actor->yawTowardsPlayer = Math_Vec3f_Yaw(&actor->world.pos, (Vec3f*)&nearest->pos);
    // The AI also reads the player itself: its height (the Bomber with the Cucco only
    // jumps off for a player at its height) and whether it hides in a Deku flower. A
    // catch cannot happen for the puppet, because it is never within reach here.
    sUpdateTarget = MMOnline_IsPuppetActor(nearest->puppet) ? nearest->puppet : nullptr;
}

// The NPC is busy with the player of this machine, so it runs here and the copy of
// another player does not move it.
extern "C" void MMOnline_KeepNpcHere(Actor* actor) {
    if (MMOnline::Instance != nullptr && MMOnline::Instance->isConnected) {
        sBusyNpcs[actor] = NowMs() + NPC_BUSY_MS;
    }
}

// Returns false when the update of the Gibdo must not run.
static bool BeforeGibdoUpdate(Actor* actor) {
    EnTalkGibud* gibdo = (EnTalkGibud*)actor;
    auto it = sFollowedEnemies.find(actor);
    if (it == sFollowedEnemies.end() || it->second.id != actor->id || sOwnCarried.count(actor) != 0 ||
        IsTradingGibdo(actor)) {
        sWasGibdoActive = EnTalkGibud_IsActive(gibdo);
        bool isWaiting = sOwnCarried.count(actor) == 0 && HasFollowedGibdo(actor);
        // The other game hangs, or its player just left.
        if (isWaiting && sWasGibdoActive && !IsTradingGibdo(actor)) {
            return false;
        }
        // Everybody has it at home while nobody deals with it.
        if (!isWaiting && !sWasGibdoActive && !EnTalkGibud_IsPrivate(gibdo) && IsAwayFromHome(actor)) {
            EnTalkGibud_SetupWalkToHome(gibdo);
            sWasGibdoActive = true;
        }
        return true;
    }

    FollowedEnemy& followed = it->second;
    // It reacts to the player who hits it.
    if (ActorSync::HasPendingHit(actor)) {
        ClaimGibdo(actor);
        return true;
    }
    // It stands with a player who wears the mask. This player can wear one too, or be attacked.
    if (!followed.state.behavior.valid) {
        if (EnTalkGibud_IsActive(gibdo)) {
            EnTalkGibud_SetupIdle(gibdo);
        }
        return true;
    }

    const RemoteTarget* target = nullptr;
    for (const RemoteTarget& remote : sRemoteTargets) {
        if (followed.state.hasTarget && remote.clientId == followed.state.targetClientId && remote.sameRoom &&
            MMOnline_IsPuppetActor(remote.puppet)) {
            target = &remote;
        }
    }
    if (target == nullptr) {
        ApplyEnemyState(actor, followed.state, actor->prevPos);
        ActorSync::SetRescueCollision(actor);
        followed.posed = followed.updated = true;
        return false;
    }

    // It hears this player, who is closer than the one that it goes after.
    constexpr f32 NOTICE_DIST = 150.0f;
    constexpr f32 MARGIN = 40.0f;
    Player* player = GET_PLAYER(gPlayState);
    if ((player->stateFlags2 & PLAYER_STATE2_8) && actor->xzDistToPlayer <= NOTICE_DIST &&
        actor->xzDistToPlayer < std::sqrt(DistSqXZ(actor->world.pos, target->pos)) - MARGIN &&
        Player_GetMask(gPlayState) != PLAYER_MASK_GIBDO && !IsLocalPlayerOccupied() &&
        EnTalkGibud_PlayerInRangeWithCorrectState(gibdo, gPlayState)) {
        ClaimGibdo(actor);
        return true;
    }

    // Until the next packet it goes on after the same player as on the other machine.
    sUpdateTarget = target->puppet;
    actor->xzDistToPlayer = followed.state.xzDistToPlayer;
    actor->playerHeightRel = followed.state.playerHeightRel;
    actor->yawTowardsPlayer = followed.state.yawTowardsPlayer;
    actor->xyzDistToPlayerSq = SQ(actor->xzDistToPlayer) + SQ(actor->playerHeightRel);
    return true;
}

bool MMOnline::BeforeActorUpdate(Actor* actor) {
    EndGuestEntrance();
    RestoreGuardDraw();
    sUpdateTarget = nullptr;
    sUpdatingNpc = nullptr;
    sUpdatingActor = actor;
    sReportedHit = nullptr;
    sReportedPartActor = nullptr;

    if (isConnected) {
        EnvironmentSync::Before(actor);
        if (EnvironmentSync::GuardLocked(actor)) {
            sFollowedNpcs.erase(actor);
            sGuardLooks.erase(actor);
            return true;
        }
    }

    if (isConnected && BossSync::HoldsIntro(actor)) {
        return false;
    }

    if (auto guest = sGuests.find(actor); guest != sGuests.end() && guest->second.id == actor->id) {
        if (!guest->second.started) {
            BeginGuestEntrance(guest->second.entrance);
            return true;
        }
        ActorSync::SetNpcCollision(actor);
        return false;
    }
    if (sHiddenBeavers.count(actor) != 0) {
        return false;
    }

    if (actor->category == ACTORCAT_NPC) {
        auto npc = sFollowedNpcs.find(actor);
        if (npc != sFollowedNpcs.end() && npc->second.id == actor->id &&
            npc->second.state.carry == MMONLINE_CARRY_HELD && !IsBusyWithLocalPlayer(actor) &&
            !RunsForLocalScene(actor)) {
            ApplyNpcState(actor, npc->second.state, actor->prevPos);
            ActorSync::SetNpcCollision(actor);
            npc->second.posed = npc->second.updated = true;
            return false;
        }
        if (isConnected && WaitsForOthers(actor)) {
            return false;
        }
        sStartingNpc = isConnected && LeavesOnceSeen(actor->id) && !ActorSync::HasSkeleton(actor) ? actor : nullptr;
        if (isConnected && !MMOnline_IsPuppetActor(actor)) {
            sUpdatingNpc = actor;
        }
        if (isConnected && actor->id == ACTOR_EN_BOMJIMB) {
            FleeFromNearestPlayer(actor);
        }
        return true;
    }

    // The update is about to handle a hit on a prop. Repeat it on the copies of
    // the other players.
    if (actor->category == ACTORCAT_PROP && PropTable_Find(actor->id) != nullptr &&
        (PropCollider(actor)->acFlags & AC_HIT)) {
        ColliderElement* element = PropColliderElement(actor);
        if (element != nullptr && element->acHitElem != nullptr && !IsRemoteHit(element->acHitElem)) {
            SendPacket_PropHit(actor, element->acHitElem->atDmgInfo.dmgFlags);
        }
    }

    // A copy of the swarm of another player only shows where it is there.
    if (IsSwarmCopy(actor)) {
        return false;
    }

    // Spawners of endless enemies (Skullfish, Wallmasters, Dragonflies) run on the
    // machine of the room master only: their enemies come from there as spawns, so
    // every player sees the same ones, and none twice.
    if (actor->id == ACTOR_EN_ENCOUNT1 && HasOtherPlayerInScene() && !IsEnemyRoomMaster()) {
        return false;
    }

    if (IsBlock(actor)) {
        // Another machine moves this block, or runs it for the players who push it.
        if (IsFollowedBlock(actor) || LocalHelpsBlock(actor, ownClientId)) {
            ((DynaPolyActor*)actor)->pushForce = 0.0f;
            return false;
        }
        sBlockSpeed = AddRemotePushes(actor, HasOtherPlayerInScene());
        sSpedBlock = actor;
        return true;
    }

    // The ruins of the Twinmold arena break on the machine of the room master only:
    // there Twinmold hits them, and the hits of the other players come to it. Here the
    // copy of Twinmold must not break them on its own, also not in its death or in the
    // cutscene of the other worm, which are at other places here. Only its opening
    // cutscene breaks its ruin on every machine.
    if (actor->id == ACTOR_EN_TANRON5 && HasOtherPlayerInScene()) {
        EnTanron5* ruin = (EnTanron5*)actor;
        if (!IsEnemyRoomMaster() && !InTwinmoldOpening() && (ruin->collider.base.acFlags & AC_HIT)) {
            Actor* by = ruin->collider.base.ac;
            ColliderElement* elem = ruin->collider.elem.acHitElem;
            ruin->collider.base.acFlags &= ~AC_HIT;
            ruin->collider.elem.acElemFlags &= ~ACELEM_HIT;
            if (by != nullptr && by->id != ACTOR_BOSS_02 && elem != nullptr && ruin->timer == 0 &&
                !Play_InCsMode(gPlayState)) {
                ActorSync::RescueHit hit;
                hit.dmgFlags = elem->atDmgInfo.dmgFlags;
                int64_t now = NowMs();
                auto sent = sRescueSentMs.find(actor);
                if (sent == sRescueSentMs.end() || now - sent->second >= RUIN_HIT_REPEAT_MS) {
                    sRescueSentMs[actor] = now;
                    SendPacket_RescueHit(actor, hit);
                }
            }
        }
        auto pending = sPendingRescues.find(actor);
        if (pending != sPendingRescues.end()) {
            ColliderElement& from = sRemoteHits[sNextRemoteHit++ % ARRAY_COUNT(sRemoteHits)];
            from.atDmgInfo.dmgFlags = pending->second.hit.dmgFlags;
            Actor* attacker = &GET_PLAYER(gPlayState)->actor;
            for (const RemoteTarget& target : sRemoteTargets) {
                if (target.clientId == pending->second.clientId && target.puppet != nullptr) {
                    attacker = target.puppet;
                }
            }
            ruin->collider.base.acFlags |= AC_HIT;
            ruin->collider.base.ac = attacker;
            ruin->collider.elem.acHitElem = &from;
            ruin->collider.elem.acElemFlags |= ACELEM_HIT;
            MMO_DEBUG_LOG("[MMOnline] Ruin hit: client {} hit a ruin of the Twinmold arena", pending->second.clientId);
            sPendingRescues.erase(pending);
        } else if (!IsEnemyRoomMaster() && IsRuin(actor) && ruin->timer == 0 && ruin->hitCount < RUIN_BROKEN) {
            ForgetRuinsOfOtherScene();
            auto known = sRuinHits.find(RuinKey(actor));
            Actor* twinmold = actor->parent;
            for (Actor* boss = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first;
                 boss != nullptr && (twinmold == nullptr || twinmold->id != ACTOR_BOSS_02); boss = boss->next) {
                twinmold = boss;
            }
            if (known != sRuinHits.end() && known->second > ruin->hitCount && twinmold != nullptr &&
                twinmold->id == ACTOR_BOSS_02) {
                // The hit of Twinmold, as on the room master's machine. In a cutscene too:
                // only the hits this machine misses come, so a ruin that its own copy of
                // the cutscene broke is not hit again.
                ColliderElement& from = sRemoteHits[sNextRemoteHit++ % ARRAY_COUNT(sRemoteHits)];
                from.atDmgInfo.dmgFlags = 0;
                ruin->collider.base.acFlags |= AC_HIT;
                ruin->collider.base.ac = twinmold;
                ruin->collider.elem.acHitElem = &from;
                ruin->collider.elem.acElemFlags |= ACELEM_HIT;
                MMO_DEBUG_LOG("[MMOnline] Ruin hit: ruin {} took hit {} of the room master", actor->params,
                              ruin->hitCount + 1);
            }
        }
    }

    if (!IsEnemyOrCucco(actor) && !IsTalkingGibdo(actor)) {
        return true;
    }

    // A touch is always about the local player, because a puppet takes no
    // damage. The damage and the knockback must not go to a puppet.
    // The cutscenes of a boss are about the local player too.
    bool canTarget = ActorSync::CanTargetPuppet(actor) && !ActorSync::HasPlayerContact(actor) &&
                     BossSync::Stage(actor) == BOSS_STAGE_NONE;

    // Another player hit the enemy that holds this player. Its update reacts to the
    // hit by its own code, and this player breaks free.
    auto rescue = sPendingRescues.find(actor);
    if (rescue != sPendingRescues.end()) {
        PendingRescue pending = rescue->second;
        sPendingRescues.erase(rescue);
        if (HoldsLocalPlayer(actor)) {
            Actor* attacker = &GET_PLAYER(gPlayState)->actor;
            for (const RemoteTarget& target : sRemoteTargets) {
                if (target.clientId == pending.clientId && target.puppet != nullptr) {
                    attacker = target.puppet;
                }
            }
            ColliderElement& from = sRemoteHits[sNextRemoteHit++ % ARRAY_COUNT(sRemoteHits)];
            bool put = ActorSync::PutRescueHit(actor, pending.hit, &from, attacker);
            FreeLocalPlayer(actor);
            MMO_DEBUG_LOG("[MMOnline] Rescue: client {} hit enemy {} (damage {} effect {} {}), this player is free",
                          pending.clientId, actor->id, (int)pending.hit.damage, (int)pending.hit.damageEffect,
                          put ? "taken" : "no collider");
        }
    }

    // Nobody can take an actor out of the hands of another player.
    auto carried = sFollowedEnemies.find(actor);
    if (carried != sFollowedEnemies.end() && carried->second.id == actor->id &&
        carried->second.state.carry == MMONLINE_CARRY_HOLDS_PLAYER && !HoldsLocalPlayer(actor)) {
        // It holds another player. Its AI here would hold the puppet, and the
        // damage of that would go to the player of this machine. It only shows
        // what the machine of that player sends.
        LogHold(sLoggedOtherHolds, actor, true, "another player");
        // The player of this machine can hit it to free the other one. The hit goes
        // to the machine that runs it.
        ActorSync::RescueHit hit;
        if (ActorSync::TakeRescueHit(actor, hit)) {
            int64_t now = NowMs();
            auto sent = sRescueSentMs.find(actor);
            if (sent == sRescueSentMs.end() || now - sent->second >= RESCUE_REPEAT_MS) {
                sRescueSentMs[actor] = now;
                SendPacket_RescueHit(actor, hit);
            }
        }
        ApplyEnemyState(actor, carried->second.state, actor->prevPos);
        ActorSync::SetRescueCollision(actor);
        carried->second.posed = carried->second.updated = true;
        return false;
    }
    if (!sLoggedOtherHolds.empty()) {
        LogHold(sLoggedOtherHolds, actor, false, "another player");
    }
    if (IsTalkingGibdo(actor)) {
        return BeforeGibdoUpdate(actor);
    }
    if (carried != sFollowedEnemies.end() && carried->second.id == actor->id &&
        IsHeldCarry(carried->second.state.carry)) {
        constexpr f32 OUT_OF_REACH = 30000.0f;
        actor->xzDistToPlayer = OUT_OF_REACH;
        actor->xyzDistToPlayerSq = SQ(OUT_OF_REACH);
        return true;
    }

    if (sRunsEnemiesForOthers) {
        // The enemy goes after the nearest player.
        const RemoteTarget* nearest = nullptr;
        f32 nearestSq = actor->xyzDistToPlayerSq;
        for (const RemoteTarget& target : sRemoteTargets) {
            f32 distSq = DistSqXZ(actor->world.pos, target.pos) + SQ(target.pos.y - actor->world.pos.y);
            if (target.sameRoom && !target.frozen && distSq < nearestSq) {
                nearest = &target;
                nearestSq = distSq;
            }
        }

        if (actor->id == ACTOR_EN_DG) {
            if (!TargetNearestDeku(actor)) {
                sEnemyTargets.erase(actor);
            }
            return true;
        }

        if (!canTarget || nearest == nullptr) {
            sEnemyTargets.erase(actor);
            return true;
        }

        sEnemyTargets[actor] = nearest->clientId;
        actor->xzDistToPlayer = std::sqrt(DistSqXZ(actor->world.pos, nearest->pos));
        actor->playerHeightRel = nearest->pos.y - actor->world.pos.y;
        actor->xyzDistToPlayerSq = nearestSq;
        actor->yawTowardsPlayer = Math_Vec3f_Yaw(&actor->world.pos, (Vec3f*)&nearest->pos);
        sUpdateTarget = MMOnline_IsPuppetActor(nearest->puppet) ? nearest->puppet : nullptr;
        return true;
    }

    auto it = sFollowedEnemies.find(actor);
    if (it == sFollowedEnemies.end() || it->second.id != actor->id) {
        return true;
    }

    // This machine runs it (RunsGrabberHere): its own player and distances.
    if (sOwnCarried.count(actor) != 0) {
        return true;
    }

    FollowedEnemy& followed = it->second;
    followed.wasHit = ActorSync::HasPendingHit(actor);
    followed.actionBefore = ActorSync::CurrentAction(actor);

    // A block can throw it back, and only this copy knows of it. The flag can stay
    // on for longer than the update that reacts to it.
    static std::set<Actor*> sBounced;
    if (!ActorSync::HasBounced(actor)) {
        sBounced.erase(actor);
    } else if (sBounced.insert(actor).second) {
        followed.wasHit = true;
    }

    // The AI of this copy must react to the same player as the room master's
    // copy. With its own distance it would start other actions, with their
    // sounds and projectiles, that the next packet then cancels.
    // When the enemy is after this player, the local distance is the right one.
    if (followed.state.hasTarget && followed.state.targetClientId != ownClientId && !OffersInteraction(actor) &&
        sLocalHitUntilMs.find(actor) == sLocalHitUntilMs.end()) {
        if (canTarget) {
            for (const RemoteTarget& target : sRemoteTargets) {
                if (target.clientId == followed.state.targetClientId && MMOnline_IsPuppetActor(target.puppet)) {
                    sUpdateTarget = target.puppet;
                }
            }
        }
        actor->xzDistToPlayer = followed.state.xzDistToPlayer;
        actor->playerHeightRel = followed.state.playerHeightRel;
        actor->yawTowardsPlayer = followed.state.yawTowardsPlayer;
        actor->xyzDistToPlayerSq = SQ(actor->xzDistToPlayer) + SQ(actor->playerHeightRel);
    }
    return true;
}

void MMOnline::AfterActorUpdate(Actor* actor) {
    EndGuestEntrance();
    if (auto guest = sGuests.find(actor); guest != sGuests.end()) {
        guest->second.started = guest->second.started || ActorSync::HasSkeleton(actor);
        return;
    }
    if (isConnected) {
        EnvironmentSync::After(actor);
        if (EnvironmentSync::GuardLocked(actor)) {
            sFollowedNpcs.erase(actor);
            sGuardLooks.erase(actor);
            return;
        }
    }
    // The actor may have killed itself in its update.
    if (actor->update == nullptr) {
        return;
    }

    // More players push this block the same way: it takes more steps this frame,
    // as many as its speed says. The cap in AddRemotePushes keeps it slow enough.
    if (actor == sSpedBlock) {
        sSpedBlock = nullptr;
        f32& steps = sBlockExtraSteps[actor];
        if (sBlockSpeed > 1.0f && HasMovedThisFrame(actor)) {
            steps += sBlockSpeed - 1.0f;
            while (steps >= 1.0f && actor->update != nullptr) {
                steps -= 1.0f;
                actor->update(actor, gPlayState);
            }
        } else {
            steps = 0.0f;
        }
        return;
    }

    if (actor->category == ACTORCAT_NPC) {
        // It just started, but for the others it is further. It goes on from there at once: Kotake
        // would start her cutscene again, and the others would join it.
        if (actor == sStartingNpc) {
            sStartingNpc = nullptr;
            MMOnlineEnemyState* state = ActorSync::HasSkeleton(actor) ? FindActiveForOthers(actor) : nullptr;
            if (state != nullptr) {
                ApplyNpcState(actor, *state, state->pos);
            }
        }
        auto it = sFollowedNpcs.find(actor);
        if (it != sFollowedNpcs.end() && it->second.id == actor->id) {
            // A guard can start to deal with this player in the update. From now on
            // it is this machine's, and the others draw it.
            if (IsGuard(actor) && GuardBusyWithLocal(actor)) {
                sFollowedNpcs.erase(it);
                return;
            }
            // A conversation can start in the update.
            if (!IsBusyWithLocalPlayer(actor) && !IsOwnCarried(actor) && !RunsForLocalScene(actor)) {
                it->second.posed = it->second.state.fresh || sNpcAiSynced.find(actor) == sNpcAiSynced.end();
                ApplyNpcState(actor, it->second.state, actor->prevPos);
            }
            it->second.updated = true;
        }
        return;
    }

    if (!MMOnline_IsSyncedEnemy(actor) && actor->category != ACTORCAT_PROP && !IsTalkingGibdo(actor)) {
        return;
    }

    auto it = sFollowedEnemies.find(actor);
    if (it == sFollowedEnemies.end() || it->second.id != actor->id) {
        // It noticed this player.
        if (IsTalkingGibdo(actor) && isConnected && !sWasGibdoActive && EnTalkGibud_IsActive((EnTalkGibud*)actor)) {
            ClaimGibdo(actor);
        }
        return;
    }

    // The player can pick it up or talk to it in this update.
    if (IsOwnCarried(actor) || IsTalkingTo(actor) || IsTradingGibdo(actor)) {
        return;
    }
    // It noticed this player while it stood with another one.
    if (IsTalkingGibdo(actor) && !it->second.state.behavior.valid && EnTalkGibud_IsActive((EnTalkGibud*)actor)) {
        ClaimGibdo(actor);
        return;
    }

    FollowedEnemy& followed = it->second;
    followed.updated = true;
    if (sReportedHit == actor) {
        followed.wasHit = true;
    } else if (ActorSync::ReportsHits(actor)) {
        followed.wasHit = false;
    } else if (ActorSync::CurrentAction(actor) == followed.actionBefore) {
        // It did not react. This copy can be older than what another player did to
        // it, so the room master must not go back to it.
        followed.wasHit = false;
    }

    if (followed.carried || actor->category == ACTORCAT_PROP) {
        followed.posed = true;
        ApplyEnemyState(actor, followed.state, actor->prevPos);
        return;
    }

    // The local player hit this copy. Show the reaction, and tell the room
    // master about it.
    auto synced = sEnemySyncedHealth.find(actor);
    bool damaged = synced != sEnemySyncedHealth.end() && actor->colChkInfo.health < synced->second;
    if (damaged || followed.wasHit) {
        sLocalHitUntilMs[actor] = NowMs() + LOCAL_HIT_MS;
        if (damaged && actor->colChkInfo.health == 0) {
            sLocalKills.insert(actor);
        }
        SendPacket_EnemyHit(actor, actor->colChkInfo.health, followed.wasHit);
    }

    // The hit started a cutscene, or other health for the next half of the fight.
    if (BossSync::IsMiniboss(actor) && BossSync::Stage(actor) != BOSS_STAGE_NONE) {
        sEnemySyncedHealth[actor] = actor->colChkInfo.health;
        return;
    }

    SyncEnemyHealth(actor, followed.state);
    if (sLocalHitUntilMs.find(actor) != sLocalHitUntilMs.end()) {
        return;
    }

    followed.posed = followed.state.fresh || !followed.state.behavior.valid;
    ApplyEnemyState(actor, followed.state, actor->prevPos);
}

void MMOnline::SendPacket_EnemyDeath(Actor* actor, int part) {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || actor == nullptr) {
        return;
    }

    if (!MMOnline_IsSyncedEnemy(actor)) {
        return;
    }

    // Only the room master reports a death. A follower reports its hits to the
    // room master through ENEMY_HIT.
    if (ownClientId == 0 || sApplyingRemoteDeath || !IsEnemyRoomMaster()) {
        return;
    }

    // The spawn point names the enemy, so every client kills the same one.
    auto home = sEnemyHome.find(actor);
    if (home == sEnemyHome.end()) {
        return;
    }

    nlohmann::json payload;
    payload["type"] = ENEMY_DEATH;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)BossSync::SyncParams(actor);
    payload["homeX"] = home->second.pos.x;
    payload["homeZ"] = home->second.pos.z;
    if (part >= 0) {
        payload["part"] = part;
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy death sent: id {} home {:.0f} at ({:.0f},{:.0f},{:.0f})", actor->id,
                  home->second.pos.x, actor->world.pos.x, actor->world.pos.y, actor->world.pos.z);
    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_EnemyHit(Actor* actor, u8 health, bool force) {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr || actor == nullptr) {
        return;
    }

    if (!MMOnline_IsSyncedEnemy(actor)) {
        return;
    }

    // Only a follower reports a hit. The room master owns the health and the
    // death of every enemy.
    if (ownClientId == 0 || sApplyingRemoteDeath || IsEnemyRoomMaster()) {
        return;
    }

    // Report only a lower health. A despawn kills the local actor without a
    // hit, so its health is not lower and no packet goes out.
    auto healthIt = sEnemySyncedHealth.find(actor);
    if (healthIt == sEnemySyncedHealth.end() || (healthIt->second <= health && !force)) {
        return;
    }
    healthIt->second = std::min(healthIt->second, health);

    auto home = sEnemyHome.find(actor);
    if (home == sEnemyHome.end()) {
        return;
    }

    nlohmann::json payload;
    payload["type"] = ENEMY_HIT;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)BossSync::SyncParams(actor);
    payload["homeX"] = home->second.pos.x;
    payload["homeY"] = home->second.pos.y;
    payload["homeZ"] = home->second.pos.z;
    payload["health"] = (int)health;
    if (sReportedPartActor == actor) {
        payload["part"] = sReportedPart;
    }
    // The reaction of this copy. An actor that is already gone has none.
    if (actor->update != nullptr) {
        payload["table"] = ActorSync::TableId();
        payload["state"] = EnemyToJson(actor, home->second.pos);
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy hit sent: id {} home {:.0f} health {}", actor->id, home->second.pos.x, (int)health);
    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_PropHit(Actor* actor, u32 dmgFlags) {
    if (!isConnected || !IsSaveLoaded() || ownClientId == 0 || !HasOtherPlayerInScene()) {
        return;
    }

    // The server only passes on the types it knows, so this goes out as a hit on
    // an enemy with a mark.
    const Vec3f& home = HomeOf(actor);
    nlohmann::json payload;
    payload["type"] = ENEMY_HIT;
    payload["prop"] = true;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)actor->params;
    payload["home"] = Vec3fToJson(home);
    payload["dmgFlags"] = dmgFlags;
    MMO_DEBUG_LOG("[MMOnline] Prop hit sent: id {} home ({:.0f},{:.0f}) damage 0x{:X}", actor->id, home.x, home.z,
                  dmgFlags);
    SendJsonToRemote(payload);
}

void MMOnline::SendPacket_RescueHit(Actor* actor, const ActorSync::RescueHit& hit) {
    auto home = sEnemyHome.find(actor);
    if (!isConnected || !IsSaveLoaded() || ownClientId == 0 || home == sEnemyHome.end()) {
        return;
    }
    // The server only passes on the types it knows, so this goes out as a hit on
    // an enemy with a mark. The room master does not apply it.
    nlohmann::json payload;
    payload["type"] = ENEMY_HIT;
    payload["rescue"] = true;
    payload["clientId"] = ownClientId;
    payload["sceneNum"] = (int)gPlayState->sceneId;
    payload["roomNum"] = (int)gPlayState->roomCtx.curRoom.num;
    payload["id"] = (int)actor->id;
    payload["params"] = (int)BossSync::SyncParams(actor);
    payload["home"] = Vec3fToJson(home->second.pos);
    payload["collider"] = hit.collider;
    payload["element"] = hit.element;
    payload["dmgFlags"] = hit.dmgFlags;
    payload["damage"] = (int)hit.damage;
    payload["effect"] = (int)hit.damageEffect;
    MMO_DEBUG_LOG("[MMOnline] Rescue hit sent: id {} damage {} effect {} flags 0x{:X}", actor->id, (int)hit.damage,
                  (int)hit.damageEffect, hit.dmgFlags);
    SendJsonToRemote(payload);
}

void MMOnline::HandlePacket_RescueHit(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    Vec3f home;
    if (clientId == 0 || clientId == ownClientId || !SameRoom(payload) || !JsonVec3(payload, "home", home)) {
        return;
    }
    s16 id = (s16)payload.value("id", -1);
    Actor* actor = FindEnemyByHome(id, (s16)payload.value("params", 0), home);
    // Only the machine of the player that it holds runs it. The ruins of the Twinmold
    // arena break on the machine of the room master.
    if (actor == nullptr || !(HoldsLocalPlayer(actor) || (actor->id == ACTOR_EN_TANRON5 && IsEnemyRoomMaster()))) {
        return;
    }
    PendingRescue& pending = sPendingRescues[actor];
    pending.clientId = clientId;
    pending.hit.collider = payload.value("collider", 0);
    pending.hit.element = payload.value("element", 0);
    pending.hit.dmgFlags = payload.value("dmgFlags", 0u);
    pending.hit.damage = (u8)std::clamp(payload.value("damage", 0), 0, 255);
    pending.hit.damageEffect = (u8)std::clamp(payload.value("effect", 0), 0, 255);
}

void MMOnline::HandlePacket_PropHit(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    Vec3f home;
    if (clientId == 0 || clientId == ownClientId || !JsonVec3(payload, "home", home) ||
        payload.value("sceneNum", -1) != (int)gPlayState->sceneId) {
        return;
    }

    s16 id = (s16)payload.value("id", -1);
    if (PropTable_Find(id) == nullptr) {
        return;
    }
    Actor* actor = FindSyncedByHome(id, (s16)payload.value("params", 0), home);
    if (actor == nullptr || actor->category != ACTORCAT_PROP || actor->init != nullptr) {
        return;
    }
    ColliderElement* element = PropColliderElement(actor);
    if (element == nullptr) {
        return;
    }

    // The next update of the prop sees this like a hit of the local player.
    ColliderElement& hit = sRemoteHits[sNextRemoteHit++ % ARRAY_COUNT(sRemoteHits)];
    hit.atDmgInfo.dmgFlags = payload.value("dmgFlags", 0u);
    element->acHitElem = &hit;
    PropCollider(actor)->acFlags |= AC_HIT;
    if (PropTable_Find(id)->hasCutscene) {
        // Without a cutscene the game lets it break at once. It must do that to its end
        // while the player looks away too.
        actor->csId = CS_ID_NONE;
        actor->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
    }

    RemoteProp& prop = sRemoteProps.try_emplace(actor).first->second;
    prop.id = actor->id;
    prop.awakeUntilMs = std::max(prop.awakeUntilMs, NowMs() + 500);
    MMO_DEBUG_LOG("[MMOnline] Prop hit: client {} id {} home ({:.0f},{:.0f})", clientId, id, home.x, home.z);
}

void MMOnline::HandlePacket_EnemyHit(nlohmann::json& payload) {
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }

    if (payload.contains("environment")) {
        if (SameRoom(payload)) {
            EnvironmentSync::ReadEvent(payload.at("environment"), payload.value("clientId", 0u));
        }
        return;
    }

    if (payload.contains("grass")) {
        if (SameRoom(payload)) {
            KeatonGrass::ReadHit(payload, payload.value("clientId", 0u));
        }
        return;
    }

    if (payload.value("prop", false)) {
        HandlePacket_PropHit(payload);
        return;
    }

    if (payload.value("rescue", false)) {
        HandlePacket_RescueHit(payload);
        return;
    }

    // Only the room master applies hits.
    if (!IsEnemyRoomMaster()) {
        return;
    }

    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId) {
        return;
    }

    if (!SameRoom(payload)) {
        return;
    }

    s16 id = (s16)IntOf(payload.contains("id") ? payload["id"] : nlohmann::json(), -1);
    s16 params = (s16)IntOf(payload.contains("params") ? payload["params"] : nlohmann::json(), 0);
    if (id < 0 || !payload.contains("homeX") || !payload.contains("homeZ") || !payload.contains("health")) {
        return;
    }

    Vec3f home;
    home.x = payload["homeX"].is_number() ? payload["homeX"].get<f32>() : 0.0f;
    home.y = (payload.contains("homeY") && payload["homeY"].is_number()) ? payload["homeY"].get<f32>() : 0.0f;
    home.z = payload["homeZ"].is_number() ? payload["homeZ"].get<f32>() : 0.0f;

    int health = IntOf(payload["health"], 0);
    if (health < 0) {
        health = 0;
    }
    if (health > 255) {
        health = 255;
    }

    Actor* actor = FindEnemyByHome(id, params, home);
    if (actor == nullptr) {
        return;
    }

    // A gold Skulltula dies by its own code on every machine (EnvironmentSync).
    if (EnvironmentSync::KillSpider(actor, health == 0)) {
        return;
    }

    // This copy is already in the cutscene that comes after the hit.
    if (BossSync::IsMiniboss(actor) && BossSync::Stage(actor) != BOSS_STAGE_NONE) {
        return;
    }

    // A Bio Deku Baba loses its head here, and then on the other machines.
    if (actor->id == ACTOR_BOSS_05 && payload.contains("part")) {
        MMO_DEBUG_LOG("[MMOnline] Enemy part hit: client {} id {} reaction {}", clientId, id,
                      IntOf(payload["part"], 0));
        Boss05_RemoveHead(actor, gPlayState, IntOf(payload["part"], 0));
        return;
    }

    if ((int)actor->colChkInfo.health > health) {
        actor->colChkInfo.health = (u8)health;
    }

    // A boss dies by its own cutscene, see BossSync::Update. In a cutscene it does
    // not react.
    if (BossSync::IsBoss(actor)) {
        MMOnlineEnemyState reaction;
        if (actor->colChkInfo.health != 0 && BossSync::Stage(actor) == BOSS_STAGE_NONE &&
            payload.value("table", 0u) == ActorSync::TableId() && payload.contains("state") &&
            EnemyFromJson(payload["state"], true, reaction) && reaction.id == id && reaction.behavior.valid) {
            ApplyEnemyAction(actor, reaction);
        }
        MMO_DEBUG_LOG("[MMOnline] Boss hit: client {} health {}", clientId, (int)actor->colChkInfo.health);
        return;
    }

    // Take over the reaction, so the enemy flinches, is stunned or plays its
    // death here too. After that the local AI goes on with it and drops the
    // item.
    MMOnlineEnemyState state;
    bool sameTable = payload.value("table", 0u) == ActorSync::TableId();
    bool reacts = sameTable && payload.contains("state") && EnemyFromJson(payload["state"], true, state) &&
                  state.id == id && state.behavior.valid && ApplyEnemyAction(actor, state);

    if (actor->colChkInfo.health == 0 && !reacts && !BossSync::IsMinion(actor)) {
        MMO_DEBUG_LOG("[MMOnline] Enemy hit: client {} killed id {} home {:.0f}", clientId, id, home.x);
        Actor_Kill(actor);
    } else if (!reacts) {
        Actor_SetColorFilter(actor, COLORFILTER_COLORFLAG_RED, 255, COLORFILTER_BUFFLAG_OPA, 8);
    }
}

void MMOnline::HandlePacket_EnemyDeath(nlohmann::json& payload) {
    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId || gPlayState == nullptr) {
        return;
    }

    // Only the room master reports a death.
    uint32_t master = RoomAuthorityClientId();
    if (master == 0 || master == ownClientId || clientId != master) {
        return;
    }

    if (!SameRoom(payload)) {
        return;
    }

    s16 id = (s16)IntOf(payload.contains("id") ? payload["id"] : nlohmann::json(), -1);
    s16 params = (s16)IntOf(payload.contains("params") ? payload["params"] : nlohmann::json(), 0);
    if (id < 0 || !payload.contains("homeX") || !payload.contains("homeZ")) {
        return;
    }

    Vec3f home;
    home.x = payload["homeX"].is_number() ? payload["homeX"].get<f32>() : 0.0f;
    home.z = payload["homeZ"].is_number() ? payload["homeZ"].get<f32>() : 0.0f;

    Actor* actor = FindEnemyByHome(id, params, home);
    if (actor == nullptr || BossSync::IsBoss(actor) || BossSync::IsMinion(actor)) {
        return;
    }
    if (actor->id == ACTOR_BOSS_05) {
        if (payload.contains("part")) {
            MMO_DEBUG_LOG("[MMOnline] Enemy part gone: client {} id {} home {:.0f} reaction {}", clientId, id, home.x,
                          IntOf(payload["part"], 0));
            Boss05_RemoveHead(actor, gPlayState, IntOf(payload["part"], 0));
            return;
        }
        // The falling head goes away when it lands, and the walking head of this
        // machine comes from it.
        if (Boss05_IsFallingHead(actor->params)) {
            return;
        }
    }

    MMO_DEBUG_LOG("[MMOnline] Enemy death: client {} killed id {} home {:.0f} at ({:.0f},{:.0f},{:.0f})", clientId, id,
                  home.x, actor->world.pos.x, actor->world.pos.y, actor->world.pos.z);
    if (sLocalKills.find(actor) != sLocalKills.end() || EnvironmentSync::KillSpider(actor, true)) {
        return;
    }
    sApplyingRemoteDeath = true;
    Actor_Kill(actor);
    sApplyingRemoteDeath = false;
}

void MMOnline::HandlePacket_EnemySpawn(nlohmann::json& payload) {
    if (!isConnected || !IsSaveLoaded() || gPlayState == nullptr) {
        return;
    }

    uint32_t clientId = payload.value("clientId", 0u);
    if (clientId == 0 || clientId == ownClientId) {
        return;
    }

    // Only the room master creates enemies.
    uint32_t master = RoomAuthorityClientId();
    if (master == 0 || master == ownClientId || clientId != master) {
        return;
    }

    if (!SameRoom(payload)) {
        return;
    }

    // A new actor in the middle of a cutscene can break the scene change.
    if (gPlayState->csCtx.state != CS_STATE_IDLE) {
        return;
    }

    // The scene is about to place its actors here. The room master sends this again.
    if (gPlayState->numSetupActors > 0) {
        return;
    }

    s16 id = (s16)IntOf(payload.contains("id") ? payload["id"] : nlohmann::json(), -1);
    if (id <= 0 || id >= ACTOR_ID_MAX) {
        return;
    }

    s16 params = (s16)IntOf(payload.contains("params") ? payload["params"] : nlohmann::json(), 0);

    if (BossSync::IsNeverSpawned(id, params)) {
        return;
    }

    // The home position is the spawn point. Use the world position when the
    // sender did not send a home position.
    Vec3f home;
    if (!JsonVec3(payload, "home", home) && !JsonVec3(payload, "pos", home)) {
        return;
    }

    // The scene load already put this enemy here. A gold Skulltula that falls out of a
    // beehive or from behind a painting is still an NPC until it lands.
    int index = IntOf(payload.contains("index") ? payload["index"] : nlohmann::json(), -1);
    if (FindSyncedByHome(id, params, home) != nullptr || FindByListIndex(id, index) != nullptr) {
        return;
    }

    s16 rot[3] = { 0, 0, 0 };
    if (payload.contains("rot") && payload["rot"].is_array() && payload["rot"].size() >= 3) {
        rot[0] = (s16)IntOf(payload["rot"][0], 0);
        rot[1] = (s16)IntOf(payload["rot"][1], 0);
        rot[2] = (s16)IntOf(payload["rot"][2], 0);
    }

    Actor* actor =
        Actor_Spawn(&gPlayState->actorCtx, gPlayState, id, home.x, home.y, home.z, rot[0], rot[1], rot[2], params);
    if (actor == nullptr) {
        MMO_DEBUG_LOG("[MMOnline] Enemy spawn: client {} id {} did not start", clientId, id);
        return;
    }

    // The spawn point is the home of the actor, so every client gives it the
    // same variant number.
    actor->home.pos = home;
    if (payload.contains("health")) {
        actor->colChkInfo.health = (u8)IntOf(payload["health"], actor->colChkInfo.health);
    }

    // This machine has the actor now, so it must not report it back. Save the
    // spawn point too, or a repeated spawn of the same enemy would make a
    // second actor and the death packet would not find this one.
    sEnemyHome[actor] = EnemyHome{ actor->id, actor->params, home };
    sSpawnSentMs[actor] = NowMs();
    SetActorListIndex(actor, (s16)std::clamp(index, -1, 255));
    sSpawnedCopies[actor] = SpawnedCopy{ actor->id, params, index, home };

    MMO_DEBUG_LOG("[MMOnline] Enemy spawn: client {} id {} at ({:.0f},{:.0f},{:.0f})", clientId, id, home.x, home.y,
                  home.z);
}

void MMOnline::DebugKillNearbyEnemies() {
    if (gPlayState == nullptr || !IsSaveLoaded() || !HasOtherPlayerInScene()) {
        return;
    }

    // Give the follower time to receive and show the enemy state first.
    static int64_t sKillAtMs = 0;
    if (sKillAtMs == 0) {
        sKillAtMs = NowMs() + 8000;
        return;
    }
    if (NowMs() < sKillAtMs) {
        return;
    }

    Player* local = GET_PLAYER(gPlayState);
    if (local == nullptr) {
        return;
    }

    sKillAtMs = 0;

    constexpr f32 MAX_DIST_SQ = 2000.0f * 2000.0f;
    uint32_t killed = 0;

    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr) {
            continue;
        }

        f32 dx = actor->world.pos.x - local->actor.world.pos.x;
        f32 dz = actor->world.pos.z - local->actor.world.pos.z;
        if ((dx * dx) + (dz * dz) > MAX_DIST_SQ) {
            continue;
        }

        // A follower reports the lethal hit after the actor is gone, without
        // transmitting a live AI state as its death reaction.
        Actor_Kill(actor);
        if (!IsEnemyRoomMaster())
            SendPacket_EnemyHit(actor, 0, true);
        killed++;
    }

    if (killed != 0) {
        MMO_DEBUG_LOG("[MMOnline] Debug kill: killed {} enemies", killed);
        CVarSetInteger(MMOnlineCVar::DebugKillEnemies, 0);
    }
}

void MMOnline::BeforeActorDraw(Actor* actor) {
    RestoreGuardDraw();
    if (!isConnected || gPlayState == nullptr || !IsGuard(actor)) {
        return;
    }
    sGuardDrawnAt[actor] = { actor->world.pos, false };
    if (EnvironmentSync::GuardLocked(actor) || GuardBusyWithLocal(actor)) {
        return;
    }
    auto it = sGuardLooks.find(actor);
    if (it == sGuardLooks.end() || NowMs() - it->second.ms > GUARD_LOOK_MS || it->second.state.id != actor->id) {
        return;
    }
    sGuardDrawnAt[actor] = { it->second.state.pos, true };
    const MMOnlineEnemyState& look = it->second.state;
    size_t size =
        gActorOverlayTable[actor->id].profile != nullptr ? gActorOverlayTable[actor->id].profile->instanceSize : 0;
    if (size < sizeof(Actor)) {
        return;
    }

    sGuardDraw.actor = actor;
    sGuardDraw.placeOnly = false;
    sGuardDraw.bytes.assign((const u8*)actor, (const u8*)actor + size);
    sGuardDraw.pos = actor->world.pos;
    sGuardDraw.worldRot = actor->world.rot;
    sGuardDraw.shapeRot = actor->shape.rot;
    sGuardDraw.yOffset = actor->shape.yOffset;

    actor->world.pos = look.pos;
    actor->world.rot = { look.worldRotX, look.worldRotY, look.worldRotZ };
    actor->shape.rot = { look.shapeRotX, look.shapeRotY, look.shapeRotZ };
    if (std::isfinite(look.shapeYOffset)) {
        actor->shape.yOffset = look.shapeYOffset;
    }
    bool behavior = ActorSync::ApplyBehavior(actor, look.behavior, look.skeletons);
    ActorSync::ApplySkeletons(actor, look.skeletons, behavior);

    // Actor_Draw set the matrix from the place of the guard here.
    Matrix_SetTranslateRotateYXZ(actor->world.pos.x, actor->world.pos.y + (actor->shape.yOffset * actor->scale.y),
                                 actor->world.pos.z, &actor->shape.rot);
    Matrix_Scale(actor->scale.x, actor->scale.y, actor->scale.z, MTXMODE_APPLY);
}

void MMOnline::AfterActorDraw(Actor* actor) {
    if (sGuardDraw.actor != actor || sGuardDraw.placeOnly) {
        return;
    }
    // Everything but the place, which the shadow after this still needs.
    Vec3f pos = actor->world.pos;
    Vec3s worldRot = actor->world.rot;
    Vec3s shapeRot = actor->shape.rot;
    f32 yOffset = actor->shape.yOffset;
    memcpy((void*)actor, sGuardDraw.bytes.data(), sGuardDraw.bytes.size());
    actor->world.pos = pos;
    actor->world.rot = worldRot;
    actor->shape.rot = shapeRot;
    actor->shape.yOffset = yOffset;
    sGuardDraw.placeOnly = true;
}

void MMOnline::ForgetGuardDraw(Actor* actor) {
    if (sGuardDraw.actor == actor) {
        sGuardDraw.actor = nullptr;
    }
    sGuardLooks.erase(actor);
    sBlockExtraSteps.erase(actor);
    sFollowedBlocksMs.erase(actor);
    sSwarmCopies.erase(actor);
    sLocalPushStartMs.erase(actor);
    sGuardDrawnAt.erase(actor);
}

void MMOnline::DebugBlockStep() {
    constexpr int64_t PLACE_AFTER_MS = 6000;
    constexpr int64_t PUSH_AFTER_MS = 10000;
    constexpr int64_t PUSH_MS = 3000;
    constexpr int64_t RESET_AFTER_MS = 20000;
    constexpr f32 IN_FRONT = 120.0f;
    static int64_t sStartMs = 0;
    static int64_t sNextLogMs = 0;
    static Actor* sBlock = nullptr;
    static bool sReset = false;
    if (gPlayState == nullptr || !IsSaveLoaded() || !HasOtherPlayerInScene()) {
        return;
    }
    MMOnline_AddObjectForTest(gPlayState, GAMEPLAY_DANGEON_KEEP);
    int64_t now = NowMs();
    if (sStartMs == 0) {
        sStartMs = now;
    }
    Player* player = GET_PLAYER(gPlayState);
    // The same spot on both machines: in front of where the test puts the players.
    Vec3f spot = { 149.0f, 0.0f, 303.0f + IN_FRONT };
    if (sBlock == nullptr && now - sStartMs >= PLACE_AFTER_MS &&
        Object_IsLoaded(&gPlayState->objectCtx, Object_GetSlot(&gPlayState->objectCtx, GAMEPLAY_DANGEON_KEEP))) {
        sBlock = Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_OBJ_OSHIHIKI, spot.x, spot.y, spot.z, 0, 0, 0,
                             (s16)0xFF00);
        MMO_DEBUG_LOG("[MMOnline] Debug block test: placed a push block: {}", sBlock != nullptr);
    }
    if (sBlock == nullptr || sBlock->update == nullptr) {
        return;
    }
    // 1: the follower pushes it away from the players, as the push of a player does.
    // 2: both push it the same way. 3: they push it against each other.
    int mode = CVarGetInteger(MMOnlineCVar::DebugBlockTest, 0);
    bool inWindow = now - sStartMs >= PUSH_AFTER_MS && now - sStartMs < PUSH_AFTER_MS + PUSH_MS;
    bool pushes = inWindow && (mode != 1 || !IsEnemyRoomMaster());
    s16 yaw = (mode == 3 && !IsEnemyRoomMaster()) ? (s16)0x8000 : (s16)0;
    if (now - sStartMs < PUSH_AFTER_MS + PUSH_MS) {
        player->actor.world.rot.y = yaw;
        player->actor.shape.rot.y = yaw;
    }
    if (pushes) {
        DynaPolyActor* dyna = (DynaPolyActor*)sBlock;
        dyna->pushForce = 2.0f;
        dyna->yRotation = yaw;
        player->stateFlags2 |= PLAYER_STATE2_10;
        player->rightHandActor = sBlock;
    } else if (player->rightHandActor == sBlock) {
        player->stateFlags2 &= ~PLAYER_STATE2_10;
        player->rightHandActor = nullptr;
    }
    // A player who comes back has the block at the start again.
    if (mode == 1 && !IsEnemyRoomMaster() && !sReset && now - sStartMs >= RESET_AFTER_MS) {
        sReset = true;
        sBlock->world.pos = spot;
        sBlock->prevPos = spot;
        sBlock->home.pos = spot;
        MMO_DEBUG_LOG("[MMOnline] Debug block test: put the block back at the start");
    }
    if (now >= sNextLogMs) {
        sNextLogMs = now + 1000;
        MMO_DEBUG_LOG("[MMOnline] Debug block test: block at ({:.1f},{:.1f},{:.1f}) moved {:.1f} pushing {} carried {} "
                      "followed {}",
                      sBlock->world.pos.x, sBlock->world.pos.y, sBlock->world.pos.z,
                      Math_Vec3f_DistXYZ(&sBlock->world.pos, &spot), pushes, sOwnCarried.count(sBlock) != 0,
                      IsFollowedBlock(sBlock));
    }
}

void MMOnline::DebugGuardStep() {
    constexpr int64_t PLACE_AFTER_MS = 6000;
    constexpr f32 IN_FRONT = 150.0f;
    constexpr f32 TO_THE_SIDE = 80.0f;
    static int64_t sStartMs = 0;
    static int64_t sNextLogMs = 0;
    static bool sPlaced = false;
    if (gPlayState == nullptr || !IsSaveLoaded() || !HasOtherPlayerInScene()) {
        return;
    }
    Actor* guard = nullptr;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->id == ACTOR_EN_STOP_HEISHI && actor->update != nullptr) {
            guard = actor;
            break;
        }
    }
    if (guard == nullptr) {
        return;
    }
    int64_t now = NowMs();
    if (sStartMs == 0) {
        sStartMs = now;
    }
    Player* player = GET_PLAYER(gPlayState);
    if (!sPlaced && now - sStartMs >= PLACE_AFTER_MS) {
        // The two stand on either side, so a guard that blocks one steps over to them.
        f32 side = IsEnemyRoomMaster() ? TO_THE_SIDE : -TO_THE_SIDE;
        s16 yaw = guard->home.rot.y;
        player->actor.world.pos.x = guard->home.pos.x + Math_SinS(yaw) * IN_FRONT + Math_CosS(yaw) * side;
        player->actor.world.pos.z = guard->home.pos.z + Math_CosS(yaw) * IN_FRONT - Math_SinS(yaw) * side;
        player->actor.world.pos.y = guard->home.pos.y;
        player->actor.prevPos = player->actor.world.pos;
        player->actor.shape.rot.y = player->actor.world.rot.y = player->yaw = (s16)(yaw + 0x8000);
        sPlaced = true;
        MMO_DEBUG_LOG("[MMOnline] Debug guard test: placed form {} in front of the guard at ({:.0f},{:.0f})",
                      (int)player->transformation, guard->home.pos.x, guard->home.pos.z);
    }
    if (now < sNextLogMs || !sPlaced) {
        return;
    }
    sNextLogMs = now + 1000;
    auto drawn = sGuardDrawnAt.find(guard);
    Vec3f at = drawn != sGuardDrawnAt.end() ? drawn->second.first : guard->world.pos;
    MMO_DEBUG_LOG("[MMOnline] Debug guard test: form {} busy {} radius {} local ({:.0f},{:.0f}) drawn ({:.0f},{:.0f}) "
                  "other {} home dist {:.0f} player dist {:.0f} y {:.0f}",
                  (int)player->transformation, GuardBusyWithLocal(guard),
                  (int)((EnStopheishi*)guard)->collider.dim.radius, guard->world.pos.x, guard->world.pos.z, at.x, at.z,
                  drawn != sGuardDrawnAt.end() && drawn->second.second, Math_Vec3f_DistXZ(&at, &guard->home.pos),
                  Math_Vec3f_DistXZ(&player->actor.world.pos, &guard->home.pos),
                  player->actor.world.pos.y - guard->home.pos.y);
}

void MMOnline::RestoreGuards() {
    RestoreGuardDraw();
}

// Test aid: how many of each enemy attack this machine has, to compare between them.
static void LogAttackCounts() {
    static int64_t sNextMs = 0;
    int64_t now = NowMs();
    if (gPlayState == nullptr || now < sNextMs) {
        return;
    }
    sNextMs = now + 1000;
    constexpr s16 ATTACKS[] = { ACTOR_EN_TANRON1, ACTOR_EN_TANRON2,  ACTOR_EN_TANRON3,
                                ACTOR_EN_TANRON5, ACTOR_EN_WIZ_FIRE, ACTOR_EN_ATTACK_NIW };
    int counts[std::size(ATTACKS)] = {};
    for (u8 category : { ACTORCAT_ENEMY, ACTORCAT_BOSS }) {
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            for (size_t i = 0; i < std::size(ATTACKS); i++) {
                counts[i] += (actor->update != nullptr && actor->id == ATTACKS[i]) ? 1 : 0;
            }
        }
    }
    MMO_DEBUG_LOG("[MMOnline] Attack counts: moths {} bubbles {} fish {} ruins {} wizfire {} cuccos {} copies {}",
                  counts[0], counts[1], counts[2], counts[3], counts[4], counts[5], sSwarmCopies.size());
    // The ruins of the Twinmold arena and their hits. The pieces and drops that a hit
    // makes are random, so the counts above can differ where the ruins do not.
    std::map<s16, int> ruins;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first; actor != nullptr; actor = actor->next) {
        if (actor->update != nullptr && IsRuin(actor)) {
            ruins[actor->params] = std::min(((EnTanron5*)actor)->hitCount, RUIN_BROKEN);
        }
    }
    if (!ruins.empty()) {
        std::string list;
        for (const auto& [params, hits] : ruins) {
            list += fmt::format(" {}:{}", params, hits);
        }
        MMO_DEBUG_LOG("[MMOnline] Ruin hits:{}", list);
    }
}

void MMOnline::DebugBossStep() {
    LogAttackCounts();
    constexpr int64_t STEP_MS = 4000;
    static int64_t sNextMs = 0;
    int bits = CVarGetInteger(MMOnlineCVar::DebugBossTest, 0);
    // 4: hit also without another player, to test a player who comes in later.
    bool alone = (bits & 4) != 0;
    if (gPlayState == nullptr || !IsSaveLoaded() || (!alone && !HasOtherPlayerInScene())) {
        return;
    }
    int64_t now = NowMs();
    if (sNextMs == 0) {
        // Give the other player time to come in and get the state.
        sNextMs = now + 10000;
    }
    if (now < sNextMs) {
        return;
    }
    sNextMs = now + STEP_MS;

    bool damage = (bits & 2) != 0;
    BossSync::DebugStep((bits & 1) != 0, damage);
    if (!damage) {
        return;
    }

    // The nearest Bio Deku Baba loses its head, as from a hit of this player.
    Player* player = GET_PLAYER(gPlayState);
    Actor* pad = nullptr;
    f32 padDistSq = SQ(1500.0f);
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr || actor->id != ACTOR_BOSS_05 || !Boss05_HasHead(actor)) {
            continue;
        }
        f32 distSq = DistSqXZ(actor->world.pos, player->actor.world.pos);
        if (distSq < padDistSq) {
            pad = actor;
            padDistSq = distSq;
        }
    }
    if (pad == nullptr) {
        return;
    }
    MMO_DEBUG_LOG("[MMOnline] Debug boss test: hit the head of the Bio Deku Baba at home {:.0f} {:.0f}", HomeOf(pad).x,
                  HomeOf(pad).z);
    // The list of followed actors is only filled while the actors update, so it
    // cannot tell here whether this copy follows the room master.
    if (IsEnemyRoomMaster() || !HasOtherPlayerInScene()) {
        Boss05_RemoveHead(pad, gPlayState, BOSS05_REACTION_DETACH);
    } else {
        // What Boss05_LilyPadWithHead_Move does with a hit on a followed copy.
        MMOnline_NotifyEnemyPartHit(pad, BOSS05_REACTION_DETACH);
        SendPacket_EnemyHit(pad, pad->colChkInfo.health, true);
        sReportedPartActor = nullptr;
    }
}

void MMOnline::DebugEnemyStep() {
    // The test players stand still. A follower makes noise once the enemy is there,
    // as from steps, so that a ReDead wakes up.
    sDebugNoise = false;
    constexpr int64_t SPAWN_AFTER_MS = 8000;
    constexpr f32 SPAWN_DIST = 120.0f;
    static int64_t sStartMs = 0;
    static int64_t sNextLogMs = 0;
    static bool sSpawned = false;

    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }
    s16 id = (s16)CVarGetInteger(MMOnlineCVar::DebugEnemyTest, 0);
    Player* player = GET_PLAYER(gPlayState);
    int64_t now = NowMs();
    LogAttackCounts();

    // Both machines need the object of the enemy: the spawn packet fails without it.
    s16 objectId = OBJECT_UNSET_0;
    if (id > 0 && id < ACTOR_ID_MAX && gActorOverlayTable[id].profile != nullptr) {
        objectId = gActorOverlayTable[id].profile->objectId;
        if (objectId > GAMEPLAY_DANGEON_KEEP) {
            MMOnline_AddObjectForTest(gPlayState, objectId);
        }
    }

    if (now >= sNextLogMs) {
        sNextLogMs = now + 1000;
        Actor* enemy = nullptr;
        for (u8 category : { ACTORCAT_ENEMY, ACTORCAT_BOSS, ACTORCAT_PROP }) {
            for (Actor* actor = gPlayState->actorCtx.actorLists[category].first;
                 actor != nullptr && id > 0 && enemy == nullptr; actor = actor->next) {
                if (actor->id == id && actor->update != nullptr && !IsSwarmCopy(actor)) {
                    enemy = actor;
                }
            }
        }
        sDebugEnemyNear = enemy != nullptr;
        EnHorse* epona = OwnEpona(player);
        MMO_DEBUG_LOG("[MMOnline] Debug enemy test: state master {} grabbed {} parent {} cs {} enemy {} dist {:.0f} "
                      "riding {} epona {} puppetHorse {}",
                      IsEnemyRoomMaster(), (player->stateFlags2 & PLAYER_STATE2_80) != 0,
                      player->actor.parent != nullptr ? (int)player->actor.parent->id : -1, (int)player->csAction,
                      enemy != nullptr, enemy != nullptr ? Actor_WorldDistXYZToActor(enemy, &player->actor) : -1.0f,
                      player->rideActor != nullptr, epona != nullptr, MMOnline_DebugPuppetHorses());
    }

    if (id <= 0 || !HasOtherPlayerInScene()) {
        return;
    }
    sDebugNoise = sDebugEnemyNear && !IsEnemyRoomMaster();

    // A rescue: a bomb of this player goes off at the enemy that holds the other one.
    int rescueTest = CVarGetInteger(MMOnlineCVar::DebugRescueTest, 0);
    if (rescueTest > 0 && IsEnemyRoomMaster()) {
        const int64_t HELD_BEFORE_MS = rescueTest * 100;
        constexpr int64_t BOMB_REPEAT_MS = 3000;
        constexpr int MAX_BOMBS = 3;
        static int64_t sHeldSinceMs = 0;
        static int64_t sNextBombMs = 0;
        static int sBombs = 0;
        Actor* holder = nullptr;
        for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].first; actor != nullptr;
             actor = actor->next) {
            if (actor->id == id && actor->update != nullptr && sLoggedOtherHolds.count(actor) != 0) {
                holder = actor;
            }
        }
        if (holder == nullptr) {
            sHeldSinceMs = 0;
        } else if (sHeldSinceMs == 0) {
            sHeldSinceMs = now;
        } else if (now - sHeldSinceMs >= HELD_BEFORE_MS && now >= sNextBombMs && sBombs < MAX_BOMBS) {
            sNextBombMs = now + BOMB_REPEAT_MS;
            sBombs++;
            Actor* bomb = Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_EN_BOM, holder->world.pos.x,
                                      holder->world.pos.y + 20.0f, holder->world.pos.z, 0, 0, 0, BOMB_TYPE_BODY);
            if (bomb != nullptr) {
                ((EnBom*)bomb)->timer = 1;
            }
            MMO_DEBUG_LOG("[MMOnline] Debug enemy test: bomb {} at enemy {} that holds another player: {}", sBombs,
                          holder->id, bomb != nullptr);
        }
    }

    if (sStartMs == 0) {
        sStartMs = now;
    }
    // Every machine places it, as a scene would.
    static Actor* sPlaced = nullptr;
    if (CVarGetInteger(MMOnlineCVar::DebugEnemyEverywhere, 0) != 0) {
        constexpr int64_t RAGE_AFTER_MS = 12000;
        if (!sSpawned && now - sStartMs >= SPAWN_AFTER_MS &&
            (objectId <= GAMEPLAY_DANGEON_KEEP ||
             Object_IsLoaded(&gPlayState->objectCtx, Object_GetSlot(&gPlayState->objectCtx, objectId)))) {
            sSpawned = true;
            // A Wizrobe looks for its platforms forever when it has fewer than two.
            if (id == ACTOR_EN_WIZ) {
                constexpr f32 PLATFORMS[][2] = { { -150.0f, 0.0f }, { 150.0f, 0.0f }, { 0.0f, 200.0f } };
                for (const auto& offset : PLATFORMS) {
                    Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_EN_WIZ_BROCK,
                                CVarGetInteger(MMOnlineCVar::DebugEnemySpotX, 0) + offset[0], player->actor.world.pos.y,
                                CVarGetInteger(MMOnlineCVar::DebugEnemySpotZ, 0) + offset[1], 0, 0, 0, 0);
                }
            }
            sPlaced = Actor_Spawn(&gPlayState->actorCtx, gPlayState, id,
                                  (f32)CVarGetInteger(MMOnlineCVar::DebugEnemySpotX, 0), player->actor.world.pos.y,
                                  (f32)CVarGetInteger(MMOnlineCVar::DebugEnemySpotZ, 0), 0, 0, 0,
                                  (s16)CVarGetInteger(MMOnlineCVar::DebugEnemyParams, 0));
            MMO_DEBUG_LOG("[MMOnline] Debug enemy test: placed {} on this machine: {}", id, sPlaced != nullptr);
        }
        // A placed miniboss has no intro cutscene to end its intro.
        static bool sSkipped = false;
        if (!sSkipped && sPlaced != nullptr && sPlaced->update != nullptr && sPlaced->init == nullptr) {
            s32 stage = BossSync::Stage(sPlaced);
            if (stage == BOSS_STAGE_INTRO_WAIT || stage == BOSS_STAGE_INTRO) {
                sSkipped = true;
                BossSync::SkipIntro(sPlaced);
                MMO_DEBUG_LOG("[MMOnline] Debug enemy test: skipped the intro of {}", sPlaced->id);
            }
        }
        // The follower hurts its Cucco, as its player would with the sword.
        if (CVarGetInteger(MMOnlineCVar::DebugEnemyRage, 0) != 0 && !IsEnemyRoomMaster() && sPlaced != nullptr &&
            sPlaced->update != nullptr && sPlaced->id == ACTOR_EN_NIW && now - sStartMs >= RAGE_AFTER_MS) {
            EnNiw* cucco = (EnNiw*)sPlaced;
            if (!cucco->isStormActive && cucco->iframeTimer == 0) {
                cucco->collider.base.acFlags |= AC_HIT;
            }
        }
        return;
    }

    if (sSpawned || now - sStartMs < SPAWN_AFTER_MS || !IsEnemyRoomMaster() ||
        CVarGetInteger(MMOnlineCVar::DebugEnemyNatural, 0) != 0) {
        return;
    }
    if (objectId > GAMEPLAY_DANGEON_KEEP) {
        s32 slot = Object_GetSlot(&gPlayState->objectCtx, objectId);
        if (slot <= OBJECT_SLOT_NONE || !Object_IsLoaded(&gPlayState->objectCtx, slot)) {
            return;
        }
    }
    for (auto& [clientId, client] : clients) {
        if (client.self || clientId == ownClientId || !client.online || client.sceneNum != gPlayState->sceneId ||
            client.puppet == nullptr || !MMOnline_IsPuppetActor(client.puppet)) {
            continue;
        }
        Actor* puppet = client.puppet;
        s16 yaw = puppet->shape.rot.y;
        f32 x = puppet->world.pos.x + Math_SinS(yaw) * SPAWN_DIST;
        f32 z = puppet->world.pos.z + Math_CosS(yaw) * SPAWN_DIST;
        s16 params = (s16)CVarGetInteger(MMOnlineCVar::DebugEnemyParams, 0);
        Actor* spawned = Actor_Spawn(&gPlayState->actorCtx, gPlayState, id, x, puppet->world.pos.y, z, 0,
                                     (s16)(yaw + 0x8000), 0, params);
        MMO_DEBUG_LOG("[MMOnline] Debug enemy test: spawned {} params {} in front of client {}: {}", id, params,
                      clientId, spawned != nullptr);
        sSpawned = true;
        return;
    }
}

// Test aid: the next frame reads a press of A (MMOnline.cpp).
bool gMMOnlineDebugPressA = false;

// DebugTalkTest 4: the player talks to the mayor and presses A through the text.
static void DebugMayorStep(int64_t now, s16 talkId) {
    constexpr int64_t PRESS_MS = 400;
    constexpr int64_t OVER_MS = 3000;
    static bool sTalked = false;
    static bool sOver = false;
    static int64_t sNextPressMs = 0;
    static int64_t sFreeSinceMs = 0;
    static int64_t sNextLogMs = 0;
    Player* player = GET_PLAYER(gPlayState);
    MessageContext* msgCtx = &gPlayState->msgCtx;
    bool busy =
        msgCtx->msgMode != MSGMODE_NONE || Play_InCsMode(gPlayState) || CutsceneManager_GetCurrentCsId() != CS_ID_NONE;

    if (!sTalked) {
        Actor* mayor = nullptr;
        for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr;
             actor = actor->next) {
            if (actor->id == talkId && actor->update != nullptr) {
                mayor = actor;
            }
        }
        if (mayor == nullptr || busy || mayor->xzDistToPlayer > 600.0f) {
            return;
        }
        sTalked = true;
        player->talkActor = mayor;
        player->talkActorDistance = mayor->xzDistToPlayer;
        gPlayState->talkWithPlayer(gPlayState, mayor);
        MMO_DEBUG_LOG("[MMOnline] Debug talk test: talks to the mayor ({})",
                      talkId == ACTOR_EN_DT ? "the mayor" : "Mutoh");
        return;
    }
    if (sOver) {
        return;
    }
    if (busy) {
        sFreeSinceMs = 0;
        if (now >= sNextPressMs) {
            sNextPressMs = now + PRESS_MS;
            gMMOnlineDebugPressA = true;
        }
        if (now >= sNextLogMs) {
            sNextLogMs = now + 1000;
            MMO_DEBUG_LOG("[MMOnline] Debug talk test: meeting text {:#06x} state {} msgMode {} cs {}",
                          msgCtx->currentTextId, (int)Message_GetState(msgCtx), (int)msgCtx->msgMode,
                          (int)CutsceneManager_GetCurrentCsId());
        }
        return;
    }
    if (sFreeSinceMs == 0) {
        sFreeSinceMs = now;
    } else if (now - sFreeSinceMs > OVER_MS) {
        sOver = true;
        MMO_DEBUG_LOG("[MMOnline] Debug talk test: the meeting is over, attended {}",
                      CHECK_WEEKEVENTREG(WEEKEVENTREG_ATTENDED_MAYOR_MEETING) ? 1 : 0);
    }
}

void MMOnline::DebugTalkStep() {
    constexpr int64_t TALK_AFTER_MS = 5000;
    constexpr int64_t CUTSCENE_AFTER_MS = 10000;
    constexpr int64_t CUTSCENE_MS = 6000;
    constexpr f32 TALK_DIST = 400.0f;
    static int64_t sStartMs = 0;
    static int64_t sNextLogMs = 0;
    static int64_t sStopMs = 0;
    static bool sTalked = false;
    static bool sStarted = false;
    static s16 sCsId = CS_ID_NONE;

    if (gPlayState == nullptr || !IsSaveLoaded() || !HasOtherPlayerInScene()) {
        return;
    }
    int bits = CVarGetInteger(MMOnlineCVar::DebugTalkTest, 0);
    Player* player = GET_PLAYER(gPlayState);
    int64_t now = NowMs();
    if (sStartMs == 0) {
        sStartMs = now;
    }

    if (now >= sNextLogMs) {
        sNextLogMs = now + 1000;
        MMO_DEBUG_LOG("[MMOnline] Debug talk test: state talking {} msgMode {} cs {} joined {} csMode {} talkActor {}",
                      (player->stateFlags1 & PLAYER_STATE1_TALKING) != 0, (int)gPlayState->msgCtx.msgMode,
                      (int)CutsceneManager_GetCurrentCsId(), sJoined.clientId, Play_InCsMode(gPlayState) != 0,
                      player->talkActor != nullptr ? (int)player->talkActor->id : -1);
    }

    if ((bits & 12) && now - sStartMs > TALK_AFTER_MS + ((bits & 16) ? 12000 : 0)) {
        DebugMayorStep(now, (bits & 8) ? ACTOR_EN_MUTO : ACTOR_EN_DT);
    }
    if ((bits & 1) && !sTalked && now - sStartMs > TALK_AFTER_MS) {
        Actor* npc = nullptr;
        f32 bestDistSq = SQ(TALK_DIST);
        for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr;
             actor = actor->next) {
            f32 distSq = Math3D_Vec3fDistSq(&actor->world.pos, &player->actor.world.pos);
            if (actor->update != nullptr && (actor->flags & ACTOR_FLAG_ATTENTION_ENABLED) &&
                !MMOnline_IsPuppetActor(actor) && distSq < bestDistSq) {
                npc = actor;
                bestDistSq = distSq;
            }
        }
        if (npc != nullptr && gPlayState->msgCtx.msgMode == MSGMODE_NONE && !Play_InCsMode(gPlayState)) {
            sTalked = true;
            // What the player does when the button to talk is pressed.
            player->talkActor = npc;
            player->talkActorDistance = npc->xzDistToPlayer;
            gPlayState->talkWithPlayer(gPlayState, npc);
            MMO_DEBUG_LOG("[MMOnline] Debug talk test: talks to id {} params {} at {:.0f}", npc->id, npc->params,
                          sqrtf(bestDistSq));
        }
    }

    if ((bits & 2) && !sStarted && now - sStartMs > CUTSCENE_AFTER_MS) {
        sStarted = true;
        for (s16 csId = 0; csId < CutsceneManager_GetSceneCsCount(); csId++) {
            if (IsSceneCutscene(csId) && !IsScriptedCutscene(csId) &&
                CutsceneManager_GetCutsceneEntry(csId)->length != 0) {
                sCsId = csId;
                break;
            }
        }
        if (sCsId == CS_ID_NONE) {
            MMO_DEBUG_LOG("[MMOnline] Debug talk test: the scene has no camera cutscene");
        } else {
            CutsceneManager_StartWithPlayerCs(sCsId, &player->actor);
            sStopMs = now + CUTSCENE_MS;
            MMO_DEBUG_LOG("[MMOnline] Debug talk test: start cutscene {} (now {})", sCsId,
                          (int)CutsceneManager_GetCurrentCsId());
        }
    }
    if (sCsId != CS_ID_NONE && now >= sStopMs) {
        if (CutsceneManager_GetCurrentCsId() == sCsId) {
            CutsceneManager_Stop(sCsId);
            Player_SetCsActionWithHaltedActors(gPlayState, nullptr, PLAYER_CSACTION_END);
        }
        MMO_DEBUG_LOG("[MMOnline] Debug talk test: stop cutscene {}", sCsId);
        sCsId = CS_ID_NONE;
    }
}

// DebugStoryTest 512.
static void DebugHeartStep(bool loaded, bool together) {
    constexpr s32 FLAG = 10;
    static int sStep = 0;
    static int64_t sStepMs = 0;
    static int64_t sNextLogMs = 0;
    static Actor* sPiece = nullptr;
    int64_t now = NowMs();
    auto log = [](const char* when) {
        MMO_DEBUG_LOG("[MMOnline] Debug heart test: {} pieces {} capacity {:#x} flag {}", when,
                      (int)GET_QUEST_HEART_PIECE_COUNT, (int)gSaveContext.save.saveInfo.playerData.healthCapacity,
                      Flags_GetCollectible(gPlayState, FLAG) ? 1 : 0);
    };
    if (!loaded) {
        if (sStep == 2) {
            sStep = 3;
        }
        return;
    }
    Player* player = GET_PLAYER(gPlayState);
    if (sStep == 0 && together) {
        if (sStepMs == 0) {
            sStepMs = now;
        } else if (now - sStepMs > 5000 && !Flags_GetCollectible(gPlayState, FLAG)) {
            log("before the pickup");
            // What the Piece of Heart and the player do when it is taken (z_en_item00.c,
            // then the get item of the player).
            MMOnline_OnPickup(&player->actor, GI_HEART_PIECE, FLAG);
            Flags_SetCollectible(gPlayState, FLAG);
            Item_Give(gPlayState, ITEM_HEART_PIECE);
            sStep = 1;
            sStepMs = now;
        }
    } else if (sStep == 1 && !Flags_GetCollectible(gPlayState, FLAG)) {
        // The player walks into it.
        for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_MISC].first; actor != nullptr;
             actor = actor->next) {
            if (actor == sPiece && actor->update != nullptr) {
                player->actor.world.pos = actor->world.pos;
            }
        }
    } else if (sStep == 1 && gPlayState->msgCtx.msgMode != MSGMODE_NONE) {
        if (now >= sNextLogMs) {
            sNextLogMs = now + 400;
            gMMOnlineDebugPressA = true;
        }
    } else if (sStep == 1 && gPlayState->msgCtx.msgMode == MSGMODE_NONE && !Play_InCsMode(gPlayState)) {
        if (sStepMs != -1) {
            log("picked up");
            sStepMs = -1;
            sNextLogMs = now + 6000;
        } else if (now >= sNextLogMs) {
            log("before the reset");
            sStep = 2;
            STOP_GAMESTATE(gGameState);
            SET_NEXT_GAMESTATE(gGameState, ConsoleLogo_Init, sizeof(ConsoleLogoState));
        }
    } else if (sStep == 3 && now >= sNextLogMs) {
        sNextLogMs = now + 2000;
        log("after the reset");
    }
}

void MMOnline::DebugStoryStep() {
    constexpr int64_t ALONE_AFTER_MS = 5000;
    constexpr int64_t TOGETHER_AFTER_MS = 5000;
    constexpr int64_t LOG_MS = 2000;
    static int64_t sLoadedMs = 0;
    static int64_t sTogetherMs = 0;
    static int64_t sNextLogMs = 0;
    static int sStep = 0;

    if (CVarGetInteger(MMOnlineCVar::DebugStoryTest, 0) & 512) {
        DebugHeartStep(gPlayState != nullptr && IsSaveLoaded(), gPlayState != nullptr && HasOtherPlayerInScene());
    }
    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }
    int bits = CVarGetInteger(MMOnlineCVar::DebugStoryTest, 0);
    int64_t now = NowMs();
    SaveInfo& info = gSaveContext.save.saveInfo;
    if (sLoadedMs == 0) {
        sLoadedMs = now;
        if (bits & 4) {
            // Without the hooks: progress made before this player joined.
            WEEKEVENTREG(WEEKEVENTREG_CLEARED_GREAT_BAY_TEMPLE >> 8) |= WEEKEVENTREG_CLEARED_GREAT_BAY_TEMPLE & 0xFF;
            WEEKEVENTREG(WEEKEVENTREG_ENTERED_WOODFALL >> 8) |= WEEKEVENTREG_ENTERED_WOODFALL & 0xFF;
            info.playerData.owlActivationFlags |= 1 << 1;
            gSaveContext.cycleSceneFlags[SCENE_KAKUSIANA].chest |= 1 << 4;
            MMO_DEBUG_LOG("[MMOnline] Debug story test: set own progress before joining");
        }
        if (bits & 8) {
            // As Skip First Cycle does, without the hooks.
            info.playerData.isMagicAcquired = true;
            info.playerData.magicLevel = 0;
            info.playerData.magic = MAGIC_NORMAL_METER;
            gSaveContext.magicFillTarget = MAGIC_NORMAL_METER;
            info.inventory.items[SLOT_OCARINA] = ITEM_OCARINA_OF_TIME;
            info.inventory.items[SLOT_MASK_DEKU] = ITEM_MASK_DEKU;
            info.inventory.questItems |= (1 << QUEST_SONG_TIME) | (1 << QUEST_SONG_HEALING);
            MMO_DEBUG_LOG("[MMOnline] Debug story test: got the items of a skipped first cycle before joining");
        }
    }
    if (sTogetherMs == 0 && HasOtherPlayerInScene()) {
        sTogetherMs = now;
    }

    if ((bits & 1) && sStep == 0 && now - sLoadedMs > ALONE_AFTER_MS) {
        sStep = 1;
        if (bits & 1024) {
            // An item from a character, and an egg for the tank of the lab.
            Item_Give(gPlayState, ITEM_MASK_BUNNY);
            info.permanentSceneFlags[SCENE_LABO].unk_14 |= 1;
            MMOnline_OnZoraEggAdded(1);
        }
        // Shared: a cleared temple, an owl statue, a Tingle map, a floor of a temple.
        SET_WEEKEVENTREG(WEEKEVENTREG_CLEARED_WOODFALL_TEMPLE);
        info.playerData.owlActivationFlags |= 1 << 5;
        info.scenesVisible[1] |= 1 << 3;
        info.permanentSceneFlags[SCENE_MITURIN].unk_14 |= 1 << 2;
        // Stays with this player: a game in progress, the first view of a place.
        SET_WEEKEVENTREG(WEEKEVENTREG_PLAYING_SWORDSMAN_MINIGAME);
        SET_WEEKEVENTREG(WEEKEVENTREG_ENTERED_SNOWHEAD);
        // Shared: magic and double magic, as the Great Fairies give them.
        info.playerData.isMagicAcquired = true;
        info.playerData.isDoubleMagicAcquired = true;
        info.playerData.magicLevel = 0;
        info.playerData.magic = MAGIC_DOUBLE_METER;
        gSaveContext.magicFillTarget = MAGIC_DOUBLE_METER;
        MMO_DEBUG_LOG("[MMOnline] Debug story test: set the first flags alone");
    }
    static bool sCaughtBombers = false;
    if ((bits & 16) && !sCaughtBombers && sTogetherMs != 0 && now - sTogetherMs > TOGETHER_AFTER_MS) {
        sCaughtBombers = true;
        // As Jim and the hidden Bombers do it (z_en_bomjima.c, z_en_bomjimb.c).
        SET_WEEKEVENTREG(WEEKEVENTREG_85_02);
        info.bombersCaughtOrder[info.bombersCaughtNum++] = 1;
        SET_WEEKEVENTREG(WEEKEVENTREG_76_01);
        SET_WEEKEVENTREG(WEEKEVENTREG_11_01);
        info.bombersCaughtOrder[info.bombersCaughtNum++] = 3;
        SET_WEEKEVENTREG(WEEKEVENTREG_76_04);
        SET_WEEKEVENTREG(WEEKEVENTREG_11_04);
        MMO_DEBUG_LOG("[MMOnline] Debug story test: caught two Bombers");
    }
    // Next to Jim, the leader of the Bombers in North Clock Town, and his place in the
    // game of each player once a second.
    static bool sFoundJim = false;
    static int64_t sNextJimLogMs = 0;
    if ((bits & 64) && now - sLoadedMs > 3000) {
        Actor* jim = nullptr;
        for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr;
             actor = actor->next) {
            if (actor->id == ACTOR_EN_BOMJIMA && actor->update != nullptr) {
                jim = actor;
                break;
            }
        }
        Player* player = GET_PLAYER(gPlayState);
        if (!sFoundJim && jim != nullptr) {
            sFoundJim = true;
            player->actor.world.pos = jim->home.pos;
            player->actor.world.pos.x += (ownClientId % 2 == 0) ? 90.0f : -90.0f;
            player->actor.home.pos = player->actor.world.pos;
            MMO_DEBUG_LOG("[MMOnline] Debug story test: found Jim at {:.0f} {:.0f} {:.0f}", jim->home.pos.x,
                          jim->home.pos.y, jim->home.pos.z);
        }
        if (jim != nullptr && now >= sNextJimLogMs) {
            sNextJimLogMs = now + 1000;
            MMO_DEBUG_LOG("[MMOnline] Debug story test: jim {:.1f} {:.1f} {:.1f} master {}", jim->world.pos.x,
                          jim->world.pos.y, jim->world.pos.z, AuthorityClientId() == ownClientId);
        }
    }
    // The game of the Bombers as a human, and with 256 a real catch: the player goes
    // to a hidden Bomber until the game's own code catches it.
    static int sHideStep = 0;
    static int64_t sHideStepMs = 0;
    static int64_t sNextHideLogMs = 0;
    if ((bits & 128) && sHideStep == 0 && sTogetherMs != 0 && now - sTogetherMs > TOGETHER_AFTER_MS) {
        sHideStep = 1;
        sHideStepMs = now;
        // The hidden Bombers come with the scene, so it loads again.
        SET_WEEKEVENTREG(WEEKEVENTREG_85_02);
        gPlayState->nextEntrance = gSaveContext.save.entrance;
        gPlayState->transitionType = TRANS_TYPE_FADE_BLACK;
        gSaveContext.nextTransitionType = TRANS_TYPE_FADE_BLACK;
        gPlayState->transitionTrigger = TRANS_TRIGGER_START;
        MMO_DEBUG_LOG("[MMOnline] Debug story test: started the hide and seek");
    }
    if ((bits & 128) && sHideStep == 1 && now - sHideStepMs > 8000 && gPlayState->transitionMode == TRANS_MODE_OFF) {
        int count = 0;
        Actor* target = nullptr;
        for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr;
             actor = actor->next) {
            if (actor->id != ACTOR_EN_BOMJIMB || actor->update == nullptr) {
                continue;
            }
            count++;
            int number = ((EnBomjimb*)actor)->unk_2C8;
            static const int CAUGHT[] = { WEEKEVENTREG_11_01, WEEKEVENTREG_11_02, WEEKEVENTREG_11_04,
                                          WEEKEVENTREG_11_08, WEEKEVENTREG_11_10 };
            if (target == nullptr && number >= 0 && number < 5 && !CHECK_WEEKEVENTREG(CAUGHT[number])) {
                target = actor;
            }
        }
        Player* player = GET_PLAYER(gPlayState);
        if ((bits & 256) && target != nullptr && gPlayState->msgCtx.msgMode == MSGMODE_NONE &&
            info.bombersCaughtNum == 0) {
            // Right next to it, so its own check (closer than 40) catches it.
            player->actor.world.pos = target->world.pos;
            player->actor.world.pos.x += 20.0f;
            player->actor.prevPos = player->actor.world.pos;
        }
        if (now >= sNextHideLogMs) {
            sNextHideLogMs = now + 1000;
            MMO_DEBUG_LOG("[MMOnline] Debug story test: hidden bombers {} caught {:#04x} num {} talking {}", count,
                          WEEKEVENTREG(11) & 0x1F, (int)info.bombersCaughtNum,
                          gPlayState->msgCtx.msgMode != MSGMODE_NONE);
        }
    }
    CartSync::DebugStep((bits & 2048) != 0, (bits & 4096) != 0, (bits & 8192) != 0);
    static bool sStartedRide = false;
    if ((bits & 32) && !sStartedRide && sTogetherMs != 0 && now - sTogetherMs > TOGETHER_AFTER_MS) {
        sStartedRide = true;
        // As Cremia's cart does it when the player says yes (z_obj_um.c).
        SET_WEEKEVENTREG(WEEKEVENTREG_DEFENDED_AGAINST_ALIENS);
        SET_WEEKEVENTREG(WEEKEVENTREG_31_80);
        gPlayState->nextEntrance = (bits & 2048) ? ENTRANCE(GORMAN_TRACK, 4) : ENTRANCE(ROMANI_RANCH, 11);
        gPlayState->transitionType = TRANS_TYPE_64;
        gSaveContext.nextTransitionType = TRANS_TYPE_FADE_WHITE;
        gPlayState->transitionTrigger = TRANS_TRIGGER_START;
        MMO_DEBUG_LOG("[MMOnline] Debug story test: started the ride with Cremia");
    }
    if ((bits & 1) && sStep == 1 && sTogetherMs != 0 && now - sTogetherMs > TOGETHER_AFTER_MS) {
        sStep = 2;
        SET_WEEKEVENTREG(WEEKEVENTREG_CLEARED_SNOWHEAD_TEMPLE);
        info.playerData.owlActivationFlags |= 1 << 6;
        info.worldMapCloudVisibility |= 1 << 4;
        MMO_DEBUG_LOG("[MMOnline] Debug story test: set the second flags together");
    }

    if ((bits & 2) && now >= sNextLogMs) {
        sNextLogMs = now + LOG_MS;
        MMO_DEBUG_LOG(
            "[MMOnline] Debug story test: state woodfall {} snowhead {} swordsman {} enteredSnowhead {} "
            "owls {:#x} map1 {:#x} clouds {:#x} floors {:#x} greatBay {} enteredWoodfall {} grottoChest {} "
            "bombers {}{}{}{}{} lottery {}{}{} magic {} double {} meter {}/{} day {} time {:#06x} server {} {:#06x} "
            "hud {}",
            CHECK_WEEKEVENTREG(WEEKEVENTREG_CLEARED_WOODFALL_TEMPLE) != 0,
            CHECK_WEEKEVENTREG(WEEKEVENTREG_CLEARED_SNOWHEAD_TEMPLE) != 0,
            CHECK_WEEKEVENTREG(WEEKEVENTREG_PLAYING_SWORDSMAN_MINIGAME) != 0,
            CHECK_WEEKEVENTREG(WEEKEVENTREG_ENTERED_SNOWHEAD) != 0, info.playerData.owlActivationFlags,
            info.scenesVisible[1], info.worldMapCloudVisibility, info.permanentSceneFlags[SCENE_MITURIN].unk_14,
            CHECK_WEEKEVENTREG(WEEKEVENTREG_CLEARED_GREAT_BAY_TEMPLE) != 0,
            CHECK_WEEKEVENTREG(WEEKEVENTREG_ENTERED_WOODFALL) != 0,
            (gSaveContext.cycleSceneFlags[SCENE_KAKUSIANA].chest >> 4) & 1, info.bomberCode[0], info.bomberCode[1],
            info.bomberCode[2], info.bomberCode[3], info.bomberCode[4], info.lotteryCodes[0][0],
            info.lotteryCodes[0][1], info.lotteryCodes[0][2], (bool)info.playerData.isMagicAcquired,
            (bool)info.playerData.isDoubleMagicAcquired, (int)info.playerData.magic, (int)gSaveContext.magicCapacity,
            (int)gSaveContext.save.day, (int)gSaveContext.save.time, hasServerTime ? (int)serverDay : -1,
            (int)serverTime, (int)Interface_GetClockDay(gPlayState));
        int puppets = 0;
        for (auto& [id, client] : clients) {
            puppets += client.puppet != nullptr && MMOnline_IsPuppetActor(client.puppet) ? 1 : 0;
        }
        MMO_DEBUG_LOG("[MMOnline] Debug story test: progress connected {} bunny {} eggs {}", isConnected.load(),
                      info.inventory.items[SLOT_MASK_BUNNY] == ITEM_MASK_BUNNY,
                      info.permanentSceneFlags[SCENE_LABO].unk_14 & 7);
        MMO_DEBUG_LOG("[MMOnline] Debug story test: ride {} entrance {:#x} players shown {}",
                      CHECK_WEEKEVENTREG(WEEKEVENTREG_31_80) != 0, (int)gSaveContext.save.entrance, puppets);
        MMO_DEBUG_LOG("[MMOnline] Debug story test: bombers started {} caught {:#04x} order {}{}{}{}{} num {}",
                      CHECK_WEEKEVENTREG(WEEKEVENTREG_85_02) != 0, WEEKEVENTREG(11) & 0x1F,
                      (int)info.bombersCaughtOrder[0], (int)info.bombersCaughtOrder[1], (int)info.bombersCaughtOrder[2],
                      (int)info.bombersCaughtOrder[3], (int)info.bombersCaughtOrder[4], (int)info.bombersCaughtNum);
        MMO_DEBUG_LOG("[MMOnline] Debug story test: skip items magic {} ocarina {} deku {} time {} healing {}",
                      (bool)info.playerData.isMagicAcquired, info.inventory.items[SLOT_OCARINA] == ITEM_OCARINA_OF_TIME,
                      info.inventory.items[SLOT_MASK_DEKU] == ITEM_MASK_DEKU, CHECK_QUEST_ITEM(QUEST_SONG_TIME) != 0,
                      CHECK_QUEST_ITEM(QUEST_SONG_HEALING) != 0);
    }
}

void MMOnline::DebugSongStep() {
    constexpr int64_t START_AFTER_MS = 8000;
    constexpr int64_t STEP_MS = 20000;
    constexpr int64_t ANSWER_AFTER_MS = 800;
    // The clock runs this long after a song before the next one, so the test sees it
    // even when a busy machine plays the cutscene slowly.
    constexpr int64_t SETTLE_MS = 10000;
    static int64_t sFreeSinceMs = 0;
    static int64_t sTogetherMs = 0;
    static int64_t sNextStepMs = 0;
    static int64_t sChoiceSinceMs = 0;
    static int64_t sNextLogMs = 0;
    static int sStep = 0;

    if (gPlayState == nullptr || !IsSaveLoaded()) {
        return;
    }
    int bits = CVarGetInteger(MMOnlineCVar::DebugSongTest, 0);
    int64_t now = NowMs();
    MessageContext* msgCtx = &gPlayState->msgCtx;
    if (sTogetherMs == 0 && HasOtherPlayerInScene()) {
        sTogetherMs = now;
        sNextStepMs = now + START_AFTER_MS;
    }

    // Plays the next song when the player is free, as the game opens the prompt
    // after the song.
    static const char* STEPS[] = { "Song of Double Time", "Song of Double Time", "Inverted Song of Time",
                                   "Inverted Song of Time", "Song of Time" };
    bool free = msgCtx->msgMode == MSGMODE_NONE && gPlayState->csCtx.state == CS_STATE_IDLE &&
                gPlayState->transitionTrigger == TRANS_TRIGGER_OFF && timeSong == TimeSong::None &&
                !Play_InCsMode(gPlayState);
    if (!free) {
        sFreeSinceMs = 0;
    } else if (sFreeSinceMs == 0) {
        sFreeSinceMs = now;
    }
    if ((bits & 8) && sStep == 0) {
        sStep = 4;
    }
    // The prompt of the vote opens later in this frame (ApplySongOfTimeState).
    static bool sPlayedAlong = false;
    if ((bits & 16) && !sPlayedAlong && sotVote.promptQueued && msgCtx->msgMode == MSGMODE_NONE) {
        sPlayedAlong = true;
        Message_StartTextbox(gPlayState, 0x1B8A, NULL);
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_SOT;
        MMOnline_NotifySongOfTimePlayed();
        MMO_DEBUG_LOG("[MMOnline] Debug song test: played the Song of Time along with the vote");
    }
    if ((bits & 1) && sTogetherMs != 0 && sStep < (int)ARRAY_COUNT(STEPS) && now >= sNextStepMs && free &&
        now - sFreeSinceMs >= SETTLE_MS) {
        switch (sStep) {
            case 0:
            case 1:
                MMOnline_StartSongOfDoubleTimePrompt(gPlayState);
                msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_DOUBLE_TIME;
                MMOnline_NotifySongOfDoubleTimePlayed();
                break;
            case 2:
            case 3:
                MMOnline_StartInvertedSongOfTimePrompt(gPlayState);
                msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_INVERTED_TIME;
                MMOnline_NotifyInvertedSongOfTimePlayed();
                break;
            default:
                Message_StartTextbox(gPlayState, 0x1B8A, NULL);
                msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_SOT;
                MMOnline_NotifySongOfTimePlayed();
                break;
        }
        MMO_DEBUG_LOG("[MMOnline] Debug song test: played the {} at day {} 0x{:04X}", STEPS[sStep],
                      (int)gSaveContext.save.day, gSaveContext.save.time);
        sStep++;
        sNextStepMs = now + STEP_MS;
    }

    // Answers yes, as the choice of the prompt does with the A button.
    u8 mode = msgCtx->ocarinaMode;
    bool songPrompt = mode == OCARINA_MODE_PROCESS_SOT || mode == OCARINA_MODE_PROCESS_SOT_MMO ||
                      mode == OCARINA_MODE_PROCESS_DOUBLE_TIME || mode == OCARINA_MODE_PROCESS_SDT_MMO ||
                      mode == OCARINA_MODE_PROCESS_INVERTED_TIME || mode == OCARINA_MODE_PROCESS_IST_MMO;
    if ((bits & 2) && songPrompt && msgCtx->msgMode == MSGMODE_TEXT_DONE &&
        msgCtx->textboxEndType == TEXTBOX_ENDTYPE_TWO_CHOICE) {
        if (sChoiceSinceMs == 0) {
            sChoiceSinceMs = now;
        } else if (now - sChoiceSinceMs > ANSWER_AFTER_MS) {
            sChoiceSinceMs = 0;
            const char* song = "Song of Time";
            if (mode == OCARINA_MODE_PROCESS_DOUBLE_TIME || mode == OCARINA_MODE_PROCESS_SDT_MMO) {
                song = "Song of Double Time";
                MMOnline_NotifySongOfDoubleTimeChoice(1);
            } else if (mode == OCARINA_MODE_PROCESS_INVERTED_TIME || mode == OCARINA_MODE_PROCESS_IST_MMO) {
                song = "Inverted Song of Time";
                MMOnline_NotifyInvertedSongOfTimeChoice(1);
            } else if (mode == OCARINA_MODE_PROCESS_SOT_MMO || MMOnline_IsSongOfTimeRequest()) {
                MMOnline_NotifySongOfTimeChoice(1);
            } else {
                // As the yes of the prompt does without a vote (z_message.c): the new
                // cycle of this game alone.
                msgCtx->msgMode = MSGMODE_NEW_CYCLE_0;
                msgCtx->decodedTextLen -= 3;
                msgCtx->unk120D6 = 0;
                msgCtx->unk120D4 = 0;
                MMO_DEBUG_LOG("[MMOnline] Debug song test: answered yes without a vote, a new cycle alone");
                return;
            }
            msgCtx->ocarinaMode = OCARINA_MODE_END;
            Message_CloseTextbox(gPlayState);
            MMO_DEBUG_LOG("[MMOnline] Debug song test: answered yes to the {}", song);
        }
    } else {
        sChoiceSinceMs = 0;
    }

    if ((bits & 4) && now >= sNextLogMs) {
        sNextLogMs = now + 1000;
        MMO_DEBUG_LOG("[MMOnline] Debug song test: clock day {} time 0x{:04X} speed {} song {} scene {} cs {}",
                      (int)gSaveContext.save.day, gSaveContext.save.time, (int)gSaveContext.save.timeSpeedOffset,
                      (int)timeSong, (int)gPlayState->sceneId, Play_InCsMode(gPlayState) ? 1 : 0);
    }
}

void MMOnline::ResetEnemySyncState() {
    ForgetGuests();
    sSpawnedCopies.clear();
    sGoneHeads.clear();
    sEnemyHome.clear();
    sEnemySyncedHealth.clear();
    sSpawnSentMs.clear();
    sLocalHitUntilMs.clear();
    sLocalKills.clear();
    sEnemyTargets.clear();
    sOwnCarried.clear();
    sGibdoClaims.clear();
    sGibdoFollowedMs.clear();
    sSentCarried = false;
    sGrabbedBy = nullptr;
    sEngagedEnemies.clear();
    sPendingRescues.clear();
    sRescuedFrom = nullptr;
    sRescueSentMs.clear();
    RestoreGuardDraw();
    sGuardLooks.clear();
    sFollowedBlocksMs.clear();
    sSwarmCopies.clear();
    sRemotePushes.clear();
    sBlockExtraSteps.clear();
    sLocalPushStartMs.clear();
    sSpedBlock = nullptr;
    sBlockSnapshots.clear();
    sRuinHits.clear();
    sRuinScene = -1;
    sRemoteProps.clear();
    sNpcStand.clear();
    sHeldByOthersMs.clear();
    sSceneNpcs.clear();
    sEnemySync.lastLogMs = 0;
}

void MMOnline::HandlePacket_WorldTime(nlohmann::json& payload) {
    // A clock that was still queued from a closed connection is old. Taking
    // it would bring back the day of a server that is gone.
    if (!isConnected || !payload.contains("time") || !payload["time"].is_number()) {
        return;
    }

    serverTime = (u16)payload["time"].get<int>();
    serverDay = (u8)payload.value("day", (int)gSaveContext.save.day);
    serverTimeSpeedOffset = (s8)payload.value("timeSpeedOffset", 0);
    serverTimeMs = NowMs();

    if (!hasServerTime) {
        hasServerTime = true;
        MMO_DEBUG_LOG("[MMOnline] Server clock 0x{:04X} day {}", serverTime, (int)serverDay);
    }
}

// The game's own dawn also updates the day on the clock of the HUD and the
// sky of the day. A day from the server must do the same, or the HUD keeps
// the old day until the next scene.
extern "C" void MMOnline_OnNewDay(int oldDay, int newDay);

static void SetDayFromServer(u8 day) {
    if (gSaveContext.save.day == day) {
        return;
    }
    int oldDay = gSaveContext.save.day;
    gSaveContext.save.day = day;
    MMOnline_OnNewDay(oldDay, day);
    Interface_NewDay(gPlayState, CURRENT_DAY);
    Environment_NewDay(&gPlayState->envCtx);
}

void MMOnline::ApplyServerTime() {
    if (gPlayState == nullptr || !IsSaveLoaded() || !hasServerTime) {
        return;
    }

    // The clock of the server is already behind the song. See TimeSong.
    if (timeSong != TimeSong::None) {
        return;
    }

    // A new save is on day 0 in the intro, until its first dawn after the clock tower.
    // It keeps its own clock there, so the intro does not use up the room's time, and
    // takes the room's clock at that dawn.
    if (gSaveContext.save.day == 0) {
        return;
    }

    // The server goes to day 4 when the third night is over, and waits there.
    // EnTest4 starts the cutscene as soon as the player is free. A client that
    // is on another day, for example after the cutscene, keeps its own clock
    // until the server starts the new cycle.
    if (serverDay > 3 && gSaveContext.save.day == 3 && moonCrash == MoonCrash::None) {
        moonCrash = MoonCrash::Pending;
        MMO_DEBUG_LOG("[MMOnline] The third day is over");
    }
    if (serverDay > 3 || moonCrash != MoonCrash::None) {
        return;
    }

    // The server owns the clock speed too. This keeps the local clock in step
    // with the server after an Inverted Song of Time vote.
    if (gSaveContext.save.timeSpeedOffset != serverTimeSpeedOffset) {
        gSaveContext.save.timeSpeedOffset = serverTimeSpeedOffset;
    }

    // If the day differs, the client is desynced. Fix the day and the time
    // right away, even if the last packet is a little old.
    if (serverDay != gSaveContext.save.day) {
        SetDayFromServer(serverDay);
        gSaveContext.save.time = serverTime;
        MMO_DEBUG_LOG("[MMOnline] Server clock applied: 0x{:04X} day {}", gSaveContext.save.time,
                      (int)gSaveContext.save.day);
        return;
    }

    // Stop trusting a clock that the server no longer sends.
    if ((NowMs() - serverTimeMs) > SERVER_TIME_MAX_AGE_MS) {
        return;
    }

    // The clock is a 16 bit ring. Compare the short way around.
    s32 diff = (s32)serverTime - (s32)gSaveContext.save.time;
    if (diff > 0x8000) {
        diff -= 0x10000;
    } else if (diff < -0x8000) {
        diff += 0x10000;
    }

    // Small differences are left alone, so the local clock is not written
    // every packet. 50 units are about 0.8 seconds of game time.
    if (diff <= 50 && diff >= -50) {
        return;
    }
    SetDayFromServer(serverDay);
    gSaveContext.save.time = serverTime;
    MMO_DEBUG_LOG("[MMOnline] Server clock applied: 0x{:04X} day {}", gSaveContext.save.time,
                  (int)gSaveContext.save.day);
}

void MMOnline::UpdateSmoothTime() {
    // The server sends its clock every 250 ms. A clock that stands still for a pause sends nothing.
    constexpr int64_t MAX_AHEAD_MS = 500;
    // A song or a command changed the clock.
    constexpr double JUMP = 100.0;
    constexpr double CORRECTION = 0.1;
    constexpr double DAY = 65536.0;

    if (!hasServerTime) {
        smoothTimeMs = 0;
        return;
    }
    int64_t now = NowMs();
    double unitsPerMs = (3 + serverTimeSpeedOffset) * 20 / 1000.0;
    // The packet was on its way for half of the ping.
    int64_t age = std::min(now - serverTimeMs, MAX_AHEAD_MS) + std::clamp(pingMs, 0, 400) / 2;
    double target = serverTime + age * unitsPerMs;
    double step = (now - smoothTimeMs) * unitsPerMs;
    // The clock is a ring. Compare the short way around.
    double diff = std::remainder(target - (smoothTime + step), DAY);
    if (smoothTimeMs == 0 || std::abs(diff) > JUMP) {
        smoothTime = target;
    } else {
        smoothTime += std::max(0.0, step + diff * CORRECTION);
    }
    smoothTime = std::fmod(smoothTime, DAY);
    smoothTimeMs = now;
}

extern "C" int MMOnline_InvasionTime(void) {
    // More than this and the game does not follow the server right now, for example during a song.
    constexpr s32 MAX_DIFF = 300;
    const s32 local = gSaveContext.save.time;
    const MMOnline* mmo = MMOnline::Instance;
    if (mmo == nullptr || !mmo->isConnected || !mmo->hasServerTime || mmo->smoothTimeMs == 0 ||
        mmo->serverDay != gSaveContext.save.day || (NowMs() - mmo->serverTimeMs) > SERVER_TIME_MAX_AGE_MS) {
        return local;
    }
    const s32 time = (s32)mmo->smoothTime;
    return std::abs(time - local) > MAX_DIFF ? local : time;
}

void MMOnline::HandlePacket_Chat(nlohmann::json& payload) {
    uint32_t sender = payload.value("clientId", 0u);
    std::string text = payload.value("text", std::string());
    // The server cleans the texts. This only stops a server that does not.
    if (text.empty() || text.size() > 4096) {
        return;
    }
    bool isSystem = payload.value("system", false);
    Chat::Add(isSystem ? "" : payload.value("name", std::string("Player")), text, sender != 0 && sender == ownClientId);
    MMO_DEBUG_LOG("[MMOnline] Chat: got {} bytes from client {}{}", text.size(), sender, isSystem ? ", a notice" : "");
}

void MMOnline::HandlePacket_ServerMessage(nlohmann::json& payload) {
    SPDLOG_INFO("[MMOnline] Server: {}", payload.value("message", std::string("")));
}
