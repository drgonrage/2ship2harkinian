#pragma once

#include <nlohmann/json.hpp>

// Both ends accept only the fields owned by the player. Never deserialize a game save from a peer.
namespace PlayerSave {
using Json = nlohmann::json;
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
    if (save.size() == 8 && save.contains("inventory")) {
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
