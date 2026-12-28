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
    // The Rosa Sisters learn Kamaro's dance. One player dances, and everybody nearby sees it.
    { SCENE_ICHIBA, { 0x2927, 0x2928, 0x2929 }, {} },
    // The meeting at the mayor's office, and its end with the Couple's Mask.
    { SCENE_SONCHONOIE,
      { 0x2ABD, 0x2ABE, 0x2ABF, 0x2AC0, 0x2AC1, 0x2AC2, 0x2AC3, 0x2AC4, 0x2AC6, 0x2AC7, 0x2AC8, 0x2AC9, 0x2ACA, 0x2ACB,
        0x2ACC, 0x2ACD, 0x2ACE, 0x2ACF, 0x2AD0 },
      {} },
    // The Great Fairies, with the texts of what they give.
    { SCENE_YOUSEI_IZUMI,
      { 0x057A, 0x057B, 0x057E, 0x057F, 0x00C8, 0x058E, 0x058F, 0x0590, 0x0086, 0x0592, 0x059D, 0x059E, 0x05A1, 0x05A2,
        0x05A5, 0x05A6, 0x05A9, 0x05AA },
      {} },
    // The postman brings the Priority Mail to Madame Aroma.
    { SCENE_MILK_BAR, { 0x27A5, 0x27A6, 0x27A7, 0x27A8, 0x27A9, 0x27AA, 0x27AB, 0x27AC, 0x27AD }, {} },
    // The business scrub calls everybody when he has taken the flower. His trade belongs to one player.
    { SCENE_CLOCKTOWER, { 0x0626 }, {} },
    // Romani thanks everybody who defended the ranch. The text of the bottle is in the middle of it, so it counts too.
    { SCENE_F01, { 0x3331, 0x3332, 0x3333, 0x0060, 0x3334 }, {} },
};

// Each player pays for themselves here, or plays a game of their own. One answer must not count for the others.
const std::set<s16> OWN_TALKS = {
    ACTOR_EN_AKINDONUTS, ACTOR_EN_AOB_01, ACTOR_EN_AZ,          ACTOR_EN_BAL,       ACTOR_EN_DNH,
    ACTOR_EN_DNO,        ACTOR_EN_DNS,    ACTOR_EN_FSN,         ACTOR_EN_FU,        ACTOR_EN_GB2,
    ACTOR_EN_GINKO_MAN,  ACTOR_EN_GO,     ACTOR_EN_IN,          ACTOR_EN_KAKASI,    ACTOR_EN_JGAME_TSN,
    ACTOR_EN_KENDO_JS,   ACTOR_EN_KGY,    ACTOR_EN_KUJIYA,      ACTOR_EN_LIFT_NUTS, ACTOR_EN_MA4,
    ACTOR_EN_MM3,        ACTOR_EN_MS,     ACTOR_EN_OSSAN,       ACTOR_EN_SCOPENUTS, ACTOR_EN_S_GORO,
    ACTOR_EN_SHN,        ACTOR_EN_SOB1,   ACTOR_EN_SYATEKI_MAN, ACTOR_EN_TAB,       ACTOR_EN_TAKARAYA,
    ACTOR_EN_TRT,        ACTOR_EN_TRT2,   ACTOR_EN_TRU,         ACTOR_EN_ZOT,
};

// A player whose connection hangs does not hold up the others for longer.
constexpr int64_t STALE_MS = 3000;
// The same for one who does nothing. Then everybody can turn the text.
constexpr int64_t IDLE_MS = 15000;
// Somebody in the scene who does not have this text yet can still get it. After this they have another one.
constexpr int64_t OTHER_TEXT_MS = 2000;
constexpr size_t MAX_STEPS = 64;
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
// The talk of this player. While somebody talks, the character does nothing in the other games, so the same talk is
// only open in two games when both started it at almost the same time. Then it is one talk with one answer.
MMOnlineTalk sTalk;
bool sIsTalking = false;
// How often each text was open in this talk. The others may have talked to the character before.
std::map<u16, int> sTalkCounts;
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

bool IsSceneText(u16 textId) {
    return textId != 0 && (FindScene(gPlayState->sceneId, textId) != nullptr || sTestTexts.contains(textId));
}

bool IsShared(u16 textId) {
    return IsSceneText(textId) || (textId != 0 && sIsTalking && !sSharesNothing);
}

std::map<u16, int>& CountsOf(u16 textId) {
    return IsSceneText(textId) ? sCounts : sTalkCounts;
}

bool IsSameTalk(const MMOnlineTalk& a, const MMOnlineTalk& b) {
    constexpr int SAME_HOME_DIST = 80;
    return a.actorId >= 0 && a.actorId == b.actorId && abs(a.homeX - b.homeX) < SAME_HOME_DIST &&
           abs(a.homeZ - b.homeZ) < SAME_HOME_DIST;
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
    return IsSceneText(sText.textId) ||
           std::any_of(sSteps.begin(), sSteps.end(),
                       [](const MMOnlineTextStep& step) { return IsSceneText(step.textId); }) ||
           (sEnteredMs != 0 && now - sEnteredMs < ENTER_MS);
}

