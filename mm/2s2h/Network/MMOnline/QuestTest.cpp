// Test aid (gMMOnline.DebugQuestTest): a script plays the game through a file. The game reads each
// new line of mmonline_test_commands.txt in its folder, and logs the quest twice a second.
// server/test/mmo_proxy_test.py --case kafei uses it.
#include "MMOnline.h"
#include "WorldSync.h"

#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>
#include <ship/Context.h>
#include <spdlog/spdlog.h>

#include "2s2h/BenPort.h"
#include "2s2h/GameInteractor/GameInteractor.h"
#include "2s2h/ShipInit.hpp"

extern "C" {
#include "z64.h"
#include "macros.h"
#include "functions.h"
#include "variables.h"
#include "overlays/actors/ovl_En_Kakasi/z_en_kakasi.h"
#include "overlays/actors/ovl_En_Suttari/z_en_suttari.h"
#include "overlays/actors/ovl_En_Test3/z_en_test3.h"
#include "overlays/actors/ovl_Obj_Nozoki/z_obj_nozoki.h"

extern s32 sSakonHideoutPhase;
extern s32 sKafeiCoupleCsPhase;
extern s32 gHorseIsMounted;

extern u16 sPersistentCycleWeekEventRegs[ARRAY_COUNT(gSaveContext.save.saveInfo.weekEventReg)];
typedef struct PersistentCycleSceneFlags {
    u32 switch0;
    u32 switch1;
    u32 chest;
    u32 collectible;
} PersistentCycleSceneFlags;
extern PersistentCycleSceneFlags sPersistentCycleSceneFlags[SCENE_MAX];

void MMOnline_StartSongOfDoubleTimePrompt(PlayState* play);
void MMOnline_StartInvertedSongOfTimePrompt(PlayState* play);
void MMOnline_NotifySongOfTimePlayed(void);
void MMOnline_NotifySongOfDoubleTimePlayed(void);
void MMOnline_NotifyInvertedSongOfTimePlayed(void);
}

