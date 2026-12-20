// SPDX-License-Identifier: MIT
// Spatial quest & cargo logistics engine (pure C++20, platform-independent).
#pragma once

#include "progression.h"
#include "road_graph.h"
#include "types.h"

struct CoPilotAdvisoryBundle;

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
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

enum class TrackedRowKind { Cargo, Trailer, Repair, Visit };

struct TrackedCargoRow {
    TrackedRowKind kind = TrackedRowKind::Cargo;
    std::string cargoId;
    std::string truckId;
    std::string cargoName;
    std::string dropoffZoneId;
    std::string dropoffZoneName;
    int cur = 0;
    int aim = 0;
    int slots = 1;  // per unit; -1 = log carrier
    bool completed = false;
    bool hasLocalSource = false;
    bool sourceIsCraft = false;
    bool sourceIsWorldCargo = false;
    bool sourceIsPreloadedTrailer = false;
    std::string craftRecipeHint;
    std::vector<ZoneCargo> craftInputs;
    int craftOutCount = 1;
    std::string sourceZoneId;
    std::string sourceZoneName;
    float sourceX = 0.0f;
    float sourceZ = 0.0f;
    float sourceDist = 0.0f;
    float sourceRelAngle = 0.0f;
    int sourceStock = -1;  // -1 = unlimited
    std::string unlockQuestTitle;
    std::string remoteMapName;
    std::string remoteZoneName;
    bool hasGateway = false;
    std::string gatewayZoneId;
    std::string gatewayZoneName;
    float gatewayX = 0.0f;
    float gatewayZ = 0.0f;
    float gatewayDist = 0.0f;
    float gatewayRelAngle = 0.0f;
    int otherJobsCount = 0;
    int otherJobsTotalNeeded = 0;
    int futureStageNeeded = 0;   // additional units needed in later stages / locked jobs on this map
    int regionFutureNeeded = 0;  // additional units needed on sibling maps in this region
    int onTruckPacked = 0;       // units snapped into truck/trailer bed slots
    int onTruckLoose = 0;        // unpacked / overpacked / crane-held units near truck
    int actionId = 0;
    bool sourceIsStaged = false; // source is confirmed staged cargo at a map location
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
    int totalOnTruckUnits = 0;
    int totalOnTruckLoose = 0;
    bool hasLogs = false;
    int occupiedSlots = 0;         // bed + trailer slots currently occupied by carried cargo
    int truckCapacitySlots = 0;    // truck bed slot capacity
    int trailerCapacitySlots = 0;  // attached trailer slot capacity
    int capacitySlots = 0;         // truck + trailer slots known this frame
    int overpackSlots = 0;         // physical rig overload (occupiedSlots - capacitySlots)
    int runCount = 1;              // trips needed when overpack is not allowed
    bool capacityKnown = false;
    bool trailerAttached = false;
    bool cargoUnknown = false;
    bool lockedContractMismatch = false;
    std::string lockedContractTitle;
    bool readyNow = false;          // every remaining unit of this stage is on the truck
    std::string readyZoneName;      // where to deliver it
    float readyDist = 0.0f;
    bool hasTargetZone = false;
    std::string targetZoneId;
    std::string targetZoneName;
    float targetX = 0.0f;
    float targetZ = 0.0f;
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
    std::string viaDeeperMapName;  // non-empty when needed on a deeper map reached via this gateway
};

struct GatewayAlert {
    bool active = false;
    std::string zoneId;
    std::string gatewayZoneName;
    std::string destMapId;
    std::string destMapName;
    float x = 0.0f;
    float z = 0.0f;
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
    std::string futureStageZoneName;  // where that later demand is delivered
    int futureStageNumber = 0;        // 1-based stage of the earliest later delivery
    int regionFutureNeeded = 0;  // sibling maps in the same region
    std::string otherMapsSummary;  // e.g. "Island Lake 6, Drummond 5"
    int slots = 1;
    bool hasLocalSource = false;
    bool sourceIsCraft = false;
    std::string craftRecipeHint;
    std::string sourceZoneId;
    std::string sourceZoneName;
    float sourceX = 0.0f;
    float sourceZ = 0.0f;
    float sourceDist = 0.0f;
    int sourceStock = -1;
    int localSpawnUnits = 0;
    std::string localSpawnSummary;
    std::string unlockQuestTitle;
    std::string unlockZoneName;
    bool unlockBlocked = false;
    std::string remoteMapName;
    std::string remoteZoneName;
    int remoteStock = -1;
    bool hasRegionSpawn = false;
    int onTruck = 0;     // units already carried (packed + loose)
    int shortfall = 0;   // now + later demand still missing after onTruck
    bool covered = false;
};

// One stop's worth of loading: everything the player should take at a single zone to cover
// current and future demand, so the HUD answers "what do I pick up now" in one line.
enum class RouteItemAction : uint8_t { Deliver, StageNearby, RetrieveAndPack };

inline const char* RouteItemActionLabel(RouteItemAction action) noexcept {
    switch (action) {
        case RouteItemAction::StageNearby: return "Stage nearby";
        case RouteItemAction::RetrieveAndPack: return "Retrieve & pack";
        case RouteItemAction::Deliver: return "Deliver";
    }
    return "Deliver";
}

