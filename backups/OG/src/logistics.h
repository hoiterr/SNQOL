// SPDX-License-Identifier: MIT
// Spatial quest & cargo logistics engine (pure C++20, platform-independent).
#pragma once

#include "types.h"

#include <string>
#include <vector>

enum class QuestStatus {
    Tracked,
    Active,
    Contract,
    Discovered,
    Unaccepted,
};

struct PinCargoItem {
    std::string cargoId;
    std::string cargoName;
    int remaining = 0;
    int aim = 0;
    int slots = 1;  // per unit; -1 = log carrier
    int actionId = 0;
};

struct OpenPin {
    std::string questId;
    std::string questTitle;
    std::string questKind;
    std::string infraTag;
    QuestStatus status = QuestStatus::Unaccepted;
    std::string zoneId;
    std::string zoneName;
    std::string giverZoneId;
    float x = 0.0f;
    float z = 0.0f;
    float dist = 0.0f;
    float relAngleRad = 0.0f;  // 0 = ahead, +pi/2 = right, -pi/2 = left
    std::vector<PinCargoItem> cargos;
    int totalSlots = 0;
    bool hasLogs = false;
    std::string nonCargoSummary;
    bool sharesTrackedCargo = false;
    bool onRoute = false;
    float detourMeters = 0.0f;
    int rewardMoney = 0;
    int rewardExp = 0;
};

struct TrackedCargoRow {
    std::string cargoId;
    std::string cargoName;
    int cur = 0;
    int aim = 0;
    int slots = 1;  // per unit; -1 = log carrier
    bool hasLocalSource = false;
    bool sourceIsCraft = false;
    std::string craftRecipeHint;
    std::string sourceZoneId;
    std::string sourceZoneName;
    float sourceDist = 0.0f;
    float sourceRelAngle = 0.0f;
    int sourceStock = -1;  // -1 = unlimited
    std::string unlockQuestTitle;
    std::string remoteMapName;
    std::string remoteZoneName;
    bool hasGateway = false;
    std::string gatewayZoneName;
    float gatewayDist = 0.0f;
    float gatewayRelAngle = 0.0f;
    int otherJobsCount = 0;
    int otherJobsTotalNeeded = 0;
    int futureStageNeeded = 0;   // additional units needed in later stages / locked jobs on this map
    int regionFutureNeeded = 0;  // additional units needed on sibling maps in this region
};

struct TrackedJobSummary {
    bool hasTracked = false;
    bool onCurrentMap = false;
    std::string questId;
    std::string title;
    std::string kind;
    std::string infraTag;
    std::string mapId;
    std::string mapName;
    int stageIndex = 0;
    int stageCount = 0;
    int blockersDone = 0;
    int blockersTotal = 0;
    int totalRemainingSlots = 0;
    bool hasLogs = false;
    bool hasTargetZone = false;
    std::string targetZoneId;
    std::string targetZoneName;
    float targetDist = 0.0f;
    float targetRelAngle = 0.0f;
    std::vector<TrackedCargoRow> cargoRows;
    std::string fallbackSummary;
    std::vector<std::string> stageZoneIds;
};

struct WarehouseMatchJob {
    std::string questId;
    std::string questTitle;
    QuestStatus status = QuestStatus::Unaccepted;
    std::string cargoId;
    std::string cargoName;
    int countNeeded = 0;
    int slots = 1;
    std::string dropoffZoneName;
    float dropoffX = 0.0f;
    float dropoffZ = 0.0f;
    float dropoffDist = 0.0f;
    float dropoffRelAngle = 0.0f;
    bool onRoute = false;
};

struct FutureSupplyHint {
    std::string cargoId;
    std::string cargoName;
    int futureCount = 0;
    int jobCount = 0;
    int slots = 1;
};

struct WarehouseAlert {
    bool active = false;
    std::string zoneId;
    std::string zoneName;
    float dist = 0.0f;
    float relAngle = 0.0f;
    float x = 0.0f;
    float z = 0.0f;
    std::vector<std::string> suppliedCargoNames;
    std::vector<WarehouseMatchJob> matches;
    std::vector<FutureSupplyHint> futureNeeds;
};

struct GatewayNeed {
    std::string cargoId;
    std::string cargoName;
    int totalNeeded = 0;
    int jobCount = 0;
    int slots = 1;
    bool availableHere = false;
};

struct GatewayAlert {
    bool active = false;
    std::string zoneId;
    std::string gatewayZoneName;
    std::string destMapId;
    std::string destMapName;
    float dist = 0.0f;
    float relAngle = 0.0f;
    std::vector<GatewayNeed> needs;
};

struct CargoDemandRow {
    std::string cargoId;
    std::string cargoName;
    int totalNeeded = 0;
    int jobCount = 0;
    int trackedNeeded = 0;
    int futureStageNeeded = 0;   // later stages + locked quests on this map
    int regionFutureNeeded = 0;  // sibling maps in the same region
    int slots = 1;
    bool hasLocalSource = false;
    bool sourceIsCraft = false;
    std::string craftRecipeHint;
    std::string sourceZoneName;
    float sourceDist = 0.0f;
    int sourceStock = -1;
    std::string unlockQuestTitle;
    std::string remoteMapName;
    std::string remoteZoneName;
};

struct OpenQuestSummary {
    std::string questId;
    std::string title;
    std::string kind;
    std::string infraTag;
    QuestStatus status = QuestStatus::Unaccepted;
    std::string needsSummary;
    int totalSlots = 0;
    bool hasLogs = false;
    float minDist = 0.0f;
    float relAngle = 0.0f;
    int rewardMoney = 0;
    int rewardExp = 0;
    bool sharesTrackedCargo = false;
    bool onRoute = false;
};

