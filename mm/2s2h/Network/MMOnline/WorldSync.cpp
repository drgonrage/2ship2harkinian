#include "MMOnline.h"
#include "WorldSync.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <map>
#include <random>
#include <set>

#include "2s2h/BenGui/Notification.h"
#include "2s2h/GameInteractor/GameInteractor.h"
#include "2s2h/Rando/Rando.h"
#include "2s2h/Rando/StaticData/StaticData.h"
#include "2s2h/SaveManager/SaveManager.h"

extern "C" {
#include "z64horse.h"
#include "2s2h/ObjectExtension/ActorListIndex.h"
#include "overlays/actors/ovl_En_Akindonuts/z_en_akindonuts.h"
#include "overlays/actors/ovl_En_Bombers2/z_en_bombers2.h"
#include "overlays/actors/ovl_En_Bomjima/z_en_bomjima.h"
#include "overlays/actors/ovl_En_Bomjimb/z_en_bomjimb.h"
#include "overlays/actors/ovl_En_Dt/z_en_dt.h"
#include "overlays/actors/ovl_En_Elfbub/z_en_elfbub.h"
#include "overlays/actors/ovl_En_Elforg/z_en_elforg.h"
#include "overlays/actors/ovl_En_Minifrog/z_en_minifrog.h"
#include "overlays/actors/ovl_En_Si/z_en_si.h"
#include "overlays/actors/ovl_En_Yb/z_en_yb.h"
#include "overlays/actors/ovl_Obj_Syokudai/z_obj_syokudai.h"

void EnElforg_ClockTownFairyCollected(EnElforg*, PlayState*);
void EnElfbub_Pop(EnElfbub*, PlayState*);

// Copied from z_player.c and z_sram_NES.c.
typedef struct GetItemEntry {
    u8 itemId;
    u8 field;
    s8 gid;
    u8 textId;
    u16 objectId;
} GetItemEntry;
extern GetItemEntry sGetItemTable[GI_MAX - 1];

typedef struct PersistentCycleSceneFlags {
    u32 switch0;
    u32 switch1;
    u32 chest;
    u32 collectible;
} PersistentCycleSceneFlags;
extern PersistentCycleSceneFlags sPersistentCycleSceneFlags[SCENE_MAX];
void Sram_ClearHighscores(void);
// Two bits for each flag.
extern u16 sPersistentCycleWeekEventRegs[ARRAY_COUNT(gSaveContext.save.saveInfo.weekEventReg)];
}

namespace {

// The flag words of a scene. They match the server (World.cpp).
enum Word {
    WORD_SWITCH0,
    WORD_SWITCH1,
    WORD_CHEST,
    WORD_CLEARED_ROOM,
    // These two last until nobody is in the scene.
    WORD_SWITCH2,
    WORD_SWITCH3,
    // An event flag of a quest. `scene` is the number of its byte then.
    WORD_EVENT,
    // Only comes with the item that it belongs to. Every player can still take
    // their own rupees and hearts.
    WORD_COLLECTIBLE,
    // Sent for an item without a flag. The server keeps such items, so it stays 8.
    WORD_NONE,
    // The owl statues that a player hit. `scene` is 0, the bit is the owl.
    WORD_OWL,
    // The map: `scene` is an index into MapWord(), the bit is the one of that word.
    WORD_MAP,
    // The floors of a temple that a player has been on, for its map. `scene` is the
    // temple. The game resets these with the Song of Time.
    WORD_FLOOR,
};

struct FlagId {
    int scene;
    int word;
    int bit;
    auto operator<=>(const FlagId&) const = default;
};

struct SharedItem {
    std::string key;
    int item;
    int getItemId;
    int dungeon;
    FlagId flag;
    int scene;
    Vec3f pos;
    bool hasScene; // the get item scene, for the players nearby
    bool fromChest;
    uint32_t clientId;
};

struct PendingShow {
    SharedItem item;
    int64_t startMs;
    bool raised; // the other player holds it up now
};

// A reward that another player got from a character who talks to this player too.
struct HeldReward {
    SharedItem item;
    int64_t talkedMs; // when that talk was last seen
};

struct FlagActivity {
    int64_t startMs = 0;
    int changes = 0;
};

constexpr int FRAME_MS = 50;

bool sWasReady = false;
// The parts that were on when this player asked for the state.
bool sHadWorld = false;
bool sHadQuests = false;
bool sHadStory = false;
// The number of the three days that the server gave. 0 until its state is here;
// the packets wait for that.
int sCycle = 0;
std::deque<nlohmann::json> sOutPackets;
nlohmann::json sOutFlags = nlohmann::json::array();
std::deque<std::pair<std::string, nlohmann::json>> sWaiting;
// The changes that the server has not confirmed. They go out again after a lost
// connection, before this game asks for the state of the room.
std::deque<nlohmann::json> sUnconfirmed;
size_t sSentCount = 0; // how many of them went out on this connection
uint64_t sLastSeq = 0;
bool sNeedsState = false;
// The room of the loaded save and its cycle. They stay when the connection is lost, so
// the changes made without one count too. 0 when the save does not follow the room.
std::string sRoom;
int sSaveCycle = 0;
std::map<FlagId, bool> sTempFlags;
// scene -> torch -> the time when it goes out, -1 for never.
std::map<int, std::map<std::string, int64_t>> sTorches;
std::set<const Actor*> sKnownTorches;
// Who changed a switch of this scene last, when that was another player.
std::map<int, std::pair<uint32_t, bool>> sRemoteSwitches;
// For each switch of this scene that changed: the number of the change, and whether another player made it.
std::map<int, std::pair<uint64_t, bool>> sSwitchChanges;
// The same, only for the last time that a switch was turned on.
std::map<int, std::pair<uint64_t, bool>> sSwitchUses;
uint64_t sSwitchChangeCount = 0;
std::map<FlagId, FlagActivity> sActivity;
std::deque<PendingShow> sShows;
std::vector<HeldReward> sHeldRewards;
// The rewards that this player got from a character, and when.
std::map<std::string, int64_t> sOwnRewards;
// Items that this player gets from something that is already shared.
std::map<int, int64_t> sExpectedGives;
// The chest or item that this player takes now.
std::string sOwnShowKey;
int64_t sOwnShowMs = 0;
int sKeyDungeon = -1;
bool sGivingRemote = false;
// The last time when this player paid something, and the last one who offered an item.
int64_t sPaidMs = 0;
int sGiverId = -1;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// The two parts that the player can turn off.
bool IsWorldOn() {
    return CVarGetInteger(MMOnlineCVar::FlagSync, 1) != 0 && !IS_RANDO;
}

bool IsQuestOn() {
    return CVarGetInteger(MMOnlineCVar::QuestSync, 1) != 0 && !IS_RANDO;
}

bool IsStoryOn();

bool IsReady() {
    MMOnline* online = MMOnline::Instance;
    // After the Song of Time or a moon crash the game first resets its own save. The room
    // comes with ROOM_INFO, and the client id is still there from the last connection.
    return online != nullptr && online->isConnected && online->ownClientId != 0 && !online->roomSaveId.empty() &&
           online->IsSaveLoaded() && (IsWorldOn() || IsQuestOn() || IsStoryOn()) && online->IsRoomSave() &&
           online->timeSong != MMOnline::TimeSong::Reset && online->moonCrash == MMOnline::MoonCrash::None;
}

bool SharesWorld() {
    return IsReady() && IsWorldOn();
}

bool SharesQuests() {
    return IsReady() && IsQuestOn();
}

bool IsStoryOn() {
    return CVarGetInteger(MMOnlineCVar::StorySync, 1) != 0 && !IS_RANDO;
}

bool SharesStory() {
    return IsReady() && IsStoryOn();
}

void Send(nlohmann::json payload) {
    payload["clientId"] = MMOnline::Instance->ownClientId;
    sOutPackets.push_back(std::move(payload));
}

// The connection is lost, but the save still goes on from the room.
bool IsRecording() {
    MMOnline* online = MMOnline::Instance;
    return online != nullptr && sSaveCycle != 0 && online->IsSaveLoaded() &&
           (IsWorldOn() || IsQuestOn() || IsStoryOn()) &&
           (gSaveContext.fileNum >= 0xFE || SaveManager_GetRoomSaves() == sRoom) &&
           online->timeSong != MMOnline::TimeSong::Reset && online->moonCrash == MMOnline::MoonCrash::None;
}

bool CanRecord() {
    return IsReady() || IsRecording();
}

bool RecordsWorld() {
    return CanRecord() && IsWorldOn();
}

int Int(const nlohmann::json& object, const char* key, int fallback) {
    auto it = object.find(key);
    return it != object.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

// MARK: - Flags

// Some scenes have two versions that share their flags.
int StorageScene(int scene, int word) {
    if (word == WORD_SWITCH2 || word == WORD_SWITCH3) {
        return scene;
    }
    if ((word == WORD_COLLECTIBLE || word == WORD_CLEARED_ROOM) && scene == SCENE_INISIE_R) {
        return scene;
    }
    return Play_GetOriginalSceneId(scene);
}

// The rewards of the Great Fairies are for each player.
bool IsSharedScene(int scene) {
    return scene >= 0 && scene < SCENE_MAX && scene != SCENE_YOUSEI_IZUMI;
}

bool IsValidFlag(const FlagId& flag) {
    return IsSharedScene(flag.scene) && flag.word >= 0 && flag.word < WORD_NONE && flag.word != WORD_EVENT &&
           flag.bit >= 0 && flag.bit < 32;
}

bool IsTemp(const FlagId& flag) {
    return flag.word == WORD_SWITCH2 || flag.word == WORD_SWITCH3;
}

u32* LiveWord(int word) {
    ActorContextSceneFlags& flags = gPlayState->actorCtx.sceneFlags;
    switch (word) {
        case WORD_SWITCH0:
            return &flags.switches[0];
        case WORD_SWITCH1:
            return &flags.switches[1];
        case WORD_SWITCH2:
            return &flags.switches[2];
        case WORD_SWITCH3:
            return &flags.switches[3];
        case WORD_CHEST:
            return &flags.chest;
        case WORD_CLEARED_ROOM:
            return &flags.clearedRoom;
        case WORD_COLLECTIBLE:
            return &flags.collectible[0];
        default:
            return nullptr;
    }
}

u32* SavedWord(const FlagId& flag) {
    CycleSceneFlags& saved = gSaveContext.cycleSceneFlags[flag.scene];
    switch (flag.word) {
        case WORD_SWITCH0:
            return &saved.switch0;
        case WORD_SWITCH1:
            return &saved.switch1;
        case WORD_CHEST:
            return &saved.chest;
        case WORD_CLEARED_ROOM:
            return &saved.clearedRoom;
        case WORD_COLLECTIBLE:
            return &saved.collectible;
        default:
            return nullptr;
    }
}

bool IsLive(const FlagId& flag) {
    return StorageScene(gPlayState->sceneId, flag.word) == flag.scene;
}

bool IsSet(const FlagId& flag) {
    const u32* word = IsLive(flag) ? LiveWord(flag.word) : SavedWord(flag);
    return word != nullptr && (*word & (1u << flag.bit)) != 0;
}

// Writes the flag without the hooks, so it does not go out again.
void SetFlag(const FlagId& flag, bool on) {
    for (u32* word : { IsLive(flag) ? LiveWord(flag.word) : nullptr, SavedWord(flag) }) {
        if (word != nullptr) {
            *word = on ? (*word | (1u << flag.bit)) : (*word & ~(1u << flag.bit));
        }
    }
}

// True when the flag stays after the Song of Time.
bool StaysInNewCycle(const FlagId& flag) {
    const PersistentCycleSceneFlags& keep = sPersistentCycleSceneFlags[flag.scene];
    u32 word = flag.word == WORD_SWITCH0       ? keep.switch0
               : flag.word == WORD_SWITCH1     ? keep.switch1
               : flag.word == WORD_CHEST       ? keep.chest
               : flag.word == WORD_COLLECTIBLE ? keep.collectible
                                               : 0;
    return (word & (1u << flag.bit)) != 0;
}

// The same for the flags of the story.
bool EventStaysInNewCycle(int event) {
    int bit = 0;
    while (bit < 7 && (event & (1 << bit)) == 0) {
        bit++;
    }
    return ((sPersistentCycleWeekEventRegs[event >> 8] >> (2 * bit)) & 3) != 0;
}

// An actor that sets a flag here while the actor of another player clears it
// would go on forever.
bool IsFlickering(const FlagId& flag) {
    constexpr int64_t WINDOW_MS = 5000;
    constexpr int MAX_CHANGES = 12;
    FlagActivity& activity = sActivity[flag];
    int64_t now = NowMs();
    if (now - activity.startMs > WINDOW_MS) {
        activity = { now, 0 };
    }
    activity.changes++;
    return activity.changes > MAX_CHANGES;
}

void AddChange(const FlagId& flag, bool on, bool keep, int dungeon = -1) {
    if (!IsReady()) {
        // A long time without a connection: the last value of each flag is enough.
        std::erase_if(sOutFlags.get_ref<nlohmann::json::array_t&>(), [&flag](const nlohmann::json& change) {
            return change["scene"] == flag.scene && change["word"] == flag.word && change["bit"] == flag.bit;
        });
    }
    sOutFlags.push_back({ { "scene", flag.scene },
                          { "word", flag.word },
                          { "bit", flag.bit },
                          { "on", on },
                          { "keep", keep },
                          { "dungeon", dungeon } });
    if (flag.word == WORD_EVENT) {
        // Some events only last for a day.
        sOutFlags.back()["day"] = (int)gSaveContext.save.day;
    }
}

void OnOwnFlag(s16 scene, FlagType type, u32 flag, bool on) {
    int dungeon = sKeyDungeon;
    sKeyDungeon = -1;
    if (!RecordsWorld() || !IsSharedScene(scene)) {
        return;
    }

    int word;
    if (type == FLAG_CYCL_SCENE_SWITCH) {
        constexpr int WORDS[4] = { WORD_SWITCH0, WORD_SWITCH1, WORD_SWITCH2, WORD_SWITCH3 };
        if (flag >= 128) {
            return;
        }
        word = WORDS[flag / 32];
        sRemoteSwitches.erase((int)flag);
        sSwitchChanges[(int)flag] = { ++sSwitchChangeCount, false };
        if (on) {
            sSwitchUses[(int)flag] = { sSwitchChangeCount, false };
        }
    } else if (type == FLAG_CYCL_SCENE_CHEST) {
        word = WORD_CHEST;
    } else if (type == FLAG_CYCL_SCENE_CLEARED_ROOM) {
        word = WORD_CLEARED_ROOM;
    } else {
        return;
    }

    FlagId id{ StorageScene(scene, word), word, (int)(flag % 32) };
    if (!IsValidFlag(id) || IsFlickering(id)) {
        return;
    }
    if (IsTemp(id)) {
        if (!IsReady()) {
            return; // only for the players in the scene now
        }
        sTempFlags[id] = on;
    }
    AddChange(id, on, StaysInNewCycle(id), dungeon);
}

// MARK: - Quests

// What the characters remember after they took or gave a quest item. The other
// event flags belong to each player.
constexpr int HANDOVER_EVENTS[] = {
    WEEKEVENTREG_74_40, // took the Moon's Tear
    WEEKEVENTREG_RECEIVED_LAND_TITLE_DEED,
    WEEKEVENTREG_61_10, // gave the land deed
    WEEKEVENTREG_61_80, // gave the swamp deed
    WEEKEVENTREG_62_04, // gave the mountain deed
    WEEKEVENTREG_62_20, // gave the ocean deed
    // Anju and Kafei
    WEEKEVENTREG_RECEIVED_ROOM_KEY,
    WEEKEVENTREG_PROMISED_MIDNIGHT_MEETING,
    WEEKEVENTREG_HAD_MIDNIGHT_MEETING,
    WEEKEVENTREG_DEPOSITED_LETTER_TO_KAFEI_SOUTH_UPPER_CLOCKTOWN,
    WEEKEVENTREG_DEPOSITED_LETTER_TO_KAFEI_NORTH_CLOCKTOWN,
    WEEKEVENTREG_DEPOSITED_LETTER_TO_KAFEI_EAST_UPPER_CLOCKTOWN,
    WEEKEVENTREG_DEPOSITED_LETTER_TO_KAFEI_EAST_LOWER_CLOCKTOWN,
    WEEKEVENTREG_DEPOSITED_LETTER_TO_KAFEI_SOUTH_LOWER_CLOCKTOWN,
    WEEKEVENTREG_LETTER_TO_KAFEI_SENT_IN_TIME,
    WEEKEVENTREG_LETTER_TO_KAFEI_SENT_LATE,
    WEEKEVENTREG_KAFEI_ENTRUSTED_LINK,
    WEEKEVENTREG_RECEIVED_PENDANT_OF_MEMORIES,
    WEEKEVENTREG_DELIVERED_PENDANT_OF_MEMORIES,
    WEEKEVENTREG_RECEIVED_PRIORITY_MAIL,
    WEEKEVENTREG_86_01, // gave the mail to the postman; he then goes through the next three
    WEEKEVENTREG_89_08,
    WEEKEVENTREG_89_40,
    WEEKEVENTREG_90_01,
    WEEKEVENTREG_57_04, // gave the mail to Madame Aroma
    WEEKEVENTREG_57_08,
    WEEKEVENTREG_BOMBERS_NOTEBOOK_EVENT_RECEIVED_ROOM_KEY,
    WEEKEVENTREG_BOMBERS_NOTEBOOK_EVENT_PROMISED_MIDNIGHT_MEETING,
    WEEKEVENTREG_BOMBERS_NOTEBOOK_EVENT_RECEIVED_LETTER_TO_KAFEI,
    WEEKEVENTREG_BOMBERS_NOTEBOOK_EVENT_DEPOSITED_LETTER_TO_KAFEI,
    WEEKEVENTREG_BOMBERS_NOTEBOOK_EVENT_RECEIVED_PENDANT_OF_MEMORIES,
    WEEKEVENTREG_BOMBERS_NOTEBOOK_EVENT_DELIVERED_PENDANT_OF_MEMORIES,
    WEEKEVENTREG_BOMBERS_NOTEBOOK_EVENT_RECEIVED_PRIORITY_MAIL,
    WEEKEVENTREG_BOMBERS_NOTEBOOK_EVENT_DELIVERED_PRIORITY_MAIL,
    // Others
    WEEKEVENTREG_90_80, // gave paper to the hand in the toilet
    WEEKEVENTREG_SAVED_KOUME,
    WEEKEVENTREG_GAVE_KOTAKE_MUSHROOM,
    WEEKEVENTREG_41_40, // gave a potion to the invisible soldier
    WEEKEVENTREG_41_80, // and got the Stone Mask
    WEEKEVENTREG_84_10, // brought the seahorse back
    WEEKEVENTREG_23_20, // brought the Deku Princess back
};

// These characters look at their flag only when the scene loads. The game of the player who
// finished with them moves them away itself (UpdateLeaving does it for the others).
constexpr int LEAVING_EVENTS[] = {
    WEEKEVENTREG_82_04, // Kamaro is healed
    WEEKEVENTREG_32_40, // the frogs go back to the mountain, the one of the Laundry Pool too
    WEEKEVENTREG_32_80,
    WEEKEVENTREG_33_01,
    WEEKEVENTREG_33_02,
    WEEKEVENTREG_RESOLVED_MAYOR_MEETING, // the visitors leave the office of the mayor
    WEEKEVENTREG_ENTERED_BOMBERS_CODE,   // the guard of the hideout stands aside
    WEEKEVENTREG_73_04,                  // the business scrub is in his flower, the one who flew there is gone
};

bool IsLeavingEvent(int event) {
    return std::find(std::begin(LEAVING_EVENTS), std::end(LEAVING_EVENTS), event) != std::end(LEAVING_EVENTS);
}

// The business scrubs and the Moon's Tear stay in the scene until it loads again.
struct Leaving {
    int event;
    int64_t startMs;
};
std::vector<Leaving> sLeaving;

bool IsHandoverEvent(int event) {
    return std::find(std::begin(HANDOVER_EVENTS), std::end(HANDOVER_EVENTS), event) != std::end(HANDOVER_EVENTS);
}

// The story flags that each player keeps for themselves, in two lists.
//
// The game clears these again (the Song of Time aside), so they hold the state of a
// game or of a scene in progress, not what has happened. tools/ lists how they were
// found. The games in the shops stay here, and the quests in progress
// (ACTIVITY_EVENTS) go to the players near the one who starts them. What a quest leads
// to is shared. They are not in the player save on the server either: a game that is
// not running any more would hold the player.
constexpr int PROGRESS_EVENTS[] = {
    WEEKEVENTREG_08_01,                      // En_Fu, En_Ma4, select
    WEEKEVENTREG_31_80,                      // Obj_Um
    WEEKEVENTREG_33_10,                      // En_Kujiya
    WEEKEVENTREG_33_20,                      // En_Kujiya
    WEEKEVENTREG_33_40,                      // En_Kujiya
    WEEKEVENTREG_41_20,                      // En_Zot
    WEEKEVENTREG_52_10,                      // En_Zos
    WEEKEVENTREG_52_40,                      // En_Scopenuts
    WEEKEVENTREG_KICKOUT_WAIT,               // En_Aob_01, En_Fu, En_Mm3, En_Syateki_Man, En_Takaraya, select
    WEEKEVENTREG_KICKOUT_TIME_PASSED,        // En_Aob_01, En_Fu, En_Mm3, En_Syateki_Man, En_Takaraya
    WEEKEVENTREG_63_08,                      // En_Akindonuts
    WEEKEVENTREG_63_10,                      // En_Akindonuts
    WEEKEVENTREG_78_01,                      // En_Zod
    WEEKEVENTREG_80_08,                      // En_Ge3
    WEEKEVENTREG_PLAYING_SWORDSMAN_MINIGAME, // En_Kendo_Js, select
    WEEKEVENTREG_83_01,                      // En_Kakasi
    WEEKEVENTREG_83_04,                      // En_Bom_Bowl_Man, En_Bomjima
    WEEKEVENTREG_84_20,                      // En_Js
    WEEKEVENTREG_85_40,                      // En_Bsb
    WEEKEVENTREG_TALKING_TO_COW_WITH_VOICE,  // En_Cow
    WEEKEVENTREG_90_20,                      // En_Jgame_Tsn, select
    WEEKEVENTREG_90_40,                      // Bg_Ingate, En_Dnh, En_Shn
    WEEKEVENTREG_92_80,                      // z_play.c
};

// What this player has seen. The player save on the server has these (CaptureOwn).
constexpr int LOCAL_EVENTS[] = {
    // The first transformation into each form shows a scene to that player.
    // Each Great Fairy has talked to this player once. Their rewards are for
    // each player too. The fairy writes these without the hook (z_en_elfgrp.c).
    WEEKEVENTREG_09_01,
    WEEKEVENTREG_09_02,
    WEEKEVENTREG_09_04,
    WEEKEVENTREG_09_08,
    WEEKEVENTREG_09_10,
    WEEKEVENTREG_30_10,
    WEEKEVENTREG_30_20,
    WEEKEVENTREG_30_40,
    WEEKEVENTREG_30_80,
    // The first visit of each place shows a scene to that player. A scene that two
    // players see together is remembered by both (RememberCutscene).
    WEEKEVENTREG_ENTERED_TERMINA_FIELD,
    WEEKEVENTREG_ENTERED_IKANA_GRAVEYARD,
    WEEKEVENTREG_ENTERED_ROMANI_RANCH,
    WEEKEVENTREG_ENTERED_GORMAN_TRACK,
    WEEKEVENTREG_ENTERED_MOUNTAIN_VILLAGE_WINTER,
    WEEKEVENTREG_ENTERED_GORON_SHRINE,
    WEEKEVENTREG_ENTERED_SNOWHEAD,
    WEEKEVENTREG_ENTERED_SOUTHERN_SWAMP_POISONED,
    WEEKEVENTREG_ENTERED_WOODFALL,
    WEEKEVENTREG_ENTERED_DEKU_PALACE,
    WEEKEVENTREG_ENTERED_GREAT_BAY_COAST,
    WEEKEVENTREG_ENTERED_PIRATES_FORTRESS,
    WEEKEVENTREG_ENTERED_ZORA_HALL,
    WEEKEVENTREG_ENTERED_WATERFALL_RAPIDS,
    WEEKEVENTREG_ENTERED_IKANA_CANYON,
    WEEKEVENTREG_ENTERED_IKANA_CASTLE,
    WEEKEVENTREG_ENTERED_STONE_TOWER,
    WEEKEVENTREG_ENTERED_STONE_TOWER_INVERTED,
    WEEKEVENTREG_ENTERED_EAST_CLOCK_TOWN,
    WEEKEVENTREG_ENTERED_WEST_CLOCK_TOWN,
    WEEKEVENTREG_ENTERED_NORTH_CLOCK_TOWN,
    WEEKEVENTREG_ENTERED_WOODFALL_TEMPLE,
    WEEKEVENTREG_ENTERED_SNOWHEAD_TEMPLE,
    WEEKEVENTREG_ENTERED_PIRATES_FORTRESS_EXTERIOR,
    WEEKEVENTREG_ENTERED_STONE_TOWER_TEMPLE,
    WEEKEVENTREG_ENTERED_STONE_TOWER_TEMPLE_INVERTED,
    WEEKEVENTREG_ENTERED_THE_MOON,
    WEEKEVENTREG_ENTERED_MOON_DEKU_TRIAL,
    WEEKEVENTREG_ENTERED_MOON_GORON_TRIAL,
    WEEKEVENTREG_ENTERED_MOON_ZORA_TRIAL,
    WEEKEVENTREG_ENTERED_WOODFALL_TEMPLE_PRISON,
    // Sold out. Every player buys their own (IsBought, IsSoldOnly), so nobody buys it for the others.
    WEEKEVENTREG_BOUGHT_CURIOSITY_SHOP_SPECIAL_ITEM,
    WEEKEVENTREG_RECEIVED_BUSINESS_SCRUB_HEART_PIECE,
};

bool IsProgressEvent(int event) {
    return std::find(std::begin(PROGRESS_EVENTS), std::end(PROGRESS_EVENTS), event) != std::end(PROGRESS_EVENTS);
}

// Numbers, not flags: the texts of the dog race and the state of the horse race.
bool IsNumberEvent(int event) {
    int byte = event >> 8;
    return (byte >= 42 && byte <= 48) || (byte == 92 && (event & WEEKEVENTREG_HORSE_RACE_STATE_MASK) != 0);
}

// What the story has done: the cleared temples, the side quests and what the
// characters remember. The scarecrow song is not a flag, so it stays with each player.
bool IsStoryEvent(int event) {
    int byte = event >> 8;
    int mask = event & 0xFF;
    if (byte < 0 || byte >= (int)ARRAY_COUNT(gSaveContext.save.saveInfo.weekEventReg) || mask == 0) {
        return false;
    }
    if (IsNumberEvent(event) || IsProgressEvent(event)) {
        return false;
    }
    return std::find(std::begin(LOCAL_EVENTS), std::end(LOCAL_EVENTS), event) == std::end(LOCAL_EVENTS);
}

// Handover events go with Sync Quests, the others with Sync Story.
bool IsSharedEvent(int event) {
    return IsHandoverEvent(event) ? IsQuestOn() : IsStoryOn() && IsStoryEvent(event);
}

int EventBit(int event) {
    int bit = 0;
    while (bit < 7 && (event & (1 << bit)) == 0) {
        bit++;
    }
    return bit;
}

// MARK: - Quests in progress

// A quest that a player starts takes the players near them along, as the cutscenes
// do: Cremia's cart, Lulu's way to the band, Aveil throwing the player out, and
// Captain Keeta's race. Each game then runs it to its own end, except for the cart
// (CartSync). What it leads to is shared (ESCORTED_CREMIA). A player who was not near
// only gets that end.
constexpr int ACTIVITY_EVENTS[] = { WEEKEVENTREG_31_80, WEEKEVENTREG_78_01, WEEKEVENTREG_80_08, WEEKEVENTREG_85_40 };
std::vector<int> sOwnActivities;

bool IsActivityEvent(int event) {
    return std::find(std::begin(ACTIVITY_EVENTS), std::end(ACTIVITY_EVENTS), event) != std::end(ACTIVITY_EVENTS);
}

// The same as for the cutscenes (IsNearCutscene in Packets.cpp).
bool IsNearPlayer(int scene, int layer, int room, const Vec3f& pos) {
    constexpr f32 JOIN_DIST_SQ = 1000.0f * 1000.0f;
    Vec3f own = GET_PLAYER(gPlayState)->actor.world.pos;
    return scene == gPlayState->sceneId && layer == gSaveContext.sceneLayer &&
           room == gPlayState->roomCtx.curRoom.num && Math3D_Vec3fDistSq(&own, (Vec3f*)&pos) <= JOIN_DIST_SQ;
}

// Sent in Update, when the game that set the flag also has the scene that the quest
// goes to.
void SendOwnActivities() {
    for (int event : sOwnActivities) {
        if (event == WEEKEVENTREG_31_80) {
            CartSync::OnStart(MMOnline::Instance->ownClientId);
        }
        const Vec3f& pos = GET_PLAYER(gPlayState)->actor.world.pos;
        nlohmann::json payload{ { "type", "WORLD_ACTIVITY" },
                                { "event", event },
                                { "scene", (int)gPlayState->sceneId },
                                { "layer", (int)gSaveContext.sceneLayer },
                                { "room", (int)gPlayState->roomCtx.curRoom.num },
                                { "x", pos.x },
                                { "y", pos.y },
                                { "z", pos.z } };
        if (gPlayState->transitionTrigger == TRANS_TRIGGER_START) {
            payload["entrance"] = (int)gPlayState->nextEntrance;
            payload["index"] = (int)gSaveContext.nextCutsceneIndex;
            payload["transition"] = (int)gPlayState->transitionType;
            payload["nextTransition"] = (int)gSaveContext.nextTransitionType;
        }
        sOutPackets.push_back(payload);
        SPDLOG_INFO("[MMOnline] Started a quest for the players near: flag {:#06x}", event);
    }
    sOwnActivities.clear();
}

void ReceiveActivity(const nlohmann::json& payload) {
    int event = Int(payload, "event", 0);
    if (event == WEEKEVENTREG_31_80) {
        CartSync::OnCartOut();
    }
    Vec3f pos = { (f32)payload.value("x", 0.0), (f32)payload.value("y", 0.0), (f32)payload.value("z", 0.0) };
    if (!IsActivityEvent(event) || CHECK_WEEKEVENTREG(event) ||
        !IsNearPlayer(Int(payload, "scene", -1), Int(payload, "layer", -1), Int(payload, "room", -1), pos)) {
        return;
    }
    bool hasExit = payload.contains("entrance");
    if (hasExit) {
        // A player who cannot go along now does not join at all.
        if (gPlayState->transitionTrigger != TRANS_TRIGGER_OFF || gPlayState->transitionMode != TRANS_MODE_OFF ||
            gPlayState->pauseCtx.state != PAUSE_STATE_OFF) {
            return;
        }
        gPlayState->nextEntrance = (u16)Int(payload, "entrance", 0);
        gSaveContext.nextCutsceneIndex = (u16)Int(payload, "index", 0);
        gPlayState->transitionType = (u8)Int(payload, "transition", TRANS_TYPE_FADE_BLACK);
        gSaveContext.nextTransitionType = (u8)Int(payload, "nextTransition", TRANS_NEXT_TYPE_DEFAULT);
        gPlayState->transitionTrigger = TRANS_TRIGGER_START;
    }
    // Without the hook: this game does not start it for others again.
    WEEKEVENTREG(event >> 8) |= event & 0xFF;
    if (event == WEEKEVENTREG_31_80) {
        CartSync::OnStart((uint32_t)Int(payload, "clientId", 0));
    }
    SPDLOG_INFO("[MMOnline] Joined the quest of a player near: flag {:#06x}{}", event,
                hasExit ? fmt::format(", to entrance {:#x}", Int(payload, "entrance", 0)) : std::string());
}

void OnOwnEvent(int event, bool on) {
    // Only the start goes out. Each game ends the quest itself.
    if (IsActivityEvent(event)) {
        if (on && IsReady() && IsStoryOn()) {
            sOwnActivities.push_back(event);
        }
        return;
    }
    if (!CanRecord() || !IsSharedEvent(event)) {
        return;
    }
    int bit = EventBit(event);
    FlagId id{ event >> 8, WORD_EVENT, bit };
    if (IsFlickering(id)) {
        return;
    }
    AddChange(id, on, EventStaysInNewCycle(event));
}

// MARK: - The Bombers

extern "C" void EnBomjimb_SitCaught(Actor* thisx);
extern "C" void MMOnline_KeepNpcHere(Actor* actor);
// z_actor.c: spawns an actor of the list of the room, as the scene does.
extern "C" Actor* Actor_SpawnEntry(ActorContext* actorCtx, ActorEntry* actorEntry, PlayState* play);

// The game of the Bombers belongs to the story: it leads to the Bombers' Notebook and
// the hideout. The room has its flags, and each machine runs the Bombers for its own
// player, while they move as in the game of the room master (IsPoseOnlyNpc in
// Packets.cpp). A Bomber that another player caught sits down here.
constexpr int BOMBER_CAUGHT_EVENTS[] = { WEEKEVENTREG_11_01, WEEKEVENTREG_11_02, WEEKEVENTREG_11_04, WEEKEVENTREG_11_08,
                                         WEEKEVENTREG_11_10 };
// The Bombers that another player caught, by number, and the start and the end of
// the game in the game of another player.
int sBombersCaughtElsewhere = 0;
bool sBombersStartedElsewhere = false;
bool sBombersWonElsewhere = false;
void ResetBomberClaims();

void OnBombersEvent(int event, bool on) {
    if (!on) {
        return;
    }
    for (int i = 0; i < (int)ARRAY_COUNT(BOMBER_CAUGHT_EVENTS); i++) {
        if (event == BOMBER_CAUGHT_EVENTS[i]) {
            sBombersCaughtElsewhere |= 1 << i;
        }
    }
    sBombersStartedElsewhere |= event == WEEKEVENTREG_73_10 || event == WEEKEVENTREG_85_02;
    sBombersWonElsewhere |= event == WEEKEVENTREG_75_40;
}

// Who catches a Bomber is the room's to say. The first player who reaches one gets
// it: the server keeps the caught Bombers in their story flags. Without it two
// players could catch the same Bomber, and count it twice or wait on each other.
enum class BomberClaim { None, Waiting, Caught, Taken };
struct BomberClaimState {
    BomberClaim state = BomberClaim::None;
    int64_t sinceMs = 0;
};
BomberClaimState sBomberClaims[ARRAY_COUNT(BOMBER_CAUGHT_EVENTS)];

// The start of the game: Jim's Bombers run off, and the scene loads again, which
// brings out the hidden Bombers. A player near the one who starts it sees the same
// (EnBomjima_MMOnlineStartRemote). Any other player in a scene with hidden Bombers
// gets them at once, without loading the scene again.
struct BombersStart {
    bool pending = false;
    bool running = false;
    int64_t sinceMs = 0;
    Vec3f pos{};
};
BombersStart sBombersStart;

void ReceiveBombersStart(const nlohmann::json& payload) {
    // As far as the cutscenes of another player reach (IsNearCutscene in Packets.cpp).
    constexpr f32 NEAR_DIST = 1000.0f;
    if (!IsStoryOn() || Int(payload, "scene", -1) != (int)gPlayState->sceneId || !payload.contains("pos") ||
        !payload["pos"].is_array() || payload["pos"].size() < 3) {
        return;
    }
    Vec3f pos = { payload["pos"][0].get<f32>(), payload["pos"][1].get<f32>(), payload["pos"][2].get<f32>() };
    Vec3f& own = GET_PLAYER(gPlayState)->actor.world.pos;
    if (!(Math3D_Vec3fDistSq(&own, &pos) <= SQ(NEAR_DIST))) {
        return;
    }
    sBombersStart = { true, false, NowMs(), pos };
    SPDLOG_INFO("[MMOnline] Client {} starts the game of the Bombers next to this player",
                Int(payload, "clientId", 0));
}

bool IsFreeForBombersStart() {
    return gPlayState->msgCtx.msgMode == MSGMODE_NONE && !Play_InCsMode(gPlayState) &&
           CutsceneManager_GetCurrentCsId() == CS_ID_NONE && gPlayState->transitionTrigger == TRANS_TRIGGER_OFF &&
           gPlayState->transitionMode == TRANS_MODE_OFF && gPlayState->pauseCtx.state == PAUSE_STATE_OFF;
}

// Runs every frame, also in the cutscene.
void UpdateBombersStart() {
    // The player can be in a conversation or a menu when it starts.
    constexpr int64_t START_WAIT_MS = 5000;
    // Longer than the cutscene. The scene loads again at its end.
    constexpr int64_t RUN_MS = 60000;
    BombersStart& start = sBombersStart;
    int64_t now = NowMs();

    if (start.running) {
        if (now - start.sinceMs > RUN_MS) {
            start = {};
            return;
        }
        // Jim and his Bombers run here, for this player's cutscene. The copies of
        // another player must not move them.
        for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr;
             actor = actor->next) {
            if (actor->id == ACTOR_EN_BOMJIMA && actor->update != nullptr) {
                MMOnline_KeepNpcHere(actor);
            }
        }
        return;
    }
    if (!start.pending) {
        return;
    }
    if (now - start.sinceMs > START_WAIT_MS) {
        // The hidden Bombers come out without the cutscene (UpdateBombers).
        start = {};
        return;
    }
    if (!IsFreeForBombersStart()) {
        return;
    }
    Actor* jim = nullptr;
    f32 bestSq = SQ(200.0f);
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->id == ACTOR_EN_BOMJIMA && actor->update != nullptr) {
            f32 distSq = Math3D_Vec3fDistSq(&actor->home.pos, &start.pos);
            if (distSq < bestSq) {
                bestSq = distSq;
                jim = actor;
            }
        }
    }
    start.pending = false;
    if (jim == nullptr || !EnBomjima_MMOnlineStartRemote(jim, gPlayState)) {
        start = {};
        return;
    }
    start.running = true;
    start.sinceMs = now;
    MMOnline_KeepNpcHere(jim);
    // The other player popped the balloon already.
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_PROP].first; actor != nullptr; actor = actor->next) {
        if (actor->id == ACTOR_EN_BOMBAL && actor->update != nullptr) {
            Actor_Kill(actor);
        }
    }
    SPDLOG_INFO("[MMOnline] The Bombers run off here too");
}