// One mission leg consuming crates from a LoadPlanItem ("Why am I loading X planks?").
struct LoadPlanAllocation {
    std::string questId;
    std::string questTitle;
    std::string dropoffZoneId;
    std::string dropoffZoneName;
    std::string stageLabel;  // "Open", "Stg 2", "Locked"
    std::string tripKey;     // matches TripSuggestion::key (questId + "\n" + cargoId)
    int count = 0;
    int slots = 0;
    float roadMeters = 0.0f;
    bool isTracked = false;
    bool isPreStage = false;
    bool isLocked = false;
    bool selected = false;
    RouteItemAction action = RouteItemAction::Deliver;
};

struct LoadPlanItem {
    std::string cargoId;
    std::string cargoName;
    int take = 0;
    int stock = -1;      // -1 = unlimited
    int slotsPerUnit = 1;
    bool forLater = false;
    std::vector<LoadPlanAllocation> allocations;
};

// Ranked candidate warehouse hub for Bulk Hauling mode (top 3 surfaced in F12 Route Builder).
struct BulkHubOption {
    std::string zoneId;
    std::string zoneName;
    float roadMeters = 0.0f;
    int fillableSlots = 0;
    int totalDemandSlots = 0;
    int openSlots = 0;
    int futureSlots = 0;
    int cargoTypes = 0;
    bool isActive = false;
    bool isOverride = false;
};

struct LoadPlan {
    bool valid = false;
    std::string zoneId;
    std::string zoneName;
    float zoneX = 0.0f;
    float zoneZ = 0.0f;
    float dist = 0.0f;
    int units = 0;
    int slots = 0;             // slots actually planned after the cap
    int requiredSlots = 0;     // slots the full demand needs, before the cap
    int slotBudget = 0;        // 0 = unlimited; mirrors RoutePlannerState::slotBudget (Alt+S)
    bool overCapacity = false; // requiredSlots > slotBudget: the truck alone cannot take it
    bool overpack = false;     // Alt+O: carry the excess loose on top instead of leaving it
    bool hasLogs = false;      // includes dedicated log-carrier loads (not counted in flatbed slots)
    bool needsLogTrailer = false;  // log-only bulk load: recommend nearest free log trailer/store
    std::string trailerName;   // nearest trailer / attach point when overCapacity or needsLogTrailer
    bool hasTrailerPos = false;
    float trailerX = 0.0f;
    float trailerZ = 0.0f;
    float trailerDist = 0.0f;
    std::vector<LoadPlanItem> items;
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

enum class TripBadgeKind { GrabHere, SameCargo, Onboard, QuickWin, OnRoute, Infra, Accept, Nearby };

struct PickupSpot {
    std::string zoneId;
    int count = 1;
};

struct TripSuggestion {
    int rank = 0;  // 1..4
    std::string key;
    bool selected = false;
    std::string questId;
    std::string questTitle;
    std::string infraTag;
    QuestStatus status = QuestStatus::Unaccepted;
    TripBadgeKind badge = TripBadgeKind::Nearby;

    bool hasPickup = false;
    bool pickupSpawnsOnAccept = false;
    bool isVehicleRecovery = false;
    bool isOnboardTopUp = false;    // carrying partial cargo; collect remaining units (up to capacity/overpack) before dropoff
    bool isSpawnPickup = false;     // pickup came from mission spawn/dropped spots (do not overwrite with warehouse)
    bool isWorldCargoPickup = false;
    bool isPreloadedTrailerPickup = false;
    bool isBulkPreStage = false;    // Bulk Hauling mode: future-stage / locked-quest pre-staging cargo
    bool isPreStage = false;        // future-stage cargo that must be staged nearby, not delivered
    bool isLocked = false;          // locked-quest pre-staging cargo
    bool isStagedRetrieval = false; // pickup is retrieving confirmed staged cargo
    bool fromBulkHub = false;       // pickup consolidated at the chosen single Bulk Hauling hub
    bool couldOverpackFull = false; // truncated by slotBudget without overpack; Alt+O would collect the full mission in 1 run
    int additionalSlots = 0;        // extra slots beyond already-carried cargo needed for this leg (for autoBundle budget)
    int stopCount = 1;  // total legs/stops including giver detour, pickups, and multi-visit chain
    std::string giverZoneId;
    std::string cargoId;
    std::string cargoName;
    int countNeeded = 0;
    int primaryPickupCount = 0;
    int slots = 0;
    bool hasLogs = false;
    bool completesQuest = false;
    std::string pickupZoneId;
    std::string pickupZoneName;
    std::string primaryPickupSpotName;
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
    std::vector<std::string> extraPickupZoneIds;
    std::vector<PickupSpot> extraPickupSpots;
    std::vector<std::string> extraVisitZoneIds;

