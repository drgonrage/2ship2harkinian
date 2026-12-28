#include "MMOnline.h"
#include "SceneSync.h"

#include <algorithm>
#include <map>
#include <set>

extern "C" {
#include "macros.h"
#include "functions.h"
#include "variables.h"
}

namespace {
struct SharedScene {
    s16 sceneId;
    std::vector<u16> texts;
    // They run in every game while it plays the scene. An actor that waits for a text in one game would
    // hold back the one that goes on in another.
    std::vector<s16> actors;
};

// Only scenes that start for everybody who is there, never a talk that a player starts: the others could
// not turn their own texts. Test a scene with two games before it goes in here.
const std::vector<SharedScene> SCENES = {
    // Sakon robs the lady of the Bomb Shop, and her thanks after it.
    { SCENE_BACKTOWN, { 0x2A30, 0x2A31, 0x2A32, 0x2A33, 0x2A34, 0x2A35, 0x2A36 }, { ACTOR_EN_SUTTARI } },
    // Kafei shows who he is, in the back room of the Curiosity Shop. The talk before it belongs to one player.
    { SCENE_AYASHIISHOP, { 0x296C, 0x296D, 0x296E, 0x296F, 0x2970, 0x2971, 0x2972, 0x2973, 0x2974, 0x2975 }, {} },
    // Anju and Kafei meet again.
    { SCENE_YADOYA, { 0x2914, 0x2915, 0x2916, 0x2917, 0x2918, 0x2919, 0x291A }, {} },
    // Romani thanks everybody who defended the ranch. The text of the bottle is in the middle of it, so it counts too.
    { SCENE_F01, { 0x3331, 0x3332, 0x3333, 0x0060, 0x3334 }, {} },
};

// A player whose connection hangs does not hold up the others for longer.
constexpr int64_t STALE_MS = 3000;
// The same for one who does nothing. Then everybody can turn the text.
constexpr int64_t IDLE_MS = 15000;
// Somebody in the scene who does not have this text yet can still get it. After this they have another one.
constexpr int64_t OTHER_TEXT_MS = 2000;
// So long the others can catch up with a step.
constexpr int64_t KEEP_MS = 10000;
// From one text to the next, and from the last sign of a scene to its first text.
constexpr int64_t GAP_MS = 1000;
constexpr int64_t ENTER_MS = 10000;
// Kafei comes to Anju in every game within this time.
constexpr int64_t REUNION_MS = 10000;
// Her room at the inn.
constexpr s8 REUNION_ROOM = 2;
// The end of a text comes after all its pages.
constexpr int END_OF_TEXT = 1000000;

struct OpenText {
    u16 textId = 0; // 0: none that is shared
    int count = 0;
    int ends = 0; // how often its end was turned here: the actor can want one more press
    int position = -1;
    int64_t openedMs = 0;
    int64_t waitsSinceMs = 0;
};

OpenText sText;
// Goes up with each text that opens, also when it is the same one again.
u32 sOpened = 0;
u32 sSeenOpened = 0;
std::map<u16, int> sCounts;
std::set<u16> sTestTexts;
bool sSharesNothing = false; // for a test
std::vector<MMOnlineTextStep> sSteps;
int64_t sEnteredMs = 0;
int64_t sLastTextMs = 0;
// When the reunion was over for somebody else, while this player was in the room.
int64_t sReunionMs = 0;
// The frame in which another player's step counted here. All who ask in it get the same answer, as with a
// press of A.
u32 sTurnedFrame = 0;
bool sIsTurned = false;
// The frame of the last own press, so that it is one step.
u32 sPressedFrame = 0;
bool sIsPressed = false;

const SharedScene* FindScene(s16 sceneId, u16 textId) {
    if (sSharesNothing) {
        return nullptr;
    }
    for (const SharedScene& scene : SCENES) {
        if (scene.sceneId == sceneId &&
            std::find(scene.texts.begin(), scene.texts.end(), textId) != scene.texts.end()) {
            return &scene;
        }
    }
    return nullptr;
}

bool IsShared(u16 textId) {
    return textId != 0 && (FindScene(gPlayState->sceneId, textId) != nullptr || sTestTexts.contains(textId));
}

bool IsSceneActor(const Actor* actor) {
    return gPlayState != nullptr && !sSharesNothing &&
           std::any_of(SCENES.begin(), SCENES.end(), [actor](const SharedScene& scene) {
               return scene.sceneId == gPlayState->sceneId &&
                      std::find(scene.actors.begin(), scene.actors.end(), actor->id) != scene.actors.end();
           });
}

bool IsOnline() {
    return MMOnline::Instance != nullptr && MMOnline::Instance->isConnected && gPlayState != nullptr;
}

// Whether this player takes part in a shared scene now.
bool IsActive() {
    int64_t now = RemoteMotion::Now();
    return sText.textId != 0 || !sSteps.empty() || (sEnteredMs != 0 && now - sEnteredMs < ENTER_MS);
}

// Calls it for each other player who takes part in a shared scene here.
template <typename Function> void ForOthers(Function function) {
    if (!IsOnline()) {
        return;
    }
    int64_t now = RemoteMotion::Now();
    for (const auto& [id, client] : MMOnline::Instance->clients) {
        if (!client.self && client.online && client.isSaveLoaded && client.sceneNum == gPlayState->sceneId &&
            client.sharedScene.isActive && now - client.sharedScene.timeMs < STALE_MS) {
            function(id, client.sharedScene);
        }
    }
}

// Follows the message system. It is called before every use, because actors run before it in a frame.
void Track() {
    int64_t now = RemoteMotion::Now();
    std::erase_if(sSteps, [now](const MMOnlineTextStep& step) { return now - step.timeMs > KEEP_MS; });

    const MessageContext& msgCtx = gPlayState->msgCtx;
    bool isOpen = msgCtx.msgMode != MSGMODE_NONE && msgCtx.msgMode != MSGMODE_TEXT_CLOSING;
    if (sText.textId != 0) {
        sLastTextMs = now;
    }
    if (!isOpen || !IsShared(msgCtx.currentTextId)) {
        sText = OpenText{};
        sSeenOpened = sOpened;
        return;
    }
    if (sText.textId != msgCtx.currentTextId || sSeenOpened != sOpened) {
        sSeenOpened = sOpened;
        sText = OpenText{};
        sText.textId = msgCtx.currentTextId;
        sText.count = ++sCounts[sText.textId];
        sText.openedMs = sText.waitsSinceMs = now;
        sEnteredMs = 0;
    }
    if (sText.count == 1) {
        // Somebody who came later counts like the others.
        ForOthers([](uint32_t id, const MMOnlineSharedSceneState& other) {
            if (other.textId == sText.textId && other.count > sText.count) {
                sText.count = sCounts[sText.textId] = other.count;
            }
        });
    }
}

// Where the text waits for a press, or -1. A page is its place in the message, which is the same in every
// game, whatever names and numbers it shows.
int PositionNow() {
    const MessageContext& msgCtx = gPlayState->msgCtx;
    if (msgCtx.msgMode == MSGMODE_TEXT_AWAIT_NEXT) {
        return msgCtx.msgBufPos;
    }
    return msgCtx.msgMode == MSGMODE_TEXT_DONE ? END_OF_TEXT + sText.ends : -1;
}

bool HasChoice(const MessageContext& msgCtx) {
    return msgCtx.textboxEndType == TEXTBOX_ENDTYPE_TWO_CHOICE || msgCtx.textboxEndType == TEXTBOX_ENDTYPE_THREE_CHOICE;
}

// The furthest step that somebody else made in the text that is open here.
bool FindStep(int position, MMOnlineTextStep& found) {
    bool isFound = false;
    ForOthers([&](uint32_t id, const MMOnlineSharedSceneState& other) {
        for (const MMOnlineTextStep& step : other.steps) {
            if (step.textId == sText.textId && step.count == sText.count && step.position >= position &&
                (!isFound || step.position > found.position)) {
                found = step;
                isFound = true;
            }
        }
    });
    return isFound;
}

// The player who turns the text that is open here, or 0 when it is the one of this game.
uint32_t FindLeader() {
    int64_t now = RemoteMotion::Now();
    if (!IsOnline() || now - sText.waitsSinceMs > IDLE_MS) {
        return 0;
    }
    uint32_t leader = 0;
    ForOthers([&](uint32_t id, const MMOnlineSharedSceneState& other) {
        // The map is sorted by id.
        bool hasText = other.textId == sText.textId && other.count == sText.count;
        if (leader == 0 && id < MMOnline::Instance->ownClientId && (hasText || now - sText.openedMs < OTHER_TEXT_MS)) {
            leader = id;
        }
    });
    return leader;
}

void AddStep(int position) {
    int choice = HasChoice(gPlayState->msgCtx) ? gPlayState->msgCtx.choiceIndex : 0;
    sSteps.push_back({ sText.textId, sText.count, position, choice, RemoteMotion::Now() });
    if (position >= END_OF_TEXT) {
        sText.ends++;
    }
    sText.waitsSinceMs = RemoteMotion::Now();
}
} // namespace

