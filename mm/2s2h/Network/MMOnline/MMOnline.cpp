#include "MMOnline.h"
#include "BossSync.h"
#include "Chat.h"
#include "../PlayerSave.h"
#include "EnvironmentSync.h"
#include "KeatonGrass.h"
#include "Lobby.h"
#include "MenuPause.h"
#include "PingMenu.h"
#include "WorldSync.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <libultraship/bridge/consolevariablebridge.h>
#include <spdlog/spdlog.h>

#include "2s2h/BenGui/Notification.h"
#include "2s2h/Enhancements/Saving/SavingEnhancements.h"
#include "2s2h/GameInteractor/GameInteractor.h"
#include "2s2h/SaveManager/SaveManager.h"
#include "2s2h/ShipInit.hpp"

extern "C" {
#include "z64.h"
#include "overlays/gamestates/ovl_file_choose/z_file_select.h"
extern PlayState* gPlayState;
extern FileSelectState* gFileSelectState;
}

std::filesystem::path SaveManager_FolderOf(const std::filesystem::path& fileName);

MMOnline* MMOnline::Instance = nullptr;

bool MMOnline::DebugLogsEnabled() {
    static const bool sessionLogging = [] {
        const char* dir = std::getenv("MMO_LOG_DIR");
        return dir && *dir;
    }();
    return sessionLogging || CVarGetInteger(MMOnlineCVar::Debug, 0) != 0;
}

void MMOnline_RegisterHooks();