    bool onRoute = false;
    float detourMeters = 0.0f;
    bool sharesTrackedCargo = false;
    bool samePickupWarehouse = false;
    bool sameDropoff = false;
    bool isBackhaul = false;
    bool clearsTrackedDetour = false;
    bool unlocksTrackedCargo = false;
    bool detouredBridge = false;
    std::string avoidedBlockerTitle;
    std::vector<Vec2> pickupRoadPoints;
    std::vector<Vec2> haulRoadPoints;
    std::string actionHint;
    int score = 0;
};

enum class RouteStopKind { Pickup, Dropoff, Accept, Visit };
enum class RouteCostBasis : uint8_t { Estimate, Road };

struct RouteStopItem {
    std::string cargoId;
    std::string cargoName;
    int count = 0;
    int baselineCarried = 0;
    int slots = 0;
    bool hasLogs = false;
    std::string questId;
    std::string questTitle;
    bool isTracked = false;
    std::string note;  // e.g. "Accept task" or "Deliver truck"
    int stageIndex = -1;
    int actionId = 0;
    bool isPreStage = false;
    bool isLocked = false;
    RouteItemAction action = RouteItemAction::Deliver;
};

struct RouteStop {
    int stepNumber = 0;  // 1..N
    RouteStopKind kind = RouteStopKind::Dropoff;
    bool completed = false;  // e.g. pickup zone already visited on this trip
    bool roadRouted = false;
    bool detouredAroundBlocker = false;
    RouteCostBasis legBasis = RouteCostBasis::Estimate;
    bool hasLegStart = false;
    float legStartX = 0.0f;
    float legStartZ = 0.0f;
    std::string avoidedBlockerTitle;
    bool crossedBuiltBridge = false;
    std::string crossedBuiltBridgeTitle;
    std::string visitKey;    // stable (zoneId|cargos) key so new jobs at same zone aren't skipped
    std::string zoneId;
    std::string zoneName;
    float x = 0.0f;
    float z = 0.0f;
    float distFromPrev = 0.0f;
    float distFromPlayer = 0.0f;
    float relAngleFromPlayer = 0.0f;
    int deltaSlots = 0;      // +slots on pickup, -slots on dropoff
    int overpackSlots = 0;   // slots beyond the slot budget carried loose on this leg
    int onTruckUnits = 0;
    int onTruckLooseUnits = 0;
    bool completedByManual = false;
    bool isCraft = false;
    bool isGateway = false;
    bool isWorldCargo = false;
    bool isPreloadedTrailer = false;
    bool tentative = false;  // later itinerary stop, replan if earlier state changes
    std::string craftRecipeHint;
    std::vector<Vec2> legPoints;  // road-following world polyline from prev stop/player -> this stop
    std::vector<RouteStopItem> items;
    std::string headline;  // e.g. "PICK UP @ Lumber Mill" or "CRAFT @ Steel Mill"
    std::string reason;    // why this stop exists: "load for <contract>" / "deliver for <contract>"
    std::string detail;    // e.g. "Planks x2 [2s] (Tracked) + x1 [1s] (Bridge)"
};

// A dropoff that the current load cannot satisfy: after earlier stops consume the carried
// units, the remaining demand needs a reload before it can be delivered.
struct ReloadHint {
    std::string zoneName;
    std::string cargoName;
    int count = 0;
};

struct RoutePlan {
    bool active = false;       // true whenever at least 1 stop exists
    bool hasBundled = false;   // true when user selected >=1 suggestion or autoBundle added >=1
    bool autoBundled = false;
    bool hasRoadDetour = false;
    std::string detourBlockerTitle;
    bool crossedBuiltBridge = false;
    std::string crossedBuiltBridgeTitle;
    int slotBudget = 4;        // 0 = unlimited
    int peakSlots = 0;
    int bundledJobCount = 0;
    float totalMeters = 0.0f;
    RouteCostBasis costBasis = RouteCostBasis::Estimate;
    bool roadBudgetExhausted = false;
    float savedMeters = 0.0f;   // estimated distance saved vs doing bundled legs separately
    bool lowFuelForRoute = false;
    bool autoSuggested = false;       // zero-planning next-job autopilot when nothing is tracked
    std::string autoSuggestedTitle;   // quest title for the auto-piloted next job
    int activeStopIndex = -1;   // first uncompleted stop (0..stops.size()-1)
    std::vector<RouteStop> stops;
    std::vector<ReloadHint> reloadNeeded;  // drops the carried load cannot cover
    int overpackCandidates = 0;       // jobs that fit only if the excess rides loose
    float overpackTripMeters = 0.0f;  // separate trips those jobs would otherwise cost
    bool locked = false;              // Alt+L: plan frozen, world scanning suppressed
    bool isOffRoute = false;
    float offRouteMeters = 0.0f;
    float backToRouteX = 0.0f;
    float backToRouteZ = 0.0f;
    bool capacityShrankWhileLocked = false;
    std::string capacityNotice;
    RouteMode routeMode = RouteMode::Mission;
    std::string bulkHubName;  // chosen single pickup hub name when routeMode == Hauling
};

// Clamps a dropoff's item counts to the units actually carried (consuming them from
// `carried` in route order). Returns false when nothing at this stop can be delivered;
// `shortfall` then receives the missing units per cargo id.
bool ClampDropoffToCarried(std::vector<RouteStopItem>& items,
                           std::unordered_map<std::string, int>& carried,
                           std::unordered_map<std::string, int>* shortfall);

struct RoutePlannerState {
    std::string levelId;
    // Constraint keys: exact "questId\ncargoId" scopes one cargo leg; wildcard "questId\n*"
    // scopes every cargo of that quest. Exclusions outrank selections and all auto-fill.
    std::set<std::string> selectedKeys;        // TripSuggestion::key values toggled by Alt+1..4
    std::set<std::string> visitedPickupKeys;   // RouteStop::visitKey auto-checked on dwell or Alt+N
    std::string dwellKey;                      // pickup visitKey currently dwelling at
    float dwellSeconds = 0.0f;                 // accumulated low-speed dwell time at pickup
    bool autoBundle = false;                   // toggled by Alt+A
    int slotBudget = 4;                        // 2 / 4 / 5 / 6 / 8 / 0 (unlimited), cycled by Alt+S
    bool slotBudgetManual = false;             // false = auto-adopt live rig capacity when known
    bool allowOverpack = false;                // Alt+O: bundle past the budget, excess rides loose
    bool locked = false;                       // Alt+L: freeze the plan snapshot
    RouteMode routeMode = RouteMode::Mission;  // Alt+K: Mission Completion vs Bulk Hauling
    int haulScope = 0;                         // 0 = Open+Future Stages, 1 = Open Only, 2 = Incl. Locked
    std::string bulkHubOverrideZoneId;         // Optional manual Bulk Hub override picked in F12
    std::set<std::string> excludedKeys;        // Legs unchecked in F12; excluded from every planner/filler
    uint64_t revision = 0;                     // bumped on hotkey/dwell/quest state mutations
};

// ---------------------------------------------------------------------------
// Campaign Horizon Plan: full future-aware forecast and mode-specific itinerary
// across the current map and its connected region siblings.
// ---------------------------------------------------------------------------
enum class HorizonNeedPhase : uint8_t {
    Now = 0,        // active/open current-stage work deliverable now
    NextStage = 1,  // immediate next stage of an active/open quest
    FutureStage = 2,// later stage of an unlocked/active/open quest
    Locked = 3,     // quest gated by unfinished prerequisites
};

struct HorizonCargoNeed {
    std::string questId;
    std::string questTitle;
    std::string questKind;
    std::string mapId;
    std::string mapName;
    std::string zoneId;
    std::string zoneName;
    std::string cargoId;
    std::string cargoName;
    int stageIndex = 0;
    int stageCount = 0;
    HorizonNeedPhase phase = HorizonNeedPhase::Now;
    int completedUnits = 0;
    int totalUnits = 0;
    int remainingUnits = 0;
    int slotsPerUnit = 1;
    int remainingSlots = 0;
    bool isLog = false;
    bool tracked = false;
    bool activeQuest = false;
    bool currentStage = false;
    bool needsAccept = false;
    bool needsGiver = false;
    bool sourceAvailableHere = false;
    bool sourceAvailableRegion = false;
    bool sourceLocked = false;
    bool needsCraft = false;
    std::string sourceUnlockQuestId;
    std::string sourceUnlockTitle;
    std::string craftZoneId;
    std::vector<ZoneCargo> craftInputs;
    int craftOutCount = 1;
    int actionId = 0;
    int mapHops = 0;
};

struct HorizonQuestForecast {
    std::string questId;
    std::string title;
    std::string kind;
    std::string infraTag;
    std::string employer;
    std::string region;
    MissionLifecycle lifecycle = MissionLifecycle::Locked;
    std::string giverZoneId;
    std::string giverZoneName;
    std::vector<std::string> mapIds;
    int stageIndex = 0;
    int stageCount = 0;
    int remainingStages = 0;
    int remainingCargoUnits = 0;
    int remainingSlots = 0;
    int remainingLogUnits = 0;
    bool tracked = false;
    bool active = false;
    bool locked = false;
    bool needsAccept = false;
    bool needsGiver = false;
    bool blocksTracked = false;
    bool unlocksTrackedCargo = false;
    bool unlocksGateway = false;
    bool unlocksTrailer = false;
    bool unlocksGarage = false;
    int dependencyDepth = 0;
    int priorityScore = 0;
    std::vector<std::string> missingBlockers;
    std::vector<HorizonCargoNeed> cargoNeeds;
};

struct HorizonMapForecast {
    std::string mapId;
    std::string mapName;
    bool isCurrent = false;
    bool reachable = false;
    int hops = 0;
    std::vector<std::string> gatewayZonePath;
    std::vector<std::string> gatewayMapPath;
    std::vector<std::string> lockedGatewayQuestIds;
    int cargoUnitsNow = 0;
    int cargoUnitsFuture = 0;
    int cargoUnitsLocked = 0;
    int cargoSlotsNow = 0;
    int cargoSlotsFuture = 0;
    int logUnitsNow = 0;
    int logUnitsFuture = 0;
    int openQuests = 0;
    int futureQuests = 0;
    int lockedQuests = 0;
    bool hasTrailerStore = false;
    std::string trailerStoreZoneId;
    std::string trailerStoreName;
    float trailerStoreX = 0.0f;
    float trailerStoreZ = 0.0f;
    std::string trailerStoreLockedByQuestId;
    bool hasGarage = false;
    bool hasFuel = false;
};

struct HorizonTripItem {
    std::string cargoId;
    std::string cargoName;
    int count = 0;
    int slotsPerUnit = 1;
    int slots = 0;
    bool isLog = false;
    HorizonNeedPhase phase = HorizonNeedPhase::Now;
    bool preStage = false;
    bool locked = false;
    bool tracked = false;
    bool needsAccept = false;
    bool needsGiver = false;
    bool isCraftInput = false;
    bool isStagedSource = false;  // retrieved from confirmed staged cargo at this location
    std::string craftTargetZoneId;
    std::string questId;
    std::string questTitle;
    std::string dropoffMapId;
    std::string dropoffZoneId;
    std::string dropoffZoneName;
    int stageIndex = 0;
    std::string note;
};

struct HorizonTripStop {
    RouteStopKind kind = RouteStopKind::Pickup;
    std::string mapId;
    std::string zoneId;
    std::string zoneName;
    float x = 0.0f;
    float z = 0.0f;
    bool isGateway = false;
    bool isCraft = false;
    bool needsTrailer = false;
    bool tentative = false;  // later stage/quest stop; replan if earlier state changes
    std::vector<HorizonTripItem> items;
    std::string reason;
};

struct HorizonTrip {
    int index = 0;
    std::string hubZoneId;
    std::string hubZoneName;
    std::string pickupMapId;
    std::string pickupMapName;
    float pickupX = 0.0f;
    float pickupZ = 0.0f;
    int capacitySlots = 0;
    int loadSlots = 0;
    int loadUnits = 0;
    int preStageUnits = 0;
    int lockedUnits = 0;
    bool hasLogs = false;
    bool needsTrailer = false;
    bool overCapacity = false;
    bool tentative = false;
    bool hasSecondPickup = false;
    std::string secondHubZoneId;
    std::string secondHubZoneName;
    float secondPickupX = 0.0f;
    float secondPickupZ = 0.0f;
    std::string trailerName;
    bool hasTrailerPos = false;
    float trailerX = 0.0f;
    float trailerZ = 0.0f;
    float trailerDist = 0.0f;
    std::string targetMapId;
    std::vector<std::string> gatewayPath;
    std::vector<HorizonTripItem> load;
    std::vector<HorizonTripStop> stops;
    float estimatedMeters = 0.0f;
    // True when any leg fell back to straight-line / cross-map cost instead of a road route.
    bool estimatedMetersIsEstimate = true;
    std::string summary;
};

struct HorizonUnlockStep {
    std::string questId;
    std::string questTitle;
    std::string reason;
    std::string cargoId;
    std::string forQuestId;
    int depth = 0;
    bool trackedNeed = false;
    bool openNow = false;
};

struct CampaignShortfall {
    std::string questId;
    std::string cargoId;
    std::string mapId;
    std::string zoneId;
    int missingUnits = 0;
    std::string reason;
};

struct CampaignHorizonPlan {
    bool valid = false;
    RouteMode mode = RouteMode::Mission;
    int haulScope = 0;
    std::string currentMapId;
    std::string currentMapName;
    int capacitySlots = 0;
    int freeSlots = 0;
    bool capacityKnown = false;
    std::vector<HorizonMapForecast> maps;
    std::vector<HorizonQuestForecast> quests;
    // Ordered rest-of-itinerary across all stages/quests: trips[0] is the concrete current
    // trip (tentative=false); later trips and their stops carry tentative=true until replanned.
    std::vector<HorizonTrip> trips;
    std::vector<HorizonUnlockStep> unlockSteps;
    std::vector<BulkHubOption> hubOptions;
    int totalRemainingCargoUnits = 0;
    int totalRemainingSlots = 0;
    int totalRemainingLogUnits = 0;
    int totalNowUnits = 0;
    int totalFutureUnits = 0;
    int totalLockedUnits = 0;
    bool needsTrailer = false;
    // True when every in-scope demand was planned. False when a quest/stage cannot be
    // completed or haul demand has unserved cargo; see shortfalls/unservedCargoUnits.
    bool coverageComplete = true;
    bool truncated = false;
    int unservedCargoUnits = 0;
    // Solver work/status: deterministic node count, budget cut-off, and trip lower bound.
    int searchNodesExpanded = 0;
    int searchNodeBudget = 0;
    bool searchBudgetHit = false;
    bool provenOptimal = false;
    int objectiveLowerBoundTrips = 0;
    double searchMs = 0.0;
    bool roadBudgetExhausted = false;
    bool estimatedMetersIsEstimate = true;
    std::vector<CampaignShortfall> shortfalls;
    std::string trailerReason;
    std::string trailerMapId;
    std::string trailerZoneId;
    std::string trailerName;
    float trailerX = 0.0f;
    float trailerZ = 0.0f;
    float trailerDist = 0.0f;
    std::string summary;
};

// Per-build phase timings (milliseconds) for profiling and budget tests.
struct LogisticsBuildTimings {
    double totalMs = 0.0;
    double supplyMs = 0.0;
    double onboardTrackedMs = 0.0;
    double campaignMs = 0.0;
    double campaignForecastMs = 0.0;
    double campaignPlanMs = 0.0;
    double opportunitiesMs = 0.0;
    double routeMs = 0.0;
    double afterDropMs = 0.0;
    double progressionMs = 0.0;
};

// Reconciled staged-cargo stock (map + location + cargo + quantity). `reserved` is debited by
// the current plan exactly once; stale/uncertain/unrecoverable/infeasible records never yield
// available stock.
struct StagedCargoRecord {
    std::string mapId;
    std::string locationId;
    std::string lotId;
    std::string locationName;
    std::string cargoId;
    std::string cargoName;
    int quantity = 0;
    int reserved = 0;
    float x = 0.0f;
    float z = 0.0f;
    bool reachable = false;
    bool unloadReloadFeasible = false;
    bool recoverable = false;
    bool userConfirmed = false;
    bool uncertain = false;
    bool stale = false;
    uint64_t evidenceRevision = 0;

