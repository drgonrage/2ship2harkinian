#pragma once

struct Actor;
#ifdef __cplusplus
#include <nlohmann/json_fwd.hpp>
#include "z64math.h"

struct MMOnlineClientState;

namespace EnvironmentSync {
void RegisterHooks();
void Disconnect();
void Update();
void Before(Actor* actor);
void After(Actor* actor);
bool GuardLocked(Actor* actor);
// The moving part of a temple that this player stands on, and the place on it.
void AddRide(nlohmann::json& payload);
void ReadRide(const nlohmann::json& payload, MMOnlineClientState& client);
// Keeps another player on the same place of that part. `from` is where the puppet was shown.
Vec3f PlaceRider(MMOnlineClientState& client, const Vec3f& from, const Vec3f& pos);
// True for a gold Skulltula. With `dies` it dies here too, by its own code, and
// leaves its token.
bool KillSpider(Actor* actor, bool dies);
void AddToPayload(nlohmann::json& payload);
void ReadSnapshot(const nlohmann::json& rows, unsigned sender);
void ReadEvent(const nlohmann::json& row, unsigned sender);
} // namespace EnvironmentSync

extern "C" {
#endif
struct Player;
struct Player* MMOnline_MarchLeader(struct Player* local);
int MMOnline_FollowsFlock(struct Actor* actor);
int MMOnline_TakeSignCut(struct Actor* actor);
int MMOnline_SignPlayerNear(struct Actor* actor);
#ifdef __cplusplus
}
#endif