enum class TripBadgeKind { GrabHere, SameCargo, QuickWin, OnRoute, Infra, Accept };

struct TripSuggestion {
    int rank = 0;  // 1..4
    std::string key;
    bool selected = false;
    std::string questId;
    std::string questTitle;
    std::string infraTag;
    QuestStatus status = QuestStatus::Unaccepted;
    TripBadgeKind badge = TripBadgeKind::QuickWin;

    bool hasPickup = false;
    std::string cargoId;
    std::string cargoName;
    int countNeeded = 0;
    int slots = 0;
    bool hasLogs = false;
    bool completesQuest = false;
    std::string pickupZoneId;
    std::string pickupZoneName;
    float pickupX = 0.0f;
    float pickupZ = 0.0f;
    float pickupDist = 0.0f;
    float pickupRelAngle = 0.0f;

    std::string dropoffZoneId;
    std::string dropoffZoneName;
    float dropoffX = 0.0f;
    float dropoffZ = 0.0f;
    float dropoffDist = 0.0f;
    float dropoffRelAngle = 0.0f;
    float haulDist = 0.0f;
    float totalTripMeters = 0.0f;

    bool onRoute = false;
    float detourMeters = 0.0f;
    bool sharesTrackedCargo = false;
    std::string actionHint;
    int score = 0;
};

enum class RouteStopKind { Pickup, Dropoff, Accept, Visit };

struct RouteStopItem {
    std::string cargoId;
    std::string cargoName;
    int count = 0;
    int slots = 0;
    bool hasLogs = false;
    std::string questId;
    std::string questTitle;
    bool isTracked = false;
    std::string note;  // e.g. "Accept task" or "Deliver truck"
};

struct RouteStop {
    int stepNumber = 0;  // 1..N
    RouteStopKind kind = RouteStopKind::Dropoff;
    bool completed = false;  // e.g. pickup zone already visited on this trip
    std::string zoneId;
    std::string zoneName;
    float x = 0.0f;
    float z = 0.0f;
    float distFromPrev = 0.0f;
    float distFromPlayer = 0.0f;
    float relAngleFromPlayer = 0.0f;
    int deltaSlots = 0;  // +slots on pickup, -slots on dropoff
    std::vector<RouteStopItem> items;
    std::string headline;  // e.g. "PICK UP @ Lumber Mill"
    std::string detail;    // e.g. "Planks x2 [2s] (Tracked) + x1 [1s] (Bridge)"
};

struct RoutePlan {
    bool active = false;       // true whenever at least 1 stop exists
    bool hasBundled = false;   // true when user selected >=1 suggestion or autoBundle added >=1
    bool autoBundled = false;
    int slotBudget = 4;        // 0 = unlimited
    int peakSlots = 0;
    int bundledJobCount = 0;
    float totalMeters = 0.0f;
    int activeStopIndex = -1;  // first uncompleted stop (0..stops.size()-1)
    std::vector<RouteStop> stops;
};

struct RoutePlannerState {
    std::string levelId;
    std::set<std::string> selectedKeys;        // TripSuggestion::key values toggled by Alt+1..4
    std::set<std::string> visitedPickupZones;  // pickup zoneIds auto-checked on arrival (<=40m)
    bool autoBundle = false;                   // toggled by Alt+A
    int slotBudget = 4;                        // 2 / 4 / 6 / 8 / 0 (unlimited), cycled by Alt+S
};

struct MapLogistics {
    TrackedJobSummary tracked;
    WarehouseAlert warehouseAlert;
    GatewayAlert gatewayAlert;
    RoutePlan route;
    std::vector<OpenPin> pins;
    std::vector<OpenPin> nearbyItems;
    std::vector<TripSuggestion> quickWins;
    std::vector<CargoDemandRow> cargoDemand;
    std::vector<OpenQuestSummary> allOpenQuests;
    float nearestFuelDist = 1e30f;
    float nearestGarageDist = 1e30f;
    bool hasSameCargoSource = false;
    float sameCargoSourceX = 0.0f;
    float sameCargoSourceZ = 0.0f;
    float sameCargoSourceDist = 1e30f;
    std::string sameCargoSourceLabel;
    int watchpointsDone = 0;
    int watchpointsTotal = 0;
    int upgradesDone = 0;
    int upgradesTotal = 0;
    int tasksDone = 0;
    int tasksTotal = 0;
    bool hasNearbyUpgrade = false;
    std::string nearbyUpgradeLabel;
    float nearbyUpgradeDist = 0.0f;
    float nearbyUpgradeAngle = 0.0f;
};

// Relative bearing from player heading: 0 = straight ahead, +pi/2 = right, -pi/2 = left.
float RelativeBearingRad(const GameState& gs, const Config& cfg, float dx, float dz);

// Match active save stage zones against dataset stages by overlap.
int MatchStage(const Quest& q, const std::vector<std::string>& zones);

// Build spatial quest, cargo, route-corridor, gateway, future-demand, and multi-stop
// route-optimization intelligence.
MapLogistics BuildMapLogistics(const LevelInfo& level, const GameState& gs, const SaveState& save,
                               const Config& cfg, const StringTable& strings,
                               const std::vector<LevelInfo>& siblings = {},
                               const RoutePlannerState* planner = nullptr);