    bool Usable() const noexcept {
        return !stale && !uncertain && recoverable && reachable && unloadReloadFeasible &&
               quantity > 0;
    }
    int Available() const noexcept {
        return Usable() ? std::max(0, quantity - reserved) : 0;
    }
};

std::vector<StagedCargoRecord> ReconcileStagedCargo(
    const SaveState& save, const LevelInfo& level, const StringTable& strings,
    const std::vector<LevelInfo>& siblings = {});
// Pure evidence ingestion contract: normalizes a stable lot identity and marks an older
// record for the same lot cleared when its map/location/cargo changed. This is the single
// write path future UI/game producers should call before storing SaveState.stagedCargoEvidence.
bool UpsertStagedCargoEvidence(std::vector<StagedCargoEvidence>& evidence,
                               StagedCargoEvidence incoming);
// Pure retrieval sync contract: debits/clears staged evidence and adds the retrieved units
// to packed carried cargo so the ledger neither re-suggests the staged source nor credits
// them as delivered.
bool RecordStagedCargoRetrieval(std::vector<StagedCargoEvidence>& evidence,
                                std::unordered_map<std::string, CarriedCargo>& carriedCargos,
                                const std::string& mapId, const std::string& locationId,
                                const std::string& cargoId, int quantity, uint64_t revision);
bool ReserveStagedCargo(std::vector<StagedCargoRecord>& records, const std::string& mapId,
                        const std::string& locationId, const std::string& cargoId, int quantity);
void ReleaseStagedReservations(std::vector<StagedCargoRecord>& records);
bool StageTargetActiveAtArrival(const LevelInfo* level, const SaveState& save,
                                const std::string& questId, int stageIndex,
                                const std::string& stopZoneId = {},
                                const std::string& cargoId = {});
void RecheckRouteStopArrivalFlags(RouteStop& stop, const LevelInfo* level, const SaveState& save);

struct MapLogistics {
    TrackedJobSummary tracked;
    CampaignHorizonPlan campaign;
    LogisticsBuildTimings timings;
    WarehouseAlert warehouseAlert;
    GatewayAlert gatewayAlert;
    RoutePlan route;
    MapProgressionSummary progression;
    uint64_t clearedBlockerMask = 0ULL;  // Multi-stage / partially-delivered bridge clearance bits
    uint64_t activeBlockerMask = 0ULL;   // Precomputed unfinished blockers for O(1) minimap rendering
    uint64_t builtBlockerMask = 0ULL;    // Precomputed built/cleared blockers for O(1) minimap rendering
    // True while cargo is physically on/near the truck: unrelated pickup suggestions are
    // suppressed so the HUD only pushes delivery of what is already loaded.
    bool onboardHold = false;
    int onboardUnits = 0;
    std::string onboardSummary;
    std::vector<OpenPin> pins;
    std::vector<OpenPin> nearbyItems;
    std::vector<TripSuggestion> quickWins;
    std::vector<CargoDemandRow> cargoDemand;
    LoadPlan loadPlan;
    std::vector<BulkHubOption> bulkHubOptions;
    int otherReadyJobs = 0;  // other active jobs whose current stage is fully loaded
    std::vector<OpenQuestSummary> allOpenQuests;
    bool hasNearestFuel = false;
    bool nearestFuelIsTrailer = false;
    float nearestFuelX = 0.0f;
    float nearestFuelZ = 0.0f;
    float nearestFuelDist = 1e30f;
    float nearestFuelAngle = 0.0f;
    std::string nearestFuelLabel;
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
    float nearbyUpgradeX = 0.0f;
    float nearbyUpgradeZ = 0.0f;
    float nearbyUpgradeDist = 0.0f;
    float nearbyUpgradeAngle = 0.0f;
    bool hasNearbyWatchpoint = false;
    std::string nearbyWatchpointLabel;
    float nearbyWatchpointX = 0.0f;
    float nearbyWatchpointZ = 0.0f;
    float nearbyWatchpointDist = 0.0f;
    float nearbyWatchpointAngle = 0.0f;