namespace {
using Json = nlohmann::json;
struct Profile {
    Json saved;
    bool creating = false;
    bool inventoryRestored = false;
    bool requested = false;
    bool autoSelect = false;
    bool restore = false;
    bool warned = false;
    // The room began a new cycle after the server got this save.
    bool missedCycle = false;
    // This game made the file for the save of the server.
    bool isNewFile = false;
    // What was different in the local save.
    std::vector<std::string> changed;
    int64_t nextWrite = 0;
} profile;

Json FileName(const void* bytes) {
    auto* data = static_cast<const unsigned char*>(bytes);
    return Json(std::vector<int>(data, data + 8));
}

Json CaptureInventory() {
    const auto& info = gSaveContext.save.saveInfo;
    const auto& inv = info.inventory;
    const auto& equip = info.equips;
    Json counts = Json::array();
    for (auto count : inv.ammo)
        counts.push_back(std::clamp<int>(count, 0, 99));
    // B may temporarily hold a minigame weapon. Only C assignments are permanent.
    return { { "items", inv.items },
             { "counts", counts },
             { "upgrades", inv.upgrades },
             { "equipment", equip.equipment },
             { "slots", std::vector<int>(equip.cButtonSlots[0] + 1, equip.cButtonSlots[0] + 4) },
             { "buttons", std::vector<int>(equip.buttonItems[0] + 1, equip.buttonItems[0] + 4) } };
}

bool CreateProfileSlot(FileSelectState* menu, int slot, const Json& saved) {
    if (!saved.contains("inventory") || !gSaveContext.flashSaveAvailable || menu->sramCtx.status != 0)
        return false;
    // A damaged slot may look empty in the menu. Preserve the original and its backup.
    for (bool backup : { false, true }) {
        auto file = SaveManager_GetFileName(slot + 1, backup);
        std::error_code error;
        if (std::filesystem::exists(SaveManager_FolderOf(file) / file, error) || error)
            return false;
    }
    for (int i = 0; i < 8; ++i)
        menu->fileNames[slot][i] = saved["name"][i].get<int>();
    menu->buttonIndex = gSaveContext.fileNum = slot;
    auto time = gSaveContext.save.time;
    Sram_InitSave(menu, &menu->sramCtx);
    // The server only keeps the save of a player who has reached Clock Town, so the intro is over. Without the
    // Ocarina the player is still a Deku Scrub.
    const bool hasOcarina = saved["inventory"]["items"][SLOT_OCARINA] == ITEM_OCARINA_OF_TIME;
    gSaveContext.save.isFirstCycle = true;
    gSaveContext.save.hasTatl = true;
    gSaveContext.save.playerForm = hasOcarina ? PLAYER_FORM_HUMAN : PLAYER_FORM_DEKU;
    gSaveContext.save.saveInfo.playerData.threeDayResetCount = hasOcarina ? 1 : 0;
    memcpy(menu->sramCtx.saveBuf, &gSaveContext.save, sizeof(Save));
    gSaveContext.save.time = time;
    int page = slot * FLASH_SAVE_MAIN_MULTIPLIER;
    Sram_SetFlashPagesDefault(&menu->sramCtx, gFlashSaveStartPages[page], gFlashSpecialSaveNumPages[page]);
    Sram_StartWriteToFlashDefault(&menu->sramCtx);
    profile.creating = profile.isNewFile = true;
    menu->nameBoxAlpha[slot] = menu->nameAlpha[slot] = 200;
    menu->connectorAlpha[slot] = 255;
    return true;
}

// Not in a game, a talk, a cutscene or while the player gets an item. The save would have only a part of it.
bool IsSafeMoment() {
    Player* player = gPlayState != nullptr ? GET_PLAYER(gPlayState) : nullptr;
    return player != nullptr && SavingEnhancements_CanSave() && WorldSync::IsSettled() &&
           player->getItemId <= GI_NONE && !(player->stateFlags1 & PLAYER_STATE1_400);
}

void UpdateProfile(MMOnline& online) {
    if (!online.profileLinked || online.roomSaveId.empty() || SaveManager_GetRoomSaves() != online.roomSaveId ||
        online.WantedSaveFolder().empty())
        return;
    auto& saved = profile.saved;
    auto* menu = gFileSelectState;
    if (menu) {
        if (!profile.autoSelect || menu->menuMode != FS_MENU_MODE_CONFIG || menu->configMode != CM_MAIN_MENU)
            return;
        const int slot = saved.at("slot");
        if (profile.creating) {
            Sram_UpdateWriteToFlashDefault(&menu->sramCtx);
            if (menu->sramCtx.status != 0)
                return;
            profile.creating = false;
        } else if (!SLOT_OCCUPIED(menu, slot) && CreateProfileSlot(menu, slot, saved)) {
            return;
        }
        profile.autoSelect = false;
        if (!SLOT_OCCUPIED(menu, slot) || FileName(menu->fileNames[slot]) != saved["name"]) {
            Chat::Add("", "Linked slot missing or renamed. Choose a room file manually.");
            return;
        }
        // Use the game's load path, including owl saves and all save-load hooks.
        menu->buttonIndex = menu->selectedFileIndex = slot;
        menu->menuMode = FS_MENU_MODE_SELECT;
        menu->selectMode = SM_LOAD_GAME;
        return;
    }
    int cycle = WorldSync::CurrentCycle();
    if (!online.IsSaveLoaded() || gSaveContext.fileNum >= FILE_NUM_MAX || cycle <= 0 ||
        online.timeSong != MMOnline::TimeSong::None || online.moonCrash != MMOnline::MoonCrash::None)
        return;
    profile.autoSelect = false;
    auto& data = gSaveContext.save.saveInfo.playerData;
    if (data.health <= 0 || data.healthCapacity <= 0)
        return;
    const auto now =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    if (!profile.restore && now < profile.nextWrite)
        return;
    profile.nextWrite = now + 2000;
    const Json name = FileName(data.playerName);
    if (!saved.is_null() && (saved["slot"] != gSaveContext.fileNum || saved["name"] != name)) {
        if (!profile.warned)
            Chat::Add("", "This slot is not linked. Your server save will stay unchanged.");
        profile.warned = true;
        profile.restore = false;
        return;
    }
    constexpr int items[] = { ITEM_BOW, ITEM_BOMB, ITEM_BOMBCHU, ITEM_DEKU_STICK, ITEM_DEKU_NUT };
    const int limits[] = { (int)CUR_CAPACITY(UPG_QUIVER), (int)CUR_CAPACITY(UPG_BOMB_BAG),
                           (int)CUR_CAPACITY(UPG_BOMB_BAG), (int)CUR_CAPACITY(UPG_DEKU_STICKS),
                           (int)CUR_CAPACITY(UPG_DEKU_NUTS) };
    if (profile.restore && saved.contains("inventory") && saved["cycle"] == cycle && !profile.inventoryRestored)
        return;
    if (profile.restore) {
        profile.restore = false;
        if (!saved.is_null() && saved["cycle"] == cycle) {
            if (data.rupees != saved["rupees"])
                profile.changed.push_back("rupees");
            data.health = std::min<int>(saved["health"].get<int>(), data.healthCapacity);
            data.rupees = std::min<int>(saved["rupees"].get<int>(), CUR_CAPACITY(UPG_WALLET));
            if (data.isMagicAcquired) {
                data.magic = std::min<int>(saved["magic"].get<int>(),
                                           data.isDoubleMagicAcquired ? MAGIC_DOUBLE_METER : MAGIC_NORMAL_METER);
                gSaveContext.magicFillTarget = data.magic;
            }
            for (size_t i = 0; i < std::size(items); ++i)
                AMMO(items[i]) = std::min<int>(saved["ammo"][i].get<int>(), limits[i]);
            std::string parts;
            for (const auto& part : profile.changed)
                parts += (parts.empty() ? "" : ", ") + part;
            SPDLOG_INFO("[MMOnline] Took the save of the server, different here: {}",
                        parts.empty() ? "nothing" : parts);
            Chat::Add("", profile.isNewFile ? "Loaded your save from the server."
                          : parts.empty()   ? "Your local save matches the server."
                                            : "Your local save now matches the server. Updated: " + parts + ".");
        }
    }
    if (!IsSafeMoment())
        return;
    Json ammo = Json::array();
    for (auto item : items)
        ammo.push_back(std::max<int>(0, AMMO(item)));
    // What the player just paid or got still runs up or down in the counter, but the bank has it already.
    const int rupees = std::clamp<int>(data.rupees + gSaveContext.rupeeAccumulator, 0, CUR_CAPACITY(UPG_WALLET));
    Json current = { { "slot", gSaveContext.fileNum },
                     { "name", name },
                     { "cycle", cycle },
                     { "health", data.health },
                     { "rupees", rupees },
                     { "magic", data.magic },
                     { "ammo", ammo } };
    current["inventory"] = CaptureInventory();
    current["own"] = WorldSync::CaptureOwn();
    if (current != saved && PlayerSave::Valid(current))
        online.SendJsonToRemote({ { "type", "PROFILE_SAVE" }, { "save", current } });
}
} // namespace

bool MMOnline::TakeMissedCycle(int cycle) {
    const auto& saved = profile.saved;
    if (!profileLinked || !profile.restore || saved.is_null() || saved["slot"] != gSaveContext.fileNum ||
        saved["name"] != FileName(gSaveContext.save.saveInfo.playerData.playerName)) {
        return false;
    }
    bool isMissed = profile.missedCycle || saved["cycle"] != cycle;
    profile.missedCycle = false;
    return isMissed;
}

