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
// The aliens attack the ranch in the game of this player.
bool DefendsRanch();
// They do in the game of another player at the ranch, but not here. This player must not run the room then.
bool FollowsInvasion();
} // namespace EnvironmentSync

extern "C" {
#endif
struct Player;
struct Player* MMOnline_MarchLeader(struct Player* local);
// Success (1), failure (2), wait for the room master (-1), or make the decision locally (0).
int MMOnline_RanchResult(struct Actor* actor);
void MMOnline_SendRanchResult(struct Actor* actor, int result);
int MMOnline_AlienRecordsKill(void);
int MMOnline_AlienCanRespawn(struct Actor* actor);
// The time of day for the invasion: a smooth copy of the server's clock, the same for every player.
// Without a server it is the clock of the game.
int MMOnline_InvasionTime(void);
// A player who comes to the ranch late has old spawn times. True when another player is there to ask.
int MMOnline_StartInvasionWait(void);
int MMOnline_WaitsForInvasion(void);
// The spawn times are here (1), wait (0), or nobody defends the ranch (-1).
int MMOnline_PollInvasionWait(void);
int MMOnline_FollowsFlock(struct Actor* actor);
int MMOnline_TakeSignCut(struct Actor* actor);
int MMOnline_SignPlayerNear(struct Actor* actor);
#ifdef __cplusplus
}
#endif