// An actor of this scene that left when it loaded, or since, comes back from the list
// of the room, as the scene would spawn it. Its init decides whether it stays.
// With `params`, only the ones with these.
void SpawnRoomActors(s16 id, s32 category, const char* what, int params = -1) {
    ActorEntry* entries = gPlayState->setupActorList;
    s32 count = ABS(gPlayState->numSetupActors);
    if (entries == nullptr) {
        return;
    }
    for (s32 i = 0; i < count; i++) {
        ActorEntry* entry = &entries[i];
        if ((entry->id & 0x1FFF) != id || (params >= 0 && entry->params != params)) {
            continue;
        }
        s32 halfDays = ((entry->rot.x & 7) << 7) | (entry->rot.z & 0x7F);
        if (halfDays != 0 && !(halfDays & gPlayState->actorCtx.halfDaysBit)) {
            continue;
        }
        Vec3f home = { (f32)entry->pos.x, (f32)entry->pos.y, (f32)entry->pos.z };
        bool there = false;
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = actor->next) {
            if (actor->id == id && actor->update != nullptr && Math3D_Vec3fDistSq(&actor->home.pos, &home) < 1.0f) {
                there = true;
                break;
            }
        }
        if (there) {
            continue;
        }
        currentActorListIndex = (s16)i;
        Actor* actor = Actor_SpawnEntry(&gPlayState->actorCtx, entry, gPlayState);
        currentActorListIndex = -1;
        if (actor != nullptr) {
            SPDLOG_INFO("[MMOnline] {} comes back", what);
        }
    }
}

// The hidden Bombers left when the scene loaded, because the game had not started.
// A caught one leaves again in its init.
void SpawnHiddenBombers() {
    SpawnRoomActors(ACTOR_EN_BOMJIMB, ACTORCAT_NPC, "A hidden Bomber (another player started the game)");
}

// The game of the Bombers lasts for one day (Sram_IncrementDay). Each machine clears
// it at its own dawn, and the room clears its flags at its dawn (StartNewWorldDay on
// the server). Then the Bombers who hid or sat leave, and Jim and his balloon are
// back, as when the scene loads again.
s16 sBombersCsId = CS_ID_NONE;
s16 sBombersCsScene = -1;
bool sBombersNewDay = false;
int64_t sBombersNewDayMs = 0;

bool IsBombersGameOn() {
    return CHECK_WEEKEVENTREG(WEEKEVENTREG_73_10) || CHECK_WEEKEVENTREG(WEEKEVENTREG_85_02);
}