// Restore before the room applies its flags, shared items and trades. Replaying a
// personal snapshot after that point could undo another player's progress.
void MMOnline::RestoreProfileInventory(int cycle) {
    const auto& saved = profile.saved;
    auto& info = gSaveContext.save.saveInfo;
    if (!profileLinked || !profile.restore || profile.inventoryRestored || !saved.contains("inventory") ||
        saved["cycle"] != cycle || saved["slot"] != gSaveContext.fileNum ||
        saved["name"] != FileName(info.playerData.playerName))
        return;
    profile.inventoryRestored = true;
    const auto& data = saved["inventory"];
    auto& inv = info.inventory;
    auto& equip = info.equips;
    for (int i = 0; i < 48; ++i) {
        int item = data["items"][i];
        bool bottle = i >= SLOT_BOTTLE_1 && i <= SLOT_BOTTLE_6;
        if (item != ITEM_NONE && !(bottle ? item >= ITEM_BOTTLE && item <= ITEM_OBABA_DRINK : SLOT(item) == i))
            return;
    }
    if (CaptureInventory() != data)
        profile.changed.push_back("items");
    for (int i = 0; i < 48; ++i)
        inv.items[i] = data["items"][i].get<int>();
    for (int i = 0; i < 24; ++i)
        inv.ammo[i] = data["counts"][i].get<int>();
    inv.upgrades = data["upgrades"].get<int>();
    equip.equipment = data["equipment"].get<int>();
    int sword = equip.equipment & 15;
    equip.buttonItems[0][0] = sword ? ITEM_SWORD_KOKIRI + sword - 1 : ITEM_NONE;
    for (int i = 0; i < 3; ++i) {
        int slot = data["slots"][i];
        int item = data["buttons"][i];
        bool arrow = item >= ITEM_BOW_FIRE && item <= ITEM_BOW_LIGHT && slot == SLOT_BOW &&
                     inv.items[slot] == ITEM_BOW && inv.items[SLOT_ARROW_FIRE + item - ITEM_BOW_FIRE] != ITEM_NONE;
        if (slot == SLOT_NONE || (!arrow && inv.items[slot] != item))
            item = ITEM_NONE;
        equip.cButtonSlots[0][i + 1] = item == ITEM_NONE ? SLOT_NONE : slot;
        equip.buttonItems[0][i + 1] = item;
    }
    if (saved.contains("own")) {
        auto changed = WorldSync::RestoreOwn(saved["own"]);
        profile.changed.insert(profile.changed.end(), changed.begin(), changed.end());
    }
    if (!saved.contains("own") || !saved["own"].contains("rewards"))
        WorldSync::CountBottles();
    SPDLOG_INFO("[MMOnline] Restored linked inventory for cycle {}", cycle);
}

// MARK: - Lifecycle

// The room of the connection: the server gets it in the handshake.
static std::string sConnectedRoom;
static std::pair<std::string, uint16_t> sConnectedAddress;
static bool sRoomChosen = false;
static std::string sHandshakeName;

bool MMOnline_IsRoomChosen() {
    return sRoomChosen;
}

static std::pair<std::string, uint16_t> ServerAddress() {
    std::string host = CVarGetString(MMOnlineCVar::Host, "127.0.0.1");
    uint16_t port = (uint16_t)CVarGetInteger(MMOnlineCVar::Port, 21051);
    // MMSteamLink starts the game with the address of its relay on this machine.
    // It is only for this run: the settings keep their own address.
    const char* server = getenv("MMO_SERVER");
    if (server != nullptr && server[0] != '\0') {
        std::string address = server;
        size_t colon = address.rfind(':');
        host = address.substr(0, colon);
        if (colon != std::string::npos) {
            port = (uint16_t)atoi(address.c_str() + colon + 1);
        }
    }

    if (host.empty()) {
        host = "127.0.0.1";
    }
    return { host, port };
}

void MMOnline::SignIn(bool create, const char* password) {
    if (!isConnected || !serverHasLogin || profileLinked)
        return;
    // Don't send credentials to the old connection while the settings are changing.
    if (ServerAddress() != sConnectedAddress || sConnectedRoom != CVarGetString(MMOnlineCVar::Room, "default") ||
        sHandshakeName != CVarGetString(MMOnlineCVar::Name, "Link")) {
        Chat::Add("", "Connection settings changed. Reconnect before signing in.");
        return;
    }
    profile.requested = true;
    SendJsonToRemote({ { "type", "PROFILE_AUTH" }, { "register", create }, { "password", password } });
}

void MMOnline::Enable() {
    if (isEnabled) {
        return;
    }
    sConnectedRoom = CVarGetString(MMOnlineCVar::Room, "default");
    auto [host, port] = ServerAddress();
    sConnectedAddress = { host, port };

    ownClientId = 0;
    sessionKey.clear();
    shownRefusal.clear();
    profile = {};

    SPDLOG_INFO("[MMOnline] Connecting to {}:{}", host, port);
    Network::Enable(host.c_str(), port);
}

void MMOnline::Disable() {
    if (!isEnabled) {
        return;
    }

    Network::Disable();
    // An automatic reconnect keeps the ID to reclaim the same player.
    ownClientId = 0;
    sessionKey.clear();
    wasConnected = false;
    hasLostConnection = false;
}

void MMOnline::OnConnected() {
    SPDLOG_INFO("[MMOnline] Connected");
    sHandshakeName = CVarGetString(MMOnlineCVar::Name, "Link");
    ResetEnemySyncState();
    SendPacket_Handshake();
}

void MMOnline::OnDisconnected() {
    SPDLOG_INFO("[MMOnline] Disconnected: {}", disconnectReason);
    roomSaveId.clear();
    serverConfirmsWorld = false;
    serverRelaysPlayers = false;
    serverHasChat = false;
    serverHasLobby = false;
    heartbeatSentMs = roundTripMs = 0;
    pingMs = -1;
    roomPings.clear();
    roomAdmins.clear();
    // Only a previously signed-in connection can resume without a fresh login.
    profile = {};
    profile.requested = profileLinked;
    serverProfiles = serverHasLogin = profileLinked = false;
    isAccepted = false;
    EnvironmentSync::Disconnect();
    KeatonGrass::Disconnect();
    CartSync::OnDisconnect();
    MenuPause::OnDisconnect();
    MMOnline_ClearShotEvents();
    RemovePuppets();
    RemoveGuests();
    clients.clear();
    RemoteAudio::EndFrame(false);
    RemoteAudio::StopAll();
    remoteNpcs.clear();
    remoteNpcTimeMs.clear();
    remoteEnemies.clear();
    remoteCarried.clear();
    remoteCarriedTimeMs.clear();
    remoteEnemyTimeMs.clear();
    ResetEnemySyncState();
    // A new server or room may have another clock, or none yet.
    hasServerTime = false;
    serverTimeMs = 0;
    smoothTimeMs = 0;
    serverTime = 0;
    serverDay = 0;
    serverTimeSpeedOffset = 0;
    m_lastSignature.clear();
    ResetSongVoteStates();
    WorldSync::OnDisconnect();
}