namespace {
constexpr int64_t LOG_MS = 500;

u16 sButtons = 0;
int sButtonFrames = 0;
u16 sNote = 0;
int sNoteFrames = 0;
s8 sStickX = 0;
s8 sStickY = 0;
int sStickFrames = 0;
bool sAsks = false;
// Turns each text by itself, with so many frames between two presses.
int sReadFrames = 0;
// The player counts as in a talk, without a character who has to be there.
int sTalkFrames = 0;

// The name of the place, for everybody who comes in. It is not part of what happens there.
bool IsSceneTitle(u16 textId) {
    return textId >= 0x100 && textId < 0x150;
}

std::string CommandPath() {
    return Ship::Context::GetPathRelativeToAppDirectory("mmonline_test_commands.txt", appShortName);
}

Actor* FindActor(s16 id) {
    for (auto& list : gPlayState->actorCtx.actorLists) {
        for (Actor* actor = list.first; actor != nullptr; actor = actor->next) {
            if (actor->id == id && actor->update != nullptr && !MMOnline_IsPuppetActor(actor)) {
                return actor;
            }
        }
    }
    return nullptr;
}

void MovePlayer(f32 x, f32 y, f32 z) {
    Player* player = GET_PLAYER(gPlayState);
    player->actor.world.pos = { x, y, z };
    player->actor.prevPos = player->actor.world.pos;
    player->actor.home.pos = player->actor.world.pos;
}

// Opens the prompt as the game does after the song: 0 is the Song of Time, 1 the Song of Double Time and
// 2 the Inverted Song of Time.
void PlayTimeSong(int song) {
    MessageContext* msgCtx = &gPlayState->msgCtx;
    if (song == 1) {
        MMOnline_StartSongOfDoubleTimePrompt(gPlayState);
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_DOUBLE_TIME;
        MMOnline_NotifySongOfDoubleTimePlayed();
    } else if (song == 2) {
        MMOnline_StartInvertedSongOfTimePrompt(gPlayState);
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_INVERTED_TIME;
        MMOnline_NotifyInvertedSongOfTimePlayed();
    } else {
        Message_StartTextbox(gPlayState, 0x1B8A, nullptr);
        msgCtx->ocarinaMode = OCARINA_MODE_PROCESS_SOT;
        MMOnline_NotifySongOfTimePlayed();
    }
}

// Turns on every flag of the story and of the scenes, as if the player had done all there is.
void SetAllFlags() {
    for (int byte = 0; byte < (int)ARRAY_COUNT(gSaveContext.save.saveInfo.weekEventReg); byte++) {
        for (int bit = 0; bit < 8; bit++) {
            SET_WEEKEVENTREG((byte << 8) | (1 << bit));
        }
    }
    for (int scene = 0; scene < SCENE_MAX; scene++) {
        CycleSceneFlags& flags = gSaveContext.cycleSceneFlags[scene];
        flags.switch0 = flags.switch1 = flags.chest = flags.collectible = flags.clearedRoom = 0xFFFFFFFF;
        for (int flag = 0; flag < 64; flag++) {
            GameInteractor_ExecuteOnSceneFlagSet(scene, FLAG_CYCL_SCENE_SWITCH, flag);
        }
        for (int flag = 0; flag < 32; flag++) {
            GameInteractor_ExecuteOnSceneFlagSet(scene, FLAG_CYCL_SCENE_CHEST, flag);
            GameInteractor_ExecuteOnSceneFlagSet(scene, FLAG_CYCL_SCENE_CLEARED_ROOM, flag);
        }
    }
}

// The flags that the Song of Time turns off (z_sram_NES.c) and that are on now.
nlohmann::json CycleFlags() {
    nlohmann::json out = nlohmann::json::array();
    for (int byte = 0; byte < (int)ARRAY_COUNT(gSaveContext.save.saveInfo.weekEventReg); byte++) {
        for (int bit = 0; bit < 8; bit++) {
            bool stays = ((sPersistentCycleWeekEventRegs[byte] >> (2 * bit)) & 3) != 0;
            if (!stays && CHECK_WEEKEVENTREG((byte << 8) | (1 << bit))) {
                out.push_back(fmt::format("event {}:{:02x}", byte, 1 << bit));
            }
        }
    }
    for (int scene = 0; scene < SCENE_MAX; scene++) {
        const CycleSceneFlags& flags = gSaveContext.cycleSceneFlags[scene];
        const PersistentCycleSceneFlags& stay = sPersistentCycleSceneFlags[scene];
        const std::pair<const char*, u32> words[] = { { "switch0", flags.switch0 & ~stay.switch0 },
                                                      { "switch1", flags.switch1 & ~stay.switch1 },
                                                      { "chest", flags.chest & ~stay.chest },
                                                      { "collectible", flags.collectible & ~stay.collectible },
                                                      { "cleared", flags.clearedRoom } };
        for (const auto& [name, word] : words) {
            if (word != 0) {
                out.push_back(fmt::format("scene {:#x} {} {:08x}", scene, name, word));
            }
        }
    }
    return out;
}

// Gives the player what only the player save on the server has (WorldSync::CaptureOwn). Another seed gives
// other values.
void FillOwn(int seed) {
    SaveInfo& info = gSaveContext.save.saveInfo;
    HS_SET_BANK_RUPEES(1000 + seed);
    info.playerData.healthCapacity = 0x60 + 0x10 * seed;
    info.inventory.questItems = (info.inventory.questItems & 0x0FFFFFFF) | ((u32)(seed % 4) << QUEST_HEART_PIECE_COUNT);
    for (int dungeon = 0; dungeon < 4; dungeon++) {
        info.inventory.dungeonKeys[dungeon] = 1 + (seed + dungeon) % 3;
        info.inventory.strayFairies[dungeon] = 5 + seed + dungeon;
    }
    info.skullTokenCount = ((10 + seed) << 16) | (20 + seed);
    SET_STOLEN_ITEM_1(ITEM_BOTTLE);
    SET_STOLEN_ITEM_2(ITEM_SWORD_GREAT_FAIRY);
    Inventory_DeleteItem(ITEM_SWORD_GREAT_FAIRY, SLOT_SWORD_GREAT_FAIRY);
    // Eight notes, then the end of the song.
    memset(info.scarecrowSpawnSong, 0, sizeof(info.scarecrowSpawnSong));
    constexpr u8 PITCHES[] = { 2, 5, 9, 11, 14 };
    for (int note = 0; note < 16; note++) {
        info.scarecrowSpawnSong[note * 8] = note < 8 ? PITCHES[(note * seed + note) % 5] : 0xFF;
        info.scarecrowSpawnSong[note * 8 + 2] = note < 8 ? 18 : 0;
        info.scarecrowSpawnSong[note * 8 + 4] = 80;
    }
    info.scarecrowSpawnSongSet = true;
    auto& dpad = gSaveContext.save.shipSaveInfo.dpadEquips;
    Item_Give(gPlayState, ITEM_DEKU_NUT);
    dpad.dpadItems[0][seed % 4] = ITEM_DEKU_NUT;
    dpad.dpadSlots[0][seed % 4] = SLOT_DEKU_NUT;
    SET_WEEKEVENTREG(WEEKEVENTREG_ENTERED_TERMINA_FIELD);
    SET_WEEKEVENTREG(WEEKEVENTREG_30_10);
    gSaveContext.cycleSceneFlags[SCENE_YOUSEI_IZUMI].switch0 |= 1u << (10 + seed);
}

void Run(const std::string& line) {
    std::istringstream in(line);
    std::string command;
    in >> command;
    auto number = [&in]() {
        std::string word;
        in >> word;
        return word.empty() ? 0L : std::strtol(word.c_str(), nullptr, 0);
    };
    if (command == "flag") {
        int event = (int)number();
        if (number() != 0) {
            SET_WEEKEVENTREG(event);
        } else {
            CLEAR_WEEKEVENTREG(event);
        }
    } else if (command == "switch") {
        int flag = (int)number();
        if (number() != 0) {
            Flags_SetSwitch(gPlayState, flag);
        } else {
            Flags_UnsetSwitch(gPlayState, flag);
        }
    } else if (command == "warp") {
        gPlayState->nextEntrance = (u16)number();
        gPlayState->transitionType = TRANS_TYPE_FADE_BLACK;
        gSaveContext.nextTransitionType = TRANS_TYPE_FADE_BLACK;
        gPlayState->transitionTrigger = TRANS_TRIGGER_START;
    } else if (command == "pos") {
        f32 x = (f32)number();
        f32 y = (f32)number();
        MovePlayer(x, y, (f32)number());
    } else if (command == "yaw") {
        Player* player = GET_PLAYER(gPlayState);
        player->actor.shape.rot.y = player->actor.world.rot.y = player->yaw = (s16)number();
    } else if (command == "to") {
        // In front of an actor, and facing it.
        if (Actor* actor = FindActor((s16)number()); actor != nullptr) {
            f32 dist = (f32)number();
            MovePlayer(actor->world.pos.x + Math_SinS(actor->shape.rot.y) * dist, actor->world.pos.y,
                       actor->world.pos.z + Math_CosS(actor->shape.rot.y) * dist);
            Player* player = GET_PLAYER(gPlayState);
            player->actor.shape.rot.y = player->actor.world.rot.y = player->yaw = actor->shape.rot.y + 0x8000;
        }
    } else if (command == "press") {
        sButtons = (u16)number();
        sButtonFrames = std::max(1, (int)number());
    } else if (command == "note") {
        // The ocarina reads the controller itself.
        sNote = (u16)number();
        sNoteFrames = std::max(1, (int)number());
    } else if (command == "ocarina") {
        // As if the player had just played this song.
        gPlayState->msgCtx.ocarinaMode = (u16)number();
        if (int song = (int)number(); song != 0) {
            gPlayState->msgCtx.lastPlayedSong = (u16)song;
        }
    } else if (command == "stick") {
        sStickX = (s8)number();
        sStickY = (s8)number();
        sStickFrames = (int)number();
    } else if (command == "mask") {
        // On a C button, or the game takes it off again.
        int mask = (int)number();
        u8 item = mask != PLAYER_MASK_NONE ? ITEM_MASK_TRUTH + mask - PLAYER_MASK_TRUTH : ITEM_NONE;
        gSaveContext.save.saveInfo.equips.buttonItems[0][EQUIP_SLOT_C_DOWN] = item; // C-left is for "hold"
        GET_PLAYER(gPlayState)->currentMask = mask;
    } else if (command == "item") {
        Item_Give(gPlayState, (u8)number());
    } else if (command == "day") {
        // Offline only: online the server has the clock.
        gSaveContext.save.day = (s32)number();
        gSaveContext.save.time = (u16)number();
    } else if (command == "clock") {
        // So far from the clock of the server. Up to 50 it stays like that.
        gSaveContext.save.time = (u16)(MMOnline::Instance->serverTime + (int)number());
    } else if (command == "text") {
        // A text that stays until it is read.
        Message_StartTextbox(gPlayState, (u16)number(), nullptr);
    } else if (command == "share") {
        SceneSync::ShareForTest((u16)number());
    } else if (command == "unshare") {
        // Every player turns their own texts, as before there were shared scenes.
        SceneSync::StopSharingForTest();
    } else if (command == "read") {
        sReadFrames = (int)number();
    } else if (command == "talking") {
        sTalkFrames = (int)number();
    } else if (command == "ask") {
        // As a character that asks something and closes the text after the answer.
        sAsks = true;
        Message_StartTextbox(gPlayState, (u16)number(), nullptr);
    } else if (command == "ride") {
        // On Epona after the next warp, as when the player rides out of a scene.
        Item_Give(gPlayState, ITEM_SONG_EPONA);
        gHorseIsMounted = true;
    } else if (command == "posted") {
        // The postman has the Priority Mail since now. His way to the Milk Bar goes by the time since then.
        D_801F4E78 = CURRENT_TIME;
        SET_WEEKEVENTREG(WEEKEVENTREG_86_01);
    } else if (command == "fairies") {
        // Every Great Fairy is whole again.
        gSaveContext.save.saveInfo.permanentSceneFlags[SCENE_YOUSEI_IZUMI].unk_14 = 0x1FFFFF;
    } else if (command == "human") {
        // After the next warp. The first Song of Time makes a Deku of Link.
        gSaveContext.save.playerForm = PLAYER_FORM_HUMAN;
        gSaveContext.save.equippedMask = PLAYER_MASK_NONE;
    } else if (command == "allflags") {
        SetAllFlags();
    } else if (command == "cycleflags") {
        nlohmann::json flags = CycleFlags();
        SPDLOG_INFO("[MMOnline] Quest test: {} flags of the cycle: {}", flags.size(), flags.dump());
    } else if (command == "reward") {
        // As when this character gives the item: the actor, the item and the flag of the reward.
        int giver = (int)number();
        int item = (int)number();
        WorldSync::SetTestGiver(giver);
        Item_Give(gPlayState, (u8)item);
        if (int event = (int)number(); event != 0) {
            SET_WEEKEVENTREG(event);
        }
    } else if (command == "fill") {
        FillOwn((int)number());
    } else if (command == "own") {
        // This player's part of the save.
        nlohmann::json own = WorldSync::CaptureOwn();
        own["rupees"] = gSaveContext.save.saveInfo.playerData.rupees;
        own["cycle"] = WorldSync::CurrentCycle();
        own["items"] = gSaveContext.save.saveInfo.inventory.items;
        SPDLOG_INFO("[MMOnline] Quest own {}", own.dump());
    } else if (command == "rupees") {
        gSaveContext.save.saveInfo.playerData.rupees = (s16)number();
    } else if (command == "song") {
        PlayTimeSong((int)number());
    } else if (command == "hold") {
        // Onto C-left, to show it to somebody.
        gSaveContext.save.saveInfo.equips.buttonItems[0][EQUIP_SLOT_C_LEFT] = (u8)number();
    } else if (command == "hitsakon") {
        // As if a weapon with this effect in his damage table had touched him: 0xF drops the bag, 0xE kills.
        if (Actor* actor = FindActor(ACTOR_EN_SUTTARI); actor != nullptr) {
            actor->colChkInfo.damageEffect = (u8)number();
            ((EnSuttari*)actor)->collider.base.acFlags |= AC_HIT;
        }
    } else if (command == "sakonend") {
        // Puts him at the end of his way, in this game only.
        EnSuttari* sakon = (EnSuttari*)FindActor(ACTOR_EN_SUTTARI);
        if (sakon != nullptr && sakon->paths[1] != nullptr) {
            const Path* path = sakon->paths[1];
            const Vec3s* points = (const Vec3s*)SEGMENTED_TO_K0(path->points);
            // Just behind the last point, which counts as reached.
            const Vec3s& last = points[path->count - 1];
            const Vec3s& before = points[path->count - 2];
            f32 length = hypotf(last.x - before.x, last.z - before.z);
            sakon->actor.world.pos.x = last.x + (last.x - before.x) / length * 10.0f;
            sakon->actor.world.pos.y = last.y;
            sakon->actor.world.pos.z = last.z + (last.z - before.z) / length * 10.0f;
            sakon->unk1F4[1] = path->count - 1;
        }
    } else if (command == "kill") {
        // The nearest one, through the normal death of an enemy.
        s16 id = (s16)number();
        Actor* nearest = nullptr;
        for (auto& list : gPlayState->actorCtx.actorLists) {
            for (Actor* actor = list.first; actor != nullptr; actor = actor->next) {
                if (actor->id == id && actor->update != nullptr &&
                    (nearest == nullptr || actor->xzDistToPlayer < nearest->xzDistToPlayer)) {
                    nearest = actor;
                }
            }
        }
        if (nearest != nullptr) {
            nearest->colChkInfo.health = 0;
            Actor_Kill(nearest);
        }
    }
    SPDLOG_INFO("[MMOnline] Quest test: ran {}", line);
}

void ReadCommands() {
    static size_t sDone = 0;
    std::ifstream file(CommandPath());
    std::string line;
    for (size_t i = 0; std::getline(file, line) && !file.eof(); i++) {
        if (i >= sDone) {
            sDone++;
            Run(line);
        }
    }
}

// Most animations are the name of an asset, but not all.
bool IsAssetName(const void* animation) {
    return animation != nullptr && strncmp((const char*)animation, "__OTR__", 7) == 0;
}

nlohmann::json Place(const Actor* actor) {
    return { (int)actor->world.pos.x, (int)actor->world.pos.y, (int)actor->world.pos.z, (int)actor->shape.rot.y };
}

int64_t ClockMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Each page and each cutscene at the moment it starts. The state comes too rarely for that.
void LogMark() {
    static std::array<int, 3> sLast = { 0, -1, CS_ID_NONE };
    const MessageContext& msgCtx = gPlayState->msgCtx;
    bool isOpen = msgCtx.msgMode != MSGMODE_NONE && msgCtx.msgMode != MSGMODE_TEXT_CLOSING;
    bool waits = msgCtx.msgMode == MSGMODE_TEXT_AWAIT_NEXT || msgCtx.msgMode == MSGMODE_TEXT_DONE;
    int text = isOpen ? msgCtx.currentTextId : 0;
    // -1 while a page appears, then its place in the message.
    int page = waits ? msgCtx.msgBufPos : -1;
    std::array<int, 3> mark = { text, page, CutsceneManager_GetCurrentCsId() };
    if (mark != sLast) {
        sLast = mark;
        SPDLOG_INFO("[MMOnline] Quest mark {}", nlohmann::json({ ClockMs(), mark[0], mark[1], mark[2] }).dump());
    }
}

void LogState() {
    Player* player = GET_PLAYER(gPlayState);
    nlohmann::json state;
    state["ms"] = ClockMs();
    state["scene"] = (int)gPlayState->sceneId;
    state["layer"] = (int)gSaveContext.sceneLayer;
    state["room"] = (int)gPlayState->roomCtx.curRoom.num;
    state["day"] = (int)gSaveContext.save.day;
    state["time"] = (int)gSaveContext.save.time;
    state["player"] = { (int)player->actor.id, Place(&player->actor), (int)player->csAction, (u32)player->stateFlags1 };
    state["cs"] = { (int)CutsceneManager_GetCurrentCsId(), (int)gPlayState->csCtx.state,
                    (int)gPlayState->csCtx.scriptIndex, (int)gPlayState->csCtx.curFrame };
    state["text"] = { (int)gPlayState->msgCtx.msgMode, (int)gPlayState->msgCtx.currentTextId,
                      (int)Message_GetState(&gPlayState->msgCtx), (int)gPlayState->msgCtx.choiceIndex };
    state["form"] = { (int)player->transformation, (int)player->currentMask };
    state["flags"] = (int)(gPlayState->actorCtx.flags & 0xF0);
    state["stopped"] = (int)Environment_IsTimeStopped();
    auto& sw = gPlayState->actorCtx.sceneFlags.switches;
    state["switches"] = { sw[0], sw[1], sw[2], sw[3] };
    state["leader"] = MMOnline::Instance->LeaderClientId();
    state["admins"] = MMOnline::Instance->roomAdmins;
    state["busy"] = (bool)Play_InCsMode(gPlayState);
    std::string events;
    for (int i = 0; i < (int)ARRAY_COUNT(gSaveContext.save.saveInfo.weekEventReg); i++) {
        events += fmt::format("{:02x}", (u8)gSaveContext.save.saveInfo.weekEventReg[i]);
    }
    state["events"] = events;
    auto& items = gSaveContext.save.saveInfo.inventory.items;
    state["trade"] = { (int)items[SLOT_TRADE_DEED], (int)items[SLOT_TRADE_KEY_MAMA], (int)items[SLOT_TRADE_COUPLE],
                       (int)items[SLOT_MASK_COUPLE], (int)items[SLOT_MASK_KEATON] };
    state["bottles"] =
        (int)std::count_if(items + SLOT_BOTTLE_1, items + SLOT_BOTTLE_6 + 1, [](u8 item) { return item != ITEM_NONE; });
    nlohmann::json actors = nlohmann::json::array();
    for (auto& list : gPlayState->actorCtx.actorLists) {
        for (Actor* actor = list.first; actor != nullptr; actor = actor->next) {
            if (actor->update == nullptr || actor->category == ACTORCAT_MISC) {
                continue;
            }
            nlohmann::json entry{ (int)actor->id, (int)actor->params, (int)actor->category, Place(actor),
                                  actor->draw != nullptr && actor->scale.x != 0.0f };
            if (actor->id == ACTOR_EN_TEST3) {
                EnTest3* kafei = (EnTest3*)actor;
                entry.push_back({ (int)kafei->scheduleResult, (int)kafei->player.csAction,
                                  IsAssetName(kafei->player.skelAnime.animation)
                                      ? std::string((const char*)kafei->player.skelAnime.animation)
                                      : std::string(),
                                  (int)kafei->player.currentMask, (int)kafei->csId, sSakonHideoutPhase,
                                  sKafeiCoupleCsPhase });
            } else if (actor->id == ACTOR_EN_KAKASI) {
                EnKakasi* pierre = (EnKakasi*)actor;
                entry.push_back({ (int)pierre->unkState196, (int)actor->shape.yOffset, (int)actor->textId });
            } else if (actor->id == ACTOR_OBJ_NOZOKI) {
                ObjNozoki* object = (ObjNozoki*)actor;
                entry.push_back({ (int)object->unk_15C, (int)object->unk_15D, (int)object->unk_15E });
            } else if (actor->id == ACTOR_PLAYER) {
                entry.push_back({ (bool)MMOnline_IsPuppetActor(actor) });
            }
            actors.push_back(std::move(entry));
        }
    }
    state["actors"] = std::move(actors);
    SPDLOG_INFO("[MMOnline] Quest state {}", state.dump());
}

void RegisterQuestTest() {
    COND_HOOK(OnGameStateMainStart, CVarGetInteger(MMOnlineCVar::DebugQuestTest, 0), []() {
        if (gPlayState == nullptr) {
            return;
        }
        Input* input = CONTROLLER1(&gPlayState->state);
        if (sReadFrames > 0 && sButtonFrames == 0 && gPlayState->msgCtx.msgMode != MSGMODE_NONE &&
            gPlayState->state.frames % (IsSceneTitle(gPlayState->msgCtx.currentTextId) ? 6 : sReadFrames) == 0) {
            // "Which item?" wants the one on C-left.
            sButtons = gPlayState->msgCtx.currentTextId == 0xFF ? BTN_CLEFT : BTN_A;
            sButtonFrames = 1;
        }
        if (sButtonFrames > 0) {
            if ((input->cur.button & sButtons) == 0) {
                input->press.button |= sButtons;
            }
            input->cur.button |= sButtons;
            sButtonFrames--;
        }
        if (sTalkFrames > 0) {
            u32& flags = GET_PLAYER(gPlayState)->stateFlags1;
            flags |= PLAYER_STATE1_TALKING | PLAYER_STATE1_20000000;
            if (--sTalkFrames == 0) {
                flags &= ~(PLAYER_STATE1_TALKING | PLAYER_STATE1_20000000);
            }
        }
        if (sNoteFrames > 0) {
            gPadMgr.inputs[0].cur.button |= sNote;
            sNoteFrames--;
        }
        if (sStickFrames > 0) {
            input->cur.stick_x = sStickX;
            input->cur.stick_y = sStickY;
            input->rel.stick_x = sStickX;
            input->rel.stick_y = sStickY;
            sStickFrames--;
        }
        if (sAsks && Message_GetState(&gPlayState->msgCtx) == TEXT_STATE_CHOICE && Message_ShouldAdvance(gPlayState)) {
            sAsks = false;
            SPDLOG_INFO("[MMOnline] Quest answer {}", gPlayState->msgCtx.choiceIndex);
            Message_CloseTextbox(gPlayState);
        }
    });
    COND_HOOK(OnGameStateMainFinish, CVarGetInteger(MMOnlineCVar::DebugQuestTest, 0), []() {
        static int64_t sNextLogMs = 0;
        if (gPlayState == nullptr || MMOnline::Instance == nullptr || !MMOnline::Instance->IsSaveLoaded()) {
            return;
        }
        ReadCommands();
        LogMark();
        int64_t now =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        if (now >= sNextLogMs) {
            sNextLogMs = now + LOG_MS;
            LogState();
        }
    });
}

RegisterShipInitFunc sInit(RegisterQuestTest, { MMOnlineCVar::DebugQuestTest });
} // namespace