void ClearBombersGame() {
    // Without the hook: the room clears its own flags at its dawn. A message from this
    // machine could come after a game that started there on the new day.
    WEEKEVENTREG(WEEKEVENTREG_73_10 >> 8) &= ~(WEEKEVENTREG_73_10 & 0xFF);
    WEEKEVENTREG(WEEKEVENTREG_85_02 >> 8) &= ~(WEEKEVENTREG_85_02 & 0xFF);
    SaveInfo& info = gSaveContext.save.saveInfo;
    info.bombersCaughtNum = 0;
    memset(info.bombersCaughtOrder, 0, sizeof(info.bombersCaughtOrder));
}

// Returns true while the end of the game waits for this player.
bool UpdateBombersNewDay() {
    // The flags of the room come a moment after the dawn of this machine.
    constexpr int64_t ROOM_WAIT_MS = 10000;
    if (!sBombersNewDay) {
        return false;
    }
    if (IsBombersGameOn() && NowMs() - sBombersNewDayMs < ROOM_WAIT_MS) {
        return true;
    }
    if (Play_InCsMode(gPlayState) || gPlayState->msgCtx.msgMode != MSGMODE_NONE ||
        gPlayState->transitionTrigger != TRANS_TRIGGER_OFF || gPlayState->transitionMode != TRANS_MODE_OFF) {
        return true;
    }
    sBombersNewDay = false;
    if (IsBombersGameOn()) {
        // A player started it again on the new day.
        return false;
    }
    sBombersStartedElsewhere = false;
    sBombersCaughtElsewhere = 0;
    sBombersStart = {};
    ResetBomberClaims();
    int left = 0;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->id == ACTOR_EN_BOMJIMB && actor->update != nullptr) {
            Actor_Kill(actor);
            left++;
        }
    }
    SpawnRoomActors(ACTOR_EN_BOMJIMA, ACTORCAT_NPC, "Jim");
    SpawnRoomActors(ACTOR_EN_BOMBAL, ACTORCAT_PROP, "Jim's balloon");
    SPDLOG_INFO("[MMOnline] A new day: the game of the Bombers is over ({} Bombers leave)", left);
    return false;
}

void ResetBomberClaims() {
    for (BomberClaimState& claim : sBomberClaims) {
        claim = {};
    }
}

void ReceiveBomberAnswer(const nlohmann::json& payload) {
    int number = Int(payload, "number", -1);
    if (number < 0 || number >= (int)ARRAY_COUNT(sBomberClaims) ||
        sBomberClaims[number].state != BomberClaim::Waiting) {
        return;
    }
    bool ok = payload.value("ok", false);
    sBomberClaims[number].state = ok ? BomberClaim::Caught : BomberClaim::Taken;
    SPDLOG_INFO("[MMOnline] Bomber {}: {}", number + 1, ok ? "this player caught them" : "another player was first");
}

void UpdateBombers() {
    // The count follows the caught Bombers, the flags of the room. The game counts
    // them itself as each one is caught, so this only changes with the other players.
    SaveInfo& info = gSaveContext.save.saveInfo;
    int caught = 0;
    // Who was caught stays in the flags after the day of the game, until the next start.
    for (int event : BOMBER_CAUGHT_EVENTS) {
        caught += (IsBombersGameOn() && CHECK_WEEKEVENTREG(event)) ? 1 : 0;
    }
    if (caught != info.bombersCaughtNum) {
        // The order: the ones that this player knew first, then the new ones.
        s8 order[ARRAY_COUNT(info.bombersCaughtOrder)] = {};
        int count = 0;
        for (int i = 0; i < info.bombersCaughtNum && i < (int)ARRAY_COUNT(order); i++) {
            int number = info.bombersCaughtOrder[i];
            if (number >= 1 && number <= 5 && CHECK_WEEKEVENTREG(BOMBER_CAUGHT_EVENTS[number - 1]) &&
                std::find(order, order + count, number) == order + count) {
                order[count++] = (s8)number;
            }
        }
        for (int i = 0; i < (int)ARRAY_COUNT(BOMBER_CAUGHT_EVENTS) && count < (int)ARRAY_COUNT(order); i++) {
            if (CHECK_WEEKEVENTREG(BOMBER_CAUGHT_EVENTS[i]) &&
                std::find(order, order + count, (s8)(i + 1)) == order + count) {
                order[count++] = (s8)(i + 1);
            }
        }
        memcpy(info.bombersCaughtOrder, order, sizeof(order));
        info.bombersCaughtNum = (s8)caught;
        SPDLOG_INFO("[MMOnline] The room has {} of the Bombers caught", caught);
    }

    if (UpdateBombersNewDay()) {
        return;
    }
    UpdateBombersStart();
    // A Bomber in a conversation or a cutscene with this player leaves after it. Jim
    // sends the Bombers off here first, and the scene loads again after it.
    if ((sBombersCaughtElsewhere == 0 && !sBombersStartedElsewhere && !sBombersWonElsewhere) ||
        Play_InCsMode(gPlayState) || gPlayState->msgCtx.msgMode != MSGMODE_NONE || sBombersStart.pending ||
        sBombersStart.running) {
        return;
    }
    if (sBombersStartedElsewhere && !sBombersWonElsewhere) {
        SpawnHiddenBombers();
    }
    // As their own code does when the scene loads with these flags.
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->update == nullptr) {
            continue;
        }
        bool leaves = false;
        if (actor->id == ACTOR_EN_BOMJIMB) {
            // It sits down, as after a catch in this game.
            int number = ((EnBomjimb*)actor)->unk_2C8;
            if (sBombersWonElsewhere || (number >= 0 && number < 5 && (sBombersCaughtElsewhere & (1 << number)))) {
                EnBomjimb_SitCaught(actor);
                SPDLOG_INFO("[MMOnline] Bomber {} sits down: another player caught them", number + 1);
            }
        } else if (actor->id == ACTOR_EN_BOMJIMA) {
            // Jim leads the game. He leaves when it starts.
            leaves = sBombersStartedElsewhere || sBombersWonElsewhere;
        }
        if (leaves) {
            Actor_Kill(actor);
            SPDLOG_INFO("[MMOnline] Jim leaves: another player started the game");
        }
    }
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_PROP].first; actor != nullptr; actor = actor->next) {
        if (actor->id == ACTOR_EN_BOMBAL && actor->update != nullptr &&
            (sBombersStartedElsewhere || sBombersWonElsewhere)) {
            Actor_Kill(actor);
        }
    }
    sBombersCaughtElsewhere = 0;
    sBombersStartedElsewhere = false;
    sBombersWonElsewhere = false;
}

} // namespace

// The day changed to the day of the room (EnTest4, DayTelop, the clock of the room) in
// place of Sram_IncrementDay. What it clears for the next day is cleared here.
extern "C" void MMOnline_OnNewDay(int oldDay, int newDay) {
    if (newDay <= oldDay || oldDay == 0) {
        return;
    }
    if (!SharesStory() || sCycle == 0) {
        // The room does not keep the game: this game clears it, as offline.
        ClearBombersGame();
    } else {
        SaveInfo& info = gSaveContext.save.saveInfo;
        info.bombersCaughtNum = 0;
        memset(info.bombersCaughtOrder, 0, sizeof(info.bombersCaughtOrder));
    }
    sBombersNewDay = gPlayState != nullptr;
    sBombersNewDayMs = NowMs();
}

// Jim's cutscene of the start, while it runs. Every player near plays it in their own
// game (EnBomjima_MMOnlineStartRemote), so it does not go to them as a cutscene to join:
// they then waited for its end before their own start, and saw it all late.
extern "C" int MMOnline_IsBombersCutscene(s16 csId) {
    return csId != CS_ID_NONE && csId == sBombersCsId && gPlayState != nullptr &&
           gPlayState->sceneId == sBombersCsScene;
}

extern "C" void MMOnline_OnBombersStart(Actor* jim, s16 csId, s32 own) {
    sBombersCsId = csId;
    sBombersCsScene = gPlayState->sceneId;
    if (!own || !SharesStory() || sCycle == 0) {
        return;
    }
    Send({ { "type", "WORLD_BOMBERS_START" },
           { "scene", (int)gPlayState->sceneId },
           { "pos", nlohmann::json::array({ jim->home.pos.x, jim->home.pos.y, jim->home.pos.z }) } });
}

extern "C" int MMOnline_ClaimBomber(int number) {
    // Offline, or without the story of the room, the game catches it alone.
    if (number < 0 || number >= (int)ARRAY_COUNT(sBomberClaims) || !SharesStory() || sCycle == 0) {
        return 1;
    }
    int event = BOMBER_CAUGHT_EVENTS[number];
    if (CHECK_WEEKEVENTREG(event)) {
        return -1;
    }
    BomberClaimState& claim = sBomberClaims[number];
    if (claim.state != BomberClaim::None) {
        return 0;
    }
    claim = { BomberClaim::Waiting, NowMs() };
    int bit = EventBit(event);
    bool keep = EventStaysInNewCycle(event);
    Send({ { "type", "WORLD_BOMBER_CATCH" }, { "number", number }, { "bit", bit }, { "keep", keep } });
    return 0;
}

extern "C" int MMOnline_BomberCatchAnswer(int number) {
    // Longer than any answer of a server that is there.
    constexpr int64_t WAIT_MS = 3000;
    if (number < 0 || number >= (int)ARRAY_COUNT(sBomberClaims)) {
        return 2;
    }
    BomberClaimState& claim = sBomberClaims[number];
    BomberClaim state = claim.state;
    if (state == BomberClaim::Waiting && SharesStory() && NowMs() - claim.sinceMs < WAIT_MS) {
        return 0;
    }
    claim = {};
    switch (state) {
        case BomberClaim::Caught:
            return 1;
        case BomberClaim::Taken:
            return -1;
        default:
            return 2;
    }
}

namespace {

void RemoveClockTownFairy();

void OnRewardFlag(int event);

void ApplyEvent(int event, bool on, bool isNew) {
    if (!IsSharedEvent(event) || (CHECK_WEEKEVENTREG(event) != 0) == on) {
        return;
    }
    if (on && isNew) {
        SceneSync::OnEventOfOthers(event);
        OnRewardFlag(event);
    }
    // Without the hook, so it does not go out again.
    u8& byte = WEEKEVENTREG(event >> 8);
    byte = on ? (byte | (event & 0xFF)) : (byte & ~(event & 0xFF));
    OnBombersEvent(event, on);
    if (on && event == WEEKEVENTREG_08_80) {
        RemoveClockTownFairy();
    }
    if (!on || !(IsHandoverEvent(event) || IsLeavingEvent(event))) {
        return;
    }
    if (event == WEEKEVENTREG_86_01 || event == WEEKEVENTREG_89_08 || event == WEEKEVENTREG_90_01) {
        // The postman takes his next step some time after this.
        D_801F4E78 = CURRENT_TIME;
    }
    sLeaving.push_back({ event, isNew ? NowMs() : 0 });
}

extern "C" void EnYb_Disappear(EnYb* yb, PlayState* play);
extern "C" void EnYb_Idle(EnYb* yb, PlayState* play);
extern "C" void EnMinifrog_SpawnDust(EnMinifrog* frog, PlayState* play);
extern "C" void EnBombers2_SetupAwaitTalk(EnBombers2* guard);
extern "C" void EnDt_SetupRegularState(EnDt* mayor, PlayState* play);

// As the actor does it in the game of the player who finished with it. Returns true when the
// actor needs no more help. The caller waits for the end of a text or a cutscene here.
bool LeaveLikeThere(Actor* actor, int event) {
    if (actor->init != nullptr) {
        return true; // it has yet to look at the flag itself
    }
    switch (event) {
        case WEEKEVENTREG_82_04: {
            EnYb* kamaro = (EnYb*)actor;
            if (kamaro->alpha == 0 || !(actor->flags & ACTOR_FLAG_INSIDE_CULLING_VOLUME)) {
                Actor_Kill(actor); // not there before midnight, or nobody here looks at him
            } else if (kamaro->actionFunc == EnYb_Idle) {
                kamaro->actor.flags &= ~ACTOR_FLAG_ATTENTION_ENABLED;
                kamaro->actionFunc = EnYb_Disappear;
                MMOnline_KeepNpcHere(actor);
            }
            return false; // until he is gone: another game can still send him
        }
        case WEEKEVENTREG_32_40:
        case WEEKEVENTREG_32_80:
        case WEEKEVENTREG_33_01:
        case WEEKEVENTREG_33_02:
            EnMinifrog_SpawnDust((EnMinifrog*)actor, gPlayState);
            SoundSource_PlaySfxAtFixedWorldPos(gPlayState, &actor->world.pos, 30, NA_SE_EN_NPC_FADEAWAY);
            Actor_Kill(actor);
            return true;
        case WEEKEVENTREG_RESOLVED_MAYOR_MEETING:
            if (actor->id != ACTOR_EN_DT) {
                Actor_Kill(actor);
                return true;
            }
            // Without the flag of his Heart Piece he would start to talk to the player here.
            if (!CHECK_WEEKEVENTREG(WEEKEVENTREG_RECEIVED_MAYOR_HEART_PIECE)) {
                return false;
            }
            ((EnDt*)actor)->npcEnMuto = nullptr;
            ((EnDt*)actor)->npcEnBaisen = nullptr;
            EnDt_SetupRegularState((EnDt*)actor, gPlayState);
            return true;
        case WEEKEVENTREG_ENTERED_BOMBERS_CODE: {
            EnBombers2* guard = (EnBombers2*)actor;
            if (!guard->hasMovedAside) {
                // As in EnBombers2_Init.
                s16 side = actor->home.rot.y + 0xC100;
                actor->world.pos.x = actor->home.pos.x + Math_SinS(side) * 50.0f;
                actor->world.pos.z = actor->home.pos.z + Math_CosS(side) * 50.0f;
                guard->hasMovedAside = true;
                EnBombers2_SetupAwaitTalk(guard);
            }
            return true;
        }
        case WEEKEVENTREG_73_04:
            Actor_Kill(actor);
            return true;
        default:
            return true;
    }
}

bool IsLeavingActor(const Actor* actor, int event) {
    switch (event) {
        case WEEKEVENTREG_82_04:
            return actor->id == ACTOR_EN_YB;
        case WEEKEVENTREG_32_40:
        case WEEKEVENTREG_32_80:
        case WEEKEVENTREG_33_01:
        case WEEKEVENTREG_33_02: {
            int frog = event == WEEKEVENTREG_32_40   ? FROG_CYAN
                       : event == WEEKEVENTREG_32_80 ? FROG_PINK
                       : event == WEEKEVENTREG_33_01 ? FROG_BLUE
                                                     : FROG_WHITE;
            return actor->id == ACTOR_EN_MINIFROG && !EN_FROG_IS_RETURNED(actor) && (actor->params & 0xF) == frog;
        }
        case WEEKEVENTREG_RESOLVED_MAYOR_MEETING:
            return actor->id == ACTOR_EN_DT ||
                   ((actor->id == ACTOR_EN_MUTO || actor->id == ACTOR_EN_BAISEN || actor->id == ACTOR_EN_HEISHI) &&
                    actor->params != 0) ||
                   (actor->id == ACTOR_EN_DAIKU && (actor->params & 0xFF) == 0);
        case WEEKEVENTREG_ENTERED_BOMBERS_CODE:
            return actor->id == ACTOR_EN_BOMBERS2;
        case WEEKEVENTREG_74_40:
            return actor->id == ACTOR_OBJ_MOON_STONE;
        case WEEKEVENTREG_RECEIVED_LAND_TITLE_DEED:
            return actor->id == ACTOR_EN_SELLNUTS;
        case WEEKEVENTREG_73_04:
            return actor->id == ACTOR_EN_SELLNUTS && (actor->params & 1);
        case WEEKEVENTREG_61_10:
        case WEEKEVENTREG_61_80:
        case WEEKEVENTREG_62_04:
        case WEEKEVENTREG_62_20: {
            int place = event == WEEKEVENTREG_61_10   ? 0
                        : event == WEEKEVENTREG_61_80 ? 1
                        : event == WEEKEVENTREG_62_04 ? 2
                                                      : 3;
            return actor->id == ACTOR_EN_AKINDONUTS && ENAKINDONUTS_GET_3(actor) == place && !ENAKINDONUTS_GET_4(actor);
        }
        default:
            return false;
    }
}

// The scrub flies away in the game of the player who traded. It moves here too,
// and is gone when it is high up or when it did not move at all.
void UpdateLeaving() {
    constexpr int64_t MAX_STAY_MS = 45000;
    constexpr f32 GONE_HEIGHT = 300.0f;

    // The camera of a cutscene can still look at it.
    if (sLeaving.empty() || gPlayState->msgCtx.msgMode != MSGMODE_NONE ||
        CutsceneManager_GetCurrentCsId() != CS_ID_NONE) {
        return;
    }
    int64_t now = NowMs();
    std::erase_if(sLeaving, [now](const Leaving& leaving) {
        bool isFound = false;
        if (leaving.event == WEEKEVENTREG_RESOLVED_MAYOR_MEETING && gPlayState->sceneId == SCENE_SONCHONOIE) {
            // They stand in the hall now.
            SpawnRoomActors(ACTOR_EN_BAISEN, ACTORCAT_NPC, "Viscen", 0);
            SpawnRoomActors(ACTOR_EN_HEISHI, ACTORCAT_NPC, "The guard of the mayor", 0);
        }
        for (int category : { ACTORCAT_NPC, ACTORCAT_PROP, ACTORCAT_ITEMACTION, ACTORCAT_BG, ACTORCAT_MISC }) {
            for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr;
                 actor = actor->next) {
                if (actor->update == nullptr || !IsLeavingActor(actor, leaving.event)) {
                    continue;
                }
                if (IsLeavingEvent(leaving.event)) {
                    isFound = !LeaveLikeThere(actor, leaving.event) || isFound;
                    continue;
                }
                if (actor->id == ACTOR_OBJ_MOON_STONE || now - leaving.startMs > MAX_STAY_MS ||
                    actor->world.pos.y - actor->home.pos.y > GONE_HEIGHT) {
                    Actor_Kill(actor);
                } else {
                    isFound = true;
                }
            }
        }
        return !isFound;
    });
}

// MARK: - Owl statues and the map

// The game sets these without a hook, so Update compares them with what it knew.
constexpr int MAP_WORD_COUNT = ARRAY_COUNT(gSaveContext.save.saveInfo.scenesVisible) + 2;
// The temples, by their scene. Other scenes use the same word for other things.
constexpr int FLOOR_SCENES[] = { SCENE_MITURIN, SCENE_HAKUGIN, SCENE_SEA, SCENE_INISIE_N };
// One bit for each floor (SET_DUNGEON_FLOOR_VISITED, FLOOR_INDEX_MAX).
constexpr u32 FLOOR_BITS = (1u << (FLOOR_INDEX_MAX + 1)) - 1;

u16 sKnownOwls = 0;
u32 sKnownMap[MAP_WORD_COUNT] = {};
u32 sKnownFloors[ARRAY_COUNT(FLOOR_SCENES)] = {};

// The Tingle maps and their clouds, then the regions that the player has reached.
u32* MapWord(int index) {
    SaveInfo& info = gSaveContext.save.saveInfo;
    int scenes = ARRAY_COUNT(info.scenesVisible);
    if (index >= 0 && index < scenes) {
        return &info.scenesVisible[index];
    }
    if (index == scenes) {
        return &info.regionsVisited;
    }
    if (index == scenes + 1) {
        return &info.worldMapCloudVisibility;
    }
    return nullptr;
}

int FloorIndex(int scene) {
    for (int i = 0; i < (int)ARRAY_COUNT(FLOOR_SCENES); i++) {
        if (FLOOR_SCENES[i] == scene) {
            return i;
        }
    }
    return -1;
}

u32& FloorWord(int index) {
    return gSaveContext.save.saveInfo.permanentSceneFlags[FLOOR_SCENES[index]].unk_14;
}

// What the room has now. Later changes are sent.
void ReadOwnProgress() {
    sKnownOwls = gSaveContext.save.saveInfo.playerData.owlActivationFlags;
    for (int i = 0; i < MAP_WORD_COUNT; i++) {
        sKnownMap[i] = *MapWord(i);
    }
    for (int i = 0; i < (int)ARRAY_COUNT(FLOOR_SCENES); i++) {
        sKnownFloors[i] = FloorWord(i) & FLOOR_BITS;
    }
}

void SendProgressBits(int scene, int word, u32 bits, bool keep) {
    for (int bit = 0; bit < 32; bit++) {
        if ((bits & (1u << bit)) == 0) {
            continue;
        }
        AddChange({ scene, word, bit }, true, keep);
    }
}