// Calls it for each other player who takes part in a shared scene here, or in the talk that is open here.
template <typename Function> void ForOthers(Function function) {
    if (!IsOnline()) {
        return;
    }
    int64_t now = RemoteMotion::Now();
    bool isTalk = sText.textId != 0 && !IsSceneText(sText.textId);
    for (const auto& [id, client] : MMOnline::Instance->clients) {
        bool takesPart = isTalk ? IsSameTalk(sTalk, client.sharedScene.talk) : client.sharedScene.isActive;
        if (!client.self && client.online && client.isSaveLoaded && client.sceneNum == gPlayState->sceneId &&
            takesPart && now - client.sharedScene.timeMs < STALE_MS) {
            function(id, client.sharedScene);
        }
    }
}

// The character that this player talks to now, or nullptr.
Actor* FindTalkActor() {
    Player* player = GET_PLAYER(gPlayState);
    Actor* actor = (player->stateFlags1 & PLAYER_STATE1_TALKING) ? player->talkActor : nullptr;
    if (actor == nullptr || actor->update == nullptr || actor->category != ACTORCAT_NPC ||
        OWN_TALKS.contains(actor->id) || MMOnline_IsPuppetActor(actor)) {
        return nullptr;
    }
    return actor;
}

void TrackTalk(int64_t now) {
    Actor* actor = FindTalkActor();
    if (actor != nullptr && !sIsTalking) {
        const Vec3f& home = MMOnline_HomeOf(actor);
        sTalk = { actor->id, (int)home.x, (int)home.z };
        sTalkCounts.clear();
        // The steps of an earlier talk would answer the questions of this one.
        std::erase_if(sSteps, [](const MMOnlineTextStep& step) { return !IsSceneText(step.textId); });
    }
    sIsTalking = actor != nullptr;
    if (sIsTalking) {
        // Somebody who started a little later still has to get there.
        for (MMOnlineTextStep& step : sSteps) {
            if (!IsSceneText(step.textId)) {
                step.timeMs = now;
            }
        }
    } else if (sSteps.empty()) {
        sTalk = {};
    }
}

// Follows the message system. It is called before every use, because actors run before it in a frame.
void Track() {
    int64_t now = RemoteMotion::Now();
    TrackTalk(now);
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
        sText.count = ++CountsOf(sText.textId)[sText.textId];
        sText.openedMs = sText.waitsSinceMs = now;
        sEnteredMs = 0;
    }
    if (sText.count == 1) {
        // Somebody who came later counts like the others.
        ForOthers([](uint32_t id, const MMOnlineSharedSceneState& other) {
            if (other.textId == sText.textId && other.count > sText.count) {
                sText.count = CountsOf(sText.textId)[sText.textId] = other.count;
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
    if (sSteps.size() >= MAX_STEPS) {
        sSteps.erase(sSteps.begin());
    }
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
    sTalk = {};
    sIsTalking = false;
    sTalkCounts.clear();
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
        isStarting = isStarting || (other.isActive && other.textId == 0 && other.steps.empty());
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
    if (leader == 0 && !IsSceneText(sText.textId)) {
        bool isAlone = true;
        ForOthers([&](uint32_t id, const MMOnlineSharedSceneState& other) { isAlone = false; });
        return isAlone ? 0 : MMOnline::Instance->ownClientId;
    }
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
    bool isActive = IsActive();
    if (!isActive && sTalk.actorId < 0) {
        return;
    }
    nlohmann::json steps = nlohmann::json::array();
    for (const MMOnlineTextStep& step : sSteps) {
        steps.push_back({ step.textId, step.count, step.position, step.choice });
    }
    bool hasChoice = sText.textId != 0 && HasChoice(gPlayState->msgCtx);
    payload["sharedScene"] = { { "text",
                                 { sText.textId, sText.count, hasChoice ? gPlayState->msgCtx.choiceIndex : 0 } },
                               { "steps", std::move(steps) },
                               { "active", isActive } };
    if (sTalk.actorId >= 0) {
        payload["sharedScene"]["talk"] = { sTalk.actorId, sTalk.homeX, sTalk.homeZ };
    }
}

void ReadPayload(const nlohmann::json& payload, MMOnlineClientState& client) {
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
            state.isActive = scene->value("active", true);
            if (auto talk = scene->find("talk"); talk != scene->end()) {
                state.talk = { talk->at(0).get<int>(), talk->at(1).get<int>(), talk->at(2).get<int>() };
            }
        } catch (const nlohmann::json::exception&) { state = MMOnlineSharedSceneState{ state.timeMs }; }
    }
    client.sharedScene = std::move(state);
}
} // namespace SceneSync
