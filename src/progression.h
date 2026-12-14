// SPDX-License-Identifier: MIT
// Pure C++20 Mission Lifecycle, Dependency / Unlock Chain, and World Vehicle index.
// Solves the gap where locked ("yet to unlock") missions were hidden and accepted
// ("picked up") missions were visually conflated with unaccepted tasks.
#pragma once

#include "types.h"

#include <string>
#include <unordered_map>
#include <vector>

enum class MissionLifecycle {
    Tracked,           // Active & currently tracked on HUD
    PickedUp,          // Accepted / started in SaveState::active (in-progress, even if untracked)
    ContractReady,     // Unlocked contract: startable anywhere from map menu (no giver needed)
    AvailableAtGiver,  // Unlocked world task: requires visiting taskGiverZone first
    Locked,            // Blocked by >= 1 unfinished prerequisite quest ("Yet to Unlock")
    Completed,         // Finished in SaveState::finished
};

struct BlockerInfo {
    std::string questId;
    std::string title;
    std::string mapName;  // non-empty when blocker lives on a sibling map
    bool finished = false;
};

struct MissionBoardEntry {
    std::string questId;
    std::string title;
    std::string kind;      // "contract", "task", "contest"
    std::string employer;
    std::string infraTag;  // "BRIDGE", "ROADBLOCK", "UNLOCKS GARAGE", etc.
    MissionLifecycle lifecycle = MissionLifecycle::AvailableAtGiver;

    bool discoveredOnMap = false;  // for world tasks: whether giver was discovered
    std::string giverZoneId;
    std::string giverZoneName;
    float nearestDistMeters = 1e30f;
    bool hasAnchor = false;
    float anchorX = 0.0f;
    float anchorZ = 0.0f;

    // Live progress for Tracked / PickedUp missions
    int unitsDelivered = 0;
    int unitsRequired = 0;
    int totalRemainingSlots = 0;
    bool hasLogs = false;
    std::string progressSummary;

    // Prerequisite ("Yet to Unlock") details
    int blockersDone = 0;
    int blockersTotal = 0;
    std::vector<BlockerInfo> missingBlockers;

    // Reverse dependency DAG: what completing this mission unlocks!
    int directUnlocksQuests = 0;
    int transitiveUnlocksQuests = 0;
    std::vector<std::string> unlockedQuestTitles;
    std::vector<std::string> unlockedFacilityLabels;  // e.g. "Factory Loading (Supply)"

    int rewardMoney = 0;
    int rewardExp = 0;
};

struct WorldVehicleEntry {
    std::string id;
    std::string displayName;
    std::string kind;       // "truck", "fuel_trailer", "service_trailer", "trailer"
    std::string task;       // non-empty when tied to a task/rescue objective
    std::string levelId;    // map the vehicle sits on; lets cross-map trailer tasks resolve
    float x = 0.0f;
    float z = 0.0f;
    float distMeters = 0.0f;
    float fuelLitres = 0.0f;
    std::string linkedObj;  // non-empty when tied to a mission/contract objective
    std::vector<std::string> cargo;  // pre-loaded packed cargo IDs spawned on this trailer/truck
};

struct MapProgressionSummary {
    int trackedOrPickedUpCount = 0;
    int readyContractsCount = 0;
    int availableTasksCount = 0;
    int lockedCount = 0;
    int completedCount = 0;

    std::vector<MissionBoardEntry> missions;   // Sorted: Tracked -> PickedUp -> Ready -> AtGiver -> Locked
    std::vector<WorldVehicleEntry> vehicles;   // Sorted by distance from player
};

const char* LifecycleBadgeText(MissionLifecycle lc, bool discoveredOnMap = true);

// Build full mission lifecycle + prerequisite/unlock chain summary for `level`.
MapProgressionSummary BuildMapProgression(const LevelInfo& level, const GameState& gs,
                                          const SaveState& save, const StringTable& strings,
                                          const std::vector<LevelInfo>& siblings = {},
                                          const std::vector<WorldVehicleEntry>* rawVehicles = nullptr);

// True if a world vehicle carries refuelable fuel (fuel tankers & maintenance trailers, excluding water tanks).
bool IsRefuelableWorldVehicle(const WorldVehicleEntry& v);

// True if a world vehicle is a water tanker trailer/semi (distinct from fuel tankers).
bool IsWaterTankVehicle(const WorldVehicleEntry& v);

// True if a world vehicle is a free, non-mission cargo trailer (excludes fuel/oil tankers,
// water tankers, service/radar/generator/farming/scout/mission-bound trailers, and log carriers
// unless `needLogs` is true).
bool IsUsableFreeCargoTrailer(const WorldVehicleEntry& v, bool needLogs = false);

// True if a world trailer/vehicle is spawned free (not tied to a mission/task) with packed cargo.
bool IsFreePreloadedTrailer(const WorldVehicleEntry& v);

// Count units of `cargoId` pre-loaded on a world vehicle/trailer.
int PreloadedCargoCount(const WorldVehicleEntry& v, const std::string& cargoId);

// Concise HUD-friendly label for a world cargo trailer (e.g. "Sideboard Semi", "Flatbed Trailer").
std::string ShortTrailerLabel(const WorldVehicleEntry& v);

// Human-readable summary of packed cargo on a trailer (e.g. "2x Concrete Blocks, 1x Metal Beams").
std::string FormatTrailerCargoSummary(const WorldVehicleEntry& v, const StringTable& strings);

// True if a world vehicle has a real fuel tank worth displaying on the Vehicle Board
// (trucks, fuel trailers, and maintenance trailers — excludes bare flatbed/sideboard/log trailers).
bool HasFuelTankDisplay(const WorldVehicleEntry& v);

// Short HUD-friendly label for a refuelable world trailer (e.g. "Fuel Trailer", "Scout Fuel Trailer").
std::string RefuelableVehicleLabel(const WorldVehicleEntry& v);

// Parse data/roads/trucks.json text into per-level WorldVehicleEntry lists.
bool LoadWorldVehiclesJson(const std::string& jsonText,
                           std::unordered_map<std::string, std::vector<WorldVehicleEntry>>& out);