// Only what comes on is sent. The Song of Time clears the floors on every client
// and on the server by itself.
void WatchProgress() {
    u16 owls = gSaveContext.save.saveInfo.playerData.owlActivationFlags;
    SendProgressBits(0, WORD_OWL, owls & ~sKnownOwls, true);
    sKnownOwls = owls;
    for (int i = 0; i < MAP_WORD_COUNT; i++) {
        u32 now = *MapWord(i);
        SendProgressBits(i, WORD_MAP, now & ~sKnownMap[i], true);
        sKnownMap[i] = now;
    }
    for (int i = 0; i < (int)ARRAY_COUNT(FLOOR_SCENES); i++) {
        u32 now = FloorWord(i) & FLOOR_BITS;
        SendProgressBits(FLOOR_SCENES[i], WORD_FLOOR, now & ~sKnownFloors[i], false);
        sKnownFloors[i] = now;
    }
}

void ApplyProgress(const FlagId& flag, bool on) {
    if (!on || !IsWorldOn() || flag.bit < 0 || flag.bit >= 32) {
        return;
    }
    u32 bit = 1u << flag.bit;
    if (flag.word == WORD_OWL && flag.scene == 0 && flag.bit < 16) {
        gSaveContext.save.saveInfo.playerData.owlActivationFlags |= (u16)bit;
        sKnownOwls |= (u16)bit;
    } else if (flag.word == WORD_MAP && MapWord(flag.scene) != nullptr) {
        *MapWord(flag.scene) |= bit;
        sKnownMap[flag.scene] |= bit;
    } else if (flag.word == WORD_FLOOR && FloorIndex(flag.scene) >= 0 && (bit & FLOOR_BITS) != 0) {
        FloorWord(FloorIndex(flag.scene)) |= bit;
        sKnownFloors[FloorIndex(flag.scene)] |= bit;
    }
}

void ApplyFlag(const FlagId& flag, bool on, int dungeon, uint32_t clientId) {
    if (flag.word == WORD_EVENT) {
        ApplyEvent((flag.scene << 8) | (1 << (flag.bit & 7)), on, clientId != 0);
        return;
    }
    if (flag.word == WORD_OWL || flag.word == WORD_MAP || flag.word == WORD_FLOOR) {
        ApplyProgress(flag, on);
        return;
    }
    if (!IsWorldOn() || !IsValidFlag(flag) || flag.word == WORD_COLLECTIBLE) {
        return;
    }
    if (IsTemp(flag)) {
        sTempFlags[flag] = on;
    }
    if (clientId != 0 && IsLive(flag) && (flag.word <= WORD_SWITCH1 || IsTemp(flag))) {
        int base = flag.word <= WORD_SWITCH1 ? flag.word : flag.word - WORD_SWITCH2 + 2;
        sRemoteSwitches[base * 32 + flag.bit] = { clientId, on };
    }
    if (IsSet(flag) == on || (IsTemp(flag) && !IsLive(flag))) {
        return;
    }
    if (IsLive(flag) && (flag.word <= WORD_SWITCH1 || IsTemp(flag))) {
        int base = flag.word <= WORD_SWITCH1 ? flag.word : flag.word - WORD_SWITCH2 + 2;
        sSwitchChanges[base * 32 + flag.bit] = { ++sSwitchChangeCount, true };
        if (on) {
            sSwitchUses[base * 32 + flag.bit] = { sSwitchChangeCount, true };
        }
    }
    SetFlag(flag, on);

    // The door took a key, and everybody has the same keys.
    if (on && dungeon >= 0 && dungeon < (int)ARRAY_COUNT(gSaveContext.save.saveInfo.inventory.dungeonKeys) &&
        DUNGEON_KEY_COUNT(dungeon) > 0) {
        DUNGEON_KEY_COUNT(dungeon) = DUNGEON_KEY_COUNT(dungeon) - 1;
    }
}

// MARK: - Items

bool IsTradeItem(int item) {
    return item >= ITEM_MOONS_TEAR && item <= ITEM_PENDANT_OF_MEMORIES;
}

bool IsFilledBottle(int item) {
    return item == ITEM_BOTTLE || item == ITEM_LONGSHOT || item == ITEM_MILK_BOTTLE || item == ITEM_GOLD_DUST ||
           item == ITEM_CHATEAU;
}

bool IsDungeonItem(int item) {
    return item == ITEM_KEY_BOSS || item == ITEM_COMPASS || item == ITEM_DUNGEON_MAP || item == ITEM_KEY_SMALL;
}

// These are only for sale. Every player buys their own one.
bool IsSoldOnly(int item) {
    return item == ITEM_MASK_ALL_NIGHT || (item >= ITEM_BOMB_BAG_20 && item <= ITEM_BOMB_BAG_40);
}

// The items that everybody gets when one player gets them from a character or
// from a cutscene. Things that run out, such as bombs, are not in it.
bool IsQuestItem(int item) {
    if (IsSoldOnly(item)) {
        return false;
    }
    return item == ITEM_OCARINA_OF_TIME || item == ITEM_BOW || (item >= ITEM_BOW_FIRE && item <= ITEM_BOW_LIGHT) ||
           (item >= ITEM_ARROW_FIRE && item <= ITEM_ARROW_LIGHT) || item == ITEM_POWDER_KEG ||
           item == ITEM_PICTOGRAPH_BOX || item == ITEM_LENS_OF_TRUTH || item == ITEM_HOOKSHOT ||
           item == ITEM_SWORD_GREAT_FAIRY || IsFilledBottle(item) ||
           (item >= ITEM_MASK_DEKU && item <= ITEM_MASK_GIANT) || item == ITEM_SWORD_GILDED ||
           item == ITEM_SHIELD_MIRROR || (item >= ITEM_QUIVER_30 && item <= ITEM_QUIVER_50) ||
           item == ITEM_WALLET_ADULT || item == ITEM_WALLET_GIANT ||
           (item >= ITEM_REMAINS_ODOLWA && item <= ITEM_REMAINS_TWINMOLD) ||
           (item >= ITEM_SONG_SONATA && item <= ITEM_BOMBERS_NOTEBOOK) || item == ITEM_SONG_LULLABY_INTRO ||
           item == ITEM_HEART_PIECE || item == ITEM_HEART_PIECE_2 || item == ITEM_HEART_CONTAINER ||
           IsDungeonItem(item);
}

// The items that can be in the save only once.
bool IsUnique(int item) {
    return IsQuestItem(item) && !IsFilledBottle(item) && item != ITEM_HEART_PIECE && item != ITEM_HEART_PIECE_2 &&
           item != ITEM_HEART_CONTAINER && item != ITEM_KEY_SMALL;
}

// True when the item would change nothing, or would take a better one away.
bool Owns(int item, int dungeon) {
    auto has = [](int slotItem) { return INV_CONTENT(slotItem) == slotItem; };

    if (item >= ITEM_SONG_SONATA && item <= ITEM_SONG_SUN) {
        return CHECK_QUEST_ITEM(item - ITEM_SONG_SONATA + QUEST_SONG_SONATA) != 0;
    }
    if (item == ITEM_SONG_LULLABY_INTRO) {
        return CHECK_QUEST_ITEM(QUEST_SONG_LULLABY) || CHECK_QUEST_ITEM(QUEST_SONG_LULLABY_INTRO);
    }
    if (item >= ITEM_REMAINS_ODOLWA && item <= ITEM_REMAINS_TWINMOLD) {
        return CHECK_QUEST_ITEM(item - ITEM_REMAINS_ODOLWA + QUEST_REMAINS_ODOLWA) != 0;
    }
    if (item == ITEM_BOMBERS_NOTEBOOK) {
        return CHECK_QUEST_ITEM(QUEST_BOMBERS_NOTEBOOK) != 0;
    }
    if (item == ITEM_KEY_BOSS || item == ITEM_COMPASS || item == ITEM_DUNGEON_MAP) {
        return CHECK_DUNGEON_ITEM(item - ITEM_KEY_BOSS, dungeon) != 0;
    }
    if (item == ITEM_SWORD_GILDED) {
        return GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SWORD) >= EQUIP_VALUE_SWORD_GILDED;
    }
    if (item == ITEM_SHIELD_MIRROR) {
        return GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SHIELD) >= EQUIP_VALUE_SHIELD_MIRROR;
    }
    if (item >= ITEM_QUIVER_30 && item <= ITEM_QUIVER_50) {
        return CUR_UPG_VALUE(UPG_QUIVER) >= item - ITEM_QUIVER_30 + 1;
    }
    if (item >= ITEM_BOMB_BAG_20 && item <= ITEM_BOMB_BAG_40) {
        return CUR_UPG_VALUE(UPG_BOMB_BAG) >= item - ITEM_BOMB_BAG_20 + 1;
    }
    if (item == ITEM_WALLET_ADULT || item == ITEM_WALLET_GIANT) {
        return CUR_UPG_VALUE(UPG_WALLET) >= item - ITEM_WALLET_ADULT + 1;
    }
    if (item == ITEM_BOW_FIRE || item == ITEM_BOW_ICE || item == ITEM_BOW_LIGHT) {
        return has(item - ITEM_BOW_FIRE + ITEM_ARROW_FIRE);
    }
    return IsUnique(item) && has(item);
}

bool HasFreeBottleSlot() {
    const u8* items = gSaveContext.save.saveInfo.inventory.items;
    return std::any_of(items + SLOT_BOTTLE_1, items + SLOT_BOTTLE_6 + 1, [](u8 item) { return item == ITEM_NONE; });
}

bool HasFlag(const SharedItem& item) {
    return item.flag.word != WORD_NONE;
}

void SendItem(const SharedItem& item, bool keep) {
    Send({ { "type", "WORLD_ITEM" },
           { "key", item.key },
           { "item", item.item },
           { "gi", item.getItemId },
           { "dungeon", item.dungeon },
           { "flagScene", item.flag.scene },
           { "word", item.flag.word },
           { "bit", item.flag.bit },
           { "scene", item.scene },
           { "pos", { item.pos.x, item.pos.y, item.pos.z } },
           { "show", item.hasScene },
           { "chest", item.fromChest },
           { "keep", keep } });
}

SharedItem NewItem(int item, int getItemId, const FlagId& flag) {
    SharedItem shared{};
    shared.item = item;
    shared.getItemId = getItemId;
    shared.dungeon = (int)gSaveContext.mapIndex;
    shared.flag = flag;
    shared.scene = gPlayState->sceneId;
    shared.pos = GET_PLAYER(gPlayState)->actor.world.pos;
    shared.key = flag.word != WORD_NONE ? "f:" + std::to_string(flag.scene) + ":" + std::to_string(flag.word) + ":" +
                                              std::to_string(flag.bit)
                                        : "g:" + std::to_string(shared.scene) + ":" + std::to_string(item);
    return shared;
}

// The flag of the item, or none when it cannot name the item.
FlagId ItemFlag(int word, int bit) {
    FlagId flag{ StorageScene(gPlayState->sceneId, word), word, bit };
    bool usable = IsValidFlag(flag) && (word != WORD_COLLECTIBLE || bit > 0);
    return usable ? flag : FlagId{ 0, WORD_NONE, 0 };
}

std::string ClientName(uint32_t clientId) {
    auto it = MMOnline::Instance->clients.find(clientId);
    return it != MMOnline::Instance->clients.end() && !it->second.name.empty() ? it->second.name : "Another player";
}

void Notify(const SharedItem& item, const char* what = "found") {
    Notification::Options notice;
    notice.prefix = ClientName(item.clientId);
    notice.message = what;
    notice.suffix = "an item";
    for (const auto& [id, entry] : Rando::StaticData::Items) {
        bool same = item.getItemId > GI_NONE ? entry.getItemId == item.getItemId : entry.itemId == item.item;
        if (same && id != RI_UNKNOWN && entry.name != nullptr && entry.name[0] != '\0') {
            notice.suffix = entry.name;
            notice.itemIcon = Rando::StaticData::GetIconTexturePath(id);
            break;
        }
    }
    notice.remainingTime = 6.0f;
    Notification::Emit(notice);
}

void GiveSilently(const SharedItem& item) {
    if (item.item == ITEM_STRAY_FAIRIES) {
        if (item.dungeon >= 0 && item.dungeon < 4) {
            gSaveContext.save.saveInfo.inventory.strayFairies[item.dungeon]++;
        }
    } else if (item.item == ITEM_SKULL_TOKEN) {
        Inventory_IncrementSkullTokenCount(item.scene);
    } else if (IsFilledBottle(item.item) && !HasFreeBottleSlot()) {
        return;
    } else {
        // The keys and maps go to the dungeon of the other player.
        u16 mapIndex = gSaveContext.mapIndex;
        if (IsDungeonItem(item.item)) {
            gSaveContext.mapIndex = (u16)item.dungeon;
        }
        sGivingRemote = true;
        Item_Give(gPlayState, (u8)item.item);
        sGivingRemote = false;
        gSaveContext.mapIndex = mapIndex;
    }
    Audio_PlaySfx(NA_SE_SY_GET_ITEM);
    Notify(item);
}

bool ReadItem(const nlohmann::json& payload, SharedItem& item) {
    item.key = payload.value("key", std::string());
    item.item = Int(payload, "item", -1);
    item.getItemId = Int(payload, "gi", 0);
    item.dungeon = Int(payload, "dungeon", 0);
    item.flag = { Int(payload, "flagScene", -1), Int(payload, "word", WORD_NONE), Int(payload, "bit", -1) };
    item.scene = Int(payload, "scene", -1);
    item.clientId = (uint32_t)Int(payload, "clientId", 0);
    item.hasScene = payload.value("show", false);
    item.fromChest = payload.value("chest", false);
    auto pos = payload.find("pos");
    if (pos != payload.end() && pos->is_array() && pos->size() == 3 && (*pos)[0].is_number() && (*pos)[1].is_number() &&
        (*pos)[2].is_number()) {
        item.pos = { (*pos)[0].get<f32>(), (*pos)[1].get<f32>(), (*pos)[2].get<f32>() };
    }
    bool validFlag = item.flag.word == WORD_NONE || IsValidFlag(item.flag);
    bool validDungeon =
        !IsDungeonItem(item.item) ||
        (item.dungeon >= 0 && item.dungeon < (int)ARRAY_COUNT(gSaveContext.save.saveInfo.inventory.dungeonKeys));
    return !item.key.empty() && validFlag && validDungeon && item.scene >= 0 && item.scene < SCENE_MAX &&
           item.item >= 0 && item.item < ITEM_NONE && item.item != ITEM_SHIP && item.getItemId >= GI_NONE &&
           item.getItemId < GI_MAX;
}

bool IsNearby(const SharedItem& item) {
    constexpr f32 NEAR_DIST = 600.0f;
    Vec3f pos = GET_PLAYER(gPlayState)->actor.world.pos;
    Vec3f itemPos = item.pos;
    return item.scene == gPlayState->sceneId && Math_Vec3f_DistXYZ(&pos, &itemPos) < NEAR_DIST;
}

bool IsBossHeart(const SharedItem& item) {
    return item.item == ITEM_HEART_CONTAINER && item.flag.word == WORD_COLLECTIBLE && item.flag.bit == 0x1F;
}

// Item_B_Heart lives in the boss list, including the two scales in Twinmold's
// arena. An offer can already be waiting for the player's next update.
bool RemoveBossHearts(const FlagId& flag) {
    if (!IsLive(flag)) {
        return false;
    }
    Player* player = GET_PLAYER(gPlayState);
    bool acceptedHere = false;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first; actor; actor = actor->next) {
        if (actor->id != ACTOR_ITEM_B_HEART || !actor->update) {
            continue;
        }
        if (actor->parent == &player->actor) {
            // The native get-item action is committed. Let it give the heart
            // and finish its own cleanup instead of starting a second award.
            acceptedHere = true;
            continue;
        }
        if (player->interactRangeActor == actor && player->getItemId == GI_HEART_CONTAINER) {
            player->interactRangeActor = nullptr;
            player->getItemId = GI_NONE;
        }
        Actor_Kill(actor);
    }
    return acceptedHere;
}

// Another player took the stray fairy in Clock Town. Both of its places have the same flag.
void RemoveClockTownFairy() {
    Actor* next = nullptr;
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_ITEMACTION].first; actor != nullptr; actor = next) {
        next = actor->next;
        // This player can have caught it at the same time. It then talks to the player, who
        // would stay frozen without it.
        if (actor->update != nullptr && actor->id == ACTOR_EN_ELFORG &&
            STRAY_FAIRY_TYPE(actor) == STRAY_FAIRY_TYPE_CLOCK_TOWN &&
            ((EnElforg*)actor)->actionFunc != EnElforg_ClockTownFairyCollected &&
            GameInteractor_Should(VB_KILL_CLOCK_TOWN_STRAY_FAIRY, true, actor)) {
            Actor_Kill(actor);
        }
    }
}

// The bubble of a fairy that is gone would stay here empty.
void PopBubble(const Actor* fairy) {
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_MISC].first; actor != nullptr; actor = actor->next) {
        if (actor == fairy->parent && actor->id == ACTOR_EN_ELFBUB && actor->update != nullptr) {
            ((EnElfbub*)actor)->actionFunc = EnElfbub_Pop;
            ((EnElfbub*)actor)->popTimer = 6;
        }
    }
}

// Another player took this item, so it cannot lie here any more.
void RemovePickups(const FlagId& flag) {
    if (!IsLive(flag)) {
        return;
    }
    for (int category : { ACTORCAT_MISC, ACTORCAT_ITEMACTION }) {
        Actor* next = nullptr;
        for (Actor* actor = gPlayState->actorCtx.actorLists[category].first; actor != nullptr; actor = next) {
            next = actor->next;
            // An item with a parent is in the hands of this player. The parent of a fairy is
            // its bubble, and the parent of a token is the Skulltula that left it.
            bool isBubbleFairy = actor->id == ACTOR_EN_ELFORG && STRAY_FAIRY_TYPE(actor) == STRAY_FAIRY_TYPE_BUBBLE;
            if (actor->update == nullptr || (actor->parent != nullptr && !isBubbleFairy && actor->id != ACTOR_EN_SI)) {
                continue;
            }
            bool taken = false;
            if (actor->id == ACTOR_EN_ITEM00 && actor->init == nullptr) {
                taken = flag.word == WORD_COLLECTIBLE && ((EnItem00*)actor)->collectibleFlag == flag.bit;
            } else if (actor->id == ACTOR_EN_ELFORG) {
                int type = STRAY_FAIRY_TYPE(actor);
                int word = type == STRAY_FAIRY_TYPE_COLLECTIBLE ? WORD_COLLECTIBLE
                           : type == STRAY_FAIRY_TYPE_CHEST     ? WORD_CHEST
                                                                : (int)STRAY_FAIRY_GET_FLAG(actor) / 32;
                taken = type != STRAY_FAIRY_TYPE_FAIRY_FOUNTAIN && type != STRAY_FAIRY_TYPE_CLOCK_TOWN &&
                        type != STRAY_FAIRY_TYPE_RETURNING_TO_FOUNTAIN && word == flag.word &&
                        (int)STRAY_FAIRY_GET_FLAG(actor) % 32 == flag.bit;
            } else if (actor->id == ACTOR_EN_SI) {
                taken = flag.word == WORD_CHEST && ENSI_GET_CHEST_FLAG(actor) == flag.bit;
            }
            if (taken && isBubbleFairy) {
                PopBubble(actor);
            }
            if (taken) {
                Actor_Kill(actor);
            }
        }
    }
}

void ReceivePower(int power, uint32_t clientId, bool isOld);

// `isOld` is true for the items from before this player came. The room gives
// those to this player too when this player found them: a game that connects
// again keeps its client id, and a save loaded again may be from before the item.
// MARK: - Rewards that characters give once

std::set<FlagId> RoomFlags(const nlohmann::json& payload);

