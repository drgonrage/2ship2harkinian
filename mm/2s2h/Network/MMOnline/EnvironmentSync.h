#pragma once

struct Actor;
#ifdef __cplusplus
#include <nlohmann/json_fwd.hpp>

namespace EnvironmentSync {
void RegisterHooks();
void Disconnect();
void Update();
void Before(Actor* actor);
void After(Actor* actor);
bool GuardLocked(Actor* actor);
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