    // Contextual "After Drop" next-step preview (only displayed within ~95m of the final dropoff).
    struct AfterDropPreview {
        bool valid = false;
        bool isNextStage = false;   // true = next stage of tracked multi-stage contract; false = nearest backhaul/next job
        float dropX = 0.0f;
        float dropZ = 0.0f;
        float dropDistMeters = 0.0f;  // live distance from player to the final dropoff
        bool hasNextPos = false;
        float nextX = 0.0f;
        float nextZ = 0.0f;
        float distFromDropMeters = 0.0f;  // distance from final dropoff to next pickup/zone
        float nextRelAngle = 0.0f;        // live bearing from player toward next action
        std::string summary;              // concise action label (without distance suffix)
        std::string questId;
    } afterDrop;
    std::vector<StagedCargoRecord> stagedCargo;
};

// Alt+L plan lock: a snapshot of the route/load plan/quick wins taken when the player has
// configured the trip. While locked the HUD serves this snapshot (distances/bearings still
// refresh) and suppresses warehouse/gateway/quest scanning; upgrades stay visible.
struct LockedPlan {
    bool valid = false;
    std::string levelId;
    std::string trackedQuestId;
    std::string trackedTitle;
    int lockCapacitySlots = 0;
    bool lockTrailerAttached = false;
    TrackedJobSummary tracked;
    RoutePlan route;
    LoadPlan loadPlan;
    std::vector<TripSuggestion> quickWins;
    std::vector<CargoDemandRow> cargoDemand;
};

LockedPlan CaptureLockedPlan(const MapLogistics& logi, const std::string& levelId);
// Serves the frozen plan but keeps step progress live: pickups, dropoffs, visits, and
// accept stops complete monotonically and activeStopIndex advances to the next unfinished stop.
void ApplyLockedPlan(MapLogistics& logi, const LockedPlan& locked, const SaveState& save,
                     const RoutePlannerState* planner, const LevelInfo* level = nullptr,
                     const StringTable* strings = nullptr, const GameState* gs = nullptr);

// Relative bearing from player heading: 0 = straight ahead, +pi/2 = right, -pi/2 = left.
float RelativeBearingRad(const GameState& gs, const Config& cfg, float dx, float dz);

// Match active save stage against dataset stages using ground-truth stageIndex when present,
// falling back to cargo/truck/visit/repair/zone overlap scoring.
int MatchStage(const Quest& q, const std::vector<std::string>& zones,
               const ObjectiveState* active = nullptr);

// Compute extra cleared blocker bits for multi-stage / multi-bridge quests where an
// individual bridge stage or zone delivery is already completed before the overall quest finishes.
uint64_t ComputePartialClearedBlockerMask(const LevelInfo& level, const SaveState& save);

// Build spatial quest, cargo, route-corridor, gateway, future-demand, and multi-stop
// route-optimization intelligence.
MapLogistics BuildMapLogistics(const LevelInfo& level, const GameState& gs, const SaveState& save,
                               const Config& cfg, const StringTable& strings,
                               const std::vector<LevelInfo>& siblings = {},
                               const RoutePlannerState* planner = nullptr,
                               const std::vector<WorldVehicleEntry>* worldVehicles = nullptr,
                               const std::vector<WorldVehicleEntry>* regionVehicles = nullptr);

// Ultra-lightweight O(N) per-frame refresh of relative compass bearings and close-range
// distances on a previously computed MapLogistics snapshot so the HUD remains smooth at
// high frame rates while heavy cargo routing / pathfinding executes asynchronously.
void RefreshLogisticsSpatial(MapLogistics& logi, const GameState& gs, const Config& cfg);

// Build a minimal O(1) placeholder snapshot for frame 1 on a newly loaded level while the
// background logistics worker finishes its initial pass.
MapLogistics BuildMinimalLogistics(const LevelInfo* level, const SaveState& save,
                                   const StringTable& strings, const GameState* gs = nullptr);

// Infers how many units of each cargo sit on the truck. SnowRunner destroys the
// SpawnedCargoData when a unit is packed, so packed cargo leaves the level-wide world dict
// and never appears near the truck. Transitions of readable data are the only signal:
//   world count drops by N  -> N units packed onto the truck
//   world count rises by N  -> N units unpacked, but only back down to the level's opening
//                              stock: loading places spawn their pile when the truck arrives,
//                              which is indistinguishable from unpacking and must not clear
//                              cargo the player still carries (measured live).
//   delivered count rises M -> M units consumed from the truck
// State resets on level change, so a bad inference never outlives the map.
struct PackedCargoTracker {
    struct PendingDrop {
        int baseline = 0;  // count before the drop
        std::chrono::steady_clock::time_point since{};
    };
    std::string level;
    std::unordered_map<std::string, int> world;     // last observed level-wide counts
    std::unordered_map<std::string, int> baseline;  // level-wide counts when the level was first seen
    std::unordered_map<std::string, int> delivered;
    std::unordered_map<std::string, int> onTruck;
    // A drop only becomes "packed" after it persists; the live level dict oscillates by the
    // number of crates on the truck every ~0.6 s, which accumulated to on-truck=30.
    std::unordered_map<std::string, PendingDrop> pendingDrop;
    bool primed = false;
};

struct PackedCargoUpdate {
    bool changed = false;
    std::string detail;  // "CargoLogsLong:3, CargoBricks:1" or empty
};

// Cargo attached to the truck outside the bed (crane hook, winch) leaves
// levelSpawnedCargoById without entering a HUD bed slot, so it disappears from both
// sources. Infer it from the transition: a world-count drop while the truck is moving,
// minus units that were packed or delivered in the same tick. Held units expire and are
// cancelled when the object reappears in the world, gets packed, or is delivered.
struct HeldCargoTracker {
    std::unordered_map<std::string, int> prevWorld;
    std::unordered_map<std::string, int> prevPacked;
    std::unordered_map<std::string, int> prevDelivered;
    std::unordered_map<std::string, int> held;
    std::unordered_map<std::string, double> heldUntil;
    bool primed = false;

