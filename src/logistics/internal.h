// SPDX-License-Identifier: MIT
// Internal shared context, intermediate tables, and helpers for the src/logistics/ pipeline.
#pragma once

#include "../logistics.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace logistics_detail {

constexpr float kDegToRad = 0.01745329252f;

inline std::string LowerAscii(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

inline std::string UpperAscii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        out[i] = static_cast<char>((c >= 'a' && c <= 'z') ? (c - 32) : c);
    }
    return out;
}

inline bool HasType(const Zone& z, const char* type) {
    return std::find(z.types.begin(), z.types.end(), type) != z.types.end();
}

inline bool HasZoneBit(const Zone& z, uint32_t bit, const char* fallbackName) {
    if (z.typeMask != 0) return (z.typeMask & bit) != 0;
    return HasType(z, fallbackName);
}

inline float Dist2D(float dx, float dz) { return std::sqrt(dx * dx + dz * dz); }

// Precomputed player heading frame: computes atan2/cos/sin ONCE per frame or tick
// instead of repeating 3 transcendentals for every pin, zone, and route stop.
struct HeadingFrame {
    bool valid = false;
    float c = 1.0f;
    float s = 0.0f;
    float mirrorX = 1.0f;

    static HeadingFrame From(const GameState& gs, const Config& cfg) noexcept {
        HeadingFrame f;
        f.valid = gs.valid;
        if (!gs.valid) return f;
        f.mirrorX = cfg.mirrorMapX ? -1.0f : 1.0f;
        const float ang =
            std::atan2(gs.forward.x, -gs.forward.z) + cfg.headingOffsetDeg * kDegToRad;
        f.c = std::cos(ang);
        f.s = std::sin(ang);
        return f;
    }

    float BearingRad(float dx, float dz) const noexcept {
        if (!valid) return 0.0f;
        const float sx = mirrorX * (c * dx + s * dz);
        const float sy = -s * dx + c * dz;
        if (std::fabs(sx) < 1e-4f && std::fabs(sy) < 1e-4f) return 0.0f;
        return std::atan2(sx, -sy);
    }
};

inline bool QuestBlocked(const Quest& q, const SaveState& save) {
    for (const std::string& b : q.blockers) {
        if (!save.HasFinishedQuest(b)) return true;
    }
    return false;
}

inline int LookupZoneStock(const SaveState& save, const std::string& levelId,
                           const std::string& zoneName, const std::string& cargoId,
                           int defaultCount) {
    const std::string key = levelId + " || " + zoneName;
    const auto& stockMap = save.CargoStock();
    if (const auto it = stockMap.find(key); it != stockMap.end()) {
        if (const auto cit = it->second.find(cargoId); cit != it->second.end()) {
            return cit->second;
        }
    }
    return defaultCount;
}

inline std::string FormatCraftHint(const CraftRecipe& cr, const StringTable& strings) {
    std::string out;
    for (size_t i = 0; i < cr.inputs.size(); ++i) {
        if (i > 0) out += " + ";
        out += std::to_string(cr.inputs[i].count) + "x " + strings.CargoName(cr.inputs[i].cargo);
    }
    return out.empty() ? std::string{} : ("needs " + out);
}

inline std::string FormatShortCargos(const std::vector<PinCargoItem>& cargos,
                                     const std::string& nonCargoSummary) {
    std::string out;
    for (size_t i = 0; i < cargos.size(); ++i) {
        if (!out.empty()) out += ", ";
        out += cargos[i].cargoName;
        if (cargos[i].remaining > 0) {
            out += " x" + std::to_string(cargos[i].remaining);
        }
    }
    if (out.empty()) return nonCargoSummary;
    if (!nonCargoSummary.empty()) {
        out += " | " + nonCargoSummary;
    }
    return out;
}

