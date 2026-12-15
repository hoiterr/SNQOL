// SPDX-License-Identifier: MIT
// Pure C++20 Next-Gen Co-Pilot Advisors:
//   1. "Repair Bridge First" Advisor (EvaluateBridgeFirstAdvice)
//   2. Route Terrain Hazard Scanner (AnalyzeRouteHazards)
//   3. Smart Recovery / Fuel / Damage Advisor (EvaluateRecoveryAdvice)
// Zero Win32 and zero ImGui dependencies so this module plugs cleanly into
// both logistics and UI layers as well as standalone offline verification tools.
#pragma once

#include "logistics.h"
#include "progression.h"
#include "road_graph.h"
#include "types.h"

#include <cstdint>
#include <string>
#include <vector>

struct BridgeFirstAdvice {
    bool active = false;
    std::string blockerQuestId;
    std::string blockerTitle;
    std::string infraTag;  // "BRIDGE" / "ROADBLOCK"
    float blockedRouteMeters = 0.0f;
    float unblockedRouteMeters = 0.0f;
    float detourSavedMeters = 0.0f;
    bool questUnblocked = false;
    std::string missingPrereqTitle;
    std::vector<std::string> neededCargos;  // e.g. "2x Wooden Planks", "1x Metal Beams"
    int totalSlots = 0;
    std::string bundleKey;  // quest ID / TripSuggestion::key so Alt+B can bundle it
    float blockerX = 0.0f;
    float blockerZ = 0.0f;
    std::string headline;   // e.g. "Fix Wooden Bridge first · saves 858m"
};

enum class HazardKind : uint8_t {
    DeepMud = 0,
    DeepWater,
    SteepSlope,
    HeavySnow,
};

struct RouteHazardPoint {
    HazardKind kind = HazardKind::DeepMud;
    float x = 0.0f;
    float z = 0.0f;
    float distAlongRouteMeters = 0.0f;
    float severity = 0.0f;  // 0..1
    float spanMeters = 0.0f;
};

struct RouteHazardSummary {
    bool valid = false;
    std::vector<RouteHazardPoint> hazards;  // clustered contiguous hazard runs ahead of truck (max 6)
    bool hasMud = false;
    bool hasWater = false;
    bool hasSlope = false;
    bool hasSnow = false;
    float nearestHazardMeters = -1.0f;
    HazardKind nearestKind = HazardKind::DeepMud;
    float worstCost = 0.0f;
    std::string prepTag;      // e.g. "DEEP MUD 180m", "HEAVY OFFROAD 240m", "CLEAN ROAD"
    std::string adviceBadge;  // e.g. "MUD / WINCH", "WATER / SNORKEL", "STEEP GRADE"
};

struct RecoveryAdvice {
    enum class Severity : uint8_t {
        None = 0,
        Caution,
        Critical,
    };
    enum class NeedKind : uint8_t {
        None = 0,
        Fuel,
        Repair,
        Submerged,
        LowFuelForRoute,
    };

    bool active = false;
    Severity severity = Severity::None;
    NeedKind need = NeedKind::None;
    std::string reason;      // e.g. "ENGINE SUBMERGED", "DAMAGED RIG (34%)", "LOW FUEL (22%)"
    std::string targetName;  // nearest unlocked Garage, Fuel Station, Fuel Semi, or Service/Maint Trailer
    float targetX = 0.0f;
    float targetZ = 0.0f;
    float roadDistMeters = 0.0f;
    float relAngleRad = 0.0f;
    bool isFreeTrailer = false;
};

struct CoPilotAdvisoryBundle {
    BridgeFirstAdvice bridgeFirst;
    RouteHazardSummary routeHazards;
    RecoveryAdvice recovery;

    bool HasAnyActive() const noexcept {
        return bridgeFirst.active || recovery.active ||
               (routeHazards.valid && !routeHazards.hazards.empty());
    }
};

// Advisor 1: Detect when an unfinished bridge or roadblock causes a significant detour
// (>= cfg.bridgeFirstDetourMeters) along the active route plan, compute exact single-blocker
// detour savings, resolve required repair cargo & prerequisite blockers, and produce a bundle key.
BridgeFirstAdvice EvaluateBridgeFirstAdvice(
    const LevelInfo& level, const GameState& gs, const SaveState& save, const Config& cfg,
    const StringTable& strings, const RoutePlan& route, uint64_t clearedBlockerMask = 0ULL,
    const std::vector<TripSuggestion>* quickWins = nullptr,
    const std::vector<LevelInfo>* siblings = nullptr);

// Advisor 2: Scan a world-space polyline ahead of the player against the binary .rnav grid,
// clustering contiguous deep-mud, deep-water, heavy-snow, and steep-grade stretches into at most
// 6 crisp upcoming hazard markers with exact distance-along-route.
RouteHazardSummary AnalyzeRouteHazards(const std::vector<Vec2>& polyline, float playerX,
                                       float playerZ, bool hasPlayerPos, const RoadNavGrid& grid,
                                       uint64_t activeBlockerMask = 0ULL,
                                       uint64_t builtBlockerMask = 0ULL,
                                       bool isSnowMap = false);

// Convenience overload scanning all remaining uncompleted legs of a RoutePlan on `level`.
RouteHazardSummary AnalyzeRouteHazards(const LevelInfo& level, const GameState& gs,
                                       const RoutePlan& route,
                                       uint64_t activeBlockerMask = 0ULL,
                                       uint64_t builtBlockerMask = 0ULL);

// Advisor 3: Evaluate live rig telemetry (submersion, steaming, integrity, fuel & route range)
// and locate the genuinely closest road-reachable unlocked Garage, Fuel Station, or free
// Fuel / Maintenance / Service Trailer (strictly excluding water tankers and empty fuel trailers).
RecoveryAdvice EvaluateRecoveryAdvice(
    const LevelInfo& level, const GameState& gs, const SaveState& save, const Config& cfg,
    const StringTable& strings, const RoutePlan& route,
    const std::vector<WorldVehicleEntry>* worldVehicles = nullptr,
    uint64_t clearedBlockerMask = 0ULL, const std::vector<LevelInfo>* siblings = nullptr);

// Single entry point evaluating all three Co-Pilot Advisors into an aggregate bundle.
CoPilotAdvisoryBundle EvaluateCoPilotAdvisors(
    const LevelInfo& level, const GameState& gs, const SaveState& save, const Config& cfg,
    const StringTable& strings, const MapLogistics& logistics,
    const std::vector<WorldVehicleEntry>* worldVehicles = nullptr,
    const std::vector<LevelInfo>* siblings = nullptr);