// The bottles and the Heart Pieces of characters. A save can have several of them, so the item does not tell if
// a player had this one. The flag of the reward does: it is on in the save of everybody who got it.
struct Reward {
    int event;
    int item;
    int giver;
};
constexpr Reward REWARDS[] = {
    { WEEKEVENTREG_57_08, ITEM_CHATEAU, ACTOR_EN_AL },
    { WEEKEVENTREG_RECEIVED_KOTAKE_BOTTLE, ITEM_LONGSHOT, ACTOR_EN_TRT },
    { WEEKEVENTREG_RECEIVED_ALIENS_BOTTLE, ITEM_MILK_BOTTLE, ACTOR_EN_INVADEPOH },
    { WEEKEVENTREG_RECEIVED_BEAVER_RACE_BOTTLE, ITEM_BOTTLE, ACTOR_EN_AZ },
    { WEEKEVENTREG_RECEIVED_GORON_RACE_BOTTLE, ITEM_GOLD_DUST, ACTOR_EN_GK },
    { WEEKEVENTREG_RECEIVED_DOGGY_RACETRACK_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_AOB_01 },
    { WEEKEVENTREG_RECEIVED_DEKU_PLAYGROUND_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_LIFT_NUTS },
    { WEEKEVENTREG_RECEIVED_HONEY_AND_DARLING_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_FU },
    { WEEKEVENTREG_RECEIVED_BEAVER_BROS_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_AZ },
    { WEEKEVENTREG_26_40, ITEM_HEART_PIECE, ACTOR_EN_DNH },
    { WEEKEVENTREG_RECEIVED_SEAHORSE_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_OT },
    { WEEKEVENTREG_RECEIVED_SWAMP_SHOOTING_GALLERY_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_SYATEKI_MAN },
    { WEEKEVENTREG_RECEIVED_TOWN_SHOOTING_GALLERY_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_SYATEKI_MAN },
    { WEEKEVENTREG_RECEIVED_FROG_CHOIR_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_MINIFROG },
    { WEEKEVENTREG_RECEIVED_EVAN_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_ZOS },
    { WEEKEVENTREG_50_02, ITEM_HEART_PIECE, ACTOR_EN_NB },
    { WEEKEVENTREG_50_04, ITEM_HEART_PIECE, ACTOR_EN_NB },
    { WEEKEVENTREG_RECEIVED_SPIRIT_HOUSE_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_GB2 },
    { WEEKEVENTREG_RECEIVED_MARINE_RESEARCH_LAB_FISH_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_COL_MAN },
    { WEEKEVENTREG_RECEIVED_BANK_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_GINKO_MAN },
    { WEEKEVENTREG_RECEIVED_MAYOR_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_DT },
    { WEEKEVENTREG_RECEIVED_SWORDSMANS_SCHOOL_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_KENDO_JS },
    { WEEKEVENTREG_73_08, ITEM_HEART_PIECE, ACTOR_EN_BJT },
    { WEEKEVENTREG_RECEIVED_ROSA_SISTERS_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_RZ },
    { WEEKEVENTREG_RECEIVED_POSTMAN_COUNTING_GAME_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_MM3 },
    { WEEKEVENTREG_RECEIVED_KEATON_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_KITAN },
    { WEEKEVENTREG_81_08, ITEM_HEART_PIECE, ACTOR_EN_PST },
    { WEEKEVENTREG_RECEIVED_FISHERMANS_JUMPING_GAME_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_JGAME_TSN },
    { WEEKEVENTREG_87_04, ITEM_HEART_PIECE, ACTOR_EN_SHN },
    { WEEKEVENTREG_87_08, ITEM_HEART_PIECE, ACTOR_EN_SHN },
    { WEEKEVENTREG_RECEIVED_GOSSIP_STONE_GROTTO_HEART_PIECE, ITEM_HEART_PIECE, ACTOR_EN_GS },
};

// The item and its character.
using RewardGroup = std::pair<int, int>;
// The items that came from a player who is here now, less their flags. The two come some seconds apart, in either
// order, and the connection can be lost between them.
std::map<RewardGroup, int> sRewardBalance;
// The bottles are from the server, and the save does not say which ones they are.
bool sCountsBottles = false;

const Reward* FindReward(int event) {
    auto it = std::find_if(std::begin(REWARDS), std::end(REWARDS), [&](const Reward& r) { return r.event == event; });
    return it != std::end(REWARDS) ? it : nullptr;
}

RewardGroup GroupOf(int item, int giver) {
    // Kotake is another actor in the shop when she looks for Koume.
    return { item == ITEM_HEART_PIECE_2 ? ITEM_HEART_PIECE : item, giver == ACTOR_EN_TRT2 ? ACTOR_EN_TRT : giver };
}

// The character of an item without a flag: "g:<scene>:<item>:<actor>", see OnOwnItem.
int GiverOf(const std::string& key) {
    int scene, item, giver;
    return std::sscanf(key.c_str(), "g:%d:%d:%d", &scene, &item, &giver) == 3 ? giver : -1;
}

bool IsRewardGiver(int giver) {
    return std::any_of(std::begin(REWARDS), std::end(REWARDS), [&](const Reward& r) { return r.giver == giver; });
}

bool HasRewardOf(int giver) {
    return std::any_of(std::begin(REWARDS), std::end(REWARDS),
                       [&](const Reward& r) { return r.giver == giver && CHECK_WEEKEVENTREG(r.event); });
}

void OnRewardItem(const SharedItem& item) {
    sRewardBalance[GroupOf(item.item, GiverOf(item.key))]++;
}

void OnRewardFlag(int event) {
    if (const Reward* reward = FindReward(event)) {
        sRewardBalance[{ reward->item, reward->giver }]--;
    }
}

// The rewards that the room got while this player was away. It runs before the flags of the room come on.
void GiveMissedRewards(const nlohmann::json& payload) {
    if (!IsWorldOn()) {
        return;
    }
    std::set<FlagId> room = RoomFlags(payload);
    std::map<RewardGroup, SharedItem> given;
    std::map<RewardGroup, int> missing;
    int bottles = 0;
    for (const auto& [key, entry] : payload.at("items").items()) {
        SharedItem item{};
        if (entry.contains("power") || !ReadItem(entry, item) || IsUnique(item.item)) {
            continue;
        }
        if (!HasFlag(item)) {
            given[GroupOf(item.item, GiverOf(item.key))] = item;
        } else if (IsFilledBottle(item.item)) {
            bottles++; // from a chest
        }
    }
    for (const Reward& reward : REWARDS) {
        RewardGroup group{ reward.item, reward.giver };
        if (!IsSharedEvent(reward.event) || !room.contains({ reward.event >> 8, WORD_EVENT, EventBit(reward.event) })) {
            continue;
        }
        if (!given.contains(group)) {
            // An option can give the item without the character (AutoBankDeposit). Without any item in the room,
            // the character is about to give it. Then it comes like for the others.
            auto other = std::find_if(given.begin(), given.end(), [&](const auto& entry) {
                return entry.first.first == reward.item && !IsRewardGiver(entry.first.second);
            });
            if (other != given.end() && !CHECK_WEEKEVENTREG(reward.event)) {
                GiveSilently(other->second);
            }
            continue;
        }
        bottles += IsFilledBottle(reward.item);
        if (!CHECK_WEEKEVENTREG(reward.event)) {
            missing[group]++;
        }
    }
    for (const auto& [group, item] : given) {
        int& balance = sRewardBalance[group];
        int count = missing[group] - balance;
        balance = std::max(0, -count);
        if (sCountsBottles && IsFilledBottle(group.first)) {
            continue;
        }
        for (; count > 0; count--) {
            SPDLOG_INFO("[MMOnline] This player missed item {} of character {}", group.first, group.second);
            GiveSilently(item);
        }
    }

    // A bottle never goes away, so a player with fewer than the room gave has missed one. This also helps a player
    // whose flag came on without the bottle.
    const u8* items = gSaveContext.save.saveInfo.inventory.items;
    int own = (STOLEN_ITEM_1 == ITEM_BOTTLE) + (STOLEN_ITEM_2 == ITEM_BOTTLE);
    own += (int)std::count_if(items + SLOT_BOTTLE_1, items + SLOT_BOTTLE_6 + 1, [](u8 i) { return i != ITEM_NONE; });
    for (; own < bottles; own++) {
        SPDLOG_INFO("[MMOnline] This player has {} bottles of {}, one more", own, bottles);
        SharedItem bottle{};
        bottle.item = ITEM_BOTTLE;
        GiveSilently(bottle);
    }
    sCountsBottles = false;
}

// Whether this character talks to the player of this game now, or hands them something.
bool IsWithGiver(int giver) {
    Player* player = GET_PLAYER(gPlayState);
    const MessageContext& msgCtx = gPlayState->msgCtx;
    // They can point to an actor that is gone, so only actors of the list are read.
    for (Actor* actor = gPlayState->actorCtx.actorLists[ACTORCAT_NPC].first; actor != nullptr; actor = actor->next) {
        if (actor->id == giver && ((msgCtx.msgMode != MSGMODE_NONE && msgCtx.talkActor == actor) ||
                                   ((player->stateFlags1 & PLAYER_STATE1_TALKING) && player->talkActor == actor) ||
                                   ((player->getItemId != GI_NONE || (player->stateFlags1 & PLAYER_STATE1_400)) &&
                                    player->interactRangeActor == actor))) {
            return true;
        }
    }
    return false;
}

// The same reward from the same character, a moment ago in this game.
bool HasOwnReward(const SharedItem& item) {
    constexpr int64_t SAME_MS = 60000;
    auto own = sOwnRewards.find(item.key);
    return own != sOwnRewards.end() && NowMs() - own->second < SAME_MS;
}

void DropReward(const SharedItem& item) {
    SPDLOG_INFO("[MMOnline] This player got item {} from character {} too, so it counts once", item.item,
                GiverOf(item.key));
    // The flag of the other player can have come first.
    int& balance = sRewardBalance[GroupOf(item.item, GiverOf(item.key))];
    balance += balance < 0;
}

// When two players stand before a character, both can get its reward, each in their own game. The one of the other
// player waits until the talk here is over: only then it is clear if this player gets their own.
void UpdateHeldRewards() {
    constexpr int64_t TALK_END_MS = 2000;
    int64_t now = NowMs();
    for (auto it = sHeldRewards.begin(); it != sHeldRewards.end();) {
        if (HasOwnReward(it->item)) {
            DropReward(it->item);
        } else if (it->item.scene == gPlayState->sceneId && IsWithGiver(GiverOf(it->item.key))) {
            it->talkedMs = now;
            ++it;
            continue;
        } else if (it->item.scene == gPlayState->sceneId && now - it->talkedMs < TALK_END_MS) {
            ++it;
            continue;
        } else {
            OnRewardItem(it->item);
            GiveSilently(it->item);
        }
        it = sHeldRewards.erase(it);
    }
}

void ReceiveItem(const nlohmann::json& payload, bool isOld) {
    if (payload.contains("power")) {
        ReceivePower(Int(payload, "power", -1), (uint32_t)Int(payload, "clientId", 0), isOld);
        return;
    }
    SharedItem item{};
    if (!IsWorldOn() || !ReadItem(payload, item) || (!isOld && item.clientId == MMOnline::Instance->ownClientId) ||
        IsSoldOnly(item.item)) {
        return;
    }

    if (HasFlag(item)) {
        // Repeat cleanup on reconnect even if this save already has the heart.
        bool acceptedHere = IsBossHeart(item) && RemoveBossHearts(item.flag);
        if (acceptedHere || IsSet(item.flag)) {
            return;
        }
        SetFlag(item.flag, true);
        RemovePickups(item.flag);
    } else if (!IsUnique(item.item)) {
        if (isOld) {
            return; // GiveMissedRewards does these: the item does not tell if this player had it
        }
        if (HasOwnReward(item)) {
            DropReward(item);
            return;
        }
        if (item.scene == gPlayState->sceneId && IsWithGiver(GiverOf(item.key))) {
            sHeldRewards.push_back({ item, NowMs() });
            return;
        }
        OnRewardItem(item);
    }
    // What Takkuri took stays with the Curiosity Shop. The room still has it, but this player buys it back.
    if (Owns(item.item, item.dungeon) || (isOld && (STOLEN_ITEM_1 == item.item || STOLEN_ITEM_2 == item.item))) {
        return;
    }

    if (!isOld && item.hasScene && item.getItemId > GI_NONE && IsNearby(item)) {
        sShows.push_back({ item, NowMs(), false });
        return;
    }
    GiveSilently(item);
}

// The get item scene for the items of the players nearby.
void UpdateShows() {
    constexpr int64_t RAISE_WAIT_MS = 10000; // the long chest scene, and some time for the network
    constexpr int64_t START_WAIT_MS = 4000;  // the player may hang on a ledge

    if (sShows.empty()) {
        return;
    }
    PendingShow& show = sShows.front();
    int64_t now = NowMs();
    if (!show.raised) {
        if (now - show.startMs < RAISE_WAIT_MS && show.item.scene == gPlayState->sceneId) {
            return;
        }
        show.raised = true;
        show.startMs = now;
    }

    SharedItem item = show.item;
    Player* player = GET_PLAYER(gPlayState);
    if (item.scene == gPlayState->sceneId && !(IsFilledBottle(item.item) && !HasFreeBottleSlot()) &&
        Player_StartSharedGetItem(gPlayState, player, item.getItemId, item.fromChest)) {
        sExpectedGives[sGetItemTable[item.getItemId - 1].itemId] = now;
    } else if (item.scene == gPlayState->sceneId && now - show.startMs < START_WAIT_MS) {
        return;
    } else {
        GiveSilently(item);
    }
    sShows.pop_front();
}

// Some items are free from one character and for sale at another one.
bool IsBought(int item) {
    constexpr int64_t TRADE_MS = 60000; // the player can read slowly
    bool hasPaid = NowMs() - sPaidMs < TRADE_MS;
    if (item == ITEM_POWDER_KEG) {
        // The shop takes the money after it gave the keg.
        return hasPaid || gPlayState->sceneId == SCENE_BOMYA;
    }
    // The price of a game is not the price of what the player wins in it.
    return item == ITEM_HEART_PIECE && hasPaid && sGiverId == ACTOR_EN_SCOPENUTS;
}

void WatchTrades() {
    if (gSaveContext.rupeeAccumulator < 0) {
        sPaidMs = NowMs();
    }
    // It is only set between the offer and the next update of the player.
    Player* player = GET_PLAYER(gPlayState);
    if (player->getItemId != GI_NONE && player->interactRangeActor != nullptr) {
        sGiverId = player->interactRangeActor->id;
    }
}

void OnOwnItem(u8 item) {
    constexpr int64_t EXPECTED_MS = 30000;
    if (sGivingRemote || !RecordsWorld()) {
        return;
    }
    auto expected = sExpectedGives.find(item);
    if (expected != sExpectedGives.end()) {
        bool isExpected = NowMs() - expected->second < EXPECTED_MS;
        sExpectedGives.erase(expected);
        if (isExpected) {
            return;
        }
    }
    if (!IsQuestItem(item) || IsBought(item)) {
        return;
    }
    SharedItem shared = NewItem(item, GI_NONE, { 0, WORD_NONE, 0 });
    if (!IsUnique(item)) {
        // Two characters of a scene can have one.
        shared.key += ":" + std::to_string(sGiverId);
        // These two give two Heart Pieces in one place. The server drops an item with a known key.
        if ((sGiverId == ACTOR_EN_NB || sGiverId == ACTOR_EN_SHN) && HasRewardOf(sGiverId)) {
            shared.key += ":2";
        }
        sOwnRewards[shared.key] = NowMs();
    }
    SendItem(shared, !IsDungeonItem(item) && item != ITEM_MASK_FIERCE_DEITY);
}

// MARK: - The powers from the Great Fairies

constexpr const char* POWER_NAMES[] = { "Magic Power", "Double Magic", "Great Spin Attack", "Double Defense" };
bool sPowers[ARRAY_COUNT(POWER_NAMES)];

bool HasPower(int power) {
    const auto& data = gSaveContext.save.saveInfo.playerData;
    switch (power) {
        case 0:
            return data.isMagicAcquired;
        case 1:
            return data.isDoubleMagicAcquired;
        case 2:
            return CHECK_WEEKEVENTREG(WEEKEVENTREG_RECEIVED_GREAT_SPIN_ATTACK) != 0;
        default:
            return data.doubleDefense;
    }
}

void ReadOwnPowers() {
    for (int i = 0; i < (int)ARRAY_COUNT(sPowers); i++) {
        sPowers[i] = HasPower(i);
    }
}

void SendOwnPowers() {
    if (!IsWorldOn()) {
        return;
    }
    for (int i = 0; i < (int)ARRAY_COUNT(sPowers); i++) {
        bool has = HasPower(i);
        if (has && !sPowers[i]) {
            Send({ { "type", "WORLD_ITEM" }, { "key", "p:" + std::to_string(i) }, { "power", i }, { "keep", true } });
        }
        sPowers[i] = has;
    }
}

// The same as the Great Fairies do. See ReceiveItem for `isOld`.
void ReceivePower(int power, uint32_t clientId, bool isOld) {
    if (!IsWorldOn() || power < 0 || power >= (int)ARRAY_COUNT(sPowers) ||
        (!isOld && clientId == MMOnline::Instance->ownClientId) || HasPower(power)) {
        return;
    }
    auto& data = gSaveContext.save.saveInfo.playerData;
    switch (power) {
        // The interface builds the meter when magicLevel is 0, and fills it to
        // the magic the player has. The Great Fairy fills the meter too, so the
        // player gets a full one. Otherwise it stays empty, and the save keeps
        // it empty.
        case 0:
            data.isMagicAcquired = true;
            data.magicLevel = 0;
            data.magic = MAGIC_NORMAL_METER;
            gSaveContext.magicFillTarget = MAGIC_NORMAL_METER;
            break;
        case 1:
            // Double magic needs the meter itself.
            data.isMagicAcquired = true;
            sPowers[0] = true;
            data.isDoubleMagicAcquired = true;
            data.magicLevel = 0;
            data.magic = MAGIC_DOUBLE_METER;
            gSaveContext.magicFillTarget = MAGIC_DOUBLE_METER;
            break;
        case 2:
            SET_WEEKEVENTREG(WEEKEVENTREG_RECEIVED_GREAT_SPIN_ATTACK);
            break;
        default:
            data.doubleDefense = true;
            break;
    }
    sPowers[power] = true;
    Audio_PlaySfx(NA_SE_SY_GET_ITEM);
    Notification::Options notice;
    notice.prefix = ClientName(clientId);
    notice.message = "got";
    notice.suffix = POWER_NAMES[power];
    notice.remainingTime = 6.0f;
    Notification::Emit(notice);
}

// Room saves that got the magic from another player before this fix kept an
// empty meter. Fill it once when such a save loads.
void FillEmptyMagicOfRoomSave() {
    MMOnline* online = MMOnline::Instance;
    auto& data = gSaveContext.save.saveInfo.playerData;
    if (online == nullptr || !online->isConnected || gSaveContext.fileNum >= 0xFE || !online->IsRoomSave() ||
        !data.isMagicAcquired || data.magic != 0) {
        return;
    }
    // Sram_OpenSave set magicLevel to 0, so the interface fills the meter to this.
    data.magic = data.isDoubleMagicAcquired ? MAGIC_DOUBLE_METER : MAGIC_NORMAL_METER;
    SPDLOG_INFO("[MMOnline] The room's save had an empty magic meter, filled to {}", (int)data.magic);
}

void ShareOwnPickup(int getItemId, const FlagId& flag, Vec3f pos, bool fromChest) {
    const GetItemEntry& entry = sGetItemTable[getItemId - 1];
    if (entry.itemId == ITEM_NONE || entry.itemId == ITEM_SHIP) {
        return;
    }
    SharedItem item = NewItem(entry.itemId, getItemId, flag);
    item.pos = pos;
    item.hasScene = true;
    item.fromChest = fromChest;
    SendItem(item, HasFlag(item) ? StaysInNewCycle(flag) : !IsDungeonItem(entry.itemId));
    sExpectedGives[entry.itemId] = NowMs();
    sOwnShowKey = item.key;
    sOwnShowMs = NowMs();
}

// MARK: - The room owns the items

// Marks a room that a save has joined. Before that the room has no items, and the
// first save that joins gives it what it has, a skipped first cycle too.
constexpr const char* START_KEY = "start";

// The items of a save that the room decides about: the ones that a save has only
// once. Not the dungeon items (each dungeon has its own, and their flags count), not
// the Powder Keg (a player can buy one), not the Gilded Sword and the Mirror Shield
// (they replace another sword or shield), not the Fire, Ice and Light bows (the
// arrows stand for them) and not the first quiver (the bow brings it).
bool IsRoomOwnedItem(int item) {
    return IsUnique(item) && !IsDungeonItem(item) && item != ITEM_POWDER_KEG && item != ITEM_SWORD_GILDED &&
           item != ITEM_SHIELD_MIRROR && !(item >= ITEM_BOW_FIRE && item <= ITEM_BOW_LIGHT) && item != ITEM_QUIVER_30;
}

