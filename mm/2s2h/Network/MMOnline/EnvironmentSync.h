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
void AddToPayload(nlohmann::json& payload);
void ReadSnapshot(const nlohmann::json& rows, unsigned sender);
void ReadEvent(const nlohmann::json& row, unsigned sender);
} // namespace EnvironmentSync

extern "C" {
#endif
int MMOnline_TakeSignCut(struct Actor* actor);
int MMOnline_SignPlayerNear(struct Actor* actor);
#ifdef __cplusplus
}
#endif