extern "C" TextTurn MMOnline_GetTextTurn(PlayState* play) {
    if (sIsTurned && sTurnedFrame == play->state.frames) {
        return TEXT_TURN_OVER;
    }
    if (!IsOnline() || (sIsPressed && sPressedFrame == play->state.frames)) {
        return TEXT_TURN_OWN;
    }
    Track();
    int position = sText.textId != 0 ? PositionNow() : -1;
    if (position < 0) {
        return TEXT_TURN_OWN;
    }
    if (position != sText.position) {
        sText.position = position;
        sText.waitsSinceMs = RemoteMotion::Now();
    }

    MMOnlineTextStep step;
    // Also for the player who leads: their game can have been away for a moment.
    if (FindStep(position, step)) {
        if (position >= END_OF_TEXT && HasChoice(play->msgCtx)) {
            play->msgCtx.choiceIndex = step.choice;
        }
        MMO_DEBUG_LOG("[MMOnline] Shared scene: text {:X} ({}) at {} turned by another player, answer {}", sText.textId,
                      sText.count, position, step.choice);
        AddStep(position);
        sIsTurned = true;
        sTurnedFrame = play->state.frames;
        return TEXT_TURN_OVER;
    }
    return FindLeader() != 0 ? TEXT_TURN_WAIT : TEXT_TURN_OWN;
}

