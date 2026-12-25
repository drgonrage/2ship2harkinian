#include "MMOnline.h"
#include "BossSync.h"
#include "EnvironmentSync.h"
#include "KeatonGrass.h"
#include "WorldSync.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <utility>

#include <libultraship/bridge/consolevariablebridge.h>
#include <spdlog/spdlog.h>

#include "2s2h/BenGui/Notification.h"
#include "2s2h/GameInteractor/GameInteractor.h"
#include "2s2h/SaveManager/SaveManager.h"
#include "2s2h/ShipInit.hpp"

extern "C" {
#include "z64.h"
#include "overlays/gamestates/ovl_file_choose/z_file_select.h"
extern PlayState* gPlayState;
extern FileSelectState* gFileSelectState;
}

MMOnline* MMOnline::Instance = nullptr;

bool MMOnline::DebugLogsEnabled() {
    static const bool sessionLogging = [] {
        const char* dir = std::getenv("MMO_LOG_DIR");
        return dir && *dir;
    }();
    return sessionLogging || CVarGetInteger(MMOnlineCVar::Debug, 0) != 0;
}

void MMOnline_RegisterHooks();

// MARK: - Lifecycle

// The room of the connection: the server gets it in the handshake.
static std::string sConnectedRoom;
static std::pair<std::string, uint16_t> sConnectedAddress;
static bool sRoomChosen = false;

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
    ResetEnemySyncState();
    SendPacket_Handshake();
}

void MMOnline::OnDisconnected() {
    SPDLOG_INFO("[MMOnline] Disconnected: {}", disconnectReason);
    roomSaveId.clear();
    serverConfirmsWorld = false;
    serverRelaysPlayers = false;
    serverHasChat = false;
    isAccepted = false;
    EnvironmentSync::Disconnect();
    KeatonGrass::Disconnect();
    MMOnline_ClearShotEvents();
    RemovePuppets();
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

    if (!isConnected) {
        WorldSync::UpdateOffline();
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
    if (now - m_lastTimeState >= 1) {
        m_lastTimeState = now;
        SendPacket_TimeState();
    }

    WorldSync::Update();

    // Before the player update, which carries the result.
    UpdateOwnShots();
    UpdateOwnCutscene();
    UpdateOwnCutsceneExit();
    UpdateActorAuthority();
    SendPacket_PlayerUpdate();
    MMOnline_ClearShotEvents();
    RemoteAudio::EndFrame(IsSaveLoaded() && HasOtherPlayerInScene());

    // The game runs at 20 frames per second. The limit is a little below one
    // frame, so a short frame does not skip a packet.
    constexpr int64_t ACTOR_UPDATE_MS = 40;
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
    ApplySongOfTimeState();
    ApplySongOfDoubleTimeState();
    ApplyInvertedSongOfTimeState();
    ApplyKakasiDanceState();
    ApplyRemoteBoat();
    ApplyRemoteNpcs();
    BossSync::Update();
    EnvironmentSync::Update();
    KeatonGrass::Update();
    ApplyRemoteEnemies();
    ApplyRemoteCarried();
    WakeActorsNearRemotePlayers();

    if (now - m_lastHeartbeat >= 5) {
        m_lastHeartbeat = now;
        SendJsonToRemote(nlohmann::json{ { "type", HEARTBEAT }, { "clientId", ownClientId } });
    }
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
            if (WorldSync::HandlePacket(type, payload, bytes)) {
                continue;
            }
            if (type == ALL_CLIENT_STATE) {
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
            }
        } catch (const std::exception& e) { SPDLOG_ERROR("[MMOnline] Failed to handle {}: {}", type, e.what()); }
    }
}

// MARK: - Hooks

void MMOnline_RegisterHooks() {
    COND_HOOK(OnGameStateMainFinish, true, []() {
        if (MMOnline::Instance != nullptr) {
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
