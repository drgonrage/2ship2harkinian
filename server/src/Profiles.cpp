#include "Server.hpp"
#include "PlayerSave.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#ifdef MMO_OPENSSL
#include <openssl/rand.h>
#endif

namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;

uint64_t Now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string Hex(const std::string& bytes) {
    std::string out;
    for (unsigned char c : bytes) {
        out += "0123456789abcdef"[c >> 4];
        out += "0123456789abcdef"[c & 15];
    }
    return out;
}

bool ValidRecord(const Json& record, bool direct) {
    if (!record.is_object() || !record.contains("version") || record["version"] != 1 || !record.contains("save") ||
        (!record["save"].is_null() && !PlayerSave::Valid(record["save"])))
        return false;
    size_t fields = record.size();
    if (record.contains("checkpoint")) {
        if (!PlayerSave::Valid(record["checkpoint"]) || record["save"].is_null() ||
            record["checkpoint"]["slot"] != record["save"]["slot"] ||
            record["checkpoint"]["name"] != record["save"]["name"])
            return false;
        --fields;
    }
    if (!direct)
        return fields == 2;
    auto hex = [&](const char* key, size_t size) {
        if (!record.contains(key) || !record[key].is_string())
            return false;
        const auto& s = record[key].get_ref<const std::string&>();
        return s.size() == size && s.find_first_not_of("0123456789abcdef") == std::string::npos;
    };
    return fields == 4 && hex("salt", 32) && hex("pbkdf2_sha256_600000", 64);
}

// Match the inventory part of Sram_SaveEndOfCycle. A profile may have been
// offline for the song, so reconcile it on sign-in as well as on the first write.
// Its flags and counts ("own") stay as they were: the game resets those (missedCycle).
void AdvanceProfile(Json& record, const MMOnline::RoomWorld& world) {
    auto& save = record["save"];
    if (!save.contains("inventory") || save["cycle"] >= world.cycle)
        return;
    int song = world.saved.value("songCycle", 0);
    if (save["cycle"] < song && save["cycle"] >= world.saved.value("previousCrash", 1)) {
        auto& inv = save["inventory"];
        auto& items = inv["items"];
        for (int slot : { 5, 11, 17 })
            items[slot] = 255; // trade items
        for (int slot = 18; slot <= 23; ++slot)
            if (items[slot] != 255)
                items[slot] = 0x12; // empty bottle
        for (int i = 0; i < 3; ++i) {
            int slot = inv["slots"][i];
            if (slot == 255)
                continue;
            if (items[slot] == 255 || (slot >= 18 && slot <= 23))
                inv["buttons"][i] = items[slot];
            if (items[slot] == 255)
                inv["slots"][i] = 255;
        }
        int equipment = inv["equipment"];
        if ((equipment & 15) < 3)
            inv["equipment"] = (equipment & 0xF0) | 1; // Razor Sword reverts to Kokiri
        inv["counts"] = std::vector<int>(24, 0);
        save["ammo"] = std::vector<int>(5, 0);
        save["rupees"] = 0;
        save["health"] = std::max(48, save["health"].get<int>());
        save["cycle"] = song;
        record["checkpoint"] = save;
    }
    // The moon rolls back even permanent items acquired since the last song.
    if (save["cycle"] < world.keepFrom && record.contains("checkpoint"))
        save = record["checkpoint"];
    if (save["cycle"] == song)
        save["cycle"] = world.cycle;
}

// The primary stays intact until its replacement is closed. Never rotate a damaged primary over a good backup.
bool Store(const std::string& path, const Json& record, const Json& previous) {
    try {
        auto replace = [](const std::string& destination, const Json& value) {
            std::string tmp = destination + ".tmp";
            std::ofstream out;
            out.exceptions(std::ios::failbit | std::ios::badbit);
            out.open(tmp, std::ios::binary | std::ios::trunc);
            out << value.dump() << '\n';
            out.close();
            fs::rename(tmp, destination);
        };
        replace(path + ".bak", previous.is_null() ? record : previous);
        replace(path, record);
        return true;
    } catch (const std::exception&) { return false; }
}

// Null means new. A damaged or unreadable record must never become available for registration.
Json Read(const std::string& path, bool direct) {
    bool found = false;
    for (const auto& candidate : { path, path + ".bak" }) {
        if (!fs::exists(candidate))
            continue;
        found = true;
        if (fs::file_size(candidate) > 64 * 1024)
            continue;
        std::ifstream file(candidate);
        auto data = Json::parse(file, nullptr, false);
        if (ValidRecord(data, direct))
            return data;
    }
    if (found)
        throw std::runtime_error("unreadable profile");
    return nullptr;
}

bool Authenticate(const std::string& path, std::string password, bool create) {
#ifdef MMO_OPENSSL
    auto data = Read(path, true);
    std::string salt(16, 0);
    if (RAND_bytes((unsigned char*)salt.data(), (int)salt.size()) != 1)
        return false;
    salt = data.is_null() ? Hex(salt) : data["salt"].get<std::string>();
    std::string key(32, 0);
    int ok = PKCS5_PBKDF2_HMAC(password.data(), (int)password.size(), (const unsigned char*)salt.data(),
                               (int)salt.size(), 600000, EVP_sha256(), (int)key.size(), (unsigned char*)key.data());
    OPENSSL_cleanse(password.data(), password.size());
    if (ok != 1)
        return false;
    auto hash = Hex(key);
    if (create && data.is_null())
        return Store(path,
                     { { "version", 1 }, { "salt", salt }, { "pbkdf2_sha256_600000", hash }, { "save", nullptr } },
                     nullptr);
    if (!create && !data.is_null()) {
        const auto& expected = data["pbkdf2_sha256_600000"].get_ref<const std::string&>();
        return CRYPTO_memcmp(hash.data(), expected.data(), hash.size()) == 0;
    }
#endif
    return false;
}
} // namespace

