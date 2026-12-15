// SPDX-License-Identifier: MIT
// Pure C++20 unified loader for level JSON, quests, contracts, road grids, and world vehicles.
#pragma once

#include "json.hpp"
#include "progression.h"
#include "road_graph.h"
#include "types.h"

#include <string>
#include <unordered_map>
#include <vector>

// Read an entire file at a UTF-8 path into a string (returns empty string on failure).
std::string ReadFileTextUtf8(const std::string& pathUtf8);

// Parse a single quest object from JSON (strictly type-checked, never throws).
Quest ParseQuest(const nlohmann::json& j);

// Load levels/<levelId>.json, optional contracts/<region>.json, and optional roads/<levelId>.rnav
// into `out`, populating zoneIndex, questIndex, and Zone::typeMask. Never throws.
bool LoadLevelJsonInfo(LevelInfo& out, const std::string& levelId, const std::string& dataDirUtf8,
                       bool loadRoadGrid = false, std::string* errOut = nullptr);

// Load <dataDirUtf8>/roads/trucks.json into per-level WorldVehicleEntry lists. Never throws.
// Note: raw JSON text parsing remains LoadWorldVehiclesJson(jsonText, out) in progression.h.
bool LoadWorldVehiclesFromDataDir(
    const std::string& dataDirUtf8,
    std::unordered_map<std::string, std::vector<WorldVehicleEntry>>& out,
    std::string* errOut = nullptr);