void MMOnline::NotifyConnection() {
    if (isRefused && !disconnectReason.empty() && disconnectReason != shownRefusal) {
        // Once for each reason: the client tries again by itself, and gets the same answer.
        shownRefusal = disconnectReason;
        SPDLOG_WARN("[MMOnline] Notice: refused: {} (this game has {})", disconnectReason, ClientVersion);
        Notification::Emit({ .message = "The server refused the connection: " + disconnectReason +
                                        ". This game has version " + ClientVersion + ".",
                             .remainingTime = 12.0f });
    }

    // An open socket is not enough: the server can still refuse the handshake.
    bool connected = isConnected && isAccepted;
    if (connected == wasConnected) {
        return;
    }
    wasConnected = connected;
    if (connected) {
        shownRefusal.clear();
    }
    if (!connected) {
        hasLostConnection = true;
        SPDLOG_INFO("[MMOnline] Notice: disconnected");
        Notification::Emit(
            { .message = "Disconnected from the server.", .suffix = "Trying to reconnect...", .remainingTime = 8.0f });
    } else if (hasLostConnection) {
        hasLostConnection = false;
        SPDLOG_INFO("[MMOnline] Notice: reconnected");
        Notification::Emit({ .message = "Reconnected to the server.", .remainingTime = 5.0f });
    }
}

bool MMOnline::IsRoomSave() const {
    // The debug saves and the boot to a warp point are never written.
    if (gSaveContext.fileNum >= 0xFE) {
        return true;
    }
    return !roomSaveId.empty() && SaveManager_GetRoomSaves() == roomSaveId;
}

std::string MMOnline::WantedSaveFolder() const {
    bool sharesProgress = CVarGetInteger(MMOnlineCVar::FlagSync, 1) != 0 ||
                          CVarGetInteger(MMOnlineCVar::QuestSync, 1) != 0 ||
                          CVarGetInteger(MMOnlineCVar::StorySync, 1) != 0;
    return isEnabled && isConnected && sharesProgress ? roomSaveId : "";
}

extern "C" void MMOnline_ChooseSaveSlots(void) {
    std::string folder = MMOnline::Instance != nullptr ? MMOnline::Instance->WantedSaveFolder() : "";
    SaveManager_SetRoomSaves(folder);
    SPDLOG_INFO("[MMOnline] The file select reads the {} save slots {}", folder.empty() ? "offline" : "room's", folder);
}

void MMOnline::UpdateSaveFolder() {
    std::string wanted = WantedSaveFolder();
    if (wanted == SaveManager_GetRoomSaves()) {
        return;
    }
    // A loaded save keeps its slots, so it is written where it came from. The
    // file select reads the slots when it starts, so it starts again, but not
    // while the player names a file or copies one.
    // Only the file select changes them. Between scenes and on the screens of a
    // new day a save is still loaded.
    if (gFileSelectState == nullptr) {
        return;
    }
    if (gFileSelectState->menuMode != FS_MENU_MODE_CONFIG || gFileSelectState->configMode != CM_MAIN_MENU) {
        return;
    }
    STOP_GAMESTATE(&gFileSelectState->state);
    SET_NEXT_GAMESTATE(&gFileSelectState->state, FileSelect_Init, sizeof(FileSelectState));
}

bool MMOnline::IsSaveLoaded() const {
    if (gPlayState == nullptr) {
        return false;
    }

    if (GET_PLAYER(gPlayState) == nullptr) {
        return false;
    }

    // Only a real gameplay save counts. Without this guard the network would
    // send state and spawn puppets during cutscenes and the title screen.
    return gSaveContext.gameMode == GAMEMODE_NORMAL;
}

bool MMOnline::HasOtherPlayerInScene() const {
    if (gPlayState == nullptr) {
        return false;
    }

    for (const auto& [clientId, client] : clients) {
        if (client.self || !client.online || !client.isSaveLoaded) {
            continue;
        }
        if (client.sceneNum == gPlayState->sceneId) {
            return true;
        }
    }

    return false;
}

std::string MMOnline::CurrentRoomSceneSignature() const {
    if (gPlayState == nullptr) {
        return "none";
    }

    return std::to_string((int)gPlayState->sceneId) + ":" + std::to_string((int)gPlayState->roomCtx.curRoom.num) + ":" +
           std::to_string((int)gSaveContext.save.entrance);
}

// MARK: - Game thread tick

void MMOnline::CaptureLocalDrawState(Player* player) {
    capturedTrail = (u8)player->unk_3D0.unk_00;
    capturedCombo = player->unk_ADD;
    std::copy(std::begin(player->arr_AF0), std::end(player->arr_AF0), capturedScales);
}