extern "C" void MMOnline_OnTextTurned(PlayState* play) {
    if (!IsOnline() || (sIsPressed && sPressedFrame == play->state.frames)) {
        return;
    }
    Track();
    int position = sText.textId != 0 ? PositionNow() : -1;
    if (position < 0) {
        return;
    }
    MMO_DEBUG_LOG("[MMOnline] Shared scene: text {:X} ({}) at {} turned here", sText.textId, sText.count, position);
    AddStep(position);
    sIsPressed = true;
    sPressedFrame = play->state.frames;
}

extern "C" s32 MMOnline_IsTextBehind(PlayState* play) {
    if (!IsOnline()) {
        return false;
    }
    Track();
    MMOnlineTextStep step;
    return sText.textId != 0 && FindStep(play->msgCtx.msgBufPos, step);
}

extern "C" s32 MMOnline_FollowsChoice(PlayState* play) {
    if (!IsOnline()) {
        return false;
    }
    Track();
    uint32_t leader = sText.textId != 0 ? FindLeader() : 0;
    if (leader == 0) {
        return false;
    }
    const MMOnlineSharedSceneState& scene = MMOnline::Instance->clients.at(leader).sharedScene;
    if (scene.textId == sText.textId && scene.count == sText.count) {
        play->msgCtx.choiceIndex = scene.choice;
    }
    return true;
}

extern "C" s32 MMOnline_IsTextOfOthers(PlayState* play) {
    if (!IsOnline()) {
        return false;
    }
    Track();
    return sText.textId != 0 && FindLeader() != 0;
}

extern "C" void MMOnline_EnterSharedScene(PlayState* play) {
    sEnteredMs = RemoteMotion::Now();
}

