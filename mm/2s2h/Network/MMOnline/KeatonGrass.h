#pragma once

#include <cstdint>
#include <nlohmann/json.hpp>

namespace KeatonGrass {
void RegisterHooks();
void Disconnect();
void Update();
void AddToPayload(nlohmann::json& payload);
void ReadSnapshot(const nlohmann::json& patches, uint32_t sender);
void ReadHit(const nlohmann::json& payload, uint32_t sender);
} // namespace KeatonGrass