void MMOnline::Tick() {
    RestoreGuards();
    BeginActorSyncFrame();

    // A game started by MMSteamLink plays online without the setting.
    static const bool sStartedOnline = getenv("MMO_SERVER") != nullptr && getenv("MMO_SERVER")[0] != '\0';
    bool wantEnabled = sStartedOnline || CVarGetInteger(MMOnlineCVar::Enabled, 0) != 0;

    if (wantEnabled && !isEnabled) {
        Enable();
    } else if (!wantEnabled && isEnabled) {
        Disable();
        return;
    }

    // The room is only sent in the handshake, so a new room needs a new connection.
    // It waits until the name has not changed for a second, so typing it does not
    // connect once for each letter.
    if (isEnabled) {
        static std::string sTypedRoom;
        static std::pair<std::string, uint16_t> sTypedAddress;
        static auto sTypedAt = std::chrono::steady_clock::now();
        std::string room = CVarGetString(MMOnlineCVar::Room, "default");
        auto address = ServerAddress();
        if (room != sTypedRoom || address != sTypedAddress) {
            sTypedRoom = room;
            sTypedAddress = address;
            sTypedAt = std::chrono::steady_clock::now();
        } else if (isRefused && address != sConnectedAddress &&
                   std::chrono::steady_clock::now() - sTypedAt > std::chrono::seconds(1)) {
            // Do not wait for the slow retry when the player picks another server.
            SPDLOG_INFO("[MMOnline] The server changed, connecting again");
            Disable();
            Enable();
        } else if (room != sConnectedRoom && std::chrono::steady_clock::now() - sTypedAt > std::chrono::seconds(1)) {
            SPDLOG_INFO("[MMOnline] The room changed to {}, connecting again", room);
            sRoomChosen = true;
            Disable();
            Enable();
            // Each room has its own save slots, so a loaded save is left and the file
            // select shows the slots of the new room.
            if (gPlayState != nullptr) {
                STOP_GAMESTATE(&gPlayState->state);
                SET_NEXT_GAMESTATE(&gPlayState->state, FileSelect_Init, sizeof(FileSelectState));
            }
        }
    }

    PollConnection();

    // The game stood still for a while, as when a debugger or the system stops it. This
    // must come before the packets of that time, which are from another room master.
    constexpr int64_t STALL_MS = 3000;
    static int64_t sLastTickMs = 0;
    const int64_t tickMs = RemoteMotion::Now();
    if (isConnected && sLastTickMs != 0 && tickMs - sLastTickMs > STALL_MS) {
        FollowAfterSilence();
    }
    sLastTickMs = tickMs;

    // Runs without a connection too, so a lost connection during the cutscene
    // does not leave an old state.
    UpdateMoonCrash();
    UpdateTimeSong();
    UpdateRemoteCutscene();
    UpdateRemoteCutsceneExit();
    Lobby::Tick();

    if (!isConnected) {
        WorldSync::UpdateOffline();
        CartSync::Update();
        // Test aid: progress without a connection.
        if (CVarGetInteger(MMOnlineCVar::DebugStoryTest, 0) & 1024) {
            DebugStoryStep();
        }
    }

    if (!isEnabled) {
        UpdateSaveFolder();
        return;
    }

    NotifyConnection();
    ProcessIncoming();
    UpdateSaveFolder();
    // Once for each save and room.
    static std::string sWarnedFor;
    std::string warnKey = roomSaveId + ":" + std::to_string(gSaveContext.fileNum);
    if (IsSaveLoaded() && !WantedSaveFolder().empty() && !IsRoomSave() && sWarnedFor != warnKey) {
        sWarnedFor = warnKey;
        Notification::Emit({ .message = "This save is not the room's. The world, the quests and the story are not "
                                        "shared. Pick a file on the file select while online to play the room's save.",
                             .remainingTime = 12.0f });
    }

    if (!isConnected) {
        return;
    }

    time_t now = time(nullptr);

    if (now - m_lastStateCheck >= 1) {
        m_lastStateCheck = now;

        std::string signature = CurrentRoomSceneSignature();
        if (signature != m_lastSignature) {
            m_lastSignature = signature;
            MMO_DEBUG_LOG("[MMOnline] Scene changed to {}", signature);
            // The enemy actors of the old scene are gone. Their saved home
            // positions must go too.
            ResetEnemySyncState();
            SendPacket_UpdateClientState();
        }
    }

    // Runs every frame, so a cutscene hides the other players on its first
    // frame. It also brings back puppets after an expected kill, for example
    // when a remote player changes form and the puppet must respawn.
    RefreshPuppets();
    RemoteAudio::Update();

    // The server advances the clock. This report lets it stop the clock only
    // when every client in the room is paused.
    // A menu that opens or closes counts at once.
    // So does a player who becomes busy, or free again.
    static bool sWasInMenu = false;
    static std::string sWasBusy;
    UpdateBusy();
    std::string busy = BusyReason();
    if (now - m_lastTimeState >= 1 || sWasInMenu != MenuPause::IsInMenu() || sWasBusy != busy) {
        sWasInMenu = MenuPause::IsInMenu();
        sWasBusy = busy;
        m_lastTimeState = now;
        SendPacket_TimeState();
    }

    WorldSync::Update();
    UpdateProfile(*this);

    // Before the player update, which carries the result.
    UpdateOwnShots();
    UpdateOwnCutscene();
    UpdateOwnCutsceneExit();
    UpdateActorAuthority();
    CartSync::Update();
    SendPacket_PlayerUpdate();
    MMOnline_ClearShotEvents();
    RemoteAudio::EndFrame(IsSaveLoaded() && HasOtherPlayerInScene());

    // The game runs at 20 frames per second. The limit is a little below one
    // frame, so a short frame does not skip a packet.
    // Behind the menu two steps of the world are only 33 ms apart, and then none comes for 67 ms.
    const int64_t ACTOR_UPDATE_MS = MMOnline_RunsBehindMenu() ? 20 : 40;
    int64_t nowMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    if (nowMs - m_lastNpcUpdateMs >= ACTOR_UPDATE_MS) {
        m_lastNpcUpdateMs = nowMs;
        SendPacket_NpcUpdate();
    }

    // The room master sends enemy state twenty times per second, so the
    // animation pose and the effects on the followers look smooth.
    if (nowMs - m_lastEnemyUpdateMs >= ACTOR_UPDATE_MS) {
        m_lastEnemyUpdateMs = nowMs;
        SendPacket_EnemyUpdate();
        SendPacket_Carried();
        SendEnemySpawns();
    }

    // Test aid only. The CVar is set to 0 in the config of a normal client.
    if (CVarGetInteger(MMOnlineCVar::DebugKillEnemies, 0) != 0) {
        DebugKillNearbyEnemies();
    }
    if (CVarGetInteger(MMOnlineCVar::DebugBossTest, 0) != 0) {
        DebugBossStep();
    }
    if (CVarGetInteger(MMOnlineCVar::DebugTalkTest, 0) != 0) {
        DebugTalkStep();
    }
    if (CVarGetInteger(MMOnlineCVar::DebugStoryTest, 0) != 0) {
        DebugStoryStep();
    }
    if (CVarGetInteger(MMOnlineCVar::DebugSongTest, 0) != 0) {
        DebugSongStep();
    }
    if (CVarGetInteger(MMOnlineCVar::DebugGuardTest, 0) != 0) {
        DebugGuardStep();
    }
    if (CVarGetInteger(MMOnlineCVar::DebugBlockTest, 0) != 0) {
        DebugBlockStep();
    }
    if (CVarGetInteger(MMOnlineCVar::DebugEnemyTest, 0) != 0 || CVarGetInteger(MMOnlineCVar::DebugHorseTest, 0) != 0) {
        DebugEnemyStep();
    }

    ApplyServerTime();
    UpdateSmoothTime();
    ApplySongOfTimeState();
    ApplySongOfDoubleTimeState();
    ApplyInvertedSongOfTimeState();
    ApplyKakasiDanceState();
    ApplyRemoteBoat();
    UpdateGuests();
    ApplyRemoteNpcs();
    BossSync::Update();
    EnvironmentSync::Update();
    KeatonGrass::Update();
    ApplyRemoteEnemies();
    ApplyRemoteCarried();
    WakeActorsNearRemotePlayers();

    static bool wasPingMenuOpen = false;
    // The server starts everybody in the lobby at the same moment with the pings.
    const bool isPingMenuOpen = PingMenu::IsOpen() || Lobby::IsOpen();
    if (now - m_lastHeartbeat >= (isPingMenuOpen ? 1 : 5) || (isPingMenuOpen && !wasPingMenuOpen)) {
        m_lastHeartbeat = now;
        heartbeatSentMs = RemoteMotion::Now();
        // With pingMs the server answers with the pings of the room.
        SendJsonToRemote({ { "type", HEARTBEAT },
                           { "clientId", ownClientId },
                           { "sentMs", heartbeatSentMs },
                           { "pingMs", pingMs } });
    }
    wasPingMenuOpen = isPingMenuOpen;
}