// Takes an item that the room does not have out of the save.
void TakeAway(int item) {
    if (item >= ITEM_SONG_SONATA && item <= ITEM_SONG_SUN) {
        REMOVE_QUEST_ITEM(item - ITEM_SONG_SONATA + QUEST_SONG_SONATA);
    } else if (item == ITEM_SONG_LULLABY_INTRO) {
        REMOVE_QUEST_ITEM(QUEST_SONG_LULLABY_INTRO);
    } else if (item >= ITEM_REMAINS_ODOLWA && item <= ITEM_REMAINS_TWINMOLD) {
        REMOVE_QUEST_ITEM(item - ITEM_REMAINS_ODOLWA + QUEST_REMAINS_ODOLWA);
    } else if (item == ITEM_BOMBERS_NOTEBOOK) {
        REMOVE_QUEST_ITEM(QUEST_BOMBERS_NOTEBOOK);
    } else if (item >= ITEM_QUIVER_40 && item <= ITEM_QUIVER_50) {
        // Back to the quiver before it.
        Inventory_ChangeUpgrade(UPG_QUIVER, item - ITEM_QUIVER_30);
    } else if (item == ITEM_WALLET_ADULT || item == ITEM_WALLET_GIANT) {
        Inventory_ChangeUpgrade(UPG_WALLET, item - ITEM_WALLET_ADULT);
        gSaveContext.save.saveInfo.playerData.rupees =
            std::min<s16>(gSaveContext.save.saveInfo.playerData.rupees, (s16)CUR_CAPACITY(UPG_WALLET));
    } else if (item == ITEM_BOW) {
        Inventory_ChangeUpgrade(UPG_QUIVER, 0);
        Inventory_DeleteItem(ITEM_BOW, SLOT(ITEM_BOW));
    } else {
        Inventory_DeleteItem(item, SLOT(item));
    }
}

// The mask of the form that the player has now stays: the player could not change
// back. It goes at the next state of the room.
bool IsMaskOfForm(int item) {
    u8 form = gSaveContext.save.playerForm;
    return (item == ITEM_MASK_DEKU && form == PLAYER_FORM_DEKU) ||
           (item == ITEM_MASK_GORON && form == PLAYER_FORM_GORON) ||
           (item == ITEM_MASK_ZORA && form == PLAYER_FORM_ZORA) ||
           (item == ITEM_MASK_FIERCE_DEITY && form == PLAYER_FORM_FIERCE_DEITY);
}

void TakeAwayPower(int power) {
    auto& data = gSaveContext.save.saveInfo.playerData;
    switch (power) {
        case 0:
            data.isMagicAcquired = false;
            data.isDoubleMagicAcquired = false;
            data.magic = 0;
            gSaveContext.magicFillTarget = 0;
            data.magicLevel = 0;
            break;
        case 1:
            data.isDoubleMagicAcquired = false;
            data.magic = std::min<s8>(data.magic, MAGIC_NORMAL_METER);
            gSaveContext.magicFillTarget = data.magic;
            // The interface builds the meter again.
            data.magicLevel = 0;
            break;
        case 2:
            CLEAR_WEEKEVENTREG(WEEKEVENTREG_RECEIVED_GREAT_SPIN_ATTACK);
            break;
        default:
            data.doubleDefense = false;
            gSaveContext.save.saveInfo.inventory.defenseHearts = 0;
            break;
    }
}

// The server decides which items and powers a save has. A save that joins the room
// gets the room's (ReceiveItem did that) and loses the ones that the room does not
// have, such as the items of a skipped first cycle in a room that started without
// it. The first save that joins a room gives it its own instead.
void FollowRoomItems(const nlohmann::json& items) {
    if (!IsWorldOn()) {
        return;
    }
    std::set<int> roomItems;
    bool roomPowers[ARRAY_COUNT(POWER_NAMES)] = {};
    for (const auto& [key, entry] : items.items()) {
        if (entry.contains("power")) {
            int power = Int(entry, "power", -1);
            if (power >= 0 && power < (int)ARRAY_COUNT(roomPowers)) {
                roomPowers[power] = true;
            }
        } else {
            roomItems.insert(Int(entry, "item", -1));
        }
    }

    if (!items.contains(START_KEY)) {
        Send({ { "type", "WORLD_ITEM" }, { "key", START_KEY }, { "keep", true } });
        int given = 0;
        for (int item = 0; item < ITEM_NONE; item++) {
            if (IsRoomOwnedItem(item) && Owns(item, 0) && !roomItems.contains(item)) {
                SharedItem shared = NewItem(item, GI_NONE, { 0, WORD_NONE, 0 });
                shared.key = "own:" + std::to_string(item);
                SendItem(shared, true);
                given++;
            }
        }
        for (int power = 0; power < (int)ARRAY_COUNT(roomPowers); power++) {
            if (HasPower(power) && !roomPowers[power]) {
                Send({ { "type", "WORLD_ITEM" },
                       { "key", "p:" + std::to_string(power) },
                       { "power", power },
                       { "keep", true } });
                given++;
            }
        }
        SPDLOG_INFO("[MMOnline] The room starts with this save: it gave the room {} items and powers", given);
        return;
    }

    int taken = 0;
    // The bigger quiver and wallet first, so each goes back one step at a time.
    for (int item = ITEM_NONE - 1; item >= 0; item--) {
        if (!IsRoomOwnedItem(item) || roomItems.contains(item) || !Owns(item, 0) || IsMaskOfForm(item)) {
            continue;
        }
        // The full Lullaby counts as the intro too.
        if (item == ITEM_SONG_LULLABY_INTRO && roomItems.contains(ITEM_SONG_LULLABY)) {
            continue;
        }
        TakeAway(item);
        SPDLOG_INFO("[MMOnline] The room does not have item {}, it is taken away", item);
        taken++;
    }
    // Double magic first: without the magic there is no double magic.
    for (int power : { 1, 0, 2, 3 }) {
        if (HasPower(power) && !roomPowers[power]) {
            TakeAwayPower(power);
            SPDLOG_INFO("[MMOnline] The room does not have power {}, it is taken away", POWER_NAMES[power]);
            taken++;
        }
    }
    if (taken > 0) {
        Notification::Emit({ .message = "This save now has the items of the room.", .remainingTime = 6.0f });
    }
}

// MARK: - Trade items

// The deed, the room key or mail, and the letter or pendant. Everybody holds the
// same one, so it changes and goes away for all of them.
constexpr int TRADE_SLOTS[] = { SLOT_TRADE_DEED, SLOT_TRADE_KEY_MAMA, SLOT_TRADE_COUPLE };
int sTrades[ARRAY_COUNT(TRADE_SLOTS)];

u8 TradeItem(int slot) {
    return gSaveContext.save.saveInfo.inventory.items[TRADE_SLOTS[slot]];
}

void ReadOwnTrades() {
    for (int i = 0; i < (int)ARRAY_COUNT(TRADE_SLOTS); i++) {
        sTrades[i] = TradeItem(i);
    }
}

void SendOwnTrades() {
    if (!IsQuestOn()) {
        return;
    }
    for (int i = 0; i < (int)ARRAY_COUNT(TRADE_SLOTS); i++) {
        if (TradeItem(i) != sTrades[i]) {
            sTrades[i] = TradeItem(i);
            Send({ { "type", "WORLD_TRADE" }, { "slot", i }, { "item", sTrades[i] } });
        }
    }
}

void ApplyTrade(int slot, int item, uint32_t clientId) {
    if (!IsQuestOn() || slot < 0 || slot >= (int)ARRAY_COUNT(TRADE_SLOTS)) {
        return;
    }
    bool isEmpty = item == ITEM_NONE;
    if ((!isEmpty && (!IsTradeItem(item) || SLOT(item) != TRADE_SLOTS[slot])) || TradeItem(slot) == item) {
        return;
    }
    SharedItem shared{};
    shared.clientId = clientId;
    if (isEmpty) {
        shared.item = TradeItem(slot);
        Inventory_DeleteItem(shared.item, TRADE_SLOTS[slot]);
        Notify(shared, "handed over");
    } else {
        shared.item = item;
        GiveSilently(shared);
    }
    sTrades[slot] = TradeItem(slot);
}

// MARK: - Torches

std::string TorchKey(const Actor* torch) {
    return std::to_string(torch->room) + ":" + std::to_string((int)torch->home.pos.x) + ":" +
           std::to_string((int)torch->home.pos.y) + ":" + std::to_string((int)torch->home.pos.z);
}

void LightTorch(Actor* torch, int64_t endMs) {
    int64_t left = endMs < 0 ? -1 : (endMs - NowMs()) / FRAME_MS;
    if (endMs < 0 || left > 0) {
        ObjSyokudai_LightRemote(torch, gPlayState, (s32)left);
    }
}

Actor* NextTorch(Actor* actor) {
    while (actor != nullptr && (actor->id != ACTOR_OBJ_SYOKUDAI || actor->init != nullptr)) {
        actor = actor->next;
    }
    return actor;
}

// A room loads its torches late. They then get what the others did before.
void UpdateTorches() {
    std::set<const Actor*> present;
    for (Actor* torch = NextTorch(gPlayState->actorCtx.actorLists[ACTORCAT_PROP].first); torch != nullptr;
         torch = NextTorch(torch->next)) {
        present.insert(torch);
        if (sKnownTorches.contains(torch)) {
            continue;
        }
        auto& torches = sTorches[gPlayState->sceneId];
        auto it = torches.find(TorchKey(torch));
        if (it != torches.end()) {
            LightTorch(torch, it->second);
        }
    }
    sKnownTorches = std::move(present);
}

void ReceiveTorch(int scene, const std::string& key, int lastsMs) {
    if (!IsWorldOn()) {
        return;
    }
    int64_t endMs = lastsMs < 0 ? -1 : NowMs() + lastsMs;
    sTorches[scene][key] = endMs;
    if (scene != gPlayState->sceneId) {
        return;
    }
    for (Actor* torch = NextTorch(gPlayState->actorCtx.actorLists[ACTORCAT_PROP].first); torch != nullptr;
         torch = NextTorch(torch->next)) {
        if (TorchKey(torch) == key) {
            LightTorch(torch, endMs);
        }
    }
}

// MARK: - The room is the save

// The words of a scene that the room keeps. The temporary switches are not here:
// they belong to the players in the scene.
constexpr int ROOM_SCENE_WORDS[] = { WORD_SWITCH0, WORD_SWITCH1, WORD_CHEST, WORD_CLEARED_ROOM, WORD_COLLECTIBLE };

// The flags that are on in the room: its flags, and the flags of its items.
std::set<FlagId> RoomFlags(const nlohmann::json& payload) {
    std::set<FlagId> flags;
    for (const auto& [sceneText, entries] : payload.at("scenes").items()) {
        for (const auto& [name, entry] : entries.items()) {
            size_t split = name.find(':');
            if (split != std::string::npos && entry.value("on", false)) {
                flags.insert(
                    { std::stoi(sceneText), std::stoi(name.substr(0, split)), std::stoi(name.substr(split + 1)) });
            }
        }
    }
    for (const auto& [key, item] : payload.at("items").items()) {
        FlagId flag{ Int(item, "flagScene", -1), Int(item, "word", WORD_NONE), Int(item, "bit", -1) };
        if (flag.word != WORD_NONE) {
            flags.insert(flag);
        }
    }
    return flags;
}

// What Takkuri took comes back in a new cycle, except for the swords that a new cycle takes away.
void GiveBackStolen(int item) {
    if (item == ITEM_SWORD_GILDED) {
        gSaveContext.save.saveInfo.equips.buttonItems[0][EQUIP_SLOT_B] = ITEM_SWORD_GILDED;
        SET_EQUIP_VALUE(EQUIP_TYPE_SWORD, EQUIP_VALUE_SWORD_GILDED);
    } else if (item == ITEM_SWORD_KOKIRI || item == ITEM_SWORD_RAZOR) {
        if (GET_CUR_EQUIP_VALUE(EQUIP_TYPE_SWORD) == EQUIP_VALUE_SWORD_NONE) {
            gSaveContext.save.saveInfo.equips.buttonItems[0][EQUIP_SLOT_B] = ITEM_SWORD_KOKIRI;
            SET_EQUIP_VALUE(EQUIP_TYPE_SWORD, EQUIP_VALUE_SWORD_KOKIRI);
        }
    } else if (item == ITEM_SWORD_GREAT_FAIRY) {
        INV_CONTENT(ITEM_SWORD_GREAT_FAIRY) = ITEM_SWORD_GREAT_FAIRY;
    } else if (item == ITEM_BOTTLE) {
        for (int slot = SLOT_BOTTLE_1; slot <= SLOT_BOTTLE_6; slot++) {
            u8& bottle = gSaveContext.save.saveInfo.inventory.items[slot];
            if (bottle == ITEM_NONE) {
                bottle = ITEM_BOTTLE;
                break;
            }
        }
    }
}

// The others began a new cycle while this player was away, so the Song of Time never ran on this save.
// The room clears its own flags (ClearWhatRoomLacks). This one clears those that stay with the player, with
// the rules of Sram_SaveEndOfCycle.
void ClearMissedCycle() {
    int cleared = 0;
    for (int byte = 0; byte < (int)ARRAY_COUNT(gSaveContext.save.saveInfo.weekEventReg); byte++) {
        for (int bit = 0; bit < 8; bit++) {
            int event = (byte << 8) | (1 << bit);
            if (CHECK_WEEKEVENTREG(event) && !EventStaysInNewCycle(event)) {
                WEEKEVENTREG(byte) &= ~(1 << bit);
                cleared++;
            }
        }
    }
    for (int scene = 0; scene < SCENE_MAX; scene++) {
        CycleSceneFlags& flags = gSaveContext.cycleSceneFlags[scene];
        const PersistentCycleSceneFlags& keep = sPersistentCycleSceneFlags[scene];
        flags.switch0 &= keep.switch0;
        flags.switch1 &= keep.switch1;
        flags.chest &= keep.chest;
        flags.collectible &= keep.collectible;
        flags.clearedRoom = 0;
    }
    const PersistentCycleSceneFlags& keep = sPersistentCycleSceneFlags[Play_GetOriginalSceneId(gPlayState->sceneId)];
    ActorContextSceneFlags& live = gPlayState->actorCtx.sceneFlags;
    live.switches[0] &= keep.switch0;
    live.switches[1] &= keep.switch1;
    live.chest &= keep.chest;
    live.collectible[0] &= keep.collectible;
    live.clearedRoom = 0;

    SaveInfo& info = gSaveContext.save.saveInfo;
    for (int dungeon = 0; dungeon < 8; dungeon++) {
        info.inventory.dungeonItems[dungeon] &= (u8)~1; // the boss key
        DUNGEON_KEY_COUNT(dungeon) = 0;
        info.inventory.strayFairies[dungeon] = 0;
    }
    info.skullTokenCount = 0;
    info.unk_EA0 = 0; // the colors of the Gossip Stones
    memset(info.alienInfo, 0, sizeof(info.alienInfo));
    info.scarecrowSpawnSongSet = false;
    Sram_ClearHighscores();
    GiveBackStolen(STOLEN_ITEM_1);
    GiveBackStolen(STOLEN_ITEM_2);
    SET_STOLEN_ITEM_1(STOLEN_ITEM_NONE);
    SET_STOLEN_ITEM_2(STOLEN_ITEM_NONE);
    SPDLOG_INFO("[MMOnline] This player missed a new cycle: {} flags of the old one are off", cleared);
}

// The server keeps what was done in the room. What this player did elsewhere is
// gone: each flag that the room shares and does not have goes off. The flags
// that stay with each player are kept. The flags of the room come on after this.
void ClearWhatRoomLacks(const nlohmann::json& payload) {
    std::set<FlagId> room = RoomFlags(payload);
    auto isOn = [&room](int scene, int word, int bit) { return room.contains(FlagId{ scene, word, bit }); };
    int cleared = 0;

    for (int byte = 0; byte < (int)ARRAY_COUNT(gSaveContext.save.saveInfo.weekEventReg); byte++) {
        for (int bit = 0; bit < 8; bit++) {
            int event = (byte << 8) | (1 << bit);
            if (CHECK_WEEKEVENTREG(event) && IsSharedEvent(event) && !isOn(byte, WORD_EVENT, bit)) {
                WEEKEVENTREG(byte) &= ~(1 << bit);
                cleared++;
            }
        }
    }
    if (!IsWorldOn()) {
        SPDLOG_INFO("[MMOnline] The room's save cleared {} flags of this player", cleared);
        return;
    }

    for (int scene = 0; scene < SCENE_MAX; scene++) {
        for (int word : ROOM_SCENE_WORDS) {
            FlagId flag{ scene, word, 0 };
            if (!IsValidFlag(flag) || StorageScene(scene, word) != scene) {
                continue;
            }
            for (flag.bit = 0; flag.bit < 32; flag.bit++) {
                if (IsSet(flag) && !room.contains(flag)) {
                    SetFlag(flag, false);
                    cleared++;
                }
            }
        }
    }

    auto clearBits = [&](u32 value, int scene, int word, u32 mask) {
        u32 kept = 0;
        for (int bit = 0; bit < 32; bit++) {
            if ((mask & (1u << bit)) != 0 && (value & (1u << bit)) != 0) {
                if (isOn(scene, word, bit)) {
                    kept |= 1u << bit;
                } else {
                    cleared++;
                }
            }
        }
        return (value & ~mask) | kept;
    };
    u16& owls = gSaveContext.save.saveInfo.playerData.owlActivationFlags;
    owls = (u16)clearBits(owls, 0, WORD_OWL, 0xFFFF);
    for (int i = 0; i < MAP_WORD_COUNT; i++) {
        *MapWord(i) = clearBits(*MapWord(i), i, WORD_MAP, 0xFFFFFFFF);
    }
    for (int i = 0; i < (int)ARRAY_COUNT(FLOOR_SCENES); i++) {
        FloorWord(i) = clearBits(FloorWord(i), FLOOR_SCENES[i], WORD_FLOOR, FLOOR_BITS);
    }
    SPDLOG_INFO("[MMOnline] The room's save cleared {} flags of this player", cleared);
}

// The codes that the game draws for each save. The server draws them once for
// the room, so the Bombers, the lottery and the Oceanside Spider House are the
// same for everybody.
void ApplyRoomCodes(const nlohmann::json& codes) {
    if (!IsStoryOn() || !codes.is_object()) {
        return;
    }
    auto read = [&codes](const char* name, size_t count, int low, int high, std::vector<int>& out) {
        auto it = codes.find(name);
        if (it == codes.end() || !it->is_array() || it->size() != count) {
            return false;
        }
        for (const auto& value : *it) {
            if (!value.is_number_integer() || value.get<int>() < low || value.get<int>() > high) {
                return false;
            }
            out.push_back(value.get<int>());
        }
        return true;
    };
    std::vector<int> lottery;
    std::vector<int> spiders;
    std::vector<int> bombers;
    SaveInfo& info = gSaveContext.save.saveInfo;
    if (read("lottery", 9, 0, 9, lottery)) {
        for (int i = 0; i < 9; i++) {
            info.lotteryCodes[i / 3][i % 3] = (s8)lottery[i];
        }
    }
    if (read("spiders", ARRAY_COUNT(info.spiderHouseMaskOrder), 0, 3, spiders)) {
        for (size_t i = 0; i < spiders.size(); i++) {
            info.spiderHouseMaskOrder[i] = (s8)spiders[i];
        }
    }
    if (read("bombers", ARRAY_COUNT(info.bomberCode), 1, 5, bombers)) {
        for (size_t i = 0; i < bombers.size(); i++) {
            info.bomberCode[i] = (s8)bombers[i];
        }
    }
}

// MARK: - Packets

void ReceiveFlags(const nlohmann::json& scenes) {
    for (const auto& [sceneText, flags] : scenes.items()) {
        for (const auto& [name, entry] : flags.items()) {
            size_t split = name.find(':');
            if (split == std::string::npos) {
                continue;
            }
            FlagId flag{ std::stoi(sceneText), std::stoi(name.substr(0, split)), std::stoi(name.substr(split + 1)) };
            ApplyFlag(flag, entry.value("on", false), Int(entry, "dungeon", -1), 0);
        }
    }
}

// MARK: - Lulu's eggs

// The tank of the Marine Research Lab keeps the number of eggs in it in the save of
// each player (EnZoraegg, the low bits of unk_14 of the lab). The eggs of every
// player go into the one tank: the server counts them for the room, and seven hatch.
// The Song of Time empties it, on the server too.
constexpr u32 LAB_EGG_MASK = 7;
constexpr int LAB_EGG_MAX = 7;

int LabEggs() {
    return (int)(gSaveContext.save.saveInfo.permanentSceneFlags[SCENE_LABO].unk_14 & LAB_EGG_MASK);
}