inline std::string FormatTruckDelivery(const std::string& truckId) {
    std::string pretty = PrettifyName(truckId);
    if (pretty.empty() || pretty == "Dropped" || pretty == "Fragile" || pretty == "Sideboard" ||
        pretty == "Rig" || pretty == "Ecogroup" || pretty == "Service") {
        return "Deliver Vehicle (" + (pretty.empty() ? truckId : pretty) + ")";
    }
    return "Deliver " + pretty;
}

inline void AccumulateSlotTotals(int count, int slotSize, int& totalSlots, bool& hasLogs) {
    if (count <= 0) return;
    if (slotSize < 0) {
        hasLogs = true;
    } else {
        totalSlots += count * slotSize;
    }
}

inline int LogTrunksPerLoadFor(const std::string& cid) {
    if (cid == "CargoLogsShort" || cid == "CargoLogsMedium" || cid == "CargoLogsLong" ||
        cid == "CargoLogsMedium_Burnt") {
        return 3;
    }
    return 1;
}

struct LocalSource {
    const Zone* zone = nullptr;
    std::string zoneDisplayName;
    bool isCraft = false;
    int stock = -1;
    float dist = 1e30f;
    float relAngle = 0.0f;
    std::string craftHint;
    std::vector<ZoneCargo> craftInputs;
    int craftOutCount = 1;
    bool isStaged = false;
    std::string stagedLocationId;
};

struct EffectiveLevelSources {
    std::unordered_map<std::string, LocalSource> best;
    std::unordered_map<std::string, std::vector<LocalSource>> all;
    std::set<std::string> availableCargos;
    std::unordered_map<std::string, std::string> unlockableBy;                 // cargoId -> questTitle
    std::unordered_map<std::string, std::string> unlockableQuestIdByCargo;     // cargoId -> questId
    std::unordered_map<std::string, std::string> unlockableZoneByCargo;        // cargoId -> zoneName
    std::unordered_map<std::string, std::string> blockedUnlockableBy;          // cargoId -> questTitle
    std::unordered_map<std::string, std::string> blockedUnlockableZoneByCargo; // cargoId -> zoneName
    std::unordered_map<std::string, std::vector<ZoneCargo>> dynamicZoneLoads;
    std::unordered_map<std::string, std::vector<CraftRecipe>> dynamicZoneCrafts;
};

struct FutureAccum {
    int total = 0;
    std::set<std::string> jobs;
    std::map<std::string, int> byMap;  // sibling mapId -> units needed
    std::string nextZone;              // destination of the earliest later stage needing this cargo
    int nextStage = 0;                 // 1-based stage number of that delivery
};

struct RemoteCandidate {
    std::string mapId;
    std::string mapName;
    std::string zoneName;
    int stock = -1;
    std::string unlockQuestTitle;
    bool unlockBlocked = false;
    bool directGateway = false;
    std::string gatewayZoneId;
    std::string gatewayZoneName;
    float gatewayX = 0.0f;
    float gatewayZ = 0.0f;
    float gatewayDist = 0.0f;
    float gatewayAngle = 0.0f;
};

struct LockedZoneInfo {
    std::string questId;
    std::string questTitle;
};

struct GatewayRef {
    const Zone* zone = nullptr;
    float dist = 1e30f;
    float angle = 0.0f;
};

struct GatewayHopResult {
    const Zone* gateway = nullptr;
    bool isLocked = false;
    std::string lockQuestTitle;
};

struct GiverTripEval {
    bool needsGiverStop = false;
    float totalMeters = 0.0f;
    float giverExtraMeters = 0.0f;
};

struct SpawnSpotEntry {
    const Zone* zone = nullptr;
    int count = 1;
};

struct WorldCargoSpot {
    std::string zoneId;
    std::string label;
    float x = 0.0f;
    float z = 0.0f;
    float dist = 0.0f;
    float relAngle = 0.0f;
    int count = 0;
    bool isPreloadedTrailer = false;
    const WorldVehicleEntry* vehicle = nullptr;
};

struct RouteSeg {
    float x0 = 0.0f;
    float z0 = 0.0f;
    float x1 = 0.0f;
    float z1 = 0.0f;
    float len = 0.0f;
};

