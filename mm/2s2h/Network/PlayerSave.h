#pragma once

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

// Both ends accept only the fields owned by the player. Never deserialize a game save from a peer.
namespace PlayerSave {
using Json = nlohmann::json;

// What the save of a player has and the room does not keep: the bank, the flags, and what is counted. The
// flags of the scenes and the counts belong together. The flag of an item says that it is counted already,
// or the room would give the item again.
inline bool ValidOwn(const Json& own) {
    auto number = [](const Json& n, int64_t min, int64_t max) {
        return n.is_number_integer() && n.get<double>() >= (double)min && n.get<double>() <= (double)max;
    };
    auto field = [&](const char* name, int64_t min, int64_t max) {
        return own.contains(name) && number(own[name], min, max);
    };
    auto list = [&](const Json& values, size_t size, int64_t min, int64_t max) {
        if (!values.is_array() || values.size() != size)
            return false;
        for (const auto& value : values)
            if (!number(value, min, max))
                return false;
        return true;
    };
    auto array = [&](const char* name, size_t size, int64_t min, int64_t max) {
        return own.contains(name) && list(own[name], size, min, max);
    };
    constexpr int64_t WORD = 0xFFFFFFFF;
    // The rewards that the player had already, by the number of their story flag. An older save has none.
    const bool hasRewards = own.contains("rewards");
    if (hasRewards) {
        if (!own["rewards"].is_array() || own["rewards"].size() > 64)
            return false;
        for (const auto& event : own["rewards"])
            if (!number(event, 0, 0x63FF))
                return false;
    }
    if (!own.is_object() || own.size() != (hasRewards ? 14 : 13) || !field("bank", 0, 9999) ||
        !field("hearts", 16, 320) || own["hearts"].get<int>() % 16 != 0 || !field("quest", 0, WORD) ||
        !array("maps", 10, 0, 7) || !array("keys", 9, -1, 99) || !array("fairies", 10, 0, 99) ||
        !array("tokens", 2, 0, 99) || !array("stolen", 2, 0, 0x4F) || !array("dpadItems", 4, 0, 255) ||
        !array("dpadSlots", 4, 0, 255) || !array("events", 100, 0, 255) || !own.contains("song") ||
        !own.contains("scenes"))
        return false;
    // Without a song it is empty.
    if (!(own["song"].is_array() && own["song"].empty()) && !array("song", 128, 0, 255))
        return false;
    // By the number of the scene, only the ones that have flags: two words of switches, the chests, the
    // cleared rooms and the pickups.
    if (!own["scenes"].is_object() || own["scenes"].size() > 120)
        return false;
    for (const auto& [scene, words] : own["scenes"].items())
        if (scene.empty() || scene.size() > 3 || scene.find_first_not_of("0123456789") != std::string::npos ||
            !list(words, 5, 0, WORD))
            return false;
    return true;
}

inline bool Valid(const Json& save) {
    auto integer = [](const Json& n, int min, int max) {
        return n.is_number_integer() && n.get<double>() >= min && n.get<double>() <= max;
    };
    auto field = [&](const char* name, int min, int max) {
        return save.contains(name) && integer(save[name], min, max);
    };
    auto array = [&](const char* name, int size, int max) {
        if (!save.contains(name) || !save[name].is_array() || save[name].size() != (size_t)size)
            return false;
        for (const auto& value : save[name])
            if (!integer(value, 0, max))
                return false;
        return true;
    };
    if (!save.is_object() || !field("slot", 0, 2) || !array("name", 8, 0x40))
        return false;
    // A save from an older game has no "own", and an even older one no inventory.
    const bool hasOwn = save.contains("own");
    if (hasOwn && !ValidOwn(save["own"]))
        return false;
    if (save.size() == (hasOwn ? 9 : 8) && save.contains("inventory")) {
        const auto& inv = save["inventory"];
        auto bytes = [&](const char* key, int size, int max, bool allowEmpty) {
            if (!inv.contains(key) || !inv[key].is_array() || inv[key].size() != (size_t)size)
                return false;
            for (const auto& value : inv[key])
                if (!integer(value, 0, max) && !(allowEmpty && value == 255))
                    return false;
            return true;
        };
        // Only real item, icon and C-button slot indices can reach the game.
        if (!inv.is_object() || inv.size() != 6 || !bytes("items", 48, 0x49, true) || !bytes("counts", 24, 99, false) ||
            !bytes("slots", 3, 47, true) || !bytes("buttons", 3, 0x4C, true) || !inv.contains("equipment") ||
            !integer(inv["equipment"], 0, 0x23) || (inv["equipment"].get<int>() & 15) > 3 ||
            !inv.contains("upgrades") || !integer(inv["upgrades"], 0, 0x36301B) ||
            (inv["upgrades"].get<int>() & ~0x36301B))
            return false;
    } else if (save.size() != 7) {
        return false;
    }
    return field("cycle", 1, 2147483647) && field("health", 1, 320) && field("magic", 0, 96) &&
           field("rupees", 0, 9999) && array("ammo", 5, 99);
}
} // namespace PlayerSave