    // detail (optional) receives "+1 CargoX, -1 CargoY" transitions for logging.
    void Update(const std::unordered_map<std::string, int>& worldNow,
                const std::unordered_map<std::string, int>& packedNow,
                const std::unordered_map<std::string, int>& deliveredNow, float speedKmh,
                double nowSeconds, std::string* detail = nullptr);
    const std::unordered_map<std::string, int>& Held() const { return held; }
    void Reset();
};

// kPackedDropConfirmSeconds: how long a world-count drop must persist before it is counted
// as cargo packed onto the truck.
constexpr float kPackedDropConfirmSeconds = 2.5f;

// Extra slots the planner will bundle when overpacking is allowed: roughly two 2-slot units
// or four 1-slot units riding loose on the bed.
constexpr int kOverpackSlotAllowance = 4;

void ObservePackedCargo(PackedCargoTracker& tracker, const std::string& level,
                        const std::unordered_map<std::string, int>& world,
                        const std::unordered_map<std::string, int>& delivered,
                        PackedCargoUpdate* updateOut = nullptr,
                        std::chrono::steady_clock::time_point now =
                            std::chrono::steady_clock::now());

// Authoritatively syncs HUD-observed packed cargo counts onto the tracker and clears
// pending world-drop confirmation timers so ObservePackedCargo cannot double-count
// the same pack event 2.5 seconds later.
void SyncHudPackedCargo(PackedCargoTracker& tracker,
                        const std::unordered_map<std::string, int>& hudPacked);

// Immutable snapshot submitted to AsyncLogisticsQueue from the render/main thread.
struct AsyncLogisticsRequest {
    std::shared_ptr<const LevelInfo> level;
    GameState gs;
    std::shared_ptr<const SaveState> save;
    Config cfg;
    const StringTable* strings = nullptr;  // owned by DataManager; must outlive queue
    std::shared_ptr<const std::vector<LevelInfo>> siblings;
    RoutePlannerState planner;
    bool hasPlanner = false;
    const std::vector<WorldVehicleEntry>* worldVehicles = nullptr;
    std::shared_ptr<const std::vector<WorldVehicleEntry>> regionVehicles;
};

struct AsyncLogisticsResult {
    std::string levelId;
    uint64_t requestHash = 0;
    uint64_t generation = 0;
    uint64_t computeUs = 0;
    MapLogistics logistics;
    std::shared_ptr<const CoPilotAdvisoryBundle> advisories;
};

struct AsyncLogisticsStats {
    uint64_t submitted = 0;
    uint64_t completed = 0;
    uint64_t coalesced = 0;
    uint64_t skippedClean = 0;
    uint64_t lastComputeUs = 0;
};

// Coalescing, single-worker asynchronous processing queue for cargo pickup & route logistics.
// Prevents DXGI PresentHook / main-thread blocking on heavy pathfinding or large regional datasets.
class AsyncLogisticsQueue {
public:
    AsyncLogisticsQueue() = default;
    ~AsyncLogisticsQueue();