void MMOnline::ProcessIncoming() {
    const uint32_t connection = SessionId();
    const auto queue = GetQueueStats();
    const size_t batch = std::min<size_t>(queue.incoming, 64);

    // A room change can reuse the same actor IDs and spawn points. Clear the
    // old samples on the game thread, before the first packet for this room.
    auto context = std::make_tuple(connection, gPlayState ? gPlayState->sceneId : -1,
                                   gPlayState ? gPlayState->roomCtx.curRoom.num : -1,
                                   gPlayState && Boss02_IsGiantSpace());
    if (context != m_motionContext) {
        m_motionContext = context;
        for (auto& [id, client] : clients) {
            client.motion = {};
        }
        remoteNpcs.clear();
        remoteEnemies.clear();
        remoteCarried.clear();
        remoteNpcTimeMs.clear();
        remoteEnemyTimeMs.clear();
        remoteCarriedTimeMs.clear();
    }

    // Measure delivery on the game thread, including bursts after a stall.
    struct DeliveryStats {
        uint32_t connection = 0;
        int64_t start = 0, lastBatch = 0, maxGap = 0, lastTick = 0, maxTick = 0;
        size_t messages = 0, peak = 0, players = 0, npcs = 0, enemies = 0;
    };
    static DeliveryStats stats;
    const bool logDelivery = isConnected && DebugLogsEnabled();
    if (logDelivery) {
        const int64_t now = RemoteMotion::Now();
        if (connection != stats.connection || !stats.start) {
            stats = { .connection = connection, .start = now, .lastBatch = now, .lastTick = now };
        }
        stats.maxTick = std::max(stats.maxTick, now - stats.lastTick);
        stats.lastTick = now;
        stats.maxGap = std::max(stats.maxGap, now - stats.lastBatch);
        if (now - stats.start >= 5000) {
            SPDLOG_INFO("[MMOnline] Client {} over {} ms: {} packets (player {}, NPC {}, enemy {}), peak batch {}, "
                        "longest gap {} ms, longest game tick {} ms, scene {}, room {}, NPC authority {}, enemy authority {}",
                        ownClientId, now - stats.start, stats.messages, stats.players, stats.npcs, stats.enemies,
                        stats.peak, stats.maxGap, stats.maxTick, std::get<1>(context), std::get<2>(context),
                        AuthorityClientId(), RoomAuthorityClientId());
            SPDLOG_INFO("[MMOnline] Client queues in/out: {}/{} packets, {}/{} bytes, {}/{} skipped snapshots, "
                        "{} blocked writes since connection",
                        queue.incoming, queue.outgoing, queue.incomingBytes, queue.outgoingBytes, queue.skippedIncoming,
                        queue.skippedOutgoing, queue.blockedWrites);
            stats = { .connection = connection, .start = now, .lastBatch = now, .lastTick = now };
        }
        if (batch) {
            stats.lastBatch = now;
        }
    } else {
        stats = {};
    }

    // A burst after a stall should not take the entire game tick. TakeIncoming
    // also stops us if the socket changed while a handler was running.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4);
    for (size_t i = 0; i < batch; ++i) {
        nlohmann::json payload;
        size_t bytes;
        if ((i && std::chrono::steady_clock::now() >= deadline) || !TakeIncoming(payload, bytes)) {
            break;
        }
        if (logDelivery) {
            ++stats.messages;
            stats.peak = std::max(stats.peak, i + 1);
        }
        std::string type = payload["type"].get<std::string>();

        try {
            if (Lobby::HandlePacket(type, payload) || MenuPause::HandlePacket(type, payload) ||
                WorldSync::HandlePacket(type, payload, bytes)) {
                continue;
            }
            if (type == HEARTBEAT) {
                if (heartbeatSentMs && payload.value("sentMs", int64_t{ 0 }) == heartbeatSentMs) {
                    int64_t elapsed = RemoteMotion::Now() - heartbeatSentMs;
                    if (elapsed >= 0 && elapsed < 1000)
                        roundTripMs = (int)elapsed;
                    heartbeatSentMs = 0;
                }
                const int64_t sentMs = payload.value("sentMs", int64_t{ 0 });
                const int64_t receivedMs = payload.value("receivedMs", int64_t{ 0 });
                if (sentMs > 0 && receivedMs >= sentMs) {
                    pingMs = (int)std::min<int64_t>(receivedMs - sentMs, 60000);
                }
                if (payload.contains("admins")) {
                    roomAdmins = payload["admins"].get<std::set<uint32_t>>();
                }
                if (payload.contains("pings")) {
                    std::map<uint32_t, int> pings;
                    for (const auto& [id, ping] : payload["pings"].items()) {
                        pings[(uint32_t)std::stoul(id)] = ping.get<int>();
                    }
                    roomPings = std::move(pings);
                    if (PingMenu::IsOpen()) {
                        MMO_DEBUG_LOG("[MMOnline] Ping menu: own {} ms, room {}", pingMs, payload["pings"].dump());
                    }
                }
            } else if (type == ALL_CLIENT_STATE) {
                HandlePacket_AllClientState(payload);
            } else if (type == UPDATE_CLIENT_STATE) {
                HandlePacket_UpdateClientState(payload);
            } else if (type == PLAYER_UPDATE) {
                stats.players += logDelivery;
                HandlePacket_PlayerUpdate(payload);
            } else if (type == NPC_UPDATE) {
                stats.npcs += logDelivery;
                HandlePacket_NpcUpdate(payload);
            } else if (type == ENEMY_UPDATE) {
                stats.enemies += logDelivery;
                HandlePacket_EnemyUpdate(payload);
            } else if (type == ENEMY_DEATH) {
                HandlePacket_EnemyDeath(payload);
            } else if (type == ENEMY_SPAWN) {
                HandlePacket_EnemySpawn(payload);
            } else if (type == ENEMY_HIT) {
                HandlePacket_EnemyHit(payload);
            } else if (type == WORLD_TIME) {
                HandlePacket_WorldTime(payload);
            } else if (type == SOT_PROMPT) {
                HandleSongVotePrompt(sotVote, SOT_VOTE);
            } else if (type == SOT_CANCEL) {
                HandleSongVoteCancel(payload, sotVote, OCARINA_MODE_PROCESS_SOT, OCARINA_MODE_PROCESS_SOT_MMO);
            } else if (type == SOT_RESET) {
                if (moonCrash == MoonCrash::Pending) {
                    moonCrash = MoonCrash::None;
                }
                StartTimeSong(TimeSong::Reset);
                HandleSongVoteApply(sotVote, OCARINA_MODE_PROCESS_SOT, OCARINA_MODE_PROCESS_SOT_MMO);
            } else if (type == SDT_PROMPT) {
                HandleSongVotePrompt(sdtVote, SDT_VOTE);
            } else if (type == SDT_CANCEL) {
                HandleSongVoteCancel(payload, sdtVote, OCARINA_MODE_PROCESS_DOUBLE_TIME, OCARINA_MODE_PROCESS_SDT_MMO);
            } else if (type == SDT_APPLY) {
                m_timeSongTarget = payload.value("time", -1);
                StartTimeSong(TimeSong::DoubleTime);
                HandleSongVoteApply(sdtVote, OCARINA_MODE_PROCESS_DOUBLE_TIME, OCARINA_MODE_PROCESS_SDT_MMO);
            } else if (type == IST_PROMPT) {
                HandleSongVotePrompt(istVote, IST_VOTE);
            } else if (type == IST_CANCEL) {
                HandleSongVoteCancel(payload, istVote, OCARINA_MODE_PROCESS_INVERTED_TIME,
                                     OCARINA_MODE_PROCESS_IST_MMO);
            } else if (type == IST_APPLY) {
                HandleSongVoteApply(istVote, OCARINA_MODE_PROCESS_INVERTED_TIME, OCARINA_MODE_PROCESS_IST_MMO);
            } else if (type == KAKASI_PROMPT) {
                HandleKakasiPrompt(payload);
            } else if (type == KAKASI_CANCEL) {
                HandleKakasiCancel();
            } else if (type == KAKASI_APPLY) {
                HandleKakasiApply(payload);
            } else if (type == KAKASI_DIG) {
                HandleKakasiDig(payload);
            } else if (type == CHAT) {
                HandlePacket_Chat(payload);
            } else if (type == SERVER_MESSAGE) {
                HandlePacket_ServerMessage(payload);
            } else if (type == "PROFILE" && serverProfiles && !profileLinked &&
                       (!serverHasLogin || profile.requested) && payload.contains("save")) {
                auto& save = payload["save"];
                if (save.is_null() || PlayerSave::Valid(save)) {
                    profileLinked = true;
                    profile.saved = save;
                    profile.missedCycle = payload.value("missedCycle", false);
                    profile.autoSelect = !save.is_null() && !IsSaveLoaded();
                    profile.restore = !payload.value("resumed", false) || !IsSaveLoaded();
                    if (profile.restore && save.contains("inventory") && IsSaveLoaded() &&
                        WorldSync::CurrentCycle() > 0)
                        SendJsonToRemote({ { "type", "WORLD_STATE_REQUEST" } });
                }
            } else if (type == "PROFILE_SAVED" && profileLinked && payload.contains("save") &&
                       PlayerSave::Valid(payload["save"])) {
                profile.saved = payload["save"];
            } else if (type == ROOM_INFO) {
                std::string id = payload.value("saveId", std::string());
                bool isValid = id.size() == 32 && std::all_of(id.begin(), id.end(), [](char c) {
                                   return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                               });
                roomSaveId = isValid ? id : "";
                sessionKey = payload.value("session", std::string());
                const auto features = payload.value("features", nlohmann::json::array());
                auto has = [&](const char* name) {
                    return std::find(features.begin(), features.end(), name) != features.end();
                };
                serverConfirmsWorld = has("worldAck");
                serverRelaysPlayers = has("playerRelay");
                serverHasChat = has("chat");
                serverHasLobby = has("lobby");
                const bool steamRelay =
                    std::getenv("MMO_SERVER") && std::getenv("MMO_NAME") && sConnectedAddress.first == "127.0.0.1";
                serverHasLogin = payload.value("login", payload.value("profiles", false) && IsSecure());
                serverProfiles = payload.value("profiles", false) && (serverHasLogin || steamRelay);
            }
        } catch (const std::exception& e) { SPDLOG_ERROR("[MMOnline] Failed to handle {}: {}", type, e.what()); }
    }
}