extern "C" s32 MMOnline_MissedReunion(PlayState* play) {
    int64_t now = RemoteMotion::Now();
    if (!IsOnline() || sReunionMs == 0 || now - sReunionMs > REUNION_MS || Play_InCsMode(play)) {
        return false;
    }
    // With a cutscene of the others this player goes along with that.
    for (const auto& [id, client] : MMOnline::Instance->clients) {
        if (!client.self && client.online && client.sceneNum == play->sceneId && client.cutscene.serial != 0 &&
            now - client.cutsceneTimeMs < STALE_MS) {
            return false;
        }
    }
    return true;
}

namespace SceneSync {
void OnEventOfOthers(int event) {
    if (event == WEEKEVENTREG_COUPLES_MASK_CUTSCENE_FINISHED && gPlayState != nullptr &&
        gPlayState->sceneId == SCENE_YADOYA && gPlayState->roomCtx.curRoom.num == REUNION_ROOM) {
        sReunionMs = RemoteMotion::Now();
    }
}

void Register() {
    COND_HOOK(OnOpenText, true, [](u16* textId, bool* loadFromMessageTable) { sOpened++; });
}

void OnSceneInit() {
    sText = OpenText{};
    sCounts.clear();
    sSteps.clear();
    sEnteredMs = sLastTextMs = sReunionMs = 0;
    sIsTurned = sIsPressed = false;
}

bool StartsHere(const Actor* actor) {
    if (!IsSceneActor(actor)) {
        return false;
    }
    bool isStarting = false;
    ForOthers([&](uint32_t id, const MMOnlineSharedSceneState& other) {
        isStarting = isStarting || (other.textId == 0 && other.steps.empty());
    });
    return isStarting;
}

bool RunsHere(const Actor* actor) {
    int64_t now = RemoteMotion::Now();
    bool isEntered = sEnteredMs != 0 && now - sEnteredMs < ENTER_MS;
    return (IsSceneActor(actor) && (isEntered || now - sLastTextMs <= GAP_MS)) || StartsHere(actor);
}

uint32_t LeaderId() {
    if (!IsOnline()) {
        return 0;
    }
    Track();
    if (sText.textId == 0) {
        return 0;
    }
    uint32_t leader = FindLeader();
    return leader != 0 ? leader : MMOnline::Instance->ownClientId;
}

void ShareForTest(u16 textId) {
    sTestTexts.insert(textId);
}

void StopSharingForTest() {
    sSharesNothing = true;
}

void AddToPayload(nlohmann::json& payload) {
    if (gPlayState == nullptr) {
        return;
    }
    Track();
    if (!IsActive()) {
        return;
    }
    nlohmann::json steps = nlohmann::json::array();
    for (const MMOnlineTextStep& step : sSteps) {
        steps.push_back({ step.textId, step.count, step.position, step.choice });
    }
    bool hasChoice = sText.textId != 0 && HasChoice(gPlayState->msgCtx);
    payload["sharedScene"] = { { "text",
                                 { sText.textId, sText.count, hasChoice ? gPlayState->msgCtx.choiceIndex : 0 } },
                               { "steps", std::move(steps) } };
}

void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client) {
    constexpr size_t MAX_STEPS = 64;
    MMOnlineSharedSceneState state;
    state.timeMs = RemoteMotion::Now();
    auto scene = payload.find("sharedScene");
    if (scene != payload.end()) {
        try {
            const auto& text = scene->at("text");
            state.textId = text.at(0).get<u16>();
            state.count = text.at(1).get<int>();
            state.choice = std::clamp(text.at(2).get<int>(), 0, 2);
            for (const auto& entry : scene->at("steps")) {
                if (state.steps.size() >= MAX_STEPS) {
                    break;
                }
                state.steps.push_back({ entry.at(0).get<u16>(), entry.at(1).get<int>(), entry.at(2).get<int>(),
                                        std::clamp(entry.at(3).get<int>(), 0, 2), state.timeMs });
            }
            state.isActive = true;
        } catch (const nlohmann::json::exception&) { state = MMOnlineSharedSceneState{ state.timeMs }; }
    }
    client.sharedScene = std::move(state);
}
} // namespace SceneSync