namespace MMOnline {
bool Server::LoadProfiles() {
    try {
        auto folder = m_statePath + ".players";
        if (fs::create_directories(folder))
            fs::permissions(folder, fs::perms::owner_all, fs::perm_options::replace);
        return fs::is_directory(folder);
    } catch (const std::exception&) { return false; }
}

std::string Server::ProfilePath(const Client& client, const std::string& account) const {
    // Hex encoding keeps even untrusted names and room identifiers out of filesystem syntax.
    return m_statePath + ".players/" + Hex(m_worlds.at(client.room).saveId) + "-" + Hex(account) + ".json";
}

void Server::OpenProfile(Client& client, const std::string& account, bool resumed) {
    for (const auto& [id, other] : m_clients) {
        if (other->Connected() && other->room == client.room && other->account == account) {
            SendNotice(client, "This player save is already in use.");
            return;
        }
    }
    try {
        auto data = Read(ProfilePath(client, account), client.steamId.empty());
        if (data.is_null()) {
            if (client.steamId.empty())
                throw std::runtime_error("missing account");
            data = { { "version", 1 }, { "save", nullptr } };
        }
        // A fresh authentication invalidates any older grace period for this account.
        if (!resumed)
            std::erase_if(m_resume, [&](const auto& entry) {
                return entry.second.account == account && entry.second.room == client.room;
            });
        client.account = account;
        client.profile = data;
        AdvanceProfile(data, m_worlds.at(client.room));
        // The game has the lists of what a new cycle resets, so it clears the flags and counts of a save
        // that comes from an older one.
        const auto& known = client.profile["save"];
        bool isMissed = !known.is_null() && known["cycle"] != data["save"]["cycle"];
        Send(client,
             { { "type", "PROFILE" }, { "save", data["save"] }, { "resumed", resumed }, { "missedCycle", isMissed } });
        SendNotice(client,
                   data["save"].is_null() ? "Signed in. Your first room slot will be linked." : "Player save linked.");
    } catch (const std::exception&) { SendNotice(client, "Player save unavailable. Your local slots are unchanged."); }
}

void Server::HandleProfile(Client& client, const std::string& type, const Json& packet) {
    auto now = Now();
    if (type == "PROFILE_AUTH" && HasLogins() && client.account.empty()) {
        if (now < client.nextLoginMs)
            return;
        client.nextLoginMs = now + 2000;
        if (m_auth.valid() || now < m_nextAuthMs) {
            SendNotice(client, "Login busy. Try again in a few seconds.");
            return;
        }
        const auto& name = client.profileName;
        if (!packet.contains("password") || !packet["password"].is_string() || !packet.contains("register") ||
            !packet["register"].is_boolean() || name.size() > 48 || name.empty() ||
            name != client.state.value("name", std::string())) {
            SendNotice(client, "Check the Name field and reconnect before signing in.");
            return;
        }
        const auto& password = packet["password"].get_ref<const std::string&>();
        if (password.size() < 12 || password.size() > 128) {
            SendNotice(client, "Use a password of 12 to 128 bytes.");
            return;
        }
        m_authAccount = "direct:" + name;
        m_authSession = client.session;
        m_authClient = client.id;
        m_nextAuthMs = now + 500;
        // One bounded worker. Password hashing must never stall the room clock.
        m_auth = std::async(std::launch::async, Authenticate, ProfilePath(client, m_authAccount), password,
                            packet["register"].get<bool>());
    } else if (type == "PROFILE_SAVE" && !client.account.empty() && now >= client.nextSaveMs) {
        client.nextSaveMs = now + 500;
        if (!packet.contains("save") || !PlayerSave::Valid(packet["save"]))
            return;
        const auto& save = packet["save"];
        const auto& old = client.profile["save"];
        if (save["cycle"] != m_worlds.at(client.room).cycle ||
            (!old.is_null() && (save["slot"] != old["slot"] || save["name"] != old["name"])))
            return;
        auto data = client.profile;
        AdvanceProfile(data, m_worlds.at(client.room));
        data["save"] = save;
        if (data != client.profile &&
            !Store(ProfilePath(client, client.account), data, old.is_null() ? Json(nullptr) : client.profile)) {
            SendNotice(client, "Could not write player save. Will retry.");
            return;
        }
        client.profile = std::move(data);
        Send(client, { { "type", "PROFILE_SAVED" }, { "save", save } });
    }
}

void Server::PollProfiles() {
    if (!m_profiles)
        return;
    const auto now = Now();
    if (!m_resume.empty() && now >= m_nextResumeSweep) {
        m_nextResumeSweep = now + 1000;
        std::erase_if(m_resume, [now](const auto& pair) { return pair.second.expires <= now; });
    }
    if (!m_auth.valid() || m_auth.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    bool ok = false;
    try {
        ok = m_auth.get();
    } catch (const std::exception&) { Log("MMOnlineServer: could not open a profile\n"); }
    auto it = m_clients.find(m_authClient);
    if (it == m_clients.end() || !it->second->Connected() || it->second->session != m_authSession)
        return;
    if (ok)
        OpenProfile(*it->second, m_authAccount);
    else
        SendNotice(*it->second, "Sign-in failed. Check your name and password or use /register for a new account.");
}
} // namespace MMOnline