struct DemandAccum {
    std::string cargoName;
    int totalNeeded = 0;
    int trackedNeeded = 0;
    std::set<std::string> jobs;
};

struct TravelCost {
    float meters = 0.0f;
    RouteCostBasis basis = RouteCostBasis::Estimate;
    bool feasible = false;
    bool roadRouted = false;
    bool detouredAroundBlocker = false;
    std::string avoidedBlockerQuestId;
    std::vector<std::string> crossedBuiltBlockerQuestIds;
    std::vector<Vec2> points;
};

// Single travel-cost service for campaign estimates, route projection and route merging.
// Cache key includes map, endpoint cells, cleared mask, roadblock flag and endpoint mode.
class TravelCostService {
public:
    static constexpr float kCrossMapTransferMeters = 350.0f;
    static constexpr int kDefaultRoadQueryBudget = 32;
    TravelCostService() = default;
    TravelCostService(const RoadNavGrid* grid, RoadRouteCache* cache, uint64_t clearedMask,
                      const GameState& gs, const std::string& levelId);
    TravelCost Leg(const std::string& mapId, float x0, float z0, float x1, float z1,
                   bool respectRoadblocks = true, bool bypassBudget = false) const;
    int RoadQueriesUsed() const { return roadQueries_; }
    int RoadQueryBudget() const { return roadQueryBudget_; }
    bool BudgetExhausted() const { return roadBudgetExhausted_; }

private:
    struct Key {
        std::string mapId;
        int sx = 0;
        int sz = 0;
        int gx = 0;
        int gz = 0;
        uint64_t clearedMask = 0;
        bool respectRoadblocks = true;
        bool staticEndpoints = true;
        bool operator==(const Key& o) const {
            return mapId == o.mapId && sx == o.sx && sz == o.sz && gx == o.gx &&
                   gz == o.gz && clearedMask == o.clearedMask &&
                   respectRoadblocks == o.respectRoadblocks &&
                   staticEndpoints == o.staticEndpoints;
        }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const noexcept {
            uint64_t h = 1469598103934665603ULL;
            auto mix = [&](uint64_t v) {
                h ^= v;
                h *= 1099511628211ULL;
            };
            for (unsigned char c : k.mapId) mix(c);
            mix(static_cast<uint32_t>(k.sx));
            mix(static_cast<uint32_t>(k.sz));
            mix(static_cast<uint32_t>(k.gx));
            mix(static_cast<uint32_t>(k.gz));
            mix(k.clearedMask);
            mix(k.respectRoadblocks ? 1u : 0u);
            mix(k.staticEndpoints ? 1u : 0u);
            return static_cast<size_t>(h);
        }
    };
    const RoadNavGrid* grid_ = nullptr;
    RoadRouteCache* cache_ = nullptr;
    uint64_t clearedMask_ = 0;
    float playerX_ = 0.0f;
    float playerZ_ = 0.0f;
    bool havePlayer_ = false;
    std::string levelId_;
    mutable std::unordered_map<Key, TravelCost, KeyHash> legCache_;
    mutable int roadQueries_ = 0;
    mutable bool roadBudgetExhausted_ = false;
    int roadQueryBudget_ = kDefaultRoadQueryBudget;
};

// Shared build pipeline context passed sequentially across the 5 logistics stages:
//   1. supply_index.cpp   -> BuildSupplyAndRegionIndex
//   2. onboard_ledger.cpp -> BuildOnboardLedger / ComputeRigCapacityAndBudget
//   3. tracked_solver.cpp -> SolveTrackedMission / BuildAfterDropPreview
//   4. opportunities.cpp  -> EvaluateOpportunities
//   5. route_optimizer.cpp -> OptimizeRoutePlan
struct LogisticsBuildContext {
    // Immutable inputs & output sink
    const LevelInfo& level;
    const GameState& gs;
    const SaveState& save;
    const Config& cfg;
    const StringTable& strings;
    const std::vector<LevelInfo>& siblings;
    const RoutePlannerState* planner = nullptr;
    const std::vector<WorldVehicleEntry>* worldVehicles = nullptr;
    const std::vector<WorldVehicleEntry>* regionVehicles = nullptr;
    RoadRouteCache* routeCache = nullptr;
    const TravelCostService* travelCost = nullptr;
    bool haveRoadGrid = false;
    uint64_t extraClearedMask = 0ULL;
    uint64_t levelClearedMask = 0ULL;
    MapLogistics& out;