void ApplyLabEggs(int count) {
    if (!IsQuestOn() || count < 0 || count > LAB_EGG_MAX || count == LabEggs()) {
        return;
    }
    u32& word = gSaveContext.save.saveInfo.permanentSceneFlags[SCENE_LABO].unk_14;
    word = (word & ~LAB_EGG_MASK) | (u32)count;
    if (gPlayState != nullptr && gPlayState->sceneId == SCENE_LABO) {
        EnZoraegg_MMOnlineShowTankEggs(gPlayState);
    }
    SPDLOG_INFO("[MMOnline] The lab's tank has {} eggs of the room", count);
}

// MARK: - Changes that the room must get

// The rest is only for the players who are there at that moment.
bool IsLasting(const nlohmann::json& packet) {
    const std::string& type = packet["type"].get_ref<const std::string&>();
    if (type == "WORLD_FLAG") {
        int word = Int(packet["changes"][0], "word", -1);
        return word != WORD_SWITCH2 && word != WORD_SWITCH3;
    }
    return type == "WORLD_ITEM" || type == "WORLD_TRADE" || type == "WORLD_EGG" || type == "WORLD_KOUME_SAVED";
}

// Names this game for the server, which counts the changes of each game.
const std::string& SenderKey() {
    static const std::string sKey = [] {
        std::random_device device;
        std::string key;
        for (int i = 0; i < 4; i++) {
            key += fmt::format("{:08x}", (uint32_t)device());
        }
        return key;
    }();
    return sKey;
}

void SendUnconfirmed() {
    // A long list must not fill the queue of the connection.
    constexpr size_t MAX_IN_FLIGHT = 64;
    MMOnline* online = MMOnline::Instance;
    if (!online->isConnected || !online->serverConfirmsWorld || online->roomSaveId != sRoom) {
        return;
    }
    while (sSentCount < sUnconfirmed.size() && sSentCount < MAX_IN_FLIGHT) {
        online->SendJsonToRemote(sUnconfirmed[sSentCount++]);
    }
}

// Turns what this player did into packets.
void QueueChanges(int cycle) {
    constexpr size_t MAX_CHANGES = 256; // the server takes 512 in a packet
    MMOnline* online = MMOnline::Instance;

    // The items go first. Their flags tell the others if they have them already.
    nlohmann::json lasting = nlohmann::json::array();
    nlohmann::json temp = nlohmann::json::array();
    for (nlohmann::json& change : sOutFlags) {
        int word = Int(change, "word", -1);
        nlohmann::json& changes = word == WORD_SWITCH2 || word == WORD_SWITCH3 ? temp : lasting;
        changes.push_back(std::move(change));
        if (changes.size() >= MAX_CHANGES) {
            Send({ { "type", "WORLD_FLAG" }, { "changes", std::exchange(changes, nlohmann::json::array()) } });
        }
    }
    sOutFlags = nlohmann::json::array();
    for (nlohmann::json& changes : { std::ref(lasting), std::ref(temp) }) {
        if (!changes.empty()) {
            Send({ { "type", "WORLD_FLAG" }, { "changes", std::move(changes) } });
        }
    }

    for (nlohmann::json& packet : sOutPackets) {
        packet["cycle"] = cycle;
        // Before ROOM_INFO nobody knows what the server can do, so the change waits.
        if (!IsLasting(packet) || (!online->roomSaveId.empty() && !online->serverConfirmsWorld)) {
            // In order: an item goes out before the news that the player holds it up.
            SendUnconfirmed();
            online->SendJsonToRemote(packet);
            continue;
        }
        packet["sender"] = SenderKey();
        packet["seq"] = ++sLastSeq;
        sUnconfirmed.push_back(std::move(packet));
    }
    sOutPackets.clear();
}

void OnConfirmed(const nlohmann::json& payload) {
    uint64_t seq = payload.value("seq", (uint64_t)0);
    while (!sUnconfirmed.empty() && sUnconfirmed.front()["seq"].get<uint64_t>() <= seq) {
        sUnconfirmed.pop_front();
        sSentCount -= sSentCount > 0 ? 1 : 0;
    }
}

// The answers of the server count even when the rest is out of date.
void ClearWaiting() {
    for (const auto& [type, payload] : sWaiting) {
        if (type == "WORLD_ACK") {
            OnConfirmed(payload);
        }
    }
    sWaiting.clear();
}

// The server made this state before it got the last changes of this player. Without
// them the save would lose what the room gets a moment later.
void AddUnconfirmed(nlohmann::json& state) {
    for (const nlohmann::json& packet : sUnconfirmed) {
        if (packet["cycle"] != state["cycle"]) {
            continue;
        }
        const std::string& type = packet["type"].get_ref<const std::string&>();
        if (type == "WORLD_FLAG") {
            for (const nlohmann::json& change : packet["changes"]) {
                std::string name = fmt::format("{}:{}", Int(change, "word", 0), Int(change, "bit", 0));
                state["scenes"][std::to_string(Int(change, "scene", 0))][name] = change;
            }
        } else if (type == "WORLD_ITEM") {
            nlohmann::json& item = state["items"][packet["key"].get<std::string>()];
            if (item.is_null()) {
                item = packet;
            }
        } else if (type == "WORLD_TRADE") {
            state["trades"][std::to_string(Int(packet, "slot", 0))] = packet["item"];
        } else if (type == "WORLD_EGG") {
            int count = Int(packet, "count", 0);
            int eggs = Int(state, "eggs", -1);
            bool adds = packet.value("add", false) && eggs >= 0;
            state["eggs"] = adds ? std::min(LAB_EGG_MAX, std::max(eggs + 1, count)) : std::max(eggs, count);
        }
    }
}

// What the game does not report, found by looking at the save.
void CollectOwnChanges() {
    if (IsWorldOn()) {
        WatchProgress();
    }
    SendOwnTrades();
    SendOwnPowers();
}

// The save goes its own way now: a new cycle, or another save. What was done in the
// room until here still counts.
void StopRecording() {
    if (sSaveCycle != 0) {
        QueueChanges(sSaveCycle);
        sSaveCycle = 0;
    }
    sOutFlags = nlohmann::json::array();
    sOutPackets.clear();
}

// The flag of such an item is already set, so the state of the room would not bring
// it again. Started shows finish in the player.
void GivePendingShows() {
    for (const PendingShow& show : sShows) {
        if (!Owns(show.item.item, show.item.dungeon)) {
            GiveSilently(show.item);
        }
    }
    sShows.clear();
    for (const HeldReward& held : sHeldRewards) {
        if (!HasOwnReward(held.item)) {
            OnRewardItem(held.item);
            GiveSilently(held.item);
        }
    }
    sHeldRewards.clear();
}

void Handle(const std::string& type, const nlohmann::json& payload) {
    if (type == "WORLD_STATE") {
        sCycle = Int(payload, "cycle", 0);
        // The save of the server first. It can be from the old cycle too.
        bool isMissed = MMOnline::Instance->TakeMissedCycle(sCycle) || (sSaveCycle != 0 && sSaveCycle != sCycle);
        MMOnline::Instance->RestoreProfileInventory(sCycle);
        if (isMissed) {
            ClearMissedCycle();
        }
        // The items first: their flags tell if this player has them already. Then
        // the save loses the items that the room does not have.
        for (const auto& [key, item] : payload.at("items").items()) {
            ReceiveItem(item, true);
        }
        FollowRoomItems(payload.at("items"));
        GiveMissedRewards(payload);
        ApplyRoomCodes(payload.value("codes", nlohmann::json::object()));
        ClearWhatRoomLacks(payload);
        ReadOwnProgress();
        ReceiveFlags(payload.at("scenes"));
        ReceiveFlags(payload.at("temp"));
        for (const auto& [slot, item] : payload.at("trades").items()) {
            ApplyTrade(std::stoi(slot), item.get<int>(), 0);
        }
        // The trade slots that this player had before are their own.
        ReadOwnTrades();
        // The eggs of the room's tank. The eggs of a room that has none yet come
        // from this player's save.
        if (payload.contains("eggs")) {
            ApplyLabEggs(Int(payload, "eggs", -1));
        } else if (IsQuestOn() && LabEggs() > 0) {
            Send({ { "type", "WORLD_EGG" }, { "count", LabEggs() }, { "add", false } });
        }
        ReadOwnPowers();
        for (const auto& [scene, torches] : payload.at("torches").items()) {
            for (const auto& [key, lastsMs] : torches.items()) {
                ReceiveTorch(std::stoi(scene), key, lastsMs.get<int>());
            }
        }
        sSaveCycle = sCycle;
    } else if (type == "WORLD_ACK") {
        OnConfirmed(payload);
    } else if (type == "WORLD_FLAG") {
        uint32_t clientId = (uint32_t)Int(payload, "clientId", 0);
        for (const auto& change : payload.at("changes")) {
            ApplyFlag({ Int(change, "scene", -1), Int(change, "word", -1), Int(change, "bit", -1) },
                      change.value("on", false), Int(change, "dungeon", -1), clientId);
        }
    } else if (type == "WORLD_ITEM") {
        ReceiveItem(payload, false);
    } else if (type == "WORLD_ACTIVITY") {
        if (IsStoryOn()) {
            ReceiveActivity(payload);
        }
    } else if (type == "WORLD_EGG") {
        ApplyLabEggs(Int(payload, "count", -1));
    } else if (type == "WORLD_TRADE") {
        ApplyTrade(Int(payload, "slot", -1), Int(payload, "item", -1), (uint32_t)Int(payload, "clientId", 0));
    } else if (type == "WORLD_ITEM_SHOWN") {
        for (PendingShow& show : sShows) {
            if (show.item.key == payload.value("key", std::string()) && !show.raised) {
                show.raised = true;
                show.startMs = NowMs();
            }
        }
    } else if (type == "WORLD_TORCH") {
        ReceiveTorch(Int(payload, "scene", -1), payload.value("key", std::string()), Int(payload, "ms", 0));
    } else if (type == "WORLD_BOMBERS_START") {
        ReceiveBombersStart(payload);
    } else if (type == "WORLD_BOMBER_ANSWER") {
        ReceiveBomberAnswer(payload);
    } else if (type == "WORLD_SCENE_CLEAR") {
        int scene = Int(payload, "scene", -1);
        std::erase_if(sTempFlags, [scene](const auto& entry) { return entry.first.scene == scene; });
        sTorches.erase(scene);
    }
}

void TryHandle(const std::string& type, const nlohmann::json& payload) {
    try {
        Handle(type, payload);
    } catch (const std::exception& e) { SPDLOG_ERROR("[MMOnline] Failed to handle {}: {}", type, e.what()); }
}

void OnSceneInit(s16 scene) {
    sBombersStart = {};
    sBombersCsId = CS_ID_NONE;
    // The scene loads the Bombers as the flags say.
    if (sBombersNewDay && !IsBombersGameOn()) {
        sBombersNewDay = false;
        sBombersStartedElsewhere = false;
        sBombersCaughtElsewhere = 0;
    }
    sKnownTorches.clear();
    sRemoteSwitches.clear();
    sSwitchChanges.clear();
    sSwitchUses.clear();
    sActivity.clear();
    sLeaving.clear(); // the new scene knows the flags
    sOwnShowKey.clear();
    // A new actor can get the address of an old one, and with it its spawn point.
    if (MMOnline::Instance != nullptr) {
        MMOnline::Instance->ResetEnemySyncState();
    }
    BossSync::OnSceneInit();
    CartSync::OnSceneInit();
    HideoutSync::OnSceneInit();
    RobberySync::OnSceneInit();
    SceneSync::OnSceneInit();
    if (!SharesWorld()) {
        return;
    }

    bool isOccupied =
        std::any_of(MMOnline::Instance->clients.begin(), MMOnline::Instance->clients.end(), [scene](const auto& entry) {
            return !entry.second.self && entry.second.online && entry.second.isSaveLoaded &&
                   entry.second.sceneNum == scene;
        });
    if (!isOccupied) {
        std::erase_if(sTempFlags, [scene](const auto& entry) { return entry.first.scene == scene; });
        sTorches.erase(scene);
        Send({ { "type", "WORLD_SCENE_ENTER" }, { "scene", (int)scene } });
        return;
    }
    for (const auto& [flag, on] : sTempFlags) {
        if (flag.scene == scene) {
            SetFlag(flag, on);
        }
    }
}

// The proxy test uses a debug save and the real pickup actor. Place it away
// from both players first, then move it into reach of the designated collector.
constexpr const char* DebugHeartTest = "gMMOnline.DebugHeartTest";
void TestBossHeart(int mode) {
    if (gSaveContext.fileNum < 0xFE || gPlayState->sceneId != SCENE_BACKTOWN) {
        return;
    }
    auto& clients = MMOnline::Instance->clients;
    if (std::none_of(clients.begin(), clients.end(), [](const auto& entry) {
            const auto& c = entry.second;
            return !c.self && c.online && c.isSaveLoaded && c.sceneNum == SCENE_BACKTOWN;
        })) {
        return;
    }
    static int frame = 0;
    static int startCapacity = 0;
    int capacity = gSaveContext.save.saveInfo.playerData.healthCapacity;
    Vec3f pos = GET_PLAYER(gPlayState)->actor.world.pos;
    if (++frame == 1) {
        startCapacity = capacity;
        MMOnline_AddObjectForTest(gPlayState, OBJECT_GI_HEARTS);
        Actor_Spawn(&gPlayState->actorCtx, gPlayState, ACTOR_ITEM_B_HEART, pos.x + 100, pos.y, pos.z, 0, 0, 0, 0);
    }
    int live = 0;
    for (Actor* a = gPlayState->actorCtx.actorLists[ACTORCAT_BOSS].first; a; a = a->next) {
        if (a->id != ACTOR_ITEM_B_HEART || !a->update || a->init) {
            continue;
        }
        ++live;
        if ((frame == 40 && mode == 1) || frame == 120) {
            a->world.pos = pos;
            a->world.pos.y += 20.0f;
            a->flags |= ACTOR_FLAG_UPDATE_CULLING_DISABLED;
        }
    }
    if (frame == 20 || frame == 100 || frame == 180) {
        SPDLOG_INFO("[MMOnline] Boss heart frame {} live {} HP gain {} collected {}", frame, live,
                    capacity - startCapacity, (int)!!Flags_GetCollectible(gPlayState, 0x1F));
    }
}

} // namespace

