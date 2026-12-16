#include "MMOnline.h"
#include "WorldSync.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <map>
#include <set>

#include "2s2h/BenGui/Notification.h"
#include "2s2h/GameInteractor/GameInteractor.h"
#include "2s2h/Rando/Rando.h"
#include "2s2h/Rando/StaticData/StaticData.h"

extern "C" {
#include "overlays/actors/ovl_En_Elforg/z_en_elforg.h"
#include "overlays/actors/ovl_Obj_Syokudai/z_obj_syokudai.h"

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
    WORD_COUNT,
    // Only comes with the item that it belongs to. Every player can still take
    // their own rupees and hearts.
    WORD_COLLECTIBLE,
    WORD_NONE,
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

struct FlagActivity {
    int64_t startMs = 0;
    int changes = 0;
};

constexpr int FRAME_MS = 50;

bool sWasReady = false;
// The number of the three days that the server gave. 0 until its state is here;
// the packets wait for that.
int sCycle = 0;
std::deque<nlohmann::json> sOutPackets;
nlohmann::json sOutFlags = nlohmann::json::array();
std::deque<std::pair<std::string, nlohmann::json>> sWaiting;
std::map<FlagId, bool> sTempFlags;
// scene -> torch -> the time when it goes out, -1 for never.
std::map<int, std::map<std::string, int64_t>> sTorches;
std::set<const Actor*> sKnownTorches;
// Who changed a switch of this scene last, when that was another player.
std::map<int, std::pair<uint32_t, bool>> sRemoteSwitches;
std::map<FlagId, FlagActivity> sActivity;
std::deque<PendingShow> sShows;
// Items that this player gets from something that is already shared.
std::map<int, int64_t> sExpectedGives;
// The chest or item that this player takes now.
std::string sOwnShowKey;
int64_t sOwnShowMs = 0;
int sKeyDungeon = -1;
bool sGivingRemote = false;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool IsReady() {
    MMOnline* online = MMOnline::Instance;
    // After the Song of Time or a moon crash the game first resets its own save.
    return online != nullptr && online->isConnected && online->ownClientId != 0 && online->IsSaveLoaded() &&
           CVarGetInteger(MMOnlineCVar::FlagSync, 1) != 0 && !IS_RANDO &&
           online->timeSong != MMOnline::TimeSong::Reset && online->moonCrash == MMOnline::MoonCrash::None;
}

void Send(nlohmann::json payload) {
    payload["clientId"] = MMOnline::Instance->ownClientId;
    sOutPackets.push_back(std::move(payload));
}

int Int(const nlohmann::json& object, const char* key, int fallback) {
    auto it = object.find(key);
    return it != object.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

// MARK: - Flags

// Some scenes have two versions that share their flags.
int StorageScene(int scene, int word) {
    if (word >= WORD_SWITCH2 && word < WORD_COUNT) {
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
    return IsSharedScene(flag.scene) && flag.word >= 0 && flag.word < WORD_NONE && flag.word != WORD_COUNT &&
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

void OnOwnFlag(s16 scene, FlagType type, u32 flag, bool on) {
    int dungeon = sKeyDungeon;
    sKeyDungeon = -1;
    if (!IsReady() || !IsSharedScene(scene)) {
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
        sTempFlags[id] = on;
    }
    sOutFlags.push_back({ { "scene", id.scene },
                          { "word", id.word },
                          { "bit", id.bit },
                          { "on", on },
                          { "keep", StaysInNewCycle(id) },
                          { "dungeon", dungeon } });
}

void ApplyFlag(const FlagId& flag, bool on, int dungeon, uint32_t clientId) {
    if (!IsValidFlag(flag) || flag.word >= WORD_COUNT) {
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

// The items that everybody gets when one player gets them from a character or
// from a cutscene. Things that run out, such as bombs, are not in it.
bool IsQuestItem(int item) {
    return item == ITEM_OCARINA_OF_TIME || item == ITEM_BOW || (item >= ITEM_BOW_FIRE && item <= ITEM_BOW_LIGHT) ||
           (item >= ITEM_ARROW_FIRE && item <= ITEM_ARROW_LIGHT) || item == ITEM_POWDER_KEG ||
           item == ITEM_PICTOGRAPH_BOX || item == ITEM_LENS_OF_TRUTH || item == ITEM_HOOKSHOT ||
           item == ITEM_SWORD_GREAT_FAIRY || IsFilledBottle(item) || IsTradeItem(item) ||
           (item >= ITEM_MASK_DEKU && item <= ITEM_MASK_GIANT) || item == ITEM_SWORD_GILDED ||
           item == ITEM_SHIELD_MIRROR || (item >= ITEM_QUIVER_30 && item <= ITEM_BOMB_BAG_40) ||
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
    if (IsTradeItem(item)) {
        // The later item of the trade replaces the earlier one.
        int own = INV_CONTENT(item);
        return own != ITEM_NONE && own >= item;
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

void Notify(const SharedItem& item) {
    Notification::Options notice;
    notice.prefix = ClientName(item.clientId);
    notice.message = "found";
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
    if (pos != payload.end() && pos->is_array() && pos->size() == 3 && (*pos)[0].is_number() &&
        (*pos)[1].is_number() && (*pos)[2].is_number()) {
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
    return item.scene == gPlayState->sceneId && Math_Vec3f_DistXYZ(&pos, &item.pos) < NEAR_DIST;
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
            if (actor->update == nullptr || actor->parent != nullptr) {
                continue;
            }
            bool taken = false;
            if (actor->id == ACTOR_EN_ITEM00 && actor->init == nullptr) {
                taken = flag.word == WORD_COLLECTIBLE && ((EnItem00*)actor)->collectibleFlag == flag.bit;
            } else if (actor->id == ACTOR_ITEM_B_HEART) {
                taken = flag.word == WORD_COLLECTIBLE && flag.bit == 0x1F;
            } else if (actor->id == ACTOR_EN_ELFORG) {
                int type = STRAY_FAIRY_TYPE(actor);
                int word = type == STRAY_FAIRY_TYPE_COLLECTIBLE ? WORD_COLLECTIBLE
                           : type == STRAY_FAIRY_TYPE_CHEST     ? WORD_CHEST
                                                                : (int)STRAY_FAIRY_GET_FLAG(actor) / 32;
                taken = type != STRAY_FAIRY_TYPE_FAIRY_FOUNTAIN && type != STRAY_FAIRY_TYPE_CLOCK_TOWN &&
                        type != STRAY_FAIRY_TYPE_RETURNING_TO_FOUNTAIN && word == flag.word &&
                        (int)STRAY_FAIRY_GET_FLAG(actor) % 32 == flag.bit;
            }
            if (taken) {
                Actor_Kill(actor);
            }
        }
    }
}

// `isOld` is true for the items from before this player came.
void ReceiveItem(const nlohmann::json& payload, bool isOld) {
    SharedItem item{};
    if (!ReadItem(payload, item) || item.clientId == MMOnline::Instance->ownClientId) {
        return;
    }

    if (HasFlag(item)) {
        if (IsSet(item.flag)) {
            return; // this player already took it
        }
        SetFlag(item.flag, true);
        RemovePickups(item.flag);
    } else if (isOld && (!IsUnique(item.item) || IsTradeItem(item.item))) {
        return; // nothing tells if this player has it, or had it
    }
    if (Owns(item.item, item.dungeon)) {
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
    if (item.scene == gPlayState->sceneId &&
        !(IsFilledBottle(item.item) && !HasFreeBottleSlot()) &&
        Player_StartSharedGetItem(gPlayState, player, item.getItemId, item.fromChest)) {
        sExpectedGives[sGetItemTable[item.getItemId - 1].itemId] = now;
    } else if (item.scene == gPlayState->sceneId && now - show.startMs < START_WAIT_MS) {
        return;
    } else {
        GiveSilently(item);
    }
    sShows.pop_front();
}

void OnOwnItem(u8 item) {
    constexpr int64_t EXPECTED_MS = 30000;
    if (sGivingRemote || !IsReady()) {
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
    if (!IsQuestItem(item)) {
        return;
    }
    SendItem(NewItem(item, GI_NONE, { 0, WORD_NONE, 0 }), !IsTradeItem(item) && !IsDungeonItem(item) && item != ITEM_MASK_FIERCE_DEITY);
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

void Handle(const std::string& type, const nlohmann::json& payload) {
    if (type == "WORLD_STATE") {
        sCycle = Int(payload, "cycle", 0);
        // The items first: their flags tell if this player has them already.
        for (const auto& [key, item] : payload.at("items").items()) {
            ReceiveItem(item, true);
        }
        ReceiveFlags(payload.at("scenes"));
        ReceiveFlags(payload.at("temp"));
        for (const auto& [scene, torches] : payload.at("torches").items()) {
            for (const auto& [key, lastsMs] : torches.items()) {
                ReceiveTorch(std::stoi(scene), key, lastsMs.get<int>());
            }
        }
    } else if (type == "WORLD_FLAG") {
        uint32_t clientId = (uint32_t)Int(payload, "clientId", 0);
        for (const auto& change : payload.at("changes")) {
            ApplyFlag({ Int(change, "scene", -1), Int(change, "word", -1), Int(change, "bit", -1) },
                      change.value("on", false), Int(change, "dungeon", -1), clientId);
        }
    } else if (type == "WORLD_ITEM") {
        ReceiveItem(payload, false);
    } else if (type == "WORLD_ITEM_SHOWN") {
        for (PendingShow& show : sShows) {
            if (show.item.key == payload.value("key", std::string()) && !show.raised) {
                show.raised = true;
                show.startMs = NowMs();
            }
        }
    } else if (type == "WORLD_TORCH") {
        ReceiveTorch(Int(payload, "scene", -1), payload.value("key", std::string()), Int(payload, "ms", 0));
    } else if (type == "WORLD_SCENE_CLEAR") {
        int scene = Int(payload, "scene", -1);
        std::erase_if(sTempFlags, [scene](const auto& entry) { return entry.first.scene == scene; });
        sTorches.erase(scene);
    }
}

void TryHandle(const std::string& type, const nlohmann::json& payload) {
    try {
        Handle(type, payload);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("[MMOnline] Failed to handle {}: {}", type, e.what());
    }
}

void OnSceneInit(s16 scene) {
    sKnownTorches.clear();
    sRemoteSwitches.clear();
    sActivity.clear();
    sOwnShowKey.clear();
    if (!IsReady()) {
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

} // namespace

namespace WorldSync {

void Reset() {
    sWasReady = false;
    sCycle = 0;
    sOutFlags = nlohmann::json::array();
    sOutPackets.clear();
    sWaiting.clear();
    sTempFlags.clear();
    sTorches.clear();
    sKnownTorches.clear();
    sRemoteSwitches.clear();
    sActivity.clear();
    sExpectedGives.clear();
    sOwnShowKey.clear();
    sShows.clear();
}

bool HandlePacket(const std::string& type, const nlohmann::json& payload) {
    if (!type.starts_with("WORLD_") || type == MMOnline::WORLD_TIME) {
        return false;
    }
    // Between two scenes there is no game that could take it.
    sWaiting.emplace_back(type, payload);
    return true;
}

void Update() {
    MMOnline* online = MMOnline::Instance;
    bool isInGame = gSaveContext.gameMode == GAMEMODE_NORMAL && online->timeSong != MMOnline::TimeSong::Reset &&
                    online->moonCrash == MMOnline::MoonCrash::None;
    if (!isInGame) {
        // The state that comes later replaces all of this.
        sWaiting.clear();
        sOutFlags = nlohmann::json::array();
        sOutPackets.clear();
        sCycle = 0;
        sTempFlags.clear();
        sTorches.clear();
        sShows.clear();
        sWasReady = false;
        return;
    }
    if (!IsReady()) {
        if (CVarGetInteger(MMOnlineCVar::FlagSync, 1) == 0 || IS_RANDO) {
            sWaiting.clear();
            sWasReady = false;
        }
        return;
    }
    if (!sWasReady) {
        sWasReady = true;
        sWaiting.clear();
        sCycle = 0;
        // After a moon crash the server starts the new cycle when it sees day 1. It
        // has to know that before it answers, or the old world comes back.
        online->SendPacket_TimeState();
        online->SendJsonToRemote({ { "type", "WORLD_STATE_REQUEST" } });
    }

    while (!sWaiting.empty()) {
        auto [type, payload] = std::move(sWaiting.front());
        sWaiting.pop_front();
        // Packets from before the state are part of it.
        if (sCycle != 0 || type == "WORLD_STATE") {
            TryHandle(type, payload);
        }
    }
    if (sCycle == 0) {
        return;
    }

    if (!sOwnShowKey.empty()) {
        constexpr int64_t LOST_MS = 15000;
        bool isRaising = Player_IsRaisingItem(GET_PLAYER(gPlayState));
        if (isRaising || NowMs() - sOwnShowMs > LOST_MS) {
            Send({ { "type", "WORLD_ITEM_SHOWN" }, { "key", sOwnShowKey } });
            sOwnShowKey.clear();
        }
    }

    UpdateTorches();
    UpdateShows();

    // The items go first. Their flags tell the others if they have them already.
    if (!sOutFlags.empty()) {
        Send({ { "type", "WORLD_FLAG" }, { "changes", sOutFlags } });
        sOutFlags = nlohmann::json::array();
    }
    for (nlohmann::json& payload : sOutPackets) {
        payload["cycle"] = sCycle;
        online->SendJsonToRemote(payload);
    }
    sOutPackets.clear();
}

void RegisterHooks() {
    COND_HOOK(OnSceneFlagSet, true,
              [](s16 sceneId, FlagType type, u32 flag) { OnOwnFlag(sceneId, type, flag, true); });
    COND_HOOK(OnSceneFlagUnset, true,
              [](s16 sceneId, FlagType type, u32 flag) { OnOwnFlag(sceneId, type, flag, false); });
    COND_HOOK(OnItemGive, true, [](u8 item) { OnOwnItem(item); });
    COND_HOOK(OnSceneInit, true, [](s8 sceneId, s8 spawnNum) { OnSceneInit(sceneId); });
}

} // namespace WorldSync

// MARK: - Called by the game

extern "C" s32 MMOnline_SharesWorld(void) {
    return IsReady();
}

extern "C" void MMOnline_OnChestOpened(Actor* chest, s32 getItemId, s32 chestFlag, s32 collectibleFlag, s32 slow) {
    // The fairy of a chest flies out and is taken later. An ice trap is only
    // for the one who opened it.
    if (!IsReady() || getItemId <= GI_NONE || getItemId >= GI_MAX || getItemId == GI_STRAY_FAIRY ||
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
    if (!IsReady() || getItemId <= GI_NONE || getItemId >= GI_MAX ||
        !IsQuestItem(sGetItemTable[getItemId - 1].itemId)) {
        return;
    }
    ShareOwnPickup(getItemId, ItemFlag(WORD_COLLECTIBLE, collectibleFlag), actor->world.pos, false);
}

extern "C" void MMOnline_OnSkullToken(s32 chestFlag) {
    FlagId flag = IsReady() ? ItemFlag(WORD_CHEST, chestFlag) : FlagId{ 0, WORD_NONE, 0 };
    if (flag.word != WORD_NONE && !IsSet(flag)) {
        SendItem(NewItem(ITEM_SKULL_TOKEN, GI_SKULL_TOKEN, flag), StaysInNewCycle(flag));
    }
}

extern "C" void MMOnline_OnStrayFairy(s32 flagKind, s32 flag) {
    if (!IsReady() || flag < 0 || flag >= 64 || !Map_IsInDungeonOrBossScene(gPlayState)) {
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

extern "C" void MMOnline_OnKeyUsed(void) {
    sKeyDungeon = (int)gSaveContext.mapIndex;
}

extern "C" void MMOnline_OnTorchLit(Actor* torch, s32 frames) {
    if (!IsReady() || frames == 0) {
        return;
    }
    int lastsMs = frames < 0 ? -1 : frames * FRAME_MS;
    std::string key = TorchKey(torch);
    sTorches[gPlayState->sceneId][key] = lastsMs < 0 ? -1 : NowMs() + lastsMs;
    Send({ { "type", "WORLD_TORCH" },
                                           { "scene", (int)gPlayState->sceneId },
                                           { "key", key },
                                           { "ms", lastsMs } });
}

extern "C" s32 MMOnline_IsSwitchHeld(Actor* actor, s32 switchFlag, s32 isPressedWhenSet, s32 isHeavy) {
    if (!IsReady()) {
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