    LogisticsBuildContext(const LevelInfo& inLevel, const GameState& inGs, const SaveState& inSave,
                          const Config& inCfg, const StringTable& inStrings,
                          const std::vector<LevelInfo>& inSiblings,
                          const RoutePlannerState* inPlanner,
                          const std::vector<WorldVehicleEntry>* inWorldVehicles,
                          const std::vector<WorldVehicleEntry>* inRegionVehicles,
                          RoadRouteCache* inRouteCache, bool inHaveRoadGrid,
                          uint64_t inExtraClearedMask, uint64_t inLevelClearedMask,
                          MapLogistics& inOut)
        : level(inLevel),
          gs(inGs),
          save(inSave),
          cfg(inCfg),
          strings(inStrings),
          siblings(inSiblings),
          planner(inPlanner),
          worldVehicles(inWorldVehicles),
          regionVehicles(inRegionVehicles),
          routeCache(inRouteCache),
          haveRoadGrid(inHaveRoadGrid),
          extraClearedMask(inExtraClearedMask),
          levelClearedMask(inLevelClearedMask),
          out(inOut),
          routeMode(inPlanner ? inPlanner->routeMode : SanitizeRouteMode(inCfg.routeMode)),
          haulScope(std::clamp(inPlanner ? inPlanner->haulScope : inCfg.haulScope, 0, 2)),
          bulkHubOverrideZoneId(inPlanner ? inPlanner->bulkHubOverrideZoneId : std::string{}) {}

    RouteMode routeMode = RouteMode::Mission;
    int haulScope = 0;  // 0 = Open + Future Stages, 1 = Open Missions Only, 2 = Include Locked Pre-Stage
    std::string bulkHubOverrideZoneId;
    std::string bulkHubZoneId;
    std::string bulkHubZoneName;
    bool bulkHubIsTrailer = false;

    // Stage 1: Supply, facility unlock, gateway, and regional demand indices
    std::unordered_map<std::string, WorldVehicleEntry> currentVehiclesOwned;
    std::unordered_map<std::string, const WorldVehicleEntry*> currentMapVehicleByTask;
    std::unordered_map<std::string, WorldVehicleEntry> regionVehiclesOwned;
    std::unordered_map<std::string, const WorldVehicleEntry*> regionVehicleByTask;

    std::unordered_map<std::string, std::unordered_map<std::string, LockedZoneInfo>>
        lockedZoneKinds;
    std::unordered_map<std::string, std::set<std::string>> unlockedZoneKinds;
    std::unordered_map<std::string, std::string> unlockedGatewayDest;
    std::unordered_map<std::string, LockedZoneInfo> lockedGatewayByDest;
    std::unordered_map<std::string, int> directUnlocksCount;

    std::unordered_map<std::string, GatewayRef> gatewaysByDest;
    const Zone* nearestAnyGateway = nullptr;
    float nearestAnyGwDist = 1e30f;
    float nearestAnyGwAngle = 0.0f;

    std::unordered_map<std::string, const ObjectiveState*> activeById;
    mutable std::unordered_map<std::string, int> deliveredOnMapCache;

    EffectiveLevelSources sources;
    const std::unordered_map<std::string, EffectiveLevelSources>* siblingSources = nullptr;
    const std::unordered_map<std::string, FutureAccum>* futureMapDemand = nullptr;
    const std::unordered_map<std::string, FutureAccum>* regionFutureDemand = nullptr;