namespace WorldSync {

bool RemoteSwitchOn(int flag) {
    auto it = sRemoteSwitches.find(flag);
    return it != sRemoteSwitches.end() && it->second.second;
}

uint32_t RemoteSwitchClient(int flag) {
    auto it = sRemoteSwitches.find(flag);
    return it != sRemoteSwitches.end() ? it->second.first : 0;
}

int CurrentCycle() {
    return sCycle;
}

// Tells everybody that Cremia is not at the ranch. It is in no scene, so nobody joins the ride.
void SendCartOut() {
    if (IsReady() && IsStoryOn()) {
        sOutPackets.push_back({ { "type", "WORLD_ACTIVITY" }, { "event", WEEKEVENTREG_31_80 }, { "scene", -1 } });
    }
}

static void Reset() {
    sWasReady = false;
    sNeedsState = false;
    sCycle = 0;
    ClearWaiting();
    sTempFlags.clear();
    sTorches.clear();
    sKnownTorches.clear();
    sRemoteSwitches.clear();
    sSwitchChanges.clear();
    sSwitchUses.clear();
    sActivity.clear();
    sOwnShowKey.clear();
    sShows.clear();
    sHeldRewards.clear();
    sOwnActivities.clear();
    ResetBomberClaims();
    sBombersStart = {};
    sBombersNewDay = false;
    sBombersCsId = CS_ID_NONE;
}

void OnDisconnect() {
    if (MMOnline::Instance->IsSaveLoaded()) {
        GivePendingShows();
    }
    Reset();
    // All of them go out again on the next connection.
    sSentCount = 0;
    if (sSaveCycle == 0) {
        sOutFlags = nlohmann::json::array();
        sOutPackets.clear();
        return;
    }
    // The rest was for the players who were there.
    std::erase_if(sOutPackets, [](const nlohmann::json& packet) { return !IsLasting(packet); });
    std::erase_if(sOutFlags.get_ref<nlohmann::json::array_t&>(), [](const nlohmann::json& change) {
        return change["word"] == WORD_SWITCH2 || change["word"] == WORD_SWITCH3;
    });
}

// Runs while there is no connection. The save goes on from the room, and the room gets
// what the player did when the connection is back.
void UpdateOffline() {
    MMOnline* online = MMOnline::Instance;
    if (sSaveCycle == 0) {
        return;
    }
    if (gSaveContext.gameMode != GAMEMODE_NORMAL || online->timeSong == MMOnline::TimeSong::Reset ||
        online->moonCrash != MMOnline::MoonCrash::None) {
        StopRecording();
        return;
    }
    if (IsRecording()) {
        WatchTrades();
        CollectOwnChanges();
    }
}

// A reset (Ctrl+R) can go to the file select without leaving the normal game mode,
// so Update did not see it. Without this the save loaded after it kept what it had
// on disk: the items that the room gave or kept since were gone.
void OnSaveLoad() {
    if (sWasReady) {
        SPDLOG_INFO("[MMOnline] A save was loaded: it asks the room for its state again");
    }
    StopRecording();
    Reset();
    sExpectedGives.clear();
    sRewardBalance.clear();
    sOwnRewards.clear();
}

void CountBottles() {
    sCountsBottles = true;
}

void SetTestGiver(int actorId) {
    sGiverId = actorId;
}

bool IsSettled() {
    return sCycle != 0 && sShows.empty() && sHeldRewards.empty() && sWaiting.empty();
}

// One word of the flags of a scene, or null when another scene keeps it.
static u32* SceneWord(int scene, int word) {
    FlagId flag{ scene, word, 0 };
    if (StorageScene(scene, word) != scene) {
        return nullptr;
    }
    return IsLive(flag) ? LiveWord(word) : SavedWord(flag);
}

// The flags of the room are not in it: they come with WORLD_STATE.
static bool IsOwnEvent(int event) {
    return !IsProgressEvent(event) && !IsNumberEvent(event) && !IsSharedEvent(event);
}

nlohmann::json CaptureOwn() {
    const SaveInfo& info = gSaveContext.save.saveInfo;
    const Inventory& inventory = info.inventory;
    auto clamped = [](const auto& values, int low, int high) {
        nlohmann::json out = nlohmann::json::array();
        for (auto value : values) {
            out.push_back(std::clamp<int>(value, low, high));
        }
        return out;
    };
    nlohmann::json events = nlohmann::json::array();
    for (int byte = 0; byte < (int)ARRAY_COUNT(info.weekEventReg); byte++) {
        int own = 0;
        for (int bit = 0; bit < 8; bit++) {
            int event = (byte << 8) | (1 << bit);
            if (CHECK_WEEKEVENTREG(event) && IsOwnEvent(event)) {
                own |= 1 << bit;
            }
        }
        events.push_back(own);
    }
    nlohmann::json scenes = nlohmann::json::object();
    for (int scene = 0; scene < SCENE_MAX; scene++) {
        nlohmann::json words = nlohmann::json::array();
        bool isEmpty = true;
        for (int word : ROOM_SCENE_WORDS) {
            const u32* flags = SceneWord(scene, word);
            words.push_back(flags != nullptr ? *flags : 0u);
            isEmpty = isEmpty && words.back() == 0u;
        }
        if (!isEmpty) {
            scenes[std::to_string(scene)] = std::move(words);
        }
    }
    nlohmann::json rewards = nlohmann::json::array();
    for (const Reward& reward : REWARDS) {
        if (CHECK_WEEKEVENTREG(reward.event)) {
            rewards.push_back(reward.event);
        }
    }
    const auto& dpad = gSaveContext.save.shipSaveInfo.dpadEquips;
    nlohmann::json song = nlohmann::json::array();
    if (info.scarecrowSpawnSongSet) {
        song = std::vector<int>(std::begin(info.scarecrowSpawnSong), std::end(info.scarecrowSpawnSong));
    }
    return { { "bank", std::min<int>(HS_GET_BANK_RUPEES(), 9999) },
             { "hearts", std::clamp<int>(info.playerData.healthCapacity, 0x10, 0x140) & ~0xF },
             // The photo itself stays with the local save.
             { "quest", inventory.questItems & ~gBitFlags[QUEST_PICTOGRAPH] },
             { "maps", clamped(inventory.dungeonItems, 0, 7) },
             { "keys", clamped(inventory.dungeonKeys, -1, 99) },
             { "fairies", clamped(inventory.strayFairies, 0, 99) },
             { "tokens",
               { std::min<u32>(info.skullTokenCount >> 16, 99), std::min<u32>(info.skullTokenCount & 0xFFFF, 99) } },
             { "stolen", { STOLEN_ITEM_1, STOLEN_ITEM_2 } },
             { "song", song },
             { "dpadItems", std::vector<int>(std::begin(dpad.dpadItems[0]), std::end(dpad.dpadItems[0])) },
             { "dpadSlots", std::vector<int>(std::begin(dpad.dpadSlots[0]), std::end(dpad.dpadSlots[0])) },
             { "events", events },
             { "rewards", rewards },
             { "scenes", scenes } };
}

// The game looks up the button of each note, so only notes that exist may get there.
static bool IsSafeSong(const nlohmann::json& song) {
    constexpr int NOTE_SIZE = 8;
    int notes = 0;
    for (size_t i = 0; i < song.size(); i += NOTE_SIZE) {
        int pitch = song[i].get<int>();
        if (pitch > 0xF && pitch != 0xFF) {
            return false;
        }
        notes += pitch != 0xFF;
    }
    return notes >= 8;
}

std::vector<std::string> RestoreOwn(const nlohmann::json& own) {
    std::vector<std::string> changed;
    const nlohmann::json before = CaptureOwn();
    auto differs = [&](std::initializer_list<const char*> keys) {
        return std::any_of(keys.begin(), keys.end(), [&](const char* key) { return before[key] != own[key]; });
    };
    SaveInfo& info = gSaveContext.save.saveInfo;
    Inventory& inventory = info.inventory;

    if (differs({ "bank" })) {
        changed.push_back("bank");
        HS_SET_BANK_RUPEES((u32)own["bank"].get<int>());
    }
    if (differs({ "hearts" }) || ((inventory.questItems ^ own["quest"].get<u32>()) >> QUEST_HEART_PIECE_COUNT) != 0) {
        changed.push_back("hearts");
    }
    info.playerData.healthCapacity = (s16)own["hearts"].get<int>();
    inventory.questItems = own["quest"].get<u32>() | (inventory.questItems & gBitFlags[QUEST_PICTOGRAPH]);
    if (differs({ "maps", "keys", "fairies", "tokens" })) {
        changed.push_back("keys, fairies and tokens");
    }
    for (int i = 0; i < (int)ARRAY_COUNT(inventory.dungeonItems); i++) {
        inventory.dungeonItems[i] = (u8)own["maps"][i].get<int>();
        inventory.strayFairies[i] = (s8)own["fairies"][i].get<int>();
    }
    for (int i = 0; i < (int)ARRAY_COUNT(inventory.dungeonKeys); i++) {
        inventory.dungeonKeys[i] = (s8)own["keys"][i].get<int>();
    }
    info.skullTokenCount = (own["tokens"][0].get<u32>() << 16) | own["tokens"][1].get<u32>();

    if (differs({ "stolen" })) {
        int stolen[2];
        for (int i = 0; i < 2; i++) {
            int item = own["stolen"][i].get<int>();
            bool isKnown = item == ITEM_BOTTLE || item == ITEM_SWORD_GREAT_FAIRY ||
                           (item >= ITEM_SWORD_KOKIRI && item <= ITEM_SWORD_GILDED);
            stolen[i] = isKnown ? item : STOLEN_ITEM_NONE;
        }
        changed.push_back("stolen items");
        SET_STOLEN_ITEM_1(stolen[0]);
        SET_STOLEN_ITEM_2(stolen[1]);
    }

    const auto& song = own["song"];
    if (differs({ "song" }) && (song.empty() || IsSafeSong(song))) {
        changed.push_back("scarecrow song");
        info.scarecrowSpawnSongSet = !song.empty();
        for (size_t i = 0; i < song.size(); i++) {
            info.scarecrowSpawnSong[i] = (u8)song[i].get<int>();
        }
        if (!song.empty()) {
            // As Sram_OpenSave does.
            memcpy(gScarecrowSpawnSongPtr, info.scarecrowSpawnSong, sizeof(info.scarecrowSpawnSong));
        }
    }

    if (differs({ "dpadItems", "dpadSlots" })) {
        changed.push_back("D-pad");
        auto& dpad = gSaveContext.save.shipSaveInfo.dpadEquips;
        for (int i = 0; i < (int)ARRAY_COUNT(dpad.dpadItems[0]); i++) {
            int slot = own["dpadSlots"][i];
            int item = own["dpadItems"][i];
            bool isArrow = item >= ITEM_BOW_FIRE && item <= ITEM_BOW_LIGHT && slot == SLOT_BOW &&
                           inventory.items[slot] == ITEM_BOW;
            bool isHeld = slot < (int)ARRAY_COUNT(inventory.items) && (isArrow || inventory.items[slot] == item);
            dpad.dpadItems[0][i] = (u8)(isHeld ? item : ITEM_NONE);
            dpad.dpadSlots[0][i] = (u8)(isHeld ? slot : SLOT_NONE);
        }
    }

    bool hasNewFlags = differs({ "events" });
    if (own.contains("rewards")) {
        hasNewFlags = hasNewFlags || differs({ "rewards" });
        for (const Reward& reward : REWARDS) {
            bool isOn = std::find(own["rewards"].begin(), own["rewards"].end(), reward.event) != own["rewards"].end();
            u8& events = WEEKEVENTREG(reward.event >> 8);
            events = isOn ? (events | (reward.event & 0xFF)) : (events & ~(reward.event & 0xFF));
        }
    }
    for (int byte = 0; byte < (int)ARRAY_COUNT(info.weekEventReg); byte++) {
        int saved = own["events"][byte];
        for (int bit = 0; bit < 8; bit++) {
            if (IsOwnEvent((byte << 8) | (1 << bit))) {
                u8& events = WEEKEVENTREG(byte);
                events = (saved & (1 << bit)) != 0 ? (events | (1 << bit)) : (events & ~(1 << bit));
            }
        }
    }
    for (int scene = 0; scene < SCENE_MAX; scene++) {
        auto it = own["scenes"].find(std::to_string(scene));
        for (int i = 0; i < (int)ARRAY_COUNT(ROOM_SCENE_WORDS); i++) {
            int word = ROOM_SCENE_WORDS[i];
            u32* flags = SceneWord(scene, word);
            if (flags == nullptr) {
                continue;
            }
            u32 saved = it != own["scenes"].end() ? (*it)[i].get<u32>() : 0;
            // The room corrects the shared ones in a moment.
            hasNewFlags = hasNewFlags || (*flags != saved && (!IsSharedScene(scene) || !IsWorldOn()));
            *flags = saved;
            *SavedWord({ scene, word, 0 }) = saved;
        }
    }
    if (hasNewFlags) {
        changed.push_back("flags");
    }
    return changed;
}

bool HandlePacket(const std::string& type, nlohmann::json& payload, size_t bytes) {
    if (!type.starts_with("WORLD_") || type == MMOnline::WORLD_TIME) {
        return false;
    }
    // Until the first state request, Update will discard these anyway.
    if (!sWasReady) {
        if (type == "WORLD_ACK") {
            OnConfirmed(payload);
        }
        return true;
    }

    // A scene transition can delay Update. If the backlog gets too large,
    // ask for a fresh state on the next ready frame.
    static size_t waitingBytes = 0;
    if (sWaiting.empty()) {
        waitingBytes = 0;
    }
    waitingBytes += bytes;
    // In order with the rest: a state from before an answer does not have the change.
    sWaiting.emplace_back(type, std::move(payload));
    if (sWaiting.size() > 512 || waitingBytes > 2 * FrameCodec::MAX_FRAME) {
        SPDLOG_WARN("[MMOnline] World queue full, requesting fresh state");
        ClearWaiting();
        sWasReady = false;
    }
    return true;
}

void Update() {
    MMOnline* online = MMOnline::Instance;
    bool isInGame = gSaveContext.gameMode == GAMEMODE_NORMAL && online->timeSong != MMOnline::TimeSong::Reset &&
                    online->moonCrash == MMOnline::MoonCrash::None;
    if (!isInGame) {
        if (online->IsSaveLoaded() && online->timeSong == MMOnline::TimeSong::Reset) {
            GivePendingShows();
        }
        // The state that comes later replaces all of this.
        StopRecording();
        SendUnconfirmed();
        ClearWaiting();
        sCycle = 0;
        sNeedsState = false;
        sTempFlags.clear();
        sTorches.clear();
        sShows.clear();
        sHeldRewards.clear();
        sOwnActivities.clear();
        sWasReady = false;
        return;
    }
    if (!IsReady()) {
        if (!IsWorldOn() && !IsQuestOn() && !IsStoryOn()) {
            StopRecording();
            ClearWaiting();
            sWasReady = false;
        }
        return;
    }
    // A part that comes on later needs the state too.
    bool isPartNew = (IsWorldOn() && !sHadWorld) || (IsQuestOn() && !sHadQuests) || (IsStoryOn() && !sHadStory);
    if (!sWasReady || isPartNew) {
        if (sRoom != online->roomSaveId) {
            if (!sUnconfirmed.empty()) {
                SPDLOG_WARN("[MMOnline] Another room: {} changes for the last one are dropped", sUnconfirmed.size());
            }
            sUnconfirmed.clear();
            sSentCount = 0;
            if (sSaveCycle != 0) {
                StopRecording();
                sUnconfirmed.clear();
            }
            sRoom = online->roomSaveId;
        }
        if (!online->serverConfirmsWorld) {
            // It would count an egg twice when it got the first one.
            sUnconfirmed.clear();
            sSentCount = 0;
        }
        if (sSaveCycle != 0) {
            // What the player did with a part turned off stays with the player.
            if (!sHadWorld) {
                ReadOwnProgress();
                ReadOwnPowers();
            }
            if (!sHadQuests) {
                ReadOwnTrades();
            }
            CollectOwnChanges();
            QueueChanges(sSaveCycle);
        }
        if (!sUnconfirmed.empty() && sSentCount == 0) {
            SPDLOG_INFO("[MMOnline] Sending {} changes that the room may not have", sUnconfirmed.size());
        }
        sWasReady = true;
        ClearWaiting();
        sCycle = 0;
        sNeedsState = true;
    }
    sHadWorld = IsWorldOn();
    sHadQuests = IsQuestOn();
    sHadStory = IsStoryOn();

    SendUnconfirmed();
    if (sNeedsState && sSentCount == sUnconfirmed.size()) {
        sNeedsState = false;
        // After a moon crash the server starts the new cycle when it sees day 1. It
        // has to know that before it answers, or the old world comes back.
        online->SendPacket_TimeState();
        online->SendJsonToRemote({ { "type", "WORLD_STATE_REQUEST" } });
    }

    while (!sWaiting.empty()) {
        auto [type, payload] = std::move(sWaiting.front());
        sWaiting.pop_front();
        if (type == "WORLD_STATE") {
            if (sSaveCycle != 0) {
                CollectOwnChanges();
            }
            QueueChanges(sSaveCycle != 0 ? sSaveCycle : Int(payload, "cycle", 0));
            AddUnconfirmed(payload);
        }
        // Packets from before the state are part of it.
        if (sCycle != 0 || type == "WORLD_STATE" || type == "WORLD_ACK") {
            TryHandle(type, payload);
        }
    }
    if (sCycle == 0) {
        return;
    }

    if (int mode = CVarGetInteger(DebugHeartTest, 0)) {
        TestBossHeart(mode);
    }
    if (!sOwnShowKey.empty()) {
        constexpr int64_t LOST_MS = 15000;
        bool isRaising = Player_IsRaisingItem(GET_PLAYER(gPlayState));
        if (isRaising || NowMs() - sOwnShowMs > LOST_MS) {
            Send({ { "type", "WORLD_ITEM_SHOWN" }, { "key", sOwnShowKey } });
            sOwnShowKey.clear();
        }
    }

    WatchTrades();
    CollectOwnChanges();
    if (IsStoryOn()) {
        UpdateBombers();
        SendOwnActivities();
    }
    UpdateLeaving();
    UpdateTorches();
    UpdateShows();
    UpdateHeldRewards();

    QueueChanges(sCycle);
    SendUnconfirmed();
}

void RegisterHooks() {
    CVarRegisterInteger(DebugHeartTest, 0);
    COND_HOOK(OnSaveLoad, true, [](s16 fileNum) {
        FillEmptyMagicOfRoomSave();
        // Test aid: Horse_SpawnOverworld puts the player on Epona.
        if (CVarGetInteger(MMOnlineCVar::DebugHorseTest, 0) == 1) {
            gHorseIsMounted = true;
        }
        // Test aid: the form of the player.
        if (CVarGetInteger(MMOnlineCVar::DebugGuardTest, 0) > 0) {
            gSaveContext.save.playerForm = CVarGetInteger(MMOnlineCVar::DebugGuardTest, 0) - 1;
        }
    });
    COND_HOOK(OnSceneFlagSet, true, [](s16 sceneId, FlagType type, u32 flag) { OnOwnFlag(sceneId, type, flag, true); });
    COND_HOOK(OnSceneFlagUnset, true,
              [](s16 sceneId, FlagType type, u32 flag) { OnOwnFlag(sceneId, type, flag, false); });
    COND_HOOK(OnFlagSet, true, [](FlagType type, u32 flag) {
        if (type == FLAG_WEEK_EVENT_REG) {
            OnOwnEvent((int)flag, true);
        }
    });
    COND_HOOK(OnFlagUnset, true, [](FlagType type, u32 flag) {
        if (type == FLAG_WEEK_EVENT_REG) {
            OnOwnEvent((int)flag, false);
        }
    });
    COND_HOOK(OnItemGive, true, [](u8 item) { OnOwnItem(item); });
    // The Song of Time without a connection. The room did not play it.
    COND_HOOK(BeforeEndOfCycleSave, true, []() {
        if (MMOnline::Instance != nullptr && !MMOnline::Instance->isConnected) {
            StopRecording();
        }
    });
    COND_HOOK(OnSceneInit, true, [](s8 sceneId, s8 spawnNum) { OnSceneInit(sceneId); });
}

} // namespace WorldSync

// MARK: - Called by the game

extern "C" s32 MMOnline_SharesWorld(void) {
    return SharesWorld();
}

static bool IsLastRemote(const std::map<int, std::pair<uint64_t, bool>>& changes, int firstFlag, int count) {
    std::pair<uint64_t, bool> last{ 0, false };
    for (auto it = changes.lower_bound(firstFlag); it != changes.end() && it->first < firstFlag + count; ++it) {
        last = std::max(last, it->second);
    }
    return last.second && SharesWorld();
}

extern "C" s32 MMOnline_IsSwitchChangeRemote(s32 firstFlag, s32 count) {
    return IsLastRemote(sSwitchChanges, firstFlag, count);
}

extern "C" s32 MMOnline_IsSwitchUsedByOther(s32 firstFlag, s32 count) {
    return IsLastRemote(sSwitchUses, firstFlag, count);
}

extern "C" s32 MMOnline_IsStoneTowerInUse(void) {
    if (!SharesWorld()) {
        return false;
    }
    const auto& clients = MMOnline::Instance->clients;
    // Also one without a signal for a moment: it is still there when it comes back.
    return std::any_of(clients.begin(), clients.end(), [](const auto& entry) {
        const MMOnlineClientState& client = entry.second;
        return !client.self && entry.first != MMOnline::Instance->ownClientId && client.isSaveLoaded &&
               (client.sceneNum == SCENE_F40 || client.sceneNum == SCENE_F41 || client.sceneNum == SCENE_INISIE_N ||
                client.sceneNum == SCENE_INISIE_R || client.sceneNum == SCENE_INISIE_BS);
    });
}

extern "C" void MMOnline_OnChestOpened(Actor* chest, s32 getItemId, s32 chestFlag, s32 collectibleFlag, s32 slow) {
    // The fairy of a chest flies out and is taken later. An ice trap is only
    // for the one who opened it.
    if (!RecordsWorld() || getItemId <= GI_NONE || getItemId >= GI_MAX || getItemId == GI_STRAY_FAIRY ||
        getItemId == GI_ICE_TRAP || getItemId == GI_SKULL_TOKEN) {
        return;
    }
    // A heart piece and a bottle come only once, but their chest closes again
    // after the Song of Time.
    bool comesOnce = (getItemId == GI_HEART_PIECE || getItemId == GI_BOTTLE) && collectibleFlag > 0;
    FlagId flag = comesOnce ? ItemFlag(WORD_COLLECTIBLE, collectibleFlag) : ItemFlag(WORD_CHEST, chestFlag);
    if (HasFlag(SharedItem{ .flag = flag }) && IsSet(flag)) {
        return;
    }
    ShareOwnPickup(getItemId, flag, chest->world.pos, slow);
}

extern "C" void MMOnline_OnPickup(Actor* actor, s32 getItemId, s32 collectibleFlag) {
    if (!RecordsWorld() || getItemId <= GI_NONE || getItemId >= GI_MAX ||
        !IsQuestItem(sGetItemTable[getItemId - 1].itemId)) {
        return;
    }
    ShareOwnPickup(getItemId, ItemFlag(WORD_COLLECTIBLE, collectibleFlag), actor->world.pos, false);
}

extern "C" void MMOnline_OnSkullToken(s32 chestFlag) {
    FlagId flag = RecordsWorld() ? ItemFlag(WORD_CHEST, chestFlag) : FlagId{ 0, WORD_NONE, 0 };
    if (flag.word != WORD_NONE && !IsSet(flag)) {
        SendItem(NewItem(ITEM_SKULL_TOKEN, GI_SKULL_TOKEN, flag), StaysInNewCycle(flag));
    }
}

extern "C" void MMOnline_OnStrayFairy(s32 flagKind, s32 flag) {
    if (!RecordsWorld() || flag < 0 || flag >= 64 || !Map_IsInDungeonOrBossScene(gPlayState)) {
        return;
    }
    FlagId id = ItemFlag(flagKind == FAIRY_FLAG_CHEST         ? WORD_CHEST
                         : flagKind == FAIRY_FLAG_COLLECTIBLE ? WORD_COLLECTIBLE
                                                              : flag / 32,
                         flagKind == FAIRY_FLAG_SWITCH ? flag % 32 : flag);
    if (id.word == WORD_NONE || IsSet(id)) {
        return;
    }
    SharedItem item = NewItem(ITEM_STRAY_FAIRIES, GI_STRAY_FAIRY, id);
    item.dungeon = gSaveContext.dungeonSceneSharedIndex;
    SendItem(item, StaysInNewCycle(id));
}

extern "C" void MMOnline_OnZoraEggAdded(s32 count) {
    if (!CanRecord() || !IsQuestOn()) {
        return;
    }
    Send({ { "type", "WORLD_EGG" }, { "count", (int)count }, { "add", true } });
}

extern "C" void MMOnline_OnKeyUsed(void) {
    sKeyDungeon = (int)gSaveContext.mapIndex;
}

extern "C" void MMOnline_OnKoumeSaved(void) {
    if (SharesStory()) {
        Send({ { "type", "WORLD_KOUME_SAVED" } });
    }
}

extern "C" void MMOnline_OnTorchLit(Actor* torch, s32 frames) {
    if (!SharesWorld() || frames == 0) {
        return;
    }
    int lastsMs = frames < 0 ? -1 : frames * FRAME_MS;
    std::string key = TorchKey(torch);
    sTorches[gPlayState->sceneId][key] = lastsMs < 0 ? -1 : NowMs() + lastsMs;
    Send({ { "type", "WORLD_TORCH" }, { "scene", (int)gPlayState->sceneId }, { "key", key }, { "ms", lastsMs } });
}

extern "C" s32 MMOnline_IsSwitchHeld(Actor* actor, s32 switchFlag, s32 isPressedWhenSet, s32 isHeavy) {
    if (!SharesWorld()) {
        return false;
    }
    auto change = sRemoteSwitches.find(switchFlag);
    for (const auto& [clientId, client] : MMOnline::Instance->clients) {
        if (client.self || !client.online || !client.isSaveLoaded || client.sceneNum != gPlayState->sceneId) {
            continue;
        }
        // It can also be a block that this player put there.
        if (change != sRemoteSwitches.end() && change->second.first == clientId &&
            change->second.second == (isPressedWhenSet != 0)) {
            return true;
        }
        constexpr f32 SWITCH_RADIUS = 35.0f;
        constexpr f32 SWITCH_HEIGHT = 25.0f;
        const Vec3f& pos = client.posRot.pos;
        if ((!isHeavy || client.form == PLAYER_FORM_GORON) && client.puppet != nullptr &&
            std::hypot(pos.x - actor->world.pos.x, pos.z - actor->world.pos.z) < SWITCH_RADIUS &&
            std::abs(pos.y - actor->world.pos.y) < SWITCH_HEIGHT) {
            return true;
        }
    }
    return false;
}
