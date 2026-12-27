#include "Server.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>

// The shared world of a room: scene flags, torches, items and the codes of the
// save. It is the save of the room: a client that joins takes it as it is.
namespace {

// The flag words of a scene. They match the client (WorldSync.cpp).
constexpr int WORD_COUNT = 12;
// These two are gone when the last player leaves the scene.
constexpr int TEMP_WORDS[] = { 4, 5 };
// 6 is an event flag of the story. The scene is the number of its byte.
// Collectibles only come with their item, and 8 means no flag at all.
constexpr int WORD_EVENT = 6;
constexpr int KOUME_EVENT[2] = { 12, 3 }; // WEEKEVENTREG_SAVED_KOUME
constexpr int WORD_COLLECTIBLE = 7;
// The hidden Bombers of Clock Town: event byte 11, bits 0 to 4, set when one is
// caught. They are the caught list of the room.
constexpr int BOMBERS_EVENT_BYTE = 11;
constexpr int BOMBER_COUNT = 5;
constexpr int WORD_NONE = 8;
// 9 to 11: owl statues, the map and the floors of a temple. They are kept like
// the other flags.
constexpr int TRADE_SLOT_COUNT = 3;
constexpr int SCENE_COUNT = 256;
constexpr size_t MAX_CHANGES = 512;
constexpr size_t MAX_ITEMS = 2048;
constexpr size_t MAX_TORCHES = 256;
constexpr size_t MAX_KEY_LENGTH = 64;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int IntField(const nlohmann::json& object, const char* key, int fallback) {
    auto it = object.find(key);
    return it != object.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

bool BoolField(const nlohmann::json& object, const char* key) {
    auto it = object.find(key);
    return it != object.end() && it->is_boolean() && it->get<bool>();
}

std::string KeyField(const nlohmann::json& object, const char* key) {
    auto it = object.find(key);
    if (it == object.end() || !it->is_string()) {
        return "";
    }
    std::string text = it->get<std::string>();
    return text.size() <= MAX_KEY_LENGTH ? text : "";
}

bool IsScene(int scene) {
    return scene >= 0 && scene < SCENE_COUNT;
}

bool IsTempWord(int word) {
    return word == TEMP_WORDS[0] || word == TEMP_WORDS[1];
}

// The game of the Bombers lasts for one day, as Sram_IncrementDay clears it in the
// game: with Jim for Deku Link (73_10) and for Link (85_02). Who was caught stays,
// and the next start clears it.
constexpr int DAILY_EVENTS[][2] = { { 73, 4 }, { 85, 1 } };

bool IsDailyEvent(int byte, int bit) {
    return std::any_of(std::begin(DAILY_EVENTS), std::end(DAILY_EVENTS),
                       [&](const auto& event) { return event[0] == byte && event[1] == bit; });
}

// Removes what a new cycle resets.
void DropCycleEntries(nlohmann::json& entries) {
    for (auto it = entries.begin(); it != entries.end();) {
        if (BoolField(*it, "keep")) {
            ++it;
        } else {
            it = entries.erase(it);
        }
    }
}

// The same rules as Sram_GenerateRandomSaveFields in the game: three lottery
// numbers for each day, the colors of the masks in the Oceanside Spider House,
// where two in a row differ, and the Bombers' code, five different digits 1 to 5.
nlohmann::json DrawCodes() {
    std::random_device device;
    std::mt19937 random(device());
    auto draw = [&random](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };

    nlohmann::json lottery = nlohmann::json::array();
    for (int i = 0; i < 9; i++) {
        lottery.push_back(draw(0, 9));
    }
    nlohmann::json spiders = nlohmann::json::array();
    int last = draw(0, 3);
    while (spiders.size() < 6) {
        int color = draw(0, 3);
        if (color != last) {
            spiders.push_back(color);
            last = color;
        }
    }
    std::vector<int> bombers = { 1, 2, 3, 4, 5 };
    std::shuffle(bombers.begin(), bombers.end(), random);
    return { { "lottery", lottery }, { "spiders", spiders }, { "bombers", bombers } };
}

} // namespace

namespace MMOnline {

bool Server::ConfirmWorldChange(Client& client, const nlohmann::json& payload) {
    constexpr size_t MAX_SENDERS = 64;
    std::string sender = KeyField(payload, "sender");
    auto seqField = payload.find("seq");
    if (sender.empty() || seqField == payload.end() || !seqField->is_number_unsigned()) {
        return false; // an older game
    }
    uint64_t seq = seqField->get<uint64_t>();

    auto& received = m_worlds[client.room].received;
    auto it = std::find_if(received.begin(), received.end(), [&](const auto& entry) { return entry.first == sender; });
    uint64_t last = 0;
    if (it != received.end()) {
        last = it->second;
        received.erase(it);
    } else if (received.size() >= MAX_SENDERS) {
        received.erase(received.begin());
    }
    received.emplace_back(sender, std::max(last, seq));
    Send(client, nlohmann::json{ { "type", "WORLD_ACK" }, { "seq", seq } });
    return seq <= last;
}

// Koume lies hurt in the Woods of Mystery until a player gives her a potion. Every game sets
// the event then, so the event alone does not tell who it was.
void Server::RecordKoumeSaver(const Client& client, bool gavePotion) {
    constexpr size_t MAX_SAVERS = 50;
    RoomWorld& world = m_worlds[client.room];
    auto& savers = world.koumeSavers;
    if (!savers.empty() && IntField(savers.back(), "cycle", -1) == world.cycle) {
        if (!gavePotion || BoolField(savers.back(), "gavePotion")) {
            return; // the first one counts
        }
        savers.erase(savers.size() - 1);
    }
    while (savers.size() >= MAX_SAVERS) {
        savers.erase(0);
    }
    const RoomClock& clock = m_roomClocks[client.room];
    std::string name = client.state.value("name", std::string("Player"));
    savers.push_back(nlohmann::json{ { "name", name },
                                     { "profile", client.profileName },
                                     { "clientId", client.id },
                                     { "cycle", world.cycle },
                                     { "day", clock.day },
                                     { "time", clock.time },
                                     { "gavePotion", gavePotion } });
    Log("MMOnlineServer: room '%s' Koume saved by '%s' (client %u) in cycle %d%s\n", client.room.c_str(), name.c_str(),
        client.id, world.cycle, gavePotion ? "" : ", from the event flag only");
}

bool Server::HandleWorldPacket(Client& client, const std::string& type, const nlohmann::json& payload) {
    if (type == "WORLD_STATE_REQUEST") {
        SendWorldState(client);
        return true;
    }

    if (!type.starts_with("WORLD_")) {
        return false;
    }
    if (ConfirmWorldChange(client, payload)) {
        return true;
    }
    int cycle = IntField(payload, "cycle", -1);
    RoomWorld& room = m_worlds[client.room];
    // The others played the Song of Time while this player had no connection. What
    // stays after the song counts as if it had come in time.
    const bool isLate = cycle >= room.keepFrom && cycle < room.cycle && (type == "WORLD_FLAG" || type == "WORLD_ITEM");
    if (cycle != room.cycle && !isLate) {
        return true;
    }

    if (type == "WORLD_SCENE_ENTER") {
        // The scene starts over for a player who is alone in it, as in the base game.
        ForgetEmptyScene(client.room, IntField(payload, "scene", -1), client.id);
        return true;
    }

    // Jim sends his Bombers off. The players near him see it too.
    if (type == "WORLD_BOMBERS_START") {
        nlohmann::json out = payload;
        out["clientId"] = client.id;
        BroadcastToRoom(client.room, out, client.id);
        return true;
    }

    // A player reached a hidden Bomber. The first one catches it. A player who comes
    // later is told so, and their Bomber sits down as caught.
    if (type == "WORLD_BOMBER_CATCH") {
        int number = IntField(payload, "number", -1);
        if (number < 0 || number >= BOMBER_COUNT) {
            return true;
        }
        RoomWorld& world = m_worlds[client.room];
        nlohmann::json& stored =
            world.scenes[std::to_string(BOMBERS_EVENT_BYTE)][std::to_string(WORD_EVENT) + ":" + std::to_string(number)];
        bool ok = !(stored.is_object() && BoolField(stored, "on"));
        if (ok) {
            // The flag of the catch, before the player's game sends it: the others
            // see the Bomber sit down at once.
            stored = nlohmann::json{ { "on", true }, { "keep", BoolField(payload, "keep") }, { "dungeon", -1 } };
            nlohmann::json change = stored;
            change["scene"] = BOMBERS_EVENT_BYTE;
            change["word"] = WORD_EVENT;
            change["bit"] = number;
            BroadcastToRoom(client.room,
                            nlohmann::json{ { "type", "WORLD_FLAG" },
                                            { "clientId", client.id },
                                            { "changes", nlohmann::json::array({ change }) } },
                            client.id);
        }
        Log("MMOnlineServer: room '%s' Bomber %d %s by client %u\n", client.room.c_str(), number + 1,
            ok ? "caught" : "already caught, refused", client.id);
        Send(client, nlohmann::json{ { "type", "WORLD_BOMBER_ANSWER" }, { "number", number }, { "ok", ok } });
        return true;
    }

    if (type == "WORLD_KOUME_SAVED") {
        RecordKoumeSaver(client, true);
        return true;
    }

    if (type == "WORLD_FLAG") {
        auto changes = payload.find("changes");
        if (changes == payload.end() || !changes->is_array()) {
            return true;
        }
        RoomWorld& world = m_worlds[client.room];
        nlohmann::json accepted = nlohmann::json::array();
        for (const auto& change : *changes) {
            if (!change.is_object() || accepted.size() >= MAX_CHANGES) {
                continue;
            }
            int scene = IntField(change, "scene", -1);
            int word = IntField(change, "word", -1);
            int bit = IntField(change, "bit", -1);
            if (!IsScene(scene) || word < 0 || word >= WORD_COUNT || word == WORD_COLLECTIBLE || word == WORD_NONE ||
                bit < 0 || bit >= 32) {
                continue;
            }
            if (isLate && (!BoolField(change, "keep") || IsTempWord(word))) {
                continue;
            }
            // The game of the Bombers from a day that is over (StartNewWorldDay).
            if (word == WORD_EVENT && BoolField(change, "on") && IsDailyEvent(scene, bit) &&
                IntField(change, "day", m_roomClocks[client.room].day) < m_roomClocks[client.room].day) {
                continue;
            }
            nlohmann::json entry{ { "on", BoolField(change, "on") },
                                  { "keep", BoolField(change, "keep") },
                                  { "dungeon", IntField(change, "dungeon", -1) } };
            nlohmann::json& scenes = IsTempWord(word) ? world.temp : world.scenes;
            nlohmann::json& stored = scenes[std::to_string(scene)][std::to_string(word) + ":" + std::to_string(bit)];
            if (stored.is_object() && BoolField(stored, "on") == BoolField(entry, "on")) {
                // Two players opened the same door. Its key counts once.
                continue;
            }
            stored = entry;
            if (!isLate && word == WORD_EVENT && scene == KOUME_EVENT[0] && bit == KOUME_EVENT[1] &&
                BoolField(entry, "on")) {
                RecordKoumeSaver(client, false);
            }
            if (isLate) {
                world.saved["scenes"][std::to_string(scene)][std::to_string(word) + ":" + std::to_string(bit)] = entry;
            }
            entry["scene"] = scene;
            entry["word"] = word;
            entry["bit"] = bit;
            accepted.push_back(entry);
        }
        if (!accepted.empty()) {
            BroadcastToRoom(client.room,
                            nlohmann::json{ { "type", "WORLD_FLAG" }, { "clientId", client.id }, { "changes", accepted } },
                            client.id);
        }
        return true;
    }

    if (type == "WORLD_ITEM") {
        std::string key = KeyField(payload, "key");
        RoomWorld& world = m_worlds[client.room];
        if (key.empty() || world.items.size() >= MAX_ITEMS || (isLate && !BoolField(payload, "keep"))) {
            return true;
        }
        nlohmann::json item = payload;
        item.erase("sender"); // only for the server
        item.erase("seq");
        item["clientId"] = client.id;
        if (world.items.contains(key)) {
            return true; // somebody else opened the same chest
        }
        world.items[key] = item;
        if (isLate) {
            world.saved["items"][key] = item;
        }
        BroadcastToRoom(client.room, item, client.id);
        m_saveRequested = true;
        return true;
    }

    if (type == "WORLD_TRADE") {
        int slot = IntField(payload, "slot", -1);
        int item = IntField(payload, "item", -1);
        if (slot < 0 || slot >= TRADE_SLOT_COUNT || item < 0 || item > 255) {
            return true;
        }
        nlohmann::json& stored = m_worlds[client.room].trades[std::to_string(slot)];
        if (stored == item) {
            return true;
        }
        stored = item;
        BroadcastToRoom(client.room,
                        nlohmann::json{ { "type", type }, { "clientId", client.id }, { "slot", slot }, { "item", item } },
                        client.id);
        m_saveRequested = true;
        return true;
    }

    // A player put an egg in the lab's tank ("add"), or joins with eggs in a tank
    // that the room has none in yet. The room counts them, and everyone gets the
    // count, the sender too: two eggs at once both count.
    if (type == "WORLD_EGG") {
        constexpr int LAB_EGG_MAX = 7;
        int count = IntField(payload, "count", -1);
        if (count < 0 || count > LAB_EGG_MAX) {
            return true;
        }
        RoomWorld& world = m_worlds[client.room];
        int before = world.labEggs;
        if (BoolField(payload, "add") && world.labEggs >= 0) {
            world.labEggs = std::min(LAB_EGG_MAX, std::max(world.labEggs + 1, count));
        } else {
            world.labEggs = std::max(world.labEggs, count);
        }
        Log("MMOnlineServer: room '%s' lab tank %d -> %d eggs (client %u)\n", client.room.c_str(), before,
            world.labEggs, client.id);
        BroadcastToRoom(client.room, nlohmann::json{ { "type", type }, { "count", world.labEggs } }, 0);
        m_saveRequested = true;
        return true;
    }

    if (type == "WORLD_ITEM_SHOWN") {
        // The player who opened the chest holds the item up now.
        BroadcastToRoom(client.room,
                        nlohmann::json{ { "type", type }, { "clientId", client.id }, { "key", KeyField(payload, "key") } },
                        client.id);
        return true;
    }

    // A quest that a player starts, for the players near them. It is not kept: a
    // player who comes later was not there.
    if (type == "WORLD_ACTIVITY") {
        nlohmann::json out = payload;
        out["clientId"] = client.id;
        BroadcastToRoom(client.room, out, client.id);
        return true;
    }

    if (type == "WORLD_TORCH") {
        int scene = IntField(payload, "scene", -1);
        std::string key = KeyField(payload, "key");
        int lastsMs = IntField(payload, "ms", 0);
        if (!IsScene(scene) || key.empty() || lastsMs == 0) {
            return true;
        }
        auto& torches = m_worlds[client.room].torches[std::to_string(scene)];
        if (torches.size() < MAX_TORCHES || torches.contains(key)) {
            torches[key] = lastsMs < 0 ? -1 : NowMs() + lastsMs;
        }
        nlohmann::json out = payload;
        out["clientId"] = client.id;
        BroadcastToRoom(client.room, out, client.id);
        return true;
    }

    return false;
}

void Server::SendRoomInfo(Client& client) {
    RoomWorld& world = m_worlds[client.room];
    if (world.saveId.empty()) {
        std::random_device device;
        std::mt19937_64 random(((uint64_t)device() << 32) ^ device());
        char text[33];
        snprintf(text, sizeof(text), "%016llx%016llx", (unsigned long long)random(), (unsigned long long)random());
        world.saveId = text;
        m_saveRequested = true;
    }
    Send(client, nlohmann::json{ { "type", "ROOM_INFO" },
                                 { "room", client.room },
                                 { "saveId", world.saveId },
                                 { "session", client.session },
                                 { "profiles", m_profiles },
                                 { "login", HasLogins() },
                                 // What an older server cannot do.
                                 { "features", { "worldAck", "playerRelay", "chat", "lobby" } } });
}

void Server::SendWorldState(Client& client) {
    RoomWorld& world = m_worlds[client.room];
    int64_t now = NowMs();
    if (world.codes.empty()) {
        world.codes = DrawCodes();
        m_saveRequested = true;
    }

    nlohmann::json torches = nlohmann::json::object();
    for (auto& [scene, list] : world.torches) {
        for (auto it = list.begin(); it != list.end();) {
            if (it->second >= 0 && it->second <= now) {
                it = list.erase(it);
                continue;
            }
            torches[scene][it->first] = it->second < 0 ? -1 : it->second - now;
            ++it;
        }
    }

    nlohmann::json state{ { "type", "WORLD_STATE" }, { "cycle", world.cycle },  { "scenes", world.scenes },
                          { "temp", world.temp },      { "torches", torches },      { "items", world.items },
                          { "trades", world.trades },  { "codes", world.codes } };
    if (world.labEggs >= 0) {
        state["eggs"] = world.labEggs;
    }
    Send(client, state);
}

void Server::ForgetEmptyScene(const std::string& room, int sceneNum, uint32_t exceptId) {
    auto it = m_worlds.find(room);
    if (it == m_worlds.end() || !IsScene(sceneNum)) {
        return;
    }
    std::string scene = std::to_string(sceneNum);
    if (!it->second.temp.contains(scene) && !it->second.torches.contains(scene)) {
        return;
    }
    for (auto& [id, client] : m_clients) {
        if (id != exceptId && client->Connected() && client->handshaken && client->room == room &&
            IntField(client->state, "sceneNum", -1) == sceneNum) {
            return;
        }
    }
    it->second.temp.erase(scene);
    it->second.torches.erase(scene);
    BroadcastToRoom(room, nlohmann::json{ { "type", "WORLD_SCENE_CLEAR" }, { "scene", sceneNum } }, 0);
}

void Server::StartNewWorldDay(const std::string& room) {
    auto it = m_worlds.find(room);
    if (it == m_worlds.end()) {
        return;
    }
    nlohmann::json changes = nlohmann::json::array();
    for (const auto& event : DAILY_EVENTS) {
        std::string scene = std::to_string(event[0]);
        std::string key = std::to_string(WORD_EVENT) + ":" + std::to_string(event[1]);
        if (!it->second.scenes.contains(scene) || !it->second.scenes[scene].contains(key)) {
            continue;
        }
        nlohmann::json& stored = it->second.scenes[scene][key];
        if (!stored.is_object() || !BoolField(stored, "on")) {
            continue;
        }
        bool keep = BoolField(stored, "keep");
        it->second.scenes[scene].erase(key);
        changes.push_back(nlohmann::json{
            { "scene", event[0] }, { "word", WORD_EVENT }, { "bit", event[1] }, { "on", false }, { "keep", keep },
            { "dungeon", -1 } });
    }
    if (changes.empty()) {
        return;
    }
    Log("MMOnlineServer: room '%s' new day, the game of the Bombers is over\n", room.c_str());
    BroadcastToRoom(room, nlohmann::json{ { "type", "WORLD_FLAG" }, { "clientId", 0 }, { "changes", changes } }, 0);
}

void Server::StartNewWorldCycle(const std::string& room, bool moonCrash) {
    RoomWorld& world = m_worlds[room];
    world.cycle++;
    world.temp = nlohmann::json::object();
    world.torches.clear();
    world.trades = nlohmann::json::object();
    // The Song of Time empties the tank, and so does the moon: the save of the last
    // new cycle had none.
    world.labEggs = -1;

    if (moonCrash) {
        world.keepFrom = world.cycle;
        // The clients load their save of the last new cycle.
        world.scenes = world.saved.value("scenes", nlohmann::json::object());
        world.items = world.saved.value("items", nlohmann::json::object());
    } else {
        for (auto& scene : world.scenes) {
            DropCycleEntries(scene);
        }
        DropCycleEntries(world.items);
        world.saved = nlohmann::json{ { "scenes", world.scenes },
                                      { "items", world.items },
                                      { "songCycle", world.cycle },
                                      { "previousCrash", world.keepFrom } };
    }
    Log("MMOnlineServer: room '%s' world starts cycle %d with %zu items\n", room.c_str(), world.cycle,
        world.items.size());
}

} // namespace MMOnline