    // Stage 2: Effective onboard carried cargo & rig slot budget
    std::map<std::string, CarriedCargo> effectiveCarried;
    std::set<std::string> carriedCargoIds;
    bool filteredYardStock = false;
    int carriedTotalUnits = 0;

    // Stage 3: Tracked mission resolution & capacity accounting
    std::set<std::string> trackedCargos;
    std::set<std::string> trackedPickupZones;
    std::unordered_map<std::string, std::string> trackedUnlockableQuests;  // questId -> cargoName
    float trackedTargetX = 0.0f;
    float trackedTargetZ = 0.0f;
    bool haveTrackedTarget = false;

    bool manualBudget = false;
    int slotBudget = 4;
    bool allowOverpack = false;
    int bundleBudget = 4;
    bool capacityAuthoritative = false;
    int freeCarrySlots = 9999;

    // Stage 4: Route corridor, open-job demand, quick wins & bundling
    std::vector<RouteSeg> routeSegs;
    std::vector<Vec2> activeRoadPolyline;
    std::set<std::string> trackedRouteBlockerIds;
    std::unordered_map<std::string, DemandAccum> demandMap;
    std::unordered_map<std::string, int> surplusCarriedForOnboard;
    std::vector<TripSuggestion> postUnloadCandidates;
    std::vector<TripSuggestion> uniqueCandidates;
    bool autoBundle = false;
    bool campaignRouteAuthoritative = false;
    int overpackCandidates = 0;
    float overpackTripMeters = 0.0f;
    std::set<std::string> activeBundledKeys;
};

// --- Stage 1: supply_index.cpp ---
EffectiveLevelSources IndexLevelSources(const LevelInfo& level, const GameState& gs,
                                        const SaveState& save, const Config& cfg,
                                        const StringTable& strings, bool usePlayerOrigin,
                                        RoadRouteCache* routeCache = nullptr,
                                        const std::vector<LevelInfo>* siblings = nullptr,
                                        uint64_t levelClearedMask = 0ULL);

void BuildSupplyAndRegionIndex(LogisticsBuildContext& ctx);

WorldVehicleEntry ResolveLiveVehiclePos(const LogisticsBuildContext& ctx,
                                        const WorldVehicleEntry& v);
const WorldVehicleEntry* FindWorldVehicle(const LogisticsBuildContext& ctx,
                                          const std::string& truckId);
const WorldVehicleEntry* FindRegionVehicle(const LogisticsBuildContext& ctx,
                                           const std::string& truckId);
bool IsMissionTrailerHitched(const LogisticsBuildContext& ctx, const std::string& truckId,
                             const WorldVehicleEntry* veh);
std::string FormatVehicleLabel(const std::string& truckId, const WorldVehicleEntry* veh);
std::string BlockerTitleOf(const LogisticsBuildContext& ctx, const std::string& qid);

const LockedZoneInfo* FindZoneLock(const LogisticsBuildContext& ctx, const std::string& zoneName,
                                   const char* kind);
bool IsZoneLocked(const LogisticsBuildContext& ctx, const std::string& zoneName, const char* kind);
bool IsZoneUnlocked(const LogisticsBuildContext& ctx, const std::string& zoneName,
                    const char* kind);
const std::string& EffectiveGatewayDest(const LogisticsBuildContext& ctx, const Zone& z);

GatewayHopResult FindNextGatewayToward(const LogisticsBuildContext& ctx,
                                       const std::string& targetMapId);
RemoteCandidate FindRemoteSource(const LogisticsBuildContext& ctx, const std::string& cargoId);
const LocalSource* ChooseBestSource(const LogisticsBuildContext& ctx, const std::string& cargoId,
                                    bool hasDrop, float dropX, float dropZ, int neededCount,
                                    const std::set<std::string>& preferredZones,
                                    bool useRoadHaul = false);
// Reserve staged stock for a planned pickup once and debit the visible LocalSource stocks so
// later suggestions/rows in the same build cannot claim the same units again.
bool ReserveStagedSource(LogisticsBuildContext& ctx, const LocalSource& src,
                         const std::string& cargoId, int quantity);