    AsyncLogisticsQueue(const AsyncLogisticsQueue&) = delete;
    AsyncLogisticsQueue& operator=(const AsyncLogisticsQueue&) = delete;

    void Start();
    void Stop();

    // Non-blocking submit from the render/main thread.
    // Returns true if a background recompute was queued, false if deduplicated (clean cache).
    bool Submit(AsyncLogisticsRequest req, bool force = false);

    // Non-blocking fetch of the latest completed logistics snapshot for levelId (or nullptr).
    std::shared_ptr<const AsyncLogisticsResult> GetLatest(const std::string& levelId) const;

    // Block until all pending work has completed (for deterministic tests / shutdown).
    void WaitIdle();

    // Invalidate deduplication state (e.g. after level unload or config reload).
    void Reset();

    AsyncLogisticsStats GetStats() const;

    static uint64_t ComputeRequestHash(const AsyncLogisticsRequest& req);

private:
    void WorkerLoop();

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::condition_variable idleCv_;
    std::thread worker_;
    bool running_ = false;
    bool stopping_ = false;
    bool busy_ = false;
    bool hasPending_ = false;
    AsyncLogisticsRequest pending_{};
    uint64_t pendingHash_ = 0;
    bool hasSubmitted_ = false;
    uint64_t lastSubmittedHash_ = 0;
    std::string lastSubmittedLevel_;
    uint64_t generation_ = 0;
    uint64_t resetEpoch_ = 0;
    std::shared_ptr<const AsyncLogisticsResult> latest_;
    AsyncLogisticsStats stats_{};
};