// MARK: - Hooks

void MMOnline_RegisterHooks() {
    COND_HOOK(OnGameStateMainFinish, true, []() {
        // Behind the menu once for each step of the world. The others expect one position for each.
        if (MMOnline::Instance != nullptr && !MMOnline_SkipsWorldFrame()) {
            MMOnline::Instance->Tick();
        }
    });

    // Test aid (DebugTalkTest 4): a press of A, before the frame reads the buttons.
    COND_HOOK(OnGameStateMainStart, true, []() {
        if (gPlayState != nullptr && gMMOnlineDebugPressA) {
            gMMOnlineDebugPressA = false;
            CONTROLLER1(&gPlayState->state)->press.button |= BTN_A;
        }
    });

    COND_HOOK(OnSaveLoad, true, [](s16 fileNum) {
        if (MMOnline::Instance != nullptr) {
            WorldSync::OnSaveLoad();
            profile.inventoryRestored = false;
            profile.restore = true;
            profile.warned = false;
            profile.autoSelect = false;
        }
    });

    COND_HOOK(BeforeEndOfCycleSave, true, []() {
        if (MMOnline::Instance != nullptr) {
            MMOnline::Instance->m_savedNewCycle = MMOnline::Instance->timeSong == MMOnline::TimeSong::Reset;
        }
    });

    COND_HOOK(BeforeMoonCrash, true, []() {
        if (MMOnline::Instance != nullptr) {
            MMOnline::Instance->OnMoonCrashStart();
        }
    });

    ActorSync::RegisterHooks();
    EnvironmentSync::RegisterHooks();
    KeatonGrass::RegisterHooks();
    WorldSync::RegisterHooks();

    COND_HOOK(ShouldActorUpdate, true, [](Actor* actor, bool* should) {
        // Another player keeps the NPC busy, so it only shows what it does there.
        if (MMOnline::Instance != nullptr && !MMOnline::Instance->BeforeActorUpdate(actor)) {
            *should = false;
        }
    });

    COND_HOOK(OnActorUpdate, true, [](Actor* actor) {
        if (MMOnline::Instance != nullptr) {
            MMOnline::Instance->AfterActorUpdate(actor);
        }
    });

    // Runs before the local player is drawn. The draw clears the Goron roll
    // trail kind and writes the spike and fin scale, and PlayerUpdate is sent
    // after the draw, so save those values first.
    COND_ID_HOOK(ShouldActorDraw, ACTOR_PLAYER, true, [](Actor* actor, bool* should) {
        if (MMOnline::Instance == nullptr || gPlayState == nullptr || actor == nullptr) {
            return;
        }

        Player* local = GET_PLAYER(gPlayState);
        if (local != nullptr && actor == &local->actor) {
            MMOnline::Instance->CaptureLocalDrawState(local);
        }
    });

    COND_HOOK(ShouldActorDraw, true, [](Actor* actor, bool* should) {
        if (MMOnline::Instance != nullptr && actor != nullptr && *should) {
            MMOnline::Instance->BeforeActorDraw(actor);
        }
    });
    COND_HOOK(OnActorDraw, true, [](Actor* actor) {
        if (MMOnline::Instance != nullptr && actor != nullptr) {
            MMOnline::Instance->AfterActorDraw(actor);
        }
    });

    COND_HOOK(OnActorInit, true, [](Actor* actor) { MMOnline_OnIceFloeSpawned(actor); });
    SceneSync::Register();
    COND_HOOK(OnActorDestroy, true, [](Actor* actor) {
        MMOnline::Instance->OnCutsceneActorDestroy(actor);
        MMOnline::Instance->ForgetGuardDraw(actor);
    });
    COND_HOOK(OnActorKill, true, [](Actor* actor) {
        if (MMOnline::Instance == nullptr || actor == nullptr) {
            return;
        }

        MMOnline_OnShotKilled(actor);

        if (actor->id == ACTOR_PLAYER) {
            MMOnline::Instance->OnPuppetActorKilled(actor);
            return;
        }

        // Enemies die through the normal kill path. The room master tells the
        // other clients, so their copy dies too. A follower reports a lowering
        // hit to the room master, which owns the death. A despawn does not
        // lower the health, so it sends no hit.
        if (MMOnline_IsSyncedEnemy(actor)) {
            if (MMOnline::Instance->IsEnemyRoomMaster()) {
                MMOnline::Instance->SendPacket_EnemyDeath(actor);
            } else {
                MMOnline::Instance->SendPacket_EnemyHit(actor, actor->colChkInfo.health);
            }
        }
    });
}

// This runs once at startup and again when one of the listed CVars changes.
// It must be idempotent: a second MMOnline would leak the first one and leave
// its network thread connected, which shows up as ghost players.
static RegisterShipInitFunc initFunc(
    []() {
        // Register the test aid, so the value from the config file is kept.
        CVarRegisterInteger(MMOnlineCVar::DebugKillEnemies, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugBossTest, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugTalkTest, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugStoryTest, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugSongTest, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugEnemyTest, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugEnemyParams, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugHorseTest, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugRescueTest, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugEnemyNatural, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugEnemyEverywhere, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugEnemySpotX, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugEnemySpotZ, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugEnemyRage, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugGuardTest, 0);
        CVarRegisterInteger(MMOnlineCVar::DebugBlockTest, 0);

        if (MMOnline::Instance != nullptr) {
            return;
        }
        MMOnline::Instance = new MMOnline();
        MMOnline_RegisterHooks();
    },
    { MMOnlineCVar::Enabled, MMOnlineCVar::Host, MMOnlineCVar::Port, MMOnlineCVar::Name, MMOnlineCVar::Room,
      MMOnlineCVar::ShowOtherPlayers, MMOnlineCVar::Debug });