bool ReserveStagedTripPickup(LogisticsBuildContext& ctx, const std::string& mapId,
                             const std::string& locationId, const std::string& cargoId,
                             int quantity);
std::vector<SpawnSpotEntry> CollectUnpickedSpawnSpots(const LogisticsBuildContext& ctx,
                                                      const QuestStage& st,
                                                      const std::string& cargoId,
                                                      bool isQuestActive, int carriedTotal,
                                                      int neededTotal,
                                                      int* rawSpotCountOut = nullptr);
std::vector<WorldCargoSpot> CollectWorldCargoSpots(const LogisticsBuildContext& ctx,
                                                   const std::string& cargoId);
const WorldCargoSpot* ChooseBestWorldSpot(const LogisticsBuildContext& ctx,
                                          const std::vector<WorldCargoSpot>& spots,
                                          const std::string& cargoId, int neededCount, bool hasDrop,
                                          float dropX, float dropZ,
                                          const std::set<std::string>& preferredZones,
                                          const std::set<std::string>& wantedCargos, bool useRoad,
                                          const LocalSource* warehouseSrc);

// --- Stage 2: onboard_ledger.cpp ---
void PopulateRigCapacitySummary(TrackedJobSummary& tracked, const SaveState& save,
                                const StringTable& strings, bool allowOverpack = false);
int GetEffectiveCarried(const LogisticsBuildContext& ctx, const std::string& cid,
                        int* packedOut = nullptr, int* looseOut = nullptr);
std::string FormatOnboardSummary(const std::map<std::string, CarriedCargo>& carried,
                                 const StringTable& strings);
void BuildOnboardLedger(LogisticsBuildContext& ctx);
void ComputeRigCapacityAndBudget(LogisticsBuildContext& ctx);

// --- Stage 3: tracked_solver.cpp ---
void SolveTrackedMission(LogisticsBuildContext& ctx);
void BuildAfterDropPreview(LogisticsBuildContext& ctx);

// Shared constraint-key semantics: wildcard "quest\n*" (or legacy "quest\n") excludes or
// selects every cargo of that quest; exact "quest\ncargo" targets one cargo leg.
inline bool IsPlannerKeyExcluded(const RoutePlannerState* planner, const std::string& questId,
                                 const std::string& cargoId) {
    if (planner == nullptr || questId.empty()) return false;
    if (planner->excludedKeys.count(questId + "\n*") != 0) return true;
    if (planner->excludedKeys.count(questId + "\n") != 0) return true;
    return !cargoId.empty() &&
           planner->excludedKeys.count(questId + "\n" + cargoId) != 0;
}
inline bool IsPlannerKeySelected(const RoutePlannerState* planner, const std::string& questId,
                                 const std::string& cargoId) {
    if (planner == nullptr || questId.empty()) return false;
    if (planner->selectedKeys.count(questId + "\n*") != 0) return true;
    if (planner->selectedKeys.count(questId + "\n") != 0) return true;
    return !cargoId.empty() &&
           planner->selectedKeys.count(questId + "\n" + cargoId) != 0;
}

// --- Stage 3.5: campaign_planner.cpp ---
// Full region/stage quest forecast, map/gateway graph, unlock chain, and mode-specific
// multi-trip / campaign itinerary planning.
void BuildCampaignHorizon(LogisticsBuildContext& ctx);
void ApplyCampaignRouteToOutput(LogisticsBuildContext& ctx);
bool ApplyCampaignHaulPlanToOutput(LogisticsBuildContext& ctx);
void ApplyCampaignMissionPlanToOutput(LogisticsBuildContext& ctx);

// --- Stage 4: opportunities.cpp ---
void EvaluateOpportunities(LogisticsBuildContext& ctx);

// --- Stage 5: route_optimizer.cpp ---
void OptimizeRoutePlan(LogisticsBuildContext& ctx);

}  // namespace logistics_detail
