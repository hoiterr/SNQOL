// SPDX-License-Identifier: MIT
// Stage 5: Precedence-constrained multi-stop route optimizer (stop graph construction, cross-map
// trailer/gateway stops, branch-and-bound & greedy TSP, road polylines, fuel check, locked plan).
#include "internal.h"

#include <algorithm>
#include <cmath>

bool ClampDropoffToCarried(std::vector<RouteStopItem>& items,
                           std::unordered_map<std::string, int>& carried,
                           std::unordered_map<std::string, int>* shortfall) {
    bool any = false;
    for (RouteStopItem& it : items) {
        // Non-cargo dropoffs (vehicles/trailers/visits) carry count==0 & empty cargoId;
        // always keep them intact so carrying unrelated cargo never deletes a trailer stop.
        if (it.cargoId.empty() && it.count <= 0) {
            any = true;
            continue;
        }
        if (it.count <= 0) continue;
        const int perUnit = it.slots > 0 ? it.slots / it.count : 0;
        int avail = 0;
        if (const auto c = carried.find(it.cargoId); c != carried.end()) avail = c->second;
        const int use = std::min(it.count, std::max(0, avail));
        if (use < it.count) {
            it.note = std::to_string(it.count - use) + " more to load";
            if (shortfall != nullptr) (*shortfall)[it.cargoId] += it.count - use;
        }
        it.count = use;
        it.slots = it.hasLogs ? 0 : perUnit * use;
        if (use > 0) {
            any = true;
            carried[it.cargoId] = std::max(0, avail - use);
        }
    }
    items.erase(std::remove_if(items.begin(), items.end(),
                               [](const RouteStopItem& it) {
                                   return !it.cargoId.empty() && it.count <= 0;
                               }),
                items.end());
    return any;
}

namespace logistics_detail {

TravelCostService::TravelCostService(const RoadNavGrid* grid, RoadRouteCache* cache,
                                     uint64_t clearedMask, const GameState& gs,
                                     const std::string& levelId)
    : grid_(grid),
      cache_(cache),
      clearedMask_(clearedMask),
      playerX_(gs.position.x),
      playerZ_(gs.position.z),
      havePlayer_(gs.valid),
      levelId_(levelId) {}

TravelCost TravelCostService::Leg(const std::string& mapId, float x0, float z0, float x1,
                                  float z1, bool respectRoadblocks, bool bypassBudget) const {
    TravelCost out;
    out.meters = Dist2D(x1 - x0, z1 - z0);
    out.basis = RouteCostBasis::Estimate;
    if (out.meters < 8.0f || mapId != levelId_ || grid_ == nullptr || !grid_->loaded() ||
        cache_ == nullptr) {
        return out;
    }
    const bool fromPlayer = havePlayer_ && std::fabs(x0 - playerX_) < 1e-3f &&
                            std::fabs(z0 - playerZ_) < 1e-3f;
    Key key;
    key.mapId = mapId;
    key.sx = static_cast<int>(std::lround(x0 * 4.0f));
    key.sz = static_cast<int>(std::lround(z0 * 4.0f));
    key.gx = static_cast<int>(std::lround(x1 * 4.0f));
    key.gz = static_cast<int>(std::lround(z1 * 4.0f));
    key.clearedMask = clearedMask_;
    key.respectRoadblocks = respectRoadblocks;
    key.staticEndpoints = !fromPlayer;
    if (const auto cit = legCache_.find(key); cit != legCache_.end()) return cit->second;
    if (!bypassBudget) {
        if (roadQueries_ >= roadQueryBudget_) {
            roadBudgetExhausted_ = true;
            return out;
        }
        ++roadQueries_;
    }

    const RoadPathResult& rp = cache_->GetOrComputeWithClearedMask(
        *grid_, x0, z0, x1, z1, clearedMask_, respectRoadblocks, !fromPlayer);
    if (rp.valid && rp.roadMeters > 0.0f) {
        out.meters = rp.roadMeters;
        out.basis = RouteCostBasis::Road;
        out.feasible = true;
        out.roadRouted = rp.usedRoadNetwork;
        out.detouredAroundBlocker = rp.detouredAroundBlocker;
        out.avoidedBlockerQuestId = rp.avoidedBlockerQuestId;
        out.crossedBuiltBlockerQuestIds = rp.crossedBuiltBlockerQuestIds;
        out.points = rp.points;
    }
    legCache_.emplace(std::move(key), out);
    return out;
}

namespace {

struct LegSpec {
    bool hasPickup = false;
    bool needsAccept = false;
    bool mustAcceptBeforePickup = false;
    bool skipDropoffItem = false;
    bool isCraftPickup = false;
    bool isCraftInput = false;
    bool isGatewayPickup = false;
    bool isWorldCargoPickup = false;
    bool isPreloadedTrailerPickup = false;
    bool isStagedPickup = false;
    std::string craftRecipeHint;
    std::string craftTargetZoneId;
    RouteStopKind dropKind = RouteStopKind::Dropoff;
    std::string acceptZoneId;
    std::string acceptZoneName;
    float acceptX = 0.0f, acceptZ = 0.0f;
    std::string pickupZoneId;
    std::string pickupZoneName;
    float pickupX = 0.0f, pickupZ = 0.0f;
    int pickupCount = 0;  // units still needed after subtracting live carried cargo
    std::string dropoffZoneId;
    std::string dropoffZoneName;
    float dropoffX = 0.0f, dropoffZ = 0.0f;
    RouteStopItem item;
};

struct RawStop {
    RouteStopKind kind = RouteStopKind::Dropoff;
    bool completed = false;
    bool completedByManual = false;
    bool spawnsAfterAccept = false;
    bool isCraft = false;
    bool isGateway = false;
    bool isWorldCargo = false;
    bool isPreloadedTrailer = false;
    std::string craftRecipeHint;
    std::string visitKey;
    std::string zoneId;
    std::string zoneName;
    float x = 0.0f, z = 0.0f;
    int deltaSlots = 0;
    int onTruckUnits = 0;
    int onTruckLooseUnits = 0;
    std::vector<RouteStopItem> items;
    std::set<int> prereqIndices;  // indices into rawStops
};

struct CraftInputLink {
    int inputStopIdx = -1;
    std::string craftZoneId;
    int inputSlots = 0;
};

float RoadOrStraightDist(const LogisticsBuildContext& ctx, float x0, float z0, float x1, float z1,
                         bool staticEndpoints) {
    const float straight = Dist2D(x1 - x0, z1 - z0);
    if (!ctx.haveRoadGrid || !ctx.routeCache || straight < 12.0f) return straight;
    const RoadPathResult& rp = ctx.routeCache->GetOrComputeWithClearedMask(
        *ctx.level.roadGrid, x0, z0, x1, z1, ctx.levelClearedMask, true, staticEndpoints);
    return (rp.valid && rp.roadMeters > 0.0f) ? rp.roadMeters : straight;
}

bool TryEmitSplitTrackedSpawnLegs(const LogisticsBuildContext& ctx, const TrackedCargoRow& row,
                                  const Zone* dz, int covered, int stillNeeded, int tripPick,
                                  int tripDeliver, bool rowIsLogs, int rowPerUnit,
                                  std::vector<LegSpec>& legs) {
    // Tracked stage-spawned world cargo (e.g. Lost Bags) with >1 spot: collect up to
    // tripPick unpicked spots nearest-first before heading to the single dropoff.
    if (tripPick <= 0) return false;
    const Quest* tq = ctx.level.FindQuest(ctx.out.tracked.questId);
    if (tq == nullptr || tq->stages.empty()) return false;

    const size_t stIdx = std::min<size_t>(
        static_cast<size_t>(std::max(0, ctx.out.tracked.stageIndex)), tq->stages.size() - 1);
    const std::vector<SpawnSpotEntry> trSpawns = CollectUnpickedSpawnSpots(
        ctx, tq->stages[stIdx], row.cargoId, ctx.activeById.count(ctx.out.tracked.questId) != 0,
        covered, stillNeeded);
    if (trSpawns.empty()) return false;

    std::vector<bool> used(trSpawns.size(), false);
    std::vector<SpawnSpotEntry> ordered;
    float cx = ctx.gs.position.x, cz = ctx.gs.position.z;
    for (size_t step = 0; step < trSpawns.size(); ++step) {
        size_t bestI = trSpawns.size();
        float bestD = 1e30f;
        for (size_t k = 0; k < trSpawns.size(); ++k) {
            if (used[k]) continue;
            const float d = Dist2D(trSpawns[k].zone->x - cx, trSpawns[k].zone->z - cz);
            if (d < bestD) {
                bestD = d;
                bestI = k;
            }
        }
        if (bestI >= trSpawns.size()) break;
        used[bestI] = true;
        ordered.push_back(trSpawns[bestI]);
        cx = trSpawns[bestI].zone->x;
        cz = trSpawns[bestI].zone->z;
    }
    if (ordered.size() <= 1 || !row.hasLocalSource || row.sourceZoneId != ordered[0].zone->name) {
        return false;
    }

    int remToAssign = tripPick;
    for (size_t si = 0; si < ordered.size() && remToAssign > 0; ++si) {
        const int spotCap = std::max(1, ordered[si].count);
        const int take = (si + 1 == ordered.size()) ? remToAssign : std::min(remToAssign, spotCap);
        remToAssign -= take;
        LegSpec leg;
        leg.hasPickup = true;
        leg.pickupCount = take;
        leg.pickupZoneId = ordered[si].zone->name;
        leg.pickupZoneName = ctx.strings.ZoneName(*ordered[si].zone);
        leg.pickupX = ordered[si].zone->x;
        leg.pickupZ = ordered[si].zone->z;
        leg.dropKind = RouteStopKind::Dropoff;
        leg.dropoffZoneId = dz->name;
        leg.dropoffZoneName = ctx.strings.ZoneName(*dz);
        leg.dropoffX = dz->x;
        leg.dropoffZ = dz->z;
        leg.item.cargoId = row.cargoId;
        leg.item.cargoName = row.cargoName;
        leg.item.hasLogs = rowIsLogs;
        leg.item.questId = ctx.out.tracked.questId;
        leg.item.questTitle = ctx.out.tracked.title;
        leg.item.isTracked = true;
        leg.item.stageIndex = ctx.out.tracked.stageIndex;
        leg.item.actionId = row.actionId;
        if (si == 0) {
            leg.item.count = tripDeliver;
            leg.item.baselineCarried = covered;
            leg.item.slots = rowIsLogs ? 0 : rowPerUnit * tripDeliver;
            leg.skipDropoffItem = false;
        } else {
            leg.item.count = take;
            leg.item.slots = rowIsLogs ? 0 : rowPerUnit * take;
            leg.skipDropoffItem = true;
        }
        legs.push_back(std::move(leg));
    }
    return true;
}

bool TryEmitDroppedPalletLegs(const LogisticsBuildContext& ctx, const TrackedCargoRow& row,
                              const Zone* dz, const Zone* fallbackDrop, int covered,
                              int stillNeeded, int tripPick, int tripDeliver, bool rowIsLogs,
                              std::vector<LegSpec>& legs) {
    // Dropped/world-spawn tracked cargo (no local warehouse): emit each dropped-pallet
    // stage zone as a Pickup prerequisite -> Dropoff so Lost Cargo routes cleanly!
    if (row.hasLocalSource || tripPick <= 0) return false;
    const Quest* tq = ctx.level.FindQuest(ctx.out.tracked.questId);
    const std::string giverId = tq ? tq->giver : std::string{};
    std::set<std::string> allTrackedDrops;
    allTrackedDrops.insert(dz->name);
    if (fallbackDrop) allTrackedDrops.insert(fallbackDrop->name);
    for (const TrackedCargoRow& dr : ctx.out.tracked.cargoRows) {
        if (!dr.dropoffZoneId.empty()) allTrackedDrops.insert(dr.dropoffZoneId);
    }
    std::vector<const Zone*> dropSpots;
    for (const std::string& zn : ctx.out.tracked.stageZoneIds) {
        if (zn == giverId || allTrackedDrops.count(zn)) continue;
        if (const Zone* pz = ctx.level.FindZone(zn)) {
            if (std::find(dropSpots.begin(), dropSpots.end(), pz) == dropSpots.end()) {
                dropSpots.push_back(pz);
            }
        }
    }
    if (covered > 0 && static_cast<int>(dropSpots.size()) > stillNeeded && ctx.gs.valid) {
        std::vector<std::pair<float, const Zone*>> nearSpots;
        for (const Zone* pz : dropSpots) {
            const float d = Dist2D(pz->x - ctx.gs.position.x, pz->z - ctx.gs.position.z);
            if (d <= 25.0f) nearSpots.emplace_back(d, pz);
        }
        std::sort(nearSpots.begin(), nearSpots.end());
        for (const auto& [d, nZone] : nearSpots) {
            (void)d;
            if (static_cast<int>(dropSpots.size()) <= stillNeeded) break;
            std::erase(dropSpots, nZone);
        }
    }
    if (dropSpots.empty()) return false;

    std::sort(dropSpots.begin(), dropSpots.end(), [&](const Zone* a, const Zone* b) {
        return Dist2D(a->x - ctx.gs.position.x, a->z - ctx.gs.position.z) <
               Dist2D(b->x - ctx.gs.position.x, b->z - ctx.gs.position.z);
    });
    const int maxSpots = std::min<int>(static_cast<int>(dropSpots.size()), tripPick);
    const int perSpotCount = std::max(1, tripPick / std::max(1, maxSpots));
    int remainingEmit = tripPick;
    for (int di = 0; di < maxSpots && remainingEmit > 0; ++di) {
        const Zone* pz = dropSpots[static_cast<size_t>(di)];
        const int cnt =
            (di + 1 == maxSpots) ? remainingEmit : std::min(perSpotCount, remainingEmit);
        if (cnt <= 0) break;
        remainingEmit -= cnt;
        LegSpec leg;
        leg.hasPickup = true;
        leg.pickupCount = cnt;
        leg.pickupZoneId = pz->name;
        leg.pickupZoneName = ctx.strings.ZoneName(*pz);
        leg.pickupX = pz->x;
        leg.pickupZ = pz->z;
        leg.dropKind = RouteStopKind::Dropoff;
        leg.dropoffZoneId = dz->name;
        leg.dropoffZoneName = ctx.strings.ZoneName(*dz);
        leg.dropoffX = dz->x;
        leg.dropoffZ = dz->z;
        leg.item.cargoId = row.cargoId;
        leg.item.cargoName = row.cargoName;
        leg.item.count = (di == 0) ? tripDeliver : cnt;
        leg.item.baselineCarried = (di == 0) ? covered : 0;
        leg.item.hasLogs = rowIsLogs;
        leg.item.slots = rowIsLogs ? 0 : (row.slots * leg.item.count);
        leg.item.questId = ctx.out.tracked.questId;
        leg.item.questTitle = ctx.out.tracked.title;
        leg.item.isTracked = true;
        leg.item.stageIndex = ctx.out.tracked.stageIndex;
        leg.item.actionId = row.actionId;
        leg.skipDropoffItem = (di > 0);
        legs.push_back(std::move(leg));
    }
    return true;
}

bool TryEmitWorldCargoLegs(const LogisticsBuildContext& ctx, const TrackedCargoRow& row,
                           const Zone* dz, int covered, int stillNeeded, int tripPick,
                           bool rowIsLogs, int rowPerUnit, std::vector<LegSpec>& legs,
                           std::vector<ReloadHint>& extraReloadHints) {
    // Loose/unpacked world cargo or free pre-loaded map trailers: start at the
    // winning chosen spot (which accounts for road distance + multi-cargo synergy),
    // then chain nearest remaining spots only if more units are still needed.
    if (!row.sourceIsWorldCargo || tripPick <= 0) return false;
    const std::vector<WorldCargoSpot> rawWorldSpots = CollectWorldCargoSpots(ctx, row.cargoId);
    if (rawWorldSpots.empty()) return false;

    std::vector<bool> used(rawWorldSpots.size(), false);
    std::vector<WorldCargoSpot> ordered;
    float cx = ctx.gs.position.x, cz = ctx.gs.position.z;
    for (size_t k = 0; k < rawWorldSpots.size(); ++k) {
        if (rawWorldSpots[k].zoneId == row.sourceZoneId) {
            used[k] = true;
            ordered.push_back(rawWorldSpots[k]);
            cx = rawWorldSpots[k].x;
            cz = rawWorldSpots[k].z;
            break;
        }
    }
    for (size_t step = ordered.size(); step < rawWorldSpots.size(); ++step) {
        size_t bestI = rawWorldSpots.size();
        float bestD = 1e30f;
        for (size_t k = 0; k < rawWorldSpots.size(); ++k) {
            if (used[k]) continue;
            const float d = Dist2D(rawWorldSpots[k].x - cx, rawWorldSpots[k].z - cz);
            if (d < bestD) {
                bestD = d;
                bestI = k;
            }
        }
        if (bestI >= rawWorldSpots.size()) break;
        used[bestI] = true;
        ordered.push_back(rawWorldSpots[bestI]);
        cx = rawWorldSpots[bestI].x;
        cz = rawWorldSpots[bestI].z;
    }

    struct WorldPick {
        WorldCargoSpot spot;
        int take = 0;
    };
    std::vector<WorldPick> picks;
    int remPick = tripPick;
    for (const WorldCargoSpot& ws : ordered) {
        if (remPick <= 0) break;
        const int take = std::min(remPick, std::max(1, ws.count));
        if (take <= 0) continue;
        picks.push_back(WorldPick{ws, take});
        remPick -= take;
    }
    if (picks.empty()) return false;

    int totalPicked = 0;
    for (const WorldPick& wp : picks) totalPicked += wp.take;
    for (size_t si = 0; si < picks.size(); ++si) {
        const WorldPick& wp = picks[si];
        LegSpec wLeg;
        wLeg.hasPickup = true;
        wLeg.isWorldCargoPickup = true;
        wLeg.isPreloadedTrailerPickup = wp.spot.isPreloadedTrailer;
        wLeg.pickupCount = wp.take;
        wLeg.pickupZoneId = wp.spot.zoneId;
        wLeg.pickupZoneName = wp.spot.label;
        wLeg.pickupX = wp.spot.x;
        wLeg.pickupZ = wp.spot.z;
        wLeg.dropKind = RouteStopKind::Dropoff;
        wLeg.dropoffZoneId = dz->name;
        wLeg.dropoffZoneName = ctx.strings.ZoneName(*dz);
        wLeg.dropoffX = dz->x;
        wLeg.dropoffZ = dz->z;
        wLeg.item.cargoId = row.cargoId;
        wLeg.item.cargoName = row.cargoName;
        wLeg.item.hasLogs = rowIsLogs;
        wLeg.item.questId = ctx.out.tracked.questId;
        wLeg.item.questTitle = ctx.out.tracked.title;
        wLeg.item.isTracked = true;
        wLeg.item.stageIndex = ctx.out.tracked.stageIndex;
        wLeg.item.actionId = row.actionId;
        if (si == 0) {
            wLeg.item.count = covered + totalPicked;
            wLeg.item.baselineCarried = covered;
            wLeg.item.slots = rowIsLogs ? 0 : rowPerUnit * wLeg.item.count;
            wLeg.skipDropoffItem = false;
        } else {
            wLeg.item.count = wp.take;
            wLeg.item.slots = rowIsLogs ? 0 : rowPerUnit * wp.take;
            wLeg.skipDropoffItem = true;
        }
        legs.push_back(std::move(wLeg));
    }
    if (totalPicked < stillNeeded) {
        ReloadHint rh;
        rh.zoneName = !row.remoteMapName.empty() ? row.remoteMapName : ctx.strings.ZoneName(*dz);
        rh.cargoName = row.cargoName;
        rh.count = stillNeeded - totalPicked;
        extraReloadHints.push_back(std::move(rh));
    }
    return true;
}

bool TryEmitNoLocalSourceLegs(const LogisticsBuildContext& ctx, const TrackedCargoRow& row,
                              const Zone* dz, int covered, int stillNeeded, int tripPick,
                              int tripDeliver, bool rowIsLogs, int rowPerUnit,
                              std::vector<LegSpec>& legs,
                              std::vector<ReloadHint>& extraReloadHints, bool& addedTrackedLeg) {
    // No local warehouse/craft/world-cargo source on this map while units are still
    // needed: NEVER emit a bogus bare DELIVER stop when the truck is empty!
    // - If carrying partial units (`covered > 0`), deliver what's onboard first and
    //   note the remaining shortfall via the remote map.
    // - If empty (`covered == 0`) and an unlocked gateway reaches a map stocking this
    //   cargo, route GATEWAY -> DROP OFF so the driver is guided to fetch it.
    // - If empty and no unlocked gateway/source exists, suppress the impossible dropoff
    //   and emit a reload/unlock hint instead.
    if (row.hasLocalSource || tripPick <= 0) return false;
    if (covered > 0) {
        LegSpec partialLeg;
        partialLeg.hasPickup = false;
        partialLeg.dropKind = RouteStopKind::Dropoff;
        partialLeg.dropoffZoneId = dz->name;
        partialLeg.dropoffZoneName = ctx.strings.ZoneName(*dz);
        partialLeg.dropoffX = dz->x;
        partialLeg.dropoffZ = dz->z;
        partialLeg.item.cargoId = row.cargoId;
        partialLeg.item.cargoName = row.cargoName;
        partialLeg.item.count = covered;
        partialLeg.item.baselineCarried = covered;
        partialLeg.item.hasLogs = rowIsLogs;
        partialLeg.item.slots = rowIsLogs ? 0 : (rowPerUnit * covered);
        partialLeg.item.questId = ctx.out.tracked.questId;
        partialLeg.item.questTitle = ctx.out.tracked.title;
        partialLeg.item.isTracked = true;
        partialLeg.item.stageIndex = ctx.out.tracked.stageIndex;
        partialLeg.item.actionId = row.actionId;
        partialLeg.item.note =
            std::to_string(stillNeeded) + " more" +
            (!row.remoteMapName.empty() ? (" via " + row.remoteMapName) : std::string{});
        legs.push_back(std::move(partialLeg));
        ReloadHint rh;
        rh.zoneName = !row.remoteMapName.empty() ? row.remoteMapName : ctx.strings.ZoneName(*dz);
        rh.cargoName = row.cargoName;
        rh.count = stillNeeded;
        extraReloadHints.push_back(std::move(rh));
        addedTrackedLeg = true;
        return true;
    }
    if (row.hasGateway && !row.gatewayZoneName.empty()) {
        LegSpec gwLeg;
        gwLeg.hasPickup = true;
        gwLeg.isGatewayPickup = true;
        gwLeg.pickupCount = tripPick;
        gwLeg.pickupZoneId =
            "__gw_" + (!row.gatewayZoneId.empty() ? row.gatewayZoneId : row.gatewayZoneName);
        gwLeg.pickupZoneName =
            !row.remoteMapName.empty() ? row.remoteMapName : row.gatewayZoneName;
        gwLeg.pickupX = row.gatewayX;
        gwLeg.pickupZ = row.gatewayZ;
        gwLeg.dropKind = RouteStopKind::Dropoff;
        gwLeg.dropoffZoneId = dz->name;
        gwLeg.dropoffZoneName = ctx.strings.ZoneName(*dz);
        gwLeg.dropoffX = dz->x;
        gwLeg.dropoffZ = dz->z;
        gwLeg.item.cargoId = row.cargoId;
        gwLeg.item.cargoName = row.cargoName;
        gwLeg.item.count = tripDeliver;
        gwLeg.item.baselineCarried = 0;
        gwLeg.item.hasLogs = rowIsLogs;
        gwLeg.item.slots = rowIsLogs ? 0 : (rowPerUnit * tripDeliver);
        gwLeg.item.questId = ctx.out.tracked.questId;
        gwLeg.item.questTitle = ctx.out.tracked.title;
        gwLeg.item.isTracked = true;
        gwLeg.item.stageIndex = ctx.out.tracked.stageIndex;
        gwLeg.item.actionId = row.actionId;
        gwLeg.item.note =
            !row.remoteZoneName.empty()
                ? ("Fetch on " + row.remoteMapName + " (" + row.remoteZoneName + ")")
                : ("Fetch on " +
                   (!row.remoteMapName.empty() ? row.remoteMapName : row.gatewayZoneName));
        legs.push_back(std::move(gwLeg));
        addedTrackedLeg = true;
        return true;
    }
    ReloadHint rh;
    rh.zoneName = !row.unlockQuestTitle.empty() ? ("Unlock: " + row.unlockQuestTitle)
                                                : ctx.strings.ZoneName(*dz);
    rh.cargoName = row.cargoName;
    rh.count = tripPick;
    extraReloadHints.push_back(std::move(rh));
    return true;
}

bool TryEmitSplitFiniteWarehouseLegs(LogisticsBuildContext& ctx, const TrackedCargoRow& row,
                                     const Zone* pz, const Zone* dz, int covered, int tripPick,
                                     bool rowIsLogs, int rowPerUnit,
                                     std::unordered_map<std::string, int>& remainingZoneStock,
                                     std::vector<LegSpec>& legs) {
    // Finite-stock multi-warehouse split routing: when the chosen warehouse
    // has fewer units in stock than `tripPick`, cap the stop to its real
    // stock and chain additional local warehouses until `tripPick` is met.
    if (row.sourceIsCraft) return false;
    const std::string primaryStockKey = pz->name + "|" + row.cargoId;
    const auto pStockIt = remainingZoneStock.find(primaryStockKey);
    const int primaryAvail = (pStockIt != remainingZoneStock.end()) ? pStockIt->second : -1;
    if (primaryAvail < 0 || primaryAvail >= tripPick) {
        if (pStockIt != remainingZoneStock.end()) {
            pStockIt->second = std::max(0, pStockIt->second - tripPick);
        }
        return false;
    }

    struct StockPick {
        const Zone* zone = nullptr;
        std::string name;
        int take = 0;
        bool finite = false;
    };
    std::vector<StockPick> picks;
    std::set<std::string> usedWh;
    int remPick = tripPick;
    float curX = ctx.gs.position.x, curZ = ctx.gs.position.z;

    auto pullFromZone = [&](const Zone* wz, const std::string& wname, int avail) {
        if (!wz || wz->name == dz->name || remPick <= 0) return;
        if (!usedWh.insert(wz->name).second) return;
        const bool finite = (avail >= 0);
        const int take = finite ? std::min(remPick, avail) : remPick;
        if (take <= 0) return;
        picks.push_back(StockPick{wz, wname, take, finite});
        remPick -= take;
        curX = wz->x;
        curZ = wz->z;
    };

    if (primaryAvail > 0) {
        pullFromZone(pz, ctx.strings.ZoneName(*pz), primaryAvail);
    }
    if (const auto ait = ctx.sources.all.find(row.cargoId); ait != ctx.sources.all.end()) {
        while (remPick > 0) {
            const LocalSource* nextSrc = nullptr;
            int nextAvail = 0;
            float bestScore = 1e30f;
            for (const LocalSource& cand : ait->second) {
                if (!cand.zone || cand.isCraft || cand.isStaged) continue;
                if (cand.zone->name == dz->name) continue;
                if (usedWh.count(cand.zone->name)) continue;
                const std::string cKey = cand.zone->name + "|" + row.cargoId;
                const auto cit = remainingZoneStock.find(cKey);
                const int cAvail = (cit != remainingZoneStock.end()) ? cit->second : -1;
                if (cAvail == 0) continue;
                float sc = Dist2D(cand.zone->x - curX, cand.zone->z - curZ) +
                           Dist2D(dz->x - cand.zone->x, dz->z - cand.zone->z) * 0.5f;
                if (ctx.trackedPickupZones.count(cand.zone->name)) {
                    sc -= 350.0f;
                }
                if (sc < bestScore) {
                    bestScore = sc;
                    nextSrc = &cand;
                    nextAvail = cAvail;
                }
            }
            if (!nextSrc) break;
            pullFromZone(nextSrc->zone, nextSrc->zoneDisplayName, nextAvail);
        }
    }

    if (picks.empty()) return false;
    int totalPicked = 0;
    for (const StockPick& sp : picks) totalPicked += sp.take;
    for (size_t si = 0; si < picks.size(); ++si) {
        const StockPick& sp = picks[si];
        if (sp.finite) {
            int& remSt = remainingZoneStock[sp.zone->name + "|" + row.cargoId];
            remSt = std::max(0, remSt - sp.take);
        }
        ctx.trackedPickupZones.insert(sp.zone->name);
        LegSpec whLeg;
        whLeg.hasPickup = true;
        whLeg.pickupCount = sp.take;
        whLeg.pickupZoneId = sp.zone->name;
        whLeg.pickupZoneName = sp.name;
        whLeg.pickupX = sp.zone->x;
        whLeg.pickupZ = sp.zone->z;
        whLeg.dropKind = RouteStopKind::Dropoff;
        whLeg.dropoffZoneId = dz->name;
        whLeg.dropoffZoneName = ctx.strings.ZoneName(*dz);
        whLeg.dropoffX = dz->x;
        whLeg.dropoffZ = dz->z;
        whLeg.item.cargoId = row.cargoId;
        whLeg.item.cargoName = row.cargoName;
        whLeg.item.hasLogs = rowIsLogs;
        whLeg.item.questId = ctx.out.tracked.questId;
        whLeg.item.questTitle = ctx.out.tracked.title;
        whLeg.item.isTracked = true;
        whLeg.item.stageIndex = ctx.out.tracked.stageIndex;
        whLeg.item.actionId = row.actionId;
        if (si == 0) {
            whLeg.item.count = covered + totalPicked;
            whLeg.item.baselineCarried = covered;
            whLeg.item.slots = rowIsLogs ? 0 : rowPerUnit * whLeg.item.count;
            whLeg.skipDropoffItem = false;
        } else {
            whLeg.item.count = sp.take;
            whLeg.item.slots = rowIsLogs ? 0 : rowPerUnit * sp.take;
            whLeg.skipDropoffItem = true;
        }
        legs.push_back(std::move(whLeg));
    }
    return true;
}

void EmitCraftInputPrerequisiteLegs(LogisticsBuildContext& ctx, const TrackedCargoRow& row,
                                    const Zone* pz, int tripPick, LegSpec& leg,
                                    std::unordered_map<std::string, int>& remainingCarried,
                                    std::vector<LegSpec>& legs) {
    // Multi-stage crafting chain: when this cargo must be crafted at `pz`,
    // select the best recipe (preferring already-onboard or locally supplied
    // raw materials) and prepend prerequisite PICK UP stops for missing inputs
    // so the route orders: Raw Material Pickup -> CRAFT @ Factory -> DROP OFF.
    leg.isCraftPickup = true;
    leg.craftRecipeHint = row.craftRecipeHint;
    std::vector<CraftRecipe> candRecipes;
    for (const CraftRecipe& cr : pz->crafts) {
        if (cr.output == row.cargoId && !cr.inputs.empty()) {
            candRecipes.push_back(cr);
        }
    }
    if (const auto dcit = ctx.sources.dynamicZoneCrafts.find(pz->name);
        dcit != ctx.sources.dynamicZoneCrafts.end()) {
        for (const CraftRecipe& cr : dcit->second) {
            if (cr.output == row.cargoId && !cr.inputs.empty()) {
                candRecipes.push_back(cr);
            }
        }
    }
    if (candRecipes.empty() && !row.craftInputs.empty()) {
        CraftRecipe fallbackRec;
        fallbackRec.output = row.cargoId;
        fallbackRec.outCount = std::max(1, row.craftOutCount);
        fallbackRec.inputs = row.craftInputs;
        candRecipes.push_back(std::move(fallbackRec));
    }

    const CraftRecipe* bestRec = nullptr;
    float bestRecScore = 1e30f;
    for (const CraftRecipe& cr : candRecipes) {
        const int outCnt = std::max(1, cr.outCount);
        const int batches = (tripPick + outCnt - 1) / outCnt;
        int missingLocal = 0;
        float rawDist = 0.0f;
        int missingUnits = 0;
        std::unordered_map<std::string, int> simCarried = remainingCarried;
        for (const ZoneCargo& inp : cr.inputs) {
            const int needIn = std::max(1, inp.count) * batches;
            int& availIn = simCarried[inp.cargo];
            const int haveIn = std::min(needIn, availIn);
            availIn -= haveIn;
            const int pickIn = needIn - haveIn;
            if (pickIn <= 0) continue;
            missingUnits += pickIn;
            const LocalSource* inSrc = ChooseBestSource(ctx, inp.cargo, true, pz->x, pz->z, pickIn,
                                                        ctx.trackedPickupZones, false);
            if (!inSrc || !inSrc->zone || inSrc->zone->name == pz->name || inSrc->isCraft) {
                ++missingLocal;
            } else {
                rawDist += inSrc->dist + Dist2D(pz->x - inSrc->zone->x, pz->z - inSrc->zone->z);
            }
        }
        const float score = static_cast<float>(missingLocal) * 100000.0f +
                            static_cast<float>(missingUnits) * 250.0f + rawDist;
        if (score < bestRecScore) {
            bestRecScore = score;
            bestRec = &cr;
        }
    }
    if (bestRec == nullptr) return;

    leg.craftRecipeHint = FormatCraftHint(*bestRec, ctx.strings);
    const int outCnt = std::max(1, bestRec->outCount);
    const int batches = (tripPick + outCnt - 1) / outCnt;
    for (const ZoneCargo& inp : bestRec->inputs) {
        const int needIn = std::max(1, inp.count) * batches;
        int& availIn = remainingCarried[inp.cargo];
        const int haveIn = std::min(needIn, availIn);
        availIn -= haveIn;
        const int pickIn = needIn - haveIn;
        if (pickIn <= 0) continue;
        const LocalSource* inSrc = ChooseBestSource(ctx, inp.cargo, true, pz->x, pz->z, pickIn,
                                                    ctx.trackedPickupZones, false);
        if (!inSrc || !inSrc->zone || inSrc->zone->name == pz->name || inSrc->isCraft) {
            continue;
        }
        ctx.trackedPickupZones.insert(inSrc->zone->name);
        const int inSlots = ctx.strings.CargoSlots(inp.cargo);
        LegSpec inLeg;
        inLeg.hasPickup = true;
        inLeg.isCraftInput = true;
        inLeg.craftTargetZoneId = pz->name;
        inLeg.pickupCount = pickIn;
        inLeg.pickupZoneId = inSrc->zone->name;
        inLeg.pickupZoneName = inSrc->zoneDisplayName;
        inLeg.pickupX = inSrc->zone->x;
        inLeg.pickupZ = inSrc->zone->z;
        inLeg.item.cargoId = inp.cargo;
        inLeg.item.cargoName = ctx.strings.CargoName(inp.cargo);
        inLeg.item.count = pickIn;
        inLeg.item.baselineCarried = haveIn;
        inLeg.item.hasLogs = (inSlots < 0);
        inLeg.item.slots = inLeg.item.hasLogs ? 0 : (std::max(1, inSlots) * pickIn);
        inLeg.item.questId = ctx.out.tracked.questId;
        inLeg.item.questTitle = ctx.out.tracked.title;
        inLeg.item.isTracked = true;
        inLeg.item.stageIndex = ctx.out.tracked.stageIndex;
        inLeg.item.note = "Craft input -> " + ctx.strings.ZoneName(*pz);
        legs.push_back(std::move(inLeg));
    }
}

void EmitTrackedCargoLegs(LogisticsBuildContext& ctx, const Zone* fallbackDrop,
                          std::unordered_map<std::string, int>& remainingCarried,
                          std::unordered_map<std::string, int>& remainingZoneStock,
                          std::vector<LegSpec>& legs, std::vector<ReloadHint>& extraReloadHints,
                          bool& addedTrackedLeg) {
    int trackedFreeSlots = ctx.freeCarrySlots;
    for (const TrackedCargoRow& row : ctx.out.tracked.cargoRows) {
        if (row.kind != TrackedRowKind::Cargo) continue;
        const int rem = std::max(0, row.aim - row.cur);
        if (rem <= 0) continue;
        const Zone* dz =
            !row.dropoffZoneId.empty() ? ctx.level.FindZone(row.dropoffZoneId) : nullptr;
        if (!dz) dz = fallbackDrop;
        if (!dz) continue;

        // Only top up what is not already covered by the remaining carried pool.
        int& availCarried = remainingCarried[row.cargoId];
        const int covered = std::min(rem, availCarried);
        availCarried -= covered;
        const int stillNeeded = rem - covered;

        // Cap pickup batch to live capacity (+4s overpack allowance when Alt+O is enabled)
        // so a 2-slot truck picks up 2 before dropping off instead of bouncing 1->drop
        // OR over-assigning 4 pickups when overpack is off.
        const bool rowIsLogs = (row.slots < 0);
        const int rowPerUnit = rowIsLogs ? 0 : std::max(1, row.slots);
        int tripPick = stillNeeded;
        if (!rowIsLogs && ctx.capacityAuthoritative && ctx.bundleBudget > 0) {
            const int fitUnits = trackedFreeSlots / rowPerUnit;
            if (covered > 0 || fitUnits > 0) {
                tripPick = std::min(stillNeeded, fitUnits);
            }
            trackedFreeSlots = std::max(0, trackedFreeSlots - tripPick * rowPerUnit);
        }
        const int tripDeliver = covered + tripPick;

        if (TryEmitSplitTrackedSpawnLegs(ctx, row, dz, covered, stillNeeded, tripPick, tripDeliver,
                                         rowIsLogs, rowPerUnit, legs)) {
            addedTrackedLeg = true;
            continue;
        }
        if (TryEmitDroppedPalletLegs(ctx, row, dz, fallbackDrop, covered, stillNeeded, tripPick,
                                     tripDeliver, rowIsLogs, legs)) {
            addedTrackedLeg = true;
            continue;
        }
        if (TryEmitWorldCargoLegs(ctx, row, dz, covered, stillNeeded, tripPick, rowIsLogs,
                                  rowPerUnit, legs, extraReloadHints)) {
            addedTrackedLeg = true;
            continue;
        }
        if (TryEmitNoLocalSourceLegs(ctx, row, dz, covered, stillNeeded, tripPick, tripDeliver,
                                     rowIsLogs, rowPerUnit, legs, extraReloadHints,
                                     addedTrackedLeg)) {
            continue;
        }

        LegSpec leg;
        leg.dropKind = RouteStopKind::Dropoff;
        leg.dropoffZoneId = dz->name;
        leg.dropoffZoneName = ctx.strings.ZoneName(*dz);
        leg.dropoffX = dz->x;
        leg.dropoffZ = dz->z;
        leg.item.cargoId = row.cargoId;
        leg.item.cargoName = row.cargoName;
        leg.item.count = tripDeliver;
        leg.item.hasLogs = rowIsLogs;
        leg.item.slots = rowIsLogs ? 0 : (row.slots * tripDeliver);
        leg.item.questId = ctx.out.tracked.questId;
        leg.item.questTitle = ctx.out.tracked.title;
        leg.item.isTracked = true;
        leg.item.stageIndex = ctx.out.tracked.stageIndex;
        leg.item.actionId = row.actionId;

        if (row.hasLocalSource && tripPick > 0) {
            if (const Zone* pz = ctx.level.FindZone(row.sourceZoneId); pz && pz->name != dz->name) {
                if (TryEmitSplitFiniteWarehouseLegs(ctx, row, pz, dz, covered, tripPick, rowIsLogs,
                                                    rowPerUnit, remainingZoneStock, legs)) {
                    addedTrackedLeg = true;
                    continue;
                }
                leg.hasPickup = true;
                leg.isStagedPickup = row.sourceIsStaged;
                leg.pickupCount = tripPick;
                leg.item.baselineCarried = covered;
                leg.pickupZoneId = pz->name;
                leg.pickupZoneName = ctx.strings.ZoneName(*pz);
                leg.pickupX = pz->x;
                leg.pickupZ = pz->z;
                if (row.sourceIsCraft) {
                    EmitCraftInputPrerequisiteLegs(ctx, row, pz, tripPick, leg, remainingCarried,
                                                   legs);
                }
            }
        }
        legs.push_back(std::move(leg));
        addedTrackedLeg = true;
    }
}

void EmitTrackedNonCargoLegs(const LogisticsBuildContext& ctx, const Zone* fallbackDrop,
                             const std::vector<ReloadHint>& extraReloadHints,
                             std::vector<LegSpec>& legs, bool& addedTrackedLeg) {
    // Emit proper 2-stop TOW -> DROP OFF legs for tracked vehicle/trailer recoveries,
    // multi-stop Visit legs for multi-zone visit/action tasks, and Repair stops even
    // when mixed with cargo deliveries on the same stage.
    const auto trActIt = ctx.activeById.find(ctx.out.tracked.questId);
    auto emitTrackedTruckLeg = [&](const std::string& truckId, const std::string& dropZoneId) {
        const Zone* dz = ctx.level.FindZone(dropZoneId);
        if (!dz) dz = fallbackDrop;
        if (!dz) return;
        const WorldVehicleEntry* veh = FindRegionVehicle(ctx, truckId);
        const std::string vLabel = FormatVehicleLabel(truckId, veh);
        const bool hitched = IsMissionTrailerHitched(ctx, truckId, veh);
        const bool offMap =
            veh != nullptr && !veh->levelId.empty() && veh->levelId != ctx.level.id;
        LegSpec leg;
        leg.dropKind = RouteStopKind::Dropoff;
        leg.dropoffZoneId = dz->name;
        leg.dropoffZoneName = ctx.strings.ZoneName(*dz);
        leg.dropoffX = dz->x;
        leg.dropoffZ = dz->z;
        leg.item.questId = ctx.out.tracked.questId;
        leg.item.questTitle = ctx.out.tracked.title;
        leg.item.isTracked = true;
        leg.item.note = hitched ? ("Deliver hitched " + vLabel)
                                : (veh ? ("Tow " + vLabel) : FormatTruckDelivery(truckId));
        if (hitched) {
            // Already attached: skip pickup stop and route directly to dropoff.
        } else if (offMap) {
            // The trailer is on another map: route via the next gateway hop.
            const GatewayHopResult gw = FindNextGatewayToward(ctx, veh->levelId);
            leg.item.note =
                "Via gateway: pick up " + vLabel + " on " + ctx.strings.LevelName(veh->levelId);
            if (gw.gateway != nullptr) {
                leg.hasPickup = true;
                leg.isGatewayPickup = true;
                leg.pickupZoneId = "__gw_" + gw.gateway->name;
                leg.pickupZoneName = ctx.strings.LevelName(veh->levelId);
                leg.pickupX = gw.gateway->x;
                leg.pickupZ = gw.gateway->z;
                leg.pickupCount = 0;
            }
        } else if (veh) {
            leg.hasPickup = true;
            leg.pickupZoneId = "__veh_" + truckId;
            leg.pickupZoneName = vLabel;
            leg.pickupX = veh->x;
            leg.pickupZ = veh->z;
            leg.pickupCount = 0;
        } else {
            leg.item.note = FormatTruckDelivery(truckId) + " · location unknown";
        }
        legs.push_back(std::move(leg));
        addedTrackedLeg = true;
    };
    auto emitTrackedVisitLeg = [&](const std::string& zoneId, const char* prefix) {
        const Zone* vz = ctx.level.FindZone(zoneId);
        if (!vz) return;
        LegSpec leg;
        leg.hasPickup = false;
        leg.dropKind = RouteStopKind::Visit;
        leg.dropoffZoneId = vz->name;
        leg.dropoffZoneName = ctx.strings.ZoneName(*vz);
        leg.dropoffX = vz->x;
        leg.dropoffZ = vz->z;
        leg.item.questId = ctx.out.tracked.questId;
        leg.item.questTitle = ctx.out.tracked.title;
        leg.item.isTracked = true;
        leg.item.note = std::string(prefix) + ctx.strings.ZoneName(*vz);
        legs.push_back(std::move(leg));
        addedTrackedLeg = true;
    };

    if (trActIt != ctx.activeById.end()) {
        for (const TruckNeed& tn : trActIt->second->trucks) {
            if (tn.delivered) continue;
            if (!tn.map.empty() && tn.map != ctx.level.id) continue;
            emitTrackedTruckLeg(tn.truckId, tn.zone);
        }
        for (const VisitNeed& vn : trActIt->second->visits) {
            if (vn.visited) continue;
            if (!vn.map.empty() && vn.map != ctx.level.id) continue;
            emitTrackedVisitLeg(vn.zone, "Visit ");
        }
        for (const RepairNeed& rn : trActIt->second->repairs) {
            if (rn.repaired && rn.refueled) continue;
            const WorldVehicleEntry* veh = FindWorldVehicle(ctx, rn.truckId);
            if (!veh) continue;
            const std::string vLabel = FormatVehicleLabel(rn.truckId, veh);
            const char* verb = (!rn.repaired && !rn.refueled)
                                   ? "Repair & Refuel "
                                   : (!rn.repaired ? "Repair " : "Refuel ");
            LegSpec leg;
            leg.hasPickup = false;
            leg.dropKind = RouteStopKind::Visit;
            leg.dropoffZoneId = "__repair_" + rn.truckId;
            leg.dropoffZoneName = vLabel;
            leg.dropoffX = veh->x;
            leg.dropoffZ = veh->z;
            leg.item.questId = ctx.out.tracked.questId;
            leg.item.questTitle = ctx.out.tracked.title;
            leg.item.isTracked = true;
            leg.item.note = std::string(verb) + vLabel;
            legs.push_back(std::move(leg));
            addedTrackedLeg = true;
        }
    } else if (const Quest* tq = ctx.level.FindQuest(ctx.out.tracked.questId);
               tq && !tq->stages.empty()) {
        const size_t stIdx = std::min<size_t>(
            static_cast<size_t>(std::max(0, ctx.out.tracked.stageIndex)), tq->stages.size() - 1);
        const QuestStage& tst = tq->stages[stIdx];
        for (const StageTruck& tr : tst.trucks) {
            if (!tr.map.empty() && tr.map != ctx.level.id) continue;
            emitTrackedTruckLeg(tr.truckId, tr.zone);
        }
        for (const StageZoneRef& vr : tst.visits) {
            if (!vr.map.empty() && vr.map != ctx.level.id) continue;
            emitTrackedVisitLeg(vr.zone, "Visit ");
        }
        for (const StageZoneRef& ar : tst.actions) {
            if (!ar.map.empty() && ar.map != ctx.level.id) continue;
            emitTrackedVisitLeg(ar.zone, "Action at ");
        }
        for (const StageTruck& rp : tst.repairs) {
            if (!rp.map.empty() && rp.map != ctx.level.id) continue;
            const WorldVehicleEntry* veh = FindWorldVehicle(ctx, rp.truckId);
            if (!veh) continue;
            const std::string vLabel = FormatVehicleLabel(rp.truckId, veh);
            LegSpec leg;
            leg.hasPickup = false;
            leg.dropKind = RouteStopKind::Visit;
            leg.dropoffZoneId = "__repair_" + rp.truckId;
            leg.dropoffZoneName = vLabel;
            leg.dropoffX = veh->x;
            leg.dropoffZ = veh->z;
            leg.item.questId = ctx.out.tracked.questId;
            leg.item.questTitle = ctx.out.tracked.title;
            leg.item.isTracked = true;
            leg.item.stageIndex = ctx.out.tracked.stageIndex;
            leg.item.note = "Repair & Refuel " + vLabel;
            legs.push_back(std::move(leg));
            addedTrackedLeg = true;
        }
    }

    if (!addedTrackedLeg && extraReloadHints.empty() && fallbackDrop) {
        LegSpec leg;
        leg.hasPickup = false;
        leg.dropKind = RouteStopKind::Visit;
        leg.dropoffZoneId = fallbackDrop->name;
        leg.dropoffZoneName = ctx.strings.ZoneName(*fallbackDrop);
        leg.dropoffX = fallbackDrop->x;
        leg.dropoffZ = fallbackDrop->z;
        leg.item.questId = ctx.out.tracked.questId;
        leg.item.questTitle = ctx.out.tracked.title;
        leg.item.isTracked = true;
        leg.item.note =
            ctx.out.tracked.fallbackSummary.empty() ? "Objective" : ctx.out.tracked.fallbackSummary;
        legs.push_back(std::move(leg));
    }
}

void EmitCrossMapReturnLegs(const LogisticsBuildContext& ctx,
                            std::unordered_map<std::string, int>& remainingCarried,
                            std::vector<LegSpec>& legs) {
    // Player is on a sourcing/transit map for an off-map tracked contract: pick up any
    // mission trailer or locally supplied cargo on THIS map, then head to the gateway
    // back toward the tracked contract's map.
    const GatewayHopResult returnGw = FindNextGatewayToward(ctx, ctx.out.tracked.mapId);
    if (returnGw.gateway == nullptr) return;

    const Zone* gw = returnGw.gateway;
    const std::string gwName = ctx.strings.ZoneName(*gw);
    bool emittedCrossMap = false;

    const auto emitCrossMapTruck = [&](const std::string& truckId) {
        const WorldVehicleEntry* veh = FindRegionVehicle(ctx, truckId);
        if (!veh) return;
        if (!veh->levelId.empty() && veh->levelId != ctx.level.id) return;
        const std::string vLabel = FormatVehicleLabel(truckId, veh);
        const bool hitched = IsMissionTrailerHitched(ctx, truckId, veh);
        LegSpec leg;
        leg.dropKind = RouteStopKind::Visit;
        leg.dropoffZoneId = gw->name;
        leg.dropoffZoneName = gwName;
        leg.dropoffX = gw->x;
        leg.dropoffZ = gw->z;
        leg.item.questId = ctx.out.tracked.questId;
        leg.item.questTitle = ctx.out.tracked.title;
        leg.item.isTracked = true;
        if (!hitched) {
            leg.hasPickup = true;
            leg.pickupZoneId = "__veh_" + truckId;
            leg.pickupZoneName = vLabel;
            leg.pickupX = veh->x;
            leg.pickupZ = veh->z;
            leg.pickupCount = 0;
            leg.item.note = "Tow " + vLabel + " -> " + ctx.out.tracked.mapName;
        } else {
            leg.item.note = "Take hitched " + vLabel + " -> " + ctx.out.tracked.mapName;
        }
        legs.push_back(std::move(leg));
        emittedCrossMap = true;
    };

    if (const auto trActIt = ctx.activeById.find(ctx.out.tracked.questId);
        trActIt != ctx.activeById.end()) {
        for (const TruckNeed& tn : trActIt->second->trucks) {
            if (!tn.delivered) emitCrossMapTruck(tn.truckId);
        }
    }
    int freeCrossSlots =
        (!ctx.allowOverpack && ctx.slotBudget > 0)
            ? std::max(0, ctx.slotBudget - ctx.out.tracked.occupiedSlots)
            : -1;
    for (const TrackedCargoRow& row : ctx.out.tracked.cargoRows) {
        if (row.kind != TrackedRowKind::Cargo) continue;
        if (ctx.routeMode == RouteMode::Hauling && row.slots < 0) continue;
        const int rem = std::max(0, row.aim - row.cur);
        if (rem <= 0) continue;
        int& availCarried = remainingCarried[row.cargoId];
        const int covered = std::min(rem, availCarried);
        availCarried -= covered;
        const int stillNeeded = rem - covered;
        const bool isLogRow = (row.slots < 0);
        const int unitSlots = isLogRow ? 0 : std::max(1, row.slots);

        // Already carrying the off-map tracked cargo on this truck: route straight to the gateway!
        if (covered > 0 && (stillNeeded <= 0 || !row.hasLocalSource ||
                            (freeCrossSlots >= 0 && !isLogRow && freeCrossSlots < unitSlots))) {
            LegSpec leg;
            leg.hasPickup = false;
            leg.dropKind = RouteStopKind::Visit;
            leg.dropoffZoneId = gw->name;
            leg.dropoffZoneName = gwName;
            leg.dropoffX = gw->x;
            leg.dropoffZ = gw->z;
            leg.item.cargoId = row.cargoId;
            leg.item.cargoName = row.cargoName;
            leg.item.count = covered;
            leg.item.baselineCarried = covered;
            leg.item.hasLogs = isLogRow;
            leg.item.slots = isLogRow ? 0 : (unitSlots * covered);
            leg.item.questId = ctx.out.tracked.questId;
            leg.item.questTitle = ctx.out.tracked.title;
            leg.item.isTracked = true;
            leg.item.note = "Deliver " + std::to_string(covered) + " " + row.cargoName + " -> " +
                            ctx.out.tracked.mapName;
            legs.push_back(std::move(leg));
            emittedCrossMap = true;
            continue;
        }
        if (stillNeeded <= 0 || !row.hasLocalSource) continue;
        // In Bulk Hauling mode with no off-map cargo onboard yet, stay on the current map's Bulk Hub
        // instead of hijacking the local haul into a cross-map gateway trip.
        if (ctx.routeMode == RouteMode::Hauling && covered == 0 && !ctx.uniqueCandidates.empty()) {
            continue;
        }
        const Zone* pz =
            row.sourceIsWorldCargo ? nullptr : ctx.level.FindZone(row.sourceZoneId);
        if (!row.sourceIsWorldCargo && (!pz || pz->name == gw->name)) continue;

        int take = stillNeeded;
        if (freeCrossSlots >= 0 && !isLogRow) {
            const int maxFit = freeCrossSlots / unitSlots;
            if (maxFit <= 0) continue;
            take = std::min(take, maxFit);
            freeCrossSlots = std::max(0, freeCrossSlots - take * unitSlots);
        }
        if (take <= 0) continue;

        LegSpec leg;
        leg.hasPickup = true;
        leg.isWorldCargoPickup = row.sourceIsWorldCargo;
        leg.isPreloadedTrailerPickup = row.sourceIsPreloadedTrailer;
        leg.isStagedPickup = row.sourceIsStaged;
        leg.pickupCount = take;
        leg.pickupZoneId = row.sourceIsWorldCargo ? row.sourceZoneId : pz->name;
        leg.pickupZoneName =
            row.sourceIsWorldCargo ? row.sourceZoneName : ctx.strings.ZoneName(*pz);
        leg.pickupX = row.sourceIsWorldCargo ? row.sourceX : pz->x;
        leg.pickupZ = row.sourceIsWorldCargo ? row.sourceZ : pz->z;
        leg.dropKind = RouteStopKind::Visit;
        leg.dropoffZoneId = gw->name;
        leg.dropoffZoneName = gwName;
        leg.dropoffX = gw->x;
        leg.dropoffZ = gw->z;
        leg.item.cargoId = row.cargoId;
        leg.item.cargoName = row.cargoName;
        leg.item.count = take + covered;
        leg.item.baselineCarried = covered;
        leg.item.hasLogs = isLogRow;
        leg.item.slots = isLogRow ? 0 : (unitSlots * (take + covered));
        leg.item.questId = ctx.out.tracked.questId;
        leg.item.questTitle = ctx.out.tracked.title;
        leg.item.isTracked = true;
        leg.item.note = "Haul " + std::to_string(take + covered) + " " + row.cargoName + " -> " +
                        ctx.out.tracked.mapName;
        legs.push_back(std::move(leg));
        emittedCrossMap = true;
    }
    if (!emittedCrossMap) {
        // If player explicitly pinned local jobs on this map (or is in Bulk Hauling mode with
        // local cargo opportunities), do NOT force an unwanted gateway detour back to an off-map
        // mission that has nothing to pick up on this map.
        const bool hasLocalPins =
            (ctx.planner != nullptr && !ctx.planner->selectedKeys.empty());
        const bool haulingWithLocalWork =
            (ctx.routeMode == RouteMode::Hauling) && !ctx.uniqueCandidates.empty();
        if (hasLocalPins || haulingWithLocalWork) {
            return;
        }
        LegSpec leg;
        leg.hasPickup = false;
        leg.dropKind = RouteStopKind::Visit;
        leg.dropoffZoneId = gw->name;
        leg.dropoffZoneName = gwName;
        leg.dropoffX = gw->x;
        leg.dropoffZ = gw->z;
        leg.item.questId = ctx.out.tracked.questId;
        leg.item.questTitle = ctx.out.tracked.title;
        leg.item.isTracked = true;
        const bool gwHasMap = !ctx.out.tracked.mapName.empty() &&
                              gwName.find(ctx.out.tracked.mapName) != std::string::npos;
        std::string offReason =
            gwHasMap ? ("Tracked: " + ctx.out.tracked.title)
                     : ("To " + ctx.out.tracked.mapName + " · " + ctx.out.tracked.title);
        if (!ctx.out.tracked.cargoRows.empty()) {
            const TrackedCargoRow& r0 = ctx.out.tracked.cargoRows.front();
            if (r0.kind == TrackedRowKind::Cargo && !r0.cargoName.empty() && r0.aim > 0) {
                const std::string prog =
                    r0.cargoName + " " + std::to_string(r0.cur) + "/" + std::to_string(r0.aim);
                offReason = gwHasMap ? ("Tracked: " + prog)
                                     : ("To " + ctx.out.tracked.mapName + " · " + prog);
            }
        }
        leg.item.note = std::move(offReason);
        legs.push_back(std::move(leg));
    }
}

void EmitBundledSuggestionLegs(const LogisticsBuildContext& ctx,
                               std::unordered_map<std::string, int>& remainingCarried,
                               std::vector<LegSpec>& legs, std::set<std::string>& bundledQuestIds) {
    for (const TripSuggestion& ts : ctx.uniqueCandidates) {
        if (!ctx.activeBundledKeys.count(ts.key)) continue;
        bundledQuestIds.insert(ts.questId);

        LegSpec leg;
        leg.hasPickup = ts.hasPickup;
        leg.isWorldCargoPickup = ts.isWorldCargoPickup;
        leg.isPreloadedTrailerPickup = ts.isPreloadedTrailerPickup;
        leg.dropKind = (ts.badge == TripBadgeKind::Accept)
                           ? RouteStopKind::Accept
                           : ((!ts.cargoId.empty() || ts.isVehicleRecovery)
                                  ? RouteStopKind::Dropoff
                                  : RouteStopKind::Visit);
        leg.pickupZoneId = ts.pickupZoneId;
        leg.pickupZoneName = ts.pickupZoneName;
        leg.pickupX = ts.pickupX;
        leg.pickupZ = ts.pickupZ;
        leg.dropoffZoneId = ts.dropoffZoneId;
        leg.dropoffZoneName = ts.dropoffZoneName;
        leg.dropoffX = ts.dropoffX;
        leg.dropoffZ = ts.dropoffZ;
        leg.item.cargoId = ts.cargoId;
        leg.item.cargoName = ts.cargoName;
        leg.item.count = ts.countNeeded;
        leg.item.slots = ts.slots;
        leg.item.hasLogs = ts.hasLogs;
        leg.item.questId = ts.questId;
        leg.item.questTitle = ts.questTitle;
        leg.item.isTracked = false;
        leg.item.note = ts.actionHint;
        leg.item.isPreStage = ts.isPreStage;
        leg.item.isLocked = ts.isLocked;
        leg.item.action = (ts.isPreStage || ts.isLocked) ? RouteItemAction::StageNearby
                                                         : RouteItemAction::Deliver;
        leg.isStagedPickup = ts.isStagedRetrieval;
        leg.pickupCount = ts.countNeeded;
        if (!ts.cargoId.empty() && ts.countNeeded > 0) {
            int& availCarried = remainingCarried[ts.cargoId];
            const int covered = std::min(ts.countNeeded, availCarried);
            availCarried -= covered;
            if (leg.hasPickup) {
                const int stillNeeded = ts.countNeeded - covered;
                if (stillNeeded <= 0) {
                    leg.hasPickup = false;
                    leg.pickupCount = 0;
                } else {
                    leg.pickupCount = stillNeeded;
                    leg.item.baselineCarried = covered;
                }
            }
        }
        // Unaccepted tasks require visiting the task giver before dropoff/completion
        // (and before picking up cargo when the task spawns its cargo upon acceptance).
        const Zone* acceptGz = nullptr;
        if (leg.dropKind != RouteStopKind::Accept && !ts.giverZoneId.empty() &&
            ts.giverZoneId != ts.dropoffZoneId) {
            acceptGz = ctx.level.FindZone(ts.giverZoneId);
            if (acceptGz) {
                leg.needsAccept = true;
                leg.mustAcceptBeforePickup = ts.pickupSpawnsOnAccept;
                leg.acceptZoneId = acceptGz->name;
                leg.acceptZoneName = ctx.strings.ZoneName(*acceptGz);
                leg.acceptX = acceptGz->x;
                leg.acceptZ = acceptGz->z;
            }
        }

        // Multi-pallet dropped cargo bundled task: split pickup counts cleanly across each
        // pickup spot and keep the full dropoff requirement on the primary leg only.
        if (ts.hasPickup && !ts.extraPickupSpots.empty()) {
            if (!ts.primaryPickupSpotName.empty()) {
                leg.pickupZoneName = ts.primaryPickupSpotName;
            }
            const int totalToPick = leg.pickupCount;
            const int perUnit =
                ts.hasLogs ? 0 : (ts.countNeeded > 0 ? std::max(1, ts.slots / ts.countNeeded) : 1);
            int remToAssign = totalToPick;
            const int firstTake = std::min(remToAssign, std::max(1, ts.primaryPickupCount));
            leg.pickupCount = firstTake;
            remToAssign = std::max(0, remToAssign - firstTake);
            legs.push_back(std::move(leg));

            for (size_t si = 0; si < ts.extraPickupSpots.size() && remToAssign > 0; ++si) {
                const PickupSpot& sp = ts.extraPickupSpots[si];
                const Zone* epz = ctx.level.FindZone(sp.zoneId);
                if (!epz) continue;
                const int spotCap = std::max(1, sp.count);
                const int take = (si + 1 == ts.extraPickupSpots.size())
                                     ? remToAssign
                                     : std::min(remToAssign, spotCap);
                remToAssign = std::max(0, remToAssign - take);

                LegSpec epLeg;
                epLeg.hasPickup = true;
                epLeg.pickupCount = take;
                epLeg.pickupZoneId = epz->name;
                epLeg.pickupZoneName = ctx.strings.ZoneName(*epz);
                epLeg.pickupX = epz->x;
                epLeg.pickupZ = epz->z;
                epLeg.dropKind = RouteStopKind::Dropoff;
                epLeg.dropoffZoneId = ts.dropoffZoneId;
                epLeg.dropoffZoneName = ts.dropoffZoneName;
                epLeg.dropoffX = ts.dropoffX;
                epLeg.dropoffZ = ts.dropoffZ;
                epLeg.item.cargoId = ts.cargoId;
                epLeg.item.cargoName = ts.cargoName;
                epLeg.item.count = take;
                epLeg.item.hasLogs = ts.hasLogs;
                epLeg.item.slots = ts.hasLogs ? 0 : perUnit * take;
                epLeg.item.questId = ts.questId;
                epLeg.item.questTitle = ts.questTitle;
                epLeg.item.isTracked = false;
                epLeg.skipDropoffItem = true;
                if (acceptGz && acceptGz->name != epz->name) {
                    epLeg.needsAccept = true;
                    epLeg.mustAcceptBeforePickup = ts.pickupSpawnsOnAccept;
                    epLeg.acceptZoneId = acceptGz->name;
                    epLeg.acceptZoneName = ctx.strings.ZoneName(*acceptGz);
                    epLeg.acceptX = acceptGz->x;
                    epLeg.acceptZ = acceptGz->z;
                }
                legs.push_back(std::move(epLeg));
            }
        } else {
            legs.push_back(std::move(leg));
        }

        // Multi-visit bundled task: add remaining visit zones to the route plan too
        for (const std::string& extraZid : ts.extraVisitZoneIds) {
            if (const Zone* ez = ctx.level.FindZone(extraZid)) {
                LegSpec extraLeg;
                extraLeg.hasPickup = false;
                extraLeg.dropKind = RouteStopKind::Visit;
                extraLeg.dropoffZoneId = ez->name;
                extraLeg.dropoffZoneName = ctx.strings.ZoneName(*ez);
                extraLeg.dropoffX = ez->x;
                extraLeg.dropoffZ = ez->z;
                extraLeg.item.questId = ts.questId;
                extraLeg.item.questTitle = ts.questTitle;
                extraLeg.item.isTracked = false;
                extraLeg.item.note = "Visit " + extraLeg.dropoffZoneName;
                if (acceptGz && acceptGz->name != ez->name) {
                    extraLeg.needsAccept = true;
                    extraLeg.acceptZoneId = acceptGz->name;
                    extraLeg.acceptZoneName = ctx.strings.ZoneName(*acceptGz);
                    extraLeg.acceptX = acceptGz->x;
                    extraLeg.acceptZ = acceptGz->z;
                }
                legs.push_back(std::move(extraLeg));
            }
        }
    }
}

void EmitAutoPilotLeg(const LogisticsBuildContext& ctx, std::vector<LegSpec>& legs,
                      bool& autoSuggestedRoute, std::string& autoSuggestedTitle) {
    // Zero-Planning "What's Next?" Seamless Auto-Pilot:
    // When nothing is tracked on this map (or Bulk Hauling skipped an unrelated off-map tracked
    // quest), nothing is manually selected, and the bed is empty, auto-guide to the best
    // immediately-actionable local job so the player can keep driving without opening menus.
    const bool allowOffMapHaulFallback =
        (ctx.routeMode == RouteMode::Hauling) && ctx.out.tracked.hasTracked &&
        !ctx.out.tracked.onCurrentMap;
    if (!legs.empty() || (ctx.out.tracked.hasTracked && !allowOffMapHaulFallback) ||
        ctx.out.onboardHold || ctx.uniqueCandidates.empty()) {
        return;
    }
    const TripSuggestion* bestAuto = nullptr;
    for (const TripSuggestion& cand : ctx.uniqueCandidates) {
        if (cand.dropoffZoneId.empty() && !cand.hasPickup) continue;
        if (!cand.cargoId.empty() &&
            IsPlannerKeyExcluded(ctx.planner, cand.questId, cand.cargoId)) {
            continue;
        }
        if (allowOffMapHaulFallback && cand.fromBulkHub && !cand.hasLogs) {
            bestAuto = &cand;
            break;
        }
        if (!cand.hasLogs && !bestAuto) {
            bestAuto = &cand;
            if (!allowOffMapHaulFallback) break;
        }
    }
    if (!bestAuto) {
        for (const TripSuggestion& cand : ctx.uniqueCandidates) {
            if (cand.dropoffZoneId.empty() && !cand.hasPickup) continue;
            if (!cand.cargoId.empty() &&
                IsPlannerKeyExcluded(ctx.planner, cand.questId, cand.cargoId)) {
                continue;
            }
            bestAuto = &cand;
            break;
        }
    }
    if (!bestAuto) return;

    autoSuggestedRoute = true;
    autoSuggestedTitle = bestAuto->questTitle;
    LegSpec leg;
    leg.hasPickup = bestAuto->hasPickup;
    leg.isWorldCargoPickup = bestAuto->isWorldCargoPickup;
    leg.isPreloadedTrailerPickup = bestAuto->isPreloadedTrailerPickup;
    leg.isStagedPickup = bestAuto->isStagedRetrieval;
    leg.dropKind = (bestAuto->badge == TripBadgeKind::Accept)
                       ? RouteStopKind::Accept
                       : ((!bestAuto->cargoId.empty() || bestAuto->isVehicleRecovery)
                              ? RouteStopKind::Dropoff
                              : RouteStopKind::Visit);
    leg.pickupZoneId = bestAuto->pickupZoneId;
    leg.pickupZoneName = bestAuto->pickupZoneName;
    leg.pickupX = bestAuto->pickupX;
    leg.pickupZ = bestAuto->pickupZ;
    leg.dropoffZoneId = bestAuto->dropoffZoneId;
    leg.dropoffZoneName = bestAuto->dropoffZoneName;
    leg.dropoffX = bestAuto->dropoffX;
    leg.dropoffZ = bestAuto->dropoffZ;
    leg.item.cargoId = bestAuto->cargoId;
    leg.item.cargoName = bestAuto->cargoName;
    leg.item.count = bestAuto->countNeeded;
    leg.item.slots = bestAuto->slots;
    leg.item.hasLogs = bestAuto->hasLogs;
    leg.item.questId = bestAuto->questId;
    leg.item.questTitle = bestAuto->questTitle;
    leg.item.isTracked = false;
    leg.item.note = bestAuto->actionHint;
    leg.item.isPreStage = bestAuto->isPreStage;
    leg.item.isLocked = bestAuto->isLocked;
    leg.item.action = (bestAuto->isPreStage || bestAuto->isLocked)
                          ? RouteItemAction::StageNearby
                          : RouteItemAction::Deliver;
    leg.pickupCount = bestAuto->countNeeded;
    if (leg.dropKind != RouteStopKind::Accept && !bestAuto->giverZoneId.empty() &&
        bestAuto->giverZoneId != bestAuto->dropoffZoneId &&
        (bestAuto->status == QuestStatus::Unaccepted ||
         bestAuto->status == QuestStatus::Discovered)) {
        if (const Zone* gz = ctx.level.FindZone(bestAuto->giverZoneId)) {
            leg.needsAccept = true;
            leg.mustAcceptBeforePickup = bestAuto->pickupSpawnsOnAccept;
            leg.acceptZoneId = gz->name;
            leg.acceptZoneName = ctx.strings.ZoneName(*gz);
            leg.acceptX = gz->x;
            leg.acceptZ = gz->z;
        }
    }
    legs.push_back(std::move(leg));
}

void CoalesceLegsIntoRawStops(const LogisticsBuildContext& ctx, const std::vector<LegSpec>& legs,
                              std::vector<RawStop>& rawStops, float& separateTripsMeters) {
    // Coalesce stops at the same (kind, zoneId) and build precedence masks
    std::unordered_map<std::string, int> stopMap;
    auto findOrCreateStop = [&](RouteStopKind kind, const std::string& zid,
                                const std::string& zname, float x, float z) -> int {
        const std::string k = std::to_string(static_cast<int>(kind)) + "|" + zid;
        auto it = stopMap.find(k);
        if (it != stopMap.end()) return it->second;
        const int idx = static_cast<int>(rawStops.size());
        RawStop rs;
        rs.kind = kind;
        rs.zoneId = zid;
        rs.zoneName = zname;
        rs.x = x;
        rs.z = z;
        rawStops.push_back(std::move(rs));
        stopMap.emplace(k, idx);
        return idx;
    };

    std::vector<CraftInputLink> craftInputLinks;
    for (const LegSpec& leg : legs) {
        if (!leg.item.cargoId.empty() &&
            IsPlannerKeyExcluded(ctx.planner, leg.item.questId, leg.item.cargoId)) {
            continue;
        }
        int pkIdx = -1;
        int accIdx = -1;
        if (leg.needsAccept && !leg.acceptZoneId.empty()) {
            accIdx = findOrCreateStop(RouteStopKind::Accept, leg.acceptZoneId, leg.acceptZoneName,
                                      leg.acceptX, leg.acceptZ);
            RouteStopItem accItem = leg.item;
            accItem.note = (leg.mustAcceptBeforePickup && !leg.item.cargoName.empty())
                               ? ("Accept to spawn " + std::to_string(leg.item.count) + " " +
                                  leg.item.cargoName)
                               : "Accept task first";
            bool dupAcc = false;
            for (auto& existing : rawStops[static_cast<size_t>(accIdx)].items) {
                if (existing.questId == accItem.questId) {
                    if (leg.mustAcceptBeforePickup && existing.note == "Accept task first") {
                        existing.note = accItem.note;
                    }
                    dupAcc = true;
                    break;
                }
            }
            if (!dupAcc) rawStops[static_cast<size_t>(accIdx)].items.push_back(std::move(accItem));
        }
        if (leg.hasPickup && !leg.pickupZoneId.empty()) {
            pkIdx = findOrCreateStop(RouteStopKind::Pickup, leg.pickupZoneId, leg.pickupZoneName,
                                     leg.pickupX, leg.pickupZ);
            RouteStopItem pickupItem = leg.item;
            if (leg.isStagedPickup) {
                pickupItem.action = RouteItemAction::RetrieveAndPack;
                pickupItem.isPreStage = false;
                pickupItem.isLocked = false;
                if (pickupItem.note.empty()) pickupItem.note = "Retrieve & pack";
            }
            if (leg.pickupCount > 0 && leg.pickupCount < pickupItem.count) {
                const int perUnit = pickupItem.count > 0 ? pickupItem.slots / pickupItem.count : 0;
                pickupItem.count = leg.pickupCount;
                pickupItem.slots = pickupItem.hasLogs ? 0 : perUnit * leg.pickupCount;
            }
            RawStop& pkStop = rawStops[static_cast<size_t>(pkIdx)];
            pkStop.items.push_back(pickupItem);
            pkStop.deltaSlots += pickupItem.slots;
            if (leg.isCraftPickup) {
                pkStop.isCraft = true;
                if (pkStop.craftRecipeHint.empty() && !leg.craftRecipeHint.empty()) {
                    pkStop.craftRecipeHint = leg.craftRecipeHint;
                }
            }
            if (leg.isGatewayPickup) pkStop.isGateway = true;
            if (leg.isWorldCargoPickup) pkStop.isWorldCargo = true;
            if (leg.isPreloadedTrailerPickup) pkStop.isPreloadedTrailer = true;
            if (leg.isCraftInput && !leg.craftTargetZoneId.empty()) {
                craftInputLinks.push_back(
                    CraftInputLink{pkIdx, leg.craftTargetZoneId, pickupItem.slots});
            }
            if (leg.mustAcceptBeforePickup) {
                pkStop.spawnsAfterAccept = true;
                if (accIdx >= 0 && accIdx != pkIdx) {
                    pkStop.prereqIndices.insert(accIdx);
                }
            }
            if (!leg.dropoffZoneId.empty()) {
                separateTripsMeters +=
                    RoadOrStraightDist(ctx, ctx.gs.position.x, ctx.gs.position.z, leg.pickupX,
                                       leg.pickupZ, false) +
                    RoadOrStraightDist(ctx, leg.pickupX, leg.pickupZ, leg.dropoffX, leg.dropoffZ,
                                       true);
            } else {
                separateTripsMeters += RoadOrStraightDist(
                    ctx, ctx.gs.position.x, ctx.gs.position.z, leg.pickupX, leg.pickupZ, false);
            }
        } else if (!leg.dropoffZoneId.empty()) {
            separateTripsMeters += RoadOrStraightDist(ctx, ctx.gs.position.x, ctx.gs.position.z,
                                                      leg.dropoffX, leg.dropoffZ, false);
        }
        if (!leg.dropoffZoneId.empty()) {
            const int dpIdx = findOrCreateStop(leg.dropKind, leg.dropoffZoneId, leg.dropoffZoneName,
                                               leg.dropoffX, leg.dropoffZ);
            if (!leg.skipDropoffItem) {
                rawStops[static_cast<size_t>(dpIdx)].items.push_back(leg.item);
                if (leg.dropKind == RouteStopKind::Dropoff) {
                    rawStops[static_cast<size_t>(dpIdx)].deltaSlots -= leg.item.slots;
                }
            }
            if (pkIdx >= 0 && pkIdx != dpIdx) {
                rawStops[static_cast<size_t>(dpIdx)].prereqIndices.insert(pkIdx);
            }
            if (accIdx >= 0 && accIdx != dpIdx) {
                rawStops[static_cast<size_t>(dpIdx)].prereqIndices.insert(accIdx);
            }
        }
    }

    for (const CraftInputLink& link : craftInputLinks) {
        const std::string craftKey =
            std::to_string(static_cast<int>(RouteStopKind::Pickup)) + "|" + link.craftZoneId;
        if (const auto cit = stopMap.find(craftKey);
            cit != stopMap.end() && cit->second != link.inputStopIdx) {
            RawStop& craftStop = rawStops[static_cast<size_t>(cit->second)];
            craftStop.prereqIndices.insert(link.inputStopIdx);
            // Raw material slots are consumed during crafting rather than stacked on top
            // of the crafted output slots.
            craftStop.deltaSlots -= link.inputSlots;
        }
    }
}

void EvaluateRawStopCompletion(const LogisticsBuildContext& ctx, std::vector<RawStop>& rawStops) {
    // Compute cargo-aware visitKey + live truck bed / overpacked cargo coverage per stop
    // using a mutable pool of effectiveCarried so multiple pickups cannot double-count
    // the same crates. Reserve baselineCarried first across all pickups.
    std::unordered_map<std::string, int> pickupPackedPool;
    std::unordered_map<std::string, int> pickupTotalPool;
    for (const auto& [cid, cc] : ctx.effectiveCarried) {
        if (cc.packedCount > 0) pickupPackedPool[cid] = cc.packedCount;
        if (cc.total() > 0) pickupTotalPool[cid] = cc.total();
    }
    for (const RawStop& rs : rawStops) {
        if (rs.kind != RouteStopKind::Pickup) continue;
        for (const RouteStopItem& it : rs.items) {
            if (!it.cargoId.empty() && it.baselineCarried > 0) {
                pickupPackedPool[it.cargoId] =
                    std::max(0, pickupPackedPool[it.cargoId] - it.baselineCarried);
                pickupTotalPool[it.cargoId] =
                    std::max(0, pickupTotalPool[it.cargoId] - it.baselineCarried);
            }
        }
    }
    for (RawStop& rs : rawStops) {
        std::unordered_map<std::string, int> totalRequiredByCargo;
        for (const RouteStopItem& it : rs.items) {
            if (!it.cargoId.empty() && it.count > 0) {
                totalRequiredByCargo[it.cargoId] += it.count;
            }
        }
        bool allPacked = !totalRequiredByCargo.empty();
        bool allCarried = !totalRequiredByCargo.empty();
        for (const auto& [cid, needed] : totalRequiredByCargo) {
            const auto ecIt = ctx.effectiveCarried.find(cid);
            const int packed = (ecIt != ctx.effectiveCarried.end()) ? ecIt->second.packedCount : 0;
            const int loose = (ecIt != ctx.effectiveCarried.end()) ? ecIt->second.looseCount : 0;
            rs.onTruckUnits += packed + loose;
            rs.onTruckLooseUnits += loose;
            if (pickupPackedPool[cid] < needed) allPacked = false;
            if (pickupTotalPool[cid] < needed) allCarried = false;
        }

        if (rs.kind != RouteStopKind::Pickup) continue;
        std::vector<std::string> parts;
        parts.reserve(rs.items.size());
        for (const RouteStopItem& it : rs.items) {
            parts.push_back(it.questId + ":" + it.cargoId + ":" + std::to_string(it.count));
        }
        std::sort(parts.begin(), parts.end());
        rs.visitKey = rs.zoneId;
        for (const std::string& pt : parts) {
            rs.visitKey += "|";
            rs.visitKey += pt;
        }
        if (ctx.planner && ctx.planner->visitedPickupKeys.count(rs.visitKey)) {
            rs.completed = true;
            rs.completedByManual = true;
        } else if (rs.zoneId.rfind("__veh_", 0) == 0) {
            const std::string vehTaskId = rs.zoneId.substr(6);
            if (IsMissionTrailerHitched(ctx, vehTaskId, FindRegionVehicle(ctx, vehTaskId))) {
                rs.completed = true;
            }
        } else if (ctx.save.cargoTelemetryValid && (allPacked || allCarried)) {
            rs.completed = true;
            for (const auto& [cid, needed] : totalRequiredByCargo) {
                pickupPackedPool[cid] = std::max(0, pickupPackedPool[cid] - needed);
                pickupTotalPool[cid] = std::max(0, pickupTotalPool[cid] - needed);
            }
        }
    }
}

std::vector<int> SolvePrecedenceTspOrder(const LogisticsBuildContext& ctx,
                                         const std::vector<RawStop>& rawStops,
                                         const std::vector<int>& doneStops,
                                         const std::vector<int>& pendingStops, int initCarried) {
    // Map pending raw indices to 0..K-1 and compute pending precedence bitmasks
    const int K = static_cast<int>(pendingStops.size());
    std::unordered_map<int, int> rawToPend;
    for (int i = 0; i < K; ++i) rawToPend[pendingStops[static_cast<size_t>(i)]] = i;

    std::vector<std::vector<int>> prereqList(static_cast<size_t>(K));
    for (int i = 0; i < K; ++i) {
        const RawStop& rs = rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
        for (int pr : rs.prereqIndices) {
            auto it = rawToPend.find(pr);
            if (it != rawToPend.end() && it->second != i) {
                prereqList[static_cast<size_t>(i)].push_back(it->second);
            }
        }
    }

    std::vector<int> bestOrder;
    if (K > 0 && K <= 10) {
        uint32_t prereqMask[10]{};
        for (int i = 0; i < K; ++i) {
            for (int p : prereqList[static_cast<size_t>(i)]) {
                prereqMask[i] |= (1u << p);
            }
        }
        // Precompute symmetric road-aware cost matrix (origin = -1 for player, 0..K-1 for pending stops).
        // Terrain costs are undirected, so only the upper triangle (j > i) is queried, halving A* calls.
        float playerToStop[10]{};
        float stopToStop[10][10]{};
        for (int i = 0; i < K; ++i) {
            const RawStop& ri =
                rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
            playerToStop[i] =
                RoadOrStraightDist(ctx, ctx.gs.position.x, ctx.gs.position.z, ri.x, ri.z, false);
            stopToStop[i][i] = 0.0f;
            for (int j = i + 1; j < K; ++j) {
                const RawStop& rj =
                    rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(j)])];
                const float d = RoadOrStraightDist(ctx, ri.x, ri.z, rj.x, rj.z, true);
                stopToStop[i][j] = d;
                stopToStop[j][i] = d;
            }
        }

        // Exact branch-and-bound precedence-constrained TSP using road distances
        float bestCost = 1e30f;
        std::vector<int> curOrder;
        curOrder.reserve(static_cast<size_t>(K));

        auto dfs = [&](auto&& self, uint32_t visitedMask, int prevStopIdx, float cost,
                       int carried) -> void {
            if (cost >= bestCost) return;
            if (static_cast<int>(curOrder.size()) == K) {
                bestCost = cost;
                bestOrder = curOrder;
                return;
            }
            int cands[10];
            float cdists[10];
            int nc = 0;
            for (int i = 0; i < K; ++i) {
                const uint32_t bit = 1u << i;
                if (visitedMask & bit) continue;
                if ((visitedMask & prereqMask[i]) != prereqMask[i]) {
                    continue;
                }
                cands[nc] = i;
                cdists[nc] =
                    (prevStopIdx < 0) ? playerToStop[i] : stopToStop[prevStopIdx][i];
                ++nc;
            }
            for (int a = 0; a < nc; ++a) {
                for (int b = a + 1; b < nc; ++b) {
                    if (cdists[b] < cdists[a]) {
                        std::swap(cdists[a], cdists[b]);
                        std::swap(cands[a], cands[b]);
                    }
                }
            }
            for (int idx = 0; idx < nc; ++idx) {
                const int i = cands[idx];
                const RawStop& rs =
                    rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
                const int nextCarried = std::max(0, carried + rs.deltaSlots);
                float stepCost = cdists[idx];
                if (ctx.bundleBudget > 0 && rs.kind == RouteStopKind::Pickup &&
                    nextCarried > ctx.bundleBudget) {
                    stepCost += 800.0f * static_cast<float>(nextCarried - ctx.bundleBudget);
                }
                curOrder.push_back(i);
                self(self, visitedMask | (1u << i), i, cost + stepCost, nextCarried);
                curOrder.pop_back();
            }
        };
        dfs(dfs, 0u, -1, 0.0f, initCarried);
    } else if (K > 10) {
        // Greedy nearest-eligible fallback for large stop lists: enforces full precedence
        // for arbitrary K (no 30-stop bitmask cap) and pre-filters by Euclidean distance so
        // road A* runs at most 6 times per step instead of O(K^2).
        std::vector<uint8_t> visited(static_cast<size_t>(K), 0);
        std::vector<std::pair<float, int>> eligible;
        eligible.reserve(static_cast<size_t>(K));
        bestOrder.reserve(static_cast<size_t>(K));
        float cx = ctx.gs.position.x, cz = ctx.gs.position.z;
        constexpr size_t kMaxRoadEvalPerStep = 6;
        for (int step = 0; step < K; ++step) {
            eligible.clear();
            for (int i = 0; i < K; ++i) {
                if (visited[static_cast<size_t>(i)]) continue;
                bool ready = true;
                for (int p : prereqList[static_cast<size_t>(i)]) {
                    if (!visited[static_cast<size_t>(p)]) {
                        ready = false;
                        break;
                    }
                }
                if (!ready) continue;
                const RawStop& rs =
                    rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
                eligible.emplace_back(Dist2D(rs.x - cx, rs.z - cz), i);
            }
            if (eligible.empty()) {
                for (int i = 0; i < K; ++i) {
                    if (visited[static_cast<size_t>(i)]) continue;
                    const RawStop& rs =
                        rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
                    eligible.emplace_back(Dist2D(rs.x - cx, rs.z - cz), i);
                }
                if (eligible.empty()) break;
            }
            const size_t evalCount = std::min(eligible.size(), kMaxRoadEvalPerStep);
            if (eligible.size() > evalCount) {
                std::partial_sort(eligible.begin(), eligible.begin() + evalCount, eligible.end());
            }
            int bestI = -1;
            float bestD = 1e30f;
            for (size_t e = 0; e < evalCount; ++e) {
                const int i = eligible[e].second;
                const RawStop& rs =
                    rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
                const float d = RoadOrStraightDist(ctx, cx, cz, rs.x, rs.z, step > 0);
                if (d < bestD) {
                    bestD = d;
                    bestI = i;
                }
            }
            if (bestI < 0) break;
            visited[static_cast<size_t>(bestI)] = 1;
            const RawStop& rs =
                rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(bestI)])];
            cx = rs.x;
            cz = rs.z;
            bestOrder.push_back(bestI);
        }
    }

    // Deliver-first: a dropoff whose cargo is already on the truck must not be
    // passed for a pickup. Stable-partition those dropoffs to the front; a stop
    // with an unmet prerequisite (accept the task, etc.) stays where the
    // precedence solver put it.
    if (!bestOrder.empty()) {
        std::unordered_map<std::string, int> deliverPool;
        for (const auto& [cid, cc] : ctx.effectiveCarried) {
            if (cc.total() > 0) deliverPool[cid] = cc.total();
        }
        std::vector<int> deliverFirst, rest;
        deliverFirst.reserve(bestOrder.size());
        rest.reserve(bestOrder.size());
        for (int idx : bestOrder) {
            const RawStop& rs = rawStops[pendingStops[static_cast<size_t>(idx)]];
            bool satisfiable = rs.kind == RouteStopKind::Dropoff;
            bool hasCargoDemand = false;
            std::unordered_map<std::string, int> needByCargo;
            if (satisfiable) {
                for (const RouteStopItem& it : rs.items) {
                    if (it.cargoId.empty() || it.count <= 0) continue;
                    hasCargoDemand = true;
                    needByCargo[it.cargoId] += it.count;
                }
                for (const auto& [cid, req] : needByCargo) {
                    const auto pit = deliverPool.find(cid);
                    const int have = (pit == deliverPool.end()) ? 0 : pit->second;
                    if (have < req) {
                        satisfiable = false;
                        break;
                    }
                }
            }
            if (satisfiable) {
                for (int pr : rs.prereqIndices) {
                    if (std::find(doneStops.begin(), doneStops.end(), pr) == doneStops.end()) {
                        satisfiable = false;
                        break;
                    }
                }
            }
            if (satisfiable && !hasCargoDemand &&
                (rs.items.empty() ||
                 rs.items[0].note.find("location unknown") != std::string::npos)) {
                satisfiable = false;
            }
            if (satisfiable) {
                for (const auto& [cid, req] : needByCargo) {
                    deliverPool[cid] -= req;
                }
            }
            (satisfiable ? deliverFirst : rest).push_back(idx);
        }
        if (!deliverFirst.empty()) {
            deliverFirst.insert(deliverFirst.end(), rest.begin(), rest.end());
            bestOrder = std::move(deliverFirst);
        }
    }
    return bestOrder;
}

void ApplyTravelCostToStop(const LogisticsBuildContext& ctx, RouteStop& st,
                           const TravelCost& tc, float prevX, float prevZ, bool hasPrev) {
    st.hasLegStart = hasPrev;
    st.legStartX = prevX;
    st.legStartZ = prevZ;
    st.distFromPrev = hasPrev ? tc.meters : 0.0f;
    st.legBasis = tc.basis;
    st.roadRouted = tc.basis == RouteCostBasis::Road && tc.roadRouted;
    st.legPoints = tc.points;
    st.detouredAroundBlocker = tc.detouredAroundBlocker;
    if (tc.detouredAroundBlocker) {
        st.avoidedBlockerTitle = BlockerTitleOf(ctx, tc.avoidedBlockerQuestId);
    }
    st.crossedBuiltBridge = !tc.crossedBuiltBlockerQuestIds.empty();
    if (st.crossedBuiltBridge) {
        st.crossedBuiltBridgeTitle =
            BlockerTitleOf(ctx, tc.crossedBuiltBlockerQuestIds.front());
    }
}

void RefreshRouteLegCosts(const LogisticsBuildContext& ctx, RoutePlan& plan) {
    float prevX = ctx.gs.position.x;
    float prevZ = ctx.gs.position.z;
    plan.totalMeters = 0.0f;
    bool anyRoad = false;
    bool allRoad = true;
    for (RouteStop& st : plan.stops) {
        const bool samePrev = st.hasLegStart &&
                              std::fabs(st.legStartX - prevX) < 1e-2f &&
                              std::fabs(st.legStartZ - prevZ) < 1e-2f;
        if (!samePrev) {
            TravelCost tc;
            if (ctx.travelCost != nullptr) {
                tc = ctx.travelCost->Leg(ctx.level.id, prevX, prevZ, st.x, st.z, true, true);
            } else {
                tc.meters = Dist2D(st.x - prevX, st.z - prevZ);
                tc.basis = RouteCostBasis::Estimate;
            }
            ApplyTravelCostToStop(ctx, st, tc, prevX, prevZ, true);
        }
        if (st.legBasis == RouteCostBasis::Road) {
            anyRoad = true;
        } else if (st.distFromPrev >= 8.0f) {
            allRoad = false;
        }
        plan.totalMeters += st.distFromPrev;
        prevX = st.x;
        prevZ = st.z;
    }
    plan.costBasis =
        (anyRoad && allRoad) ? RouteCostBasis::Road : RouteCostBasis::Estimate;
    plan.roadBudgetExhausted = false;
}

RouteStop FormatRouteStop(const LogisticsBuildContext& ctx, const RawStop& rs, int stepNum,
                          float prevX, float prevZ) {
    RouteStop st;
    st.stepNumber = stepNum;
    st.kind = rs.kind;
    st.completed = rs.completed;
    st.visitKey = rs.visitKey;
    st.zoneId = rs.zoneId;
    st.zoneName = rs.zoneName;
    st.x = rs.x;
    st.z = rs.z;
    st.distFromPlayer = Dist2D(rs.x - ctx.gs.position.x, rs.z - ctx.gs.position.z);
    {
        TravelCost leg;
        if (!rs.completed && ctx.haveRoadGrid && ctx.travelCost != nullptr) {
            leg = ctx.travelCost->Leg(ctx.level.id, prevX, prevZ, rs.x, rs.z, true, true);
        } else {
            leg.meters = Dist2D(rs.x - prevX, rs.z - prevZ);
            leg.basis = RouteCostBasis::Estimate;
        }
        ApplyTravelCostToStop(ctx, st, leg, prevX, prevZ, true);
    }
    if (!rs.completed && ctx.haveRoadGrid && ctx.travelCost != nullptr && ctx.gs.valid &&
        st.distFromPlayer >= 8.0f) {
        const bool prevIsPlayer = std::fabs(prevX - ctx.gs.position.x) < 1e-3f &&
                                  std::fabs(prevZ - ctx.gs.position.z) < 1e-3f;
        if (prevIsPlayer) {
            st.distFromPlayer = st.distFromPrev;
        } else {
            const TravelCost pp = ctx.travelCost->Leg(
                ctx.level.id, ctx.gs.position.x, ctx.gs.position.z, rs.x, rs.z, true, true);
            if (pp.basis == RouteCostBasis::Road && pp.meters > 0.0f) {
                st.distFromPlayer = pp.meters;
            }
        }
    }
    st.relAngleFromPlayer = RelativeBearingRad(ctx.gs, ctx.cfg, rs.x - ctx.gs.position.x,
                                               rs.z - ctx.gs.position.z);
    st.deltaSlots = rs.deltaSlots;
    st.onTruckUnits = rs.onTruckUnits;
    st.onTruckLooseUnits = rs.onTruckLooseUnits;
    st.completedByManual = rs.completedByManual;
    st.isCraft = rs.isCraft;
    st.isGateway = rs.isGateway;
    st.isWorldCargo = rs.isWorldCargo;
    st.isPreloadedTrailer = rs.isPreloadedTrailer;
    st.craftRecipeHint = rs.craftRecipeHint;
    st.items = rs.items;
    // Recheck unlock/stage flags against the live save at arrival. A staged item never gets
    // credited as a delivery until its target stage is actually active/unlocked.
    RecheckRouteStopArrivalFlags(st, &ctx.level, ctx.save);
    bool allStageNearby = !st.items.empty();
    bool allRetrieve = !st.items.empty();
    for (const RouteStopItem& it : st.items) {
        if (it.cargoId.empty()) continue;
        allStageNearby = allStageNearby && it.action == RouteItemAction::StageNearby;
        allRetrieve = allRetrieve && it.action == RouteItemAction::RetrieveAndPack;
    }

    if (rs.kind == RouteStopKind::Visit && !rs.isGateway) {
        if (const Zone* vz = ctx.level.FindZone(rs.zoneId)) {
            if (HasZoneBit(*vz, kZoneBitGateway, "gateway")) {
                st.isGateway = true;
            }
        }
    }

    const bool isVehStop = (rs.zoneId.rfind("__veh_", 0) == 0);
    const char* verb = st.isGateway ? "GATEWAY" : "VISIT";
    if (rs.kind == RouteStopKind::Pickup) {
        verb = isVehStop
                   ? (rs.completed ? "TOWED" : "TOW")
                   : (st.isGateway
                          ? "GATEWAY"
                          : (rs.isPreloadedTrailer
                                 ? (rs.completed ? "LOADED" : "TRAILER")
                                 : (rs.isCraft ? (rs.completed ? "CRAFTED" : "CRAFT")
                                               : (allRetrieve ? "RETRIEVE & PACK"
                                                              : (rs.completed ? "LOADED"
                                                                             : "PICK UP")))));
    } else if (rs.kind == RouteStopKind::Dropoff) {
        verb = st.isGateway ? "GATEWAY" : (allStageNearby ? "STAGE NEARBY" : "DROP OFF");
    } else if (rs.kind == RouteStopKind::Accept) {
        verb = "ACCEPT";
    }
    st.headline = std::string(verb) + (st.isGateway ? " -> " : " @ ") + rs.zoneName;
    {
        std::string why;
        const RouteStopItem* primaryItem = nullptr;
        for (const RouteStopItem& it : rs.items) {
            if (it.questTitle.empty()) continue;
            if (it.isTracked) {
                why = it.questTitle;
                primaryItem = &it;
                break;
            }
            if (why.empty()) {
                why = it.questTitle;
                primaryItem = &it;
            }
        }
        if (!why.empty()) {
            if (isVehStop) {
                st.reason = (rs.completed ? "towed for " : "hitch trailer for ") + why;
            } else if (rs.kind == RouteStopKind::Pickup && rs.isGateway && primaryItem) {
                if (!primaryItem->cargoId.empty() && primaryItem->count > 0) {
                    st.reason = "fetch " + std::to_string(primaryItem->count) + " " +
                                primaryItem->cargoName + " on " + rs.zoneName + " · " + why;
                } else if (!primaryItem->note.empty()) {
                    st.reason = primaryItem->note + " · " + why;
                } else {
                    st.reason = "travel to " + rs.zoneName + " · " + why;
                }
            } else if (rs.kind == RouteStopKind::Pickup && rs.isPreloadedTrailer && primaryItem &&
                       !primaryItem->cargoId.empty() && primaryItem->count > 0) {
                std::string cargoList;
                for (const RouteStopItem& it : rs.items) {
                    if (it.cargoId.empty() || it.count <= 0) continue;
                    if (!cargoList.empty()) cargoList += " + ";
                    cargoList += std::to_string(it.count) + " " + it.cargoName;
                }
                st.reason = "packed on trailer: " + cargoList + " · " + why;
            } else if (rs.kind == RouteStopKind::Pickup && rs.isWorldCargo && primaryItem &&
                       !primaryItem->cargoId.empty() && primaryItem->count > 0) {
                st.reason = "loose on map: " + std::to_string(primaryItem->count) + " " +
                            primaryItem->cargoName + " · " + why;
            } else if (rs.kind == RouteStopKind::Pickup && rs.isCraft && primaryItem &&
                       !primaryItem->cargoId.empty() && primaryItem->count > 0) {
                st.reason = "craft " + std::to_string(primaryItem->count) + " " +
                            primaryItem->cargoName;
                if (!rs.craftRecipeHint.empty()) {
                    st.reason += " (" + rs.craftRecipeHint + ")";
                }
                st.reason += " · " + why;
            } else if (rs.kind == RouteStopKind::Pickup && primaryItem &&
                       primaryItem->note.rfind("Craft input -> ", 0) == 0 &&
                       !primaryItem->cargoId.empty() && primaryItem->count > 0) {
                st.reason = primaryItem->note + " (" + std::to_string(primaryItem->count) + " " +
                            primaryItem->cargoName + ") · " + why;
            } else if (rs.kind == RouteStopKind::Pickup && primaryItem &&
                       !primaryItem->cargoId.empty() && primaryItem->count > 0) {
                const int have = GetEffectiveCarried(ctx, primaryItem->cargoId);
                st.reason = "need " + std::to_string(primaryItem->count) + " " +
                            primaryItem->cargoName + " (carry " + std::to_string(have) + ")";
                if (rs.spawnsAfterAccept) st.reason += " (spawns after Accept)";
                st.reason += " · " + why;
            } else if (rs.kind == RouteStopKind::Accept) {
                const std::string accPrefix =
                    (primaryItem && !primaryItem->note.empty()) ? primaryItem->note
                                                                : "Accept task first";
                st.reason = accPrefix + " · " + why;
            } else if (rs.kind == RouteStopKind::Visit && primaryItem &&
                       !primaryItem->note.empty()) {
                st.reason = primaryItem->note + " · " + why;
            } else {
                st.reason =
                    (rs.kind == RouteStopKind::Pickup
                         ? (allRetrieve ? "retrieve & pack for " : "load for ")
                         : (allStageNearby ? "stage nearby for " : "deliver for ")) +
                    why;
            }
        }
    }

    // Merge identical cargo types at the same stop for crisp readability
    std::string det;
    if (rs.kind == RouteStopKind::Pickup || rs.kind == RouteStopKind::Dropoff) {
        struct MergedCargo {
            std::string name;
            int count = 0;
            int slots = 0;
            bool hasLogs = false;
            bool hasTracked = false;
            RouteItemAction action = RouteItemAction::Deliver;
            std::vector<std::string> quests;
        };
        std::unordered_map<std::string, MergedCargo> mc;
        std::vector<std::string> order;
        for (const RouteStopItem& it : st.items) {
            if (!it.cargoId.empty() && it.count <= 0) continue;
            const std::string key =
                it.cargoId.empty()
                    ? it.note
                    : (it.cargoId + "|" +
                       std::to_string(static_cast<int>(it.action)));
            auto mit = mc.find(key);
            if (mit == mc.end()) {
                order.push_back(key);
                mit = mc.emplace(key, MergedCargo{}).first;
                mit->second.name = it.cargoName.empty() ? it.note : it.cargoName;
                mit->second.action = it.action;
            }
            mit->second.count += it.count;
            mit->second.slots += it.slots;
            mit->second.hasLogs = mit->second.hasLogs || it.hasLogs;
            mit->second.hasTracked = mit->second.hasTracked || it.isTracked;
            const std::string qtag = it.isTracked ? "Tracked" : it.questTitle;
            if (std::find(mit->second.quests.begin(), mit->second.quests.end(), qtag) ==
                mit->second.quests.end()) {
                mit->second.quests.push_back(qtag);
            }
        }
        for (size_t i = 0; i < order.size(); ++i) {
            const MergedCargo& m = mc[order[i]];
            if (i > 0) det += " + ";
            det += m.name;
            if (m.count > 0) det += " x" + std::to_string(m.count);
            if (m.hasLogs) det += " [LOG]";
            else if (m.slots > 0) det += " [" + std::to_string(m.slots) + "s]";
            if (m.action != RouteItemAction::Deliver) {
                det += " · ";
                det += RouteItemActionLabel(m.action);
            }
            if (rs.kind == RouteStopKind::Dropoff && !m.quests.empty()) {
                det += " -> " + m.quests[0];
                if (m.quests.size() > 1) {
                    det += " (+" + std::to_string(m.quests.size() - 1) + ")";
                }
            } else if (rs.kind == RouteStopKind::Pickup && m.quests.size() > 1) {
                det += " (" + std::to_string(m.quests.size()) + " jobs)";
            }
        }
    } else {
        for (size_t i = 0; i < rs.items.size(); ++i) {
            if (i > 0) det += ", ";
            det += rs.items[i].questTitle;
            if (!rs.items[i].note.empty() && rs.kind == RouteStopKind::Visit) {
                det += " (" + rs.items[i].note + ")";
            }
        }
    }
    st.detail = std::move(det);
    return st;
}

RoutePlan AssembleFinalRoutePlan(const LogisticsBuildContext& ctx,
                                 const std::vector<RawStop>& rawStops,
                                 const std::vector<int>& doneStops,
                                 const std::vector<int>& pendingStops,
                                 const std::vector<int>& bestOrder, int initCarried,
                                 float separateTripsMeters,
                                 const std::set<std::string>& bundledQuestIds,
                                 bool autoSuggestedRoute, const std::string& autoSuggestedTitle,
                                 const std::vector<ReloadHint>& extraReloadHints) {
    RoutePlan plan;
    plan.routeMode = ctx.routeMode;
    plan.bulkHubName = ctx.bulkHubZoneName;
    plan.slotBudget = ctx.slotBudget;
    plan.autoBundled = ctx.autoBundle && !ctx.activeBundledKeys.empty();
    plan.hasBundled = !ctx.activeBundledKeys.empty();
    plan.bundledJobCount = static_cast<int>(bundledQuestIds.size());

    // Emit already-loaded pickups first (compact completed state) if dropoffs remain
    for (int di : doneStops) {
        plan.stops.push_back(FormatRouteStop(ctx, rawStops[static_cast<size_t>(di)], 0,
                                             ctx.gs.position.x, ctx.gs.position.z));
    }

    float prevX = ctx.gs.position.x;
    float prevZ = ctx.gs.position.z;
    int carried = initCarried;
    int peak = carried;
    int stepNum = 1;
    // Track carried units along the ordered stop list: credit pending pickups as they
    // are visited and spend carried units once at each dropoff so a "carry 2, pick up 4,
    // deliver 6" route delivers all 6 while two competing dropoffs still detect reload.
    std::unordered_map<std::string, int> carriedByCargo;
    if (ctx.out.onboardHold) {
        for (const auto& [cid, cc] : ctx.effectiveCarried) carriedByCargo[cid] = cc.total();
        for (int di : doneStops) {
            const RawStop& drs = rawStops[static_cast<size_t>(di)];
            if (drs.kind == RouteStopKind::Pickup && drs.completedByManual) {
                for (const RouteStopItem& it : drs.items) {
                    if (!it.cargoId.empty() && it.count > 0) {
                        carriedByCargo[it.cargoId] += it.count;
                    }
                }
            }
        }
    }

    for (int pendIdx : bestOrder) {
        RawStop rs = rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(pendIdx)])];
        if (ctx.out.onboardHold && rs.kind == RouteStopKind::Pickup) {
            for (const RouteStopItem& it : rs.items) {
                if (!it.cargoId.empty() && it.count > 0) {
                    carriedByCargo[it.cargoId] += it.count;
                }
            }
        } else if (ctx.out.onboardHold && rs.kind == RouteStopKind::Dropoff) {
            std::unordered_map<std::string, int> shortfall;
            const bool anyDeliverable =
                ClampDropoffToCarried(rs.items, carriedByCargo, &shortfall);
            for (const auto& [cid, n] : shortfall) {
                if (n <= 0) continue;
                ReloadHint rh;
                rh.zoneName = rs.zoneName;
                rh.cargoName = ctx.strings.CargoName(cid);
                rh.count = n;
                plan.reloadNeeded.push_back(std::move(rh));
            }
            if (!anyDeliverable) {
                continue;  // cannot deliver here with the current load
            }
            int slots = 0;
            for (const RouteStopItem& it : rs.items) slots += it.slots;
            rs.deltaSlots = -slots;
        }
        if (plan.activeStopIndex < 0) {
            plan.activeStopIndex = static_cast<int>(plan.stops.size());
        }
        RouteStop st = FormatRouteStop(ctx, rs, stepNum++, prevX, prevZ);
        if (st.detouredAroundBlocker) {
            plan.hasRoadDetour = true;
            if (plan.detourBlockerTitle.empty()) {
                plan.detourBlockerTitle = st.avoidedBlockerTitle;
            }
        }
        if (st.crossedBuiltBridge) {
            plan.crossedBuiltBridge = true;
            if (plan.crossedBuiltBridgeTitle.empty()) {
                plan.crossedBuiltBridgeTitle = st.crossedBuiltBridgeTitle;
            }
        }
        plan.totalMeters += st.distFromPrev;
        carried = std::max(0, carried + rs.deltaSlots);
        peak = std::max(peak, carried);
        if (ctx.slotBudget > 0 && carried > ctx.slotBudget) {
            st.overpackSlots = carried - ctx.slotBudget;
        }
        prevX = rs.x;
        prevZ = rs.z;
        plan.stops.push_back(std::move(st));
    }

    plan.peakSlots = peak;
    plan.costBasis = RouteCostBasis::Estimate;
    {
        bool anyRoad = false;
        bool allRoad = true;
        for (const RouteStop& st : plan.stops) {
            if (st.legBasis == RouteCostBasis::Road) {
                anyRoad = true;
            } else if (st.distFromPrev >= 8.0f) {
                allRoad = false;
            }
        }
        if (anyRoad && allRoad) plan.costBasis = RouteCostBasis::Road;
    }
    plan.roadBudgetExhausted = false;
    plan.overpackCandidates = ctx.overpackCandidates;
    plan.overpackTripMeters = ctx.overpackTripMeters;
    if (plan.hasBundled && separateTripsMeters > plan.totalMeters + 40.0f) {
        plan.savedMeters = separateTripsMeters - plan.totalMeters;
    }
    plan.autoSuggested = autoSuggestedRoute;
    plan.autoSuggestedTitle = autoSuggestedTitle;
    bool fuelTankCritical = false;
    if (ctx.gs.fuelValid && plan.totalMeters > 100.0f) {
        const bool rangeShort =
            ctx.gs.fuelRangeKm > 0.0f && ctx.gs.fuelRangeKm * 1000.0f < plan.totalMeters * 1.15f;
        fuelTankCritical = ctx.gs.fuelMax > 1.0f && (ctx.gs.fuelCur / ctx.gs.fuelMax) < 0.20f &&
                           plan.totalMeters > 350.0f;
        plan.lowFuelForRoute = rangeShort || fuelTankCritical;
    }
    plan.reloadNeeded.insert(plan.reloadNeeded.end(), extraReloadHints.begin(),
                             extraReloadHints.end());
    plan.active = !plan.stops.empty();
    return plan;
}

bool LockedTrailerIsHitched(const MapLogistics& logi, const SaveState& save,
                            const std::string& truckId) {
    if (save.attachedTrailerName.empty() || truckId.empty()) return false;
    const std::string att = LowerAscii(save.attachedTrailerName);
    const std::string tid = LowerAscii(truckId);
    if (att == tid || att.find(tid) != std::string::npos || tid.find(att) != std::string::npos) {
        return true;
    }
    for (const WorldVehicleEntry& wv : logi.progression.vehicles) {
        if (wv.task.empty() || wv.id.empty()) continue;
        if (LowerAscii(wv.task) == tid) {
            const std::string vid = LowerAscii(wv.id);
            if (att == vid || att.find(vid) != std::string::npos ||
                vid.find(att) != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

void SyncLockedTrackedRowsAndCapacity(
    MapLogistics& logi, const LockedPlan& locked, const SaveState& save,
    const RoutePlannerState* planner, const StringTable* strings,
    const std::unordered_map<std::string, const ObjectiveState*>& activeById,
    const std::map<std::string, CarriedCargo>& effectiveLockedCarried) {
    const ObjectiveState* lockObj = nullptr;
    if (auto it = activeById.find(locked.trackedQuestId); it != activeById.end()) {
        lockObj = it->second;
    }
    const bool lockFinished = save.HasFinishedQuest(locked.trackedQuestId);
    std::unordered_map<std::string, int> remPacked;
    std::unordered_map<std::string, int> remLoose;
    for (const auto& [cid, cc] : effectiveLockedCarried) {
        if (cc.packedCount > 0) remPacked[cid] = cc.packedCount;
        if (cc.looseCount > 0) remLoose[cid] = cc.looseCount;
    }
    std::vector<size_t> dedupCargoIdx;
    if (lockObj != nullptr) {
        std::set<int> seenAct;
        for (size_t ci = 0; ci < lockObj->cargos.size(); ++ci) {
            const int aid = lockObj->cargos[ci].actionId;
            if (aid > 0 && !seenAct.insert(aid).second) continue;
            dedupCargoIdx.push_back(ci);
        }
    }
    std::vector<size_t> usedCargoIdx;
    logi.tracked.totalRemainingSlots = 0;
    for (TrackedCargoRow& row : logi.tracked.cargoRows) {
        if (lockFinished) {
            row.cur = row.aim;
            row.completed = true;
        } else if (lockObj != nullptr) {
            if (row.kind == TrackedRowKind::Cargo) {
                int matchedCur = -1;
                if (row.actionId > 0) {
                    for (size_t ci : dedupCargoIdx) {
                        if (std::find(usedCargoIdx.begin(), usedCargoIdx.end(), ci) !=
                            usedCargoIdx.end()) {
                            continue;
                        }
                        const CargoNeed& cn = lockObj->cargos[ci];
                        if (cn.actionId == row.actionId && cn.cargo == row.cargoId) {
                            usedCargoIdx.push_back(ci);
                            matchedCur = cn.cur;
                            break;
                        }
                    }
                }
                if (matchedCur < 0) {
                    for (size_t ci : dedupCargoIdx) {
                        if (std::find(usedCargoIdx.begin(), usedCargoIdx.end(), ci) !=
                            usedCargoIdx.end()) {
                            continue;
                        }
                        const CargoNeed& cn = lockObj->cargos[ci];
                        if (cn.cargo != row.cargoId) continue;
                        if (!row.dropoffZoneId.empty() && !cn.zone.empty() &&
                            cn.zone != row.dropoffZoneId) {
                            continue;
                        }
                        usedCargoIdx.push_back(ci);
                        matchedCur = cn.cur;
                        break;
                    }
                }
                if (matchedCur >= 0) {
                    row.cur = matchedCur;
                    row.completed = (row.cur >= row.aim);
                }
            } else if (row.kind == TrackedRowKind::Trailer) {
                for (const TruckNeed& tn : lockObj->trucks) {
                    if (tn.truckId == row.truckId) {
                        row.cur = tn.delivered ? 1 : 0;
                        row.completed = tn.delivered;
                        row.onTruckPacked =
                            (!tn.delivered && LockedTrailerIsHitched(logi, save, row.truckId)) ? 1
                                                                                               : 0;
                        break;
                    }
                }
            } else if (row.kind == TrackedRowKind::Repair) {
                for (const RepairNeed& rn : lockObj->repairs) {
                    if (rn.truckId == row.truckId) {
                        row.completed = (rn.repaired && rn.refueled);
                        row.cur = row.completed ? 1 : 0;
                        break;
                    }
                }
            } else if (row.kind == TrackedRowKind::Visit) {
                for (const VisitNeed& vn : lockObj->visits) {
                    if (vn.zone == row.dropoffZoneId) {
                        row.completed = vn.visited;
                        row.cur = vn.visited ? 1 : 0;
                        break;
                    }
                }
            }
        }
        if (row.kind == TrackedRowKind::Cargo) {
            const int rem = std::max(0, row.aim - row.cur);
            const int up = std::min(rem, remPacked[row.cargoId]);
            remPacked[row.cargoId] -= up;
            const int ul = std::min(rem - up, remLoose[row.cargoId]);
            remLoose[row.cargoId] -= ul;
            row.onTruckPacked = up;
            row.onTruckLoose = ul;
            const int toLoad = rem - (up + ul);
            if (toLoad > 0 && row.slots > 0) {
                logi.tracked.totalRemainingSlots += toLoad * row.slots;
            }
        }
    }
    int packedSlots = 0;
    if (save.cargoTelemetryValid) {
        int occ = 0;
        for (const auto& [cid, cc] : effectiveLockedCarried) {
            const int tot = cc.total();
            if (tot <= 0) continue;
            const int sl = strings ? strings->CargoSlots(cid) : 0;
            if (sl > 0) {
                occ += tot * sl;
                if (cc.packedCount > 0) packedSlots += cc.packedCount * sl;
            }
        }
        if (strings != nullptr) logi.tracked.occupiedSlots = occ;
    }
    logi.tracked.truckCapacitySlots = save.truckCargoCapacity;
    logi.tracked.trailerCapacitySlots = save.trailerCargoCapacity;
    int capSlots =
        save.cargoCapacityValid ? (save.truckCargoCapacity + save.trailerCargoCapacity) : 0;
    if (save.cargoCapacityValid && packedSlots > 0 && capSlots < packedSlots) {
        capSlots = packedSlots;
    }
    logi.tracked.capacitySlots = capSlots;
    const bool pendingTrailerCap =
        save.trailerAttached && save.trailerCargoCapacity <= 0 && !save.cargoTelemetryRead;
    logi.tracked.capacityKnown = logi.tracked.capacitySlots > 0 && !pendingTrailerCap;
    logi.tracked.trailerAttached = save.trailerAttached;
    if (logi.tracked.capacityKnown) {
        const bool allowOver = planner != nullptr && planner->allowOverpack;
        const int needSlots = logi.tracked.occupiedSlots + logi.tracked.totalRemainingSlots;
        logi.tracked.overpackSlots =
            std::max(0, logi.tracked.occupiedSlots - logi.tracked.capacitySlots);
        logi.tracked.runCount =
            (allowOver || needSlots <= 0)
                ? 1
                : std::max(1, (needSlots + logi.tracked.capacitySlots - 1) /
                                  logi.tracked.capacitySlots);
    } else {
        logi.tracked.overpackSlots = 0;
        logi.tracked.runCount = 1;
    }

    const int curCap = logi.tracked.capacitySlots;
    const int needSlots = logi.tracked.occupiedSlots + logi.tracked.totalRemainingSlots;
    if (locked.lockCapacitySlots > 0 && curCap > 0 && curCap < locked.lockCapacitySlots &&
        needSlots > curCap) {
        logi.route.capacityShrankWhileLocked = true;
        logi.route.capacityNotice = "Trailer detached (" + std::to_string(curCap) + "s < " +
                                    std::to_string(locked.lockCapacitySlots) +
                                    "s) - extra run or Alt+L replan";
    } else if (save.trailerAttached != locked.lockTrailerAttached) {
        if (save.trailerAttached && curCap > locked.lockCapacitySlots && curCap > 0) {
            logi.route.capacityNotice =
                "Trailer attached (" + std::to_string(curCap) + "s) - Alt+L to combine more";
        } else if (!save.trailerAttached) {
            logi.route.capacityNotice = "Trailer detached - keeping stop order";
        }
    }
}

bool IsLockedStopDeliveredInSave(
    const RouteStop& st, const LockedPlan& locked, const SaveState& save,
    const std::unordered_map<std::string, const ObjectiveState*>& activeById) {
    if (st.items.empty()) return false;
    bool hasKnownItem = false;
    for (const RouteStopItem& it : st.items) {
        if (it.questId.empty()) return false;
        if (st.kind == RouteStopKind::Dropoff &&
            it.action == RouteItemAction::StageNearby) {
            return false;  // staging is never credited as a delivery
        }
        if (save.HasFinishedQuest(it.questId)) {
            hasKnownItem = true;
            continue;
        }
        const auto oIt = activeById.find(it.questId);
        if (oIt == activeById.end()) return false;
        const ObjectiveState* obj = oIt->second;
        const bool advancedStage =
            (it.stageIndex >= 0 && obj->stageIndex > it.stageIndex) ||
            (it.questId == locked.trackedQuestId && locked.tracked.stageCount > 1 &&
             obj->stageIndex > locked.tracked.stageIndex);
        if (advancedStage) {
            hasKnownItem = true;
            continue;
        }
        if (st.kind == RouteStopKind::Accept) {
            hasKnownItem = true;
            continue;
        }
        if (st.kind == RouteStopKind::Visit) {
            if (st.zoneId.rfind("__repair_", 0) == 0) {
                const std::string tid = st.zoneId.substr(9);
                bool matched = false;
                for (const RepairNeed& rn : obj->repairs) {
                    if (rn.truckId == tid) {
                        matched = (rn.repaired && rn.refueled);
                        break;
                    }
                }
                if (!matched) return false;
                hasKnownItem = true;
                continue;
            }
            bool matched = false;
            for (const VisitNeed& vn : obj->visits) {
                if (vn.zone == st.zoneId) {
                    matched = vn.visited;
                    break;
                }
            }
            if (!matched) return false;
            hasKnownItem = true;
            continue;
        }
        if (st.kind == RouteStopKind::Dropoff) {
            if (!it.cargoId.empty() && it.count > 0) {
                bool anyMatch = false;
                bool allDone = true;
                if (it.actionId > 0) {
                    for (const CargoNeed& cn : obj->cargos) {
                        if (cn.actionId == it.actionId && cn.cargo == it.cargoId) {
                            anyMatch = true;
                            if (cn.cur < cn.aim) allDone = false;
                        }
                    }
                }
                if (!anyMatch) {
                    for (const CargoNeed& cn : obj->cargos) {
                        if (cn.cargo != it.cargoId) continue;
                        if (!st.zoneId.empty() && !cn.zone.empty() && cn.zone != st.zoneId) {
                            continue;
                        }
                        anyMatch = true;
                        if (cn.cur < cn.aim) allDone = false;
                    }
                }
                if (!anyMatch || !allDone) return false;
                hasKnownItem = true;
            } else {
                bool anyAtZone = false;
                bool allDone = true;
                for (const TruckNeed& tn : obj->trucks) {
                    if (st.zoneId.empty() || tn.zone.empty() || tn.zone == st.zoneId) {
                        anyAtZone = true;
                        if (!tn.delivered) allDone = false;
                    }
                }
                if (!anyAtZone || !allDone) return false;
                hasKnownItem = true;
            }
        }
    }
    return hasKnownItem;
}

}  // namespace

void OptimizeRoutePlan(LogisticsBuildContext& ctx) {
    // ========================================================================
    // Precedence-Constrained Multi-Stop Route Optimizer
    // Builds a clear, ordered trip (PICK UP -> DROP OFF / ACCEPT / VISIT)
    // combining the tracked mission + any user-selected or auto-bundled stops.
    // ========================================================================
    std::vector<LegSpec> legs;
    std::vector<ReloadHint> extraReloadHints;
    std::set<std::string> bundledQuestIds;

    // Track onboard cargo as a decremented pool across tracked + bundled legs so two
    // rows sharing a cargo type never double-count the same crates on the truck.
    std::unordered_map<std::string, int> remainingCarried;
    for (const auto& [cid, cc] : ctx.effectiveCarried) {
        if (cc.total() > 0) remainingCarried[cid] = cc.total();
    }

    // Track remaining finite stock per (zoneId, cargoId) across tracked legs so split
    // pickups and multi-row missions never over-ask a limited-stock warehouse.
    std::unordered_map<std::string, int> remainingZoneStock;
    for (const auto& [cid, vec] : ctx.sources.all) {
        for (const LocalSource& src : vec) {
            if (!src.zone || src.isCraft || src.stock < 0) continue;
            const std::string sk = src.zone->name + "|" + cid;
            auto it = remainingZoneStock.find(sk);
            if (it == remainingZoneStock.end() || src.stock > it->second) {
                remainingZoneStock[sk] = src.stock;
            }
        }
    }

    // 1. Tracked mission legs (current map or cross-map transit return)
    const bool haulingWithBulkLegs =
        (ctx.routeMode == RouteMode::Hauling) && !ctx.activeBundledKeys.empty() &&
        !ctx.out.onboardHold;
    if (ctx.out.tracked.hasTracked && ctx.out.tracked.onCurrentMap) {
        const Zone* fallbackDrop = ctx.out.tracked.hasTargetZone
                                       ? ctx.level.FindZone(ctx.out.tracked.targetZoneId)
                                       : nullptr;
        bool addedTrackedLeg = false;
        // Tracked mission work is never filler: keep its cargo source chain (including remote
        // gateways, world cargo, preloaded trailers and crafts) AND its non-cargo objectives even
        // while Bulk Hauling bundles hub-sourced jobs. Bulk filler is added afterwards within the
        // remaining slot budget, so tracked requirements are never silently dropped.
        EmitTrackedCargoLegs(ctx, fallbackDrop, remainingCarried, remainingZoneStock, legs,
                             extraReloadHints, addedTrackedLeg);
        EmitTrackedNonCargoLegs(ctx, fallbackDrop, extraReloadHints, legs, addedTrackedLeg);
    } else if (ctx.out.tracked.hasTracked && !ctx.out.tracked.onCurrentMap &&
               !ctx.out.tracked.mapId.empty() && !haulingWithBulkLegs) {
        EmitCrossMapReturnLegs(ctx, remainingCarried, legs);
    }

    // 2. Selected / Auto-Bundled suggestion legs
    EmitBundledSuggestionLegs(ctx, remainingCarried, legs, bundledQuestIds);

    // 3. Zero-Planning "What's Next?" Seamless Auto-Pilot
    bool autoSuggestedRoute = false;
    std::string autoSuggestedTitle;
    // An authoritative campaign trip already supplies the next action; do not let
    // the zero-planning autopilot append a different run's cargo after it.
    if (!ctx.campaignRouteAuthoritative) {
        EmitAutoPilotLeg(ctx, legs, autoSuggestedRoute, autoSuggestedTitle);
    }

    if (legs.empty() && ctx.routeMode == RouteMode::Mission &&
        ctx.out.route.stops.empty()) {
        ApplyCampaignMissionPlanToOutput(ctx);
    }

    if (legs.empty()) {
        ctx.out.route.routeMode = ctx.routeMode;
        ctx.out.route.bulkHubName = ctx.bulkHubZoneName;
        if (!extraReloadHints.empty()) {
            ctx.out.route.reloadNeeded = std::move(extraReloadHints);
        }
        // The legacy leg pipeline may have produced no legs while Bulk Hauling already
        // materialized the chosen hub's pickup/dropoffs in ctx.out.route. Keep them and
        // recompute the active stop from completion state instead of returning a route with
        // active=true and activeStopIndex=-1.
        if (!ctx.out.route.stops.empty()) {
            RoutePlan& plan = ctx.out.route;
            plan.active = true;
            int firstPending = -1;
            for (size_t i = 0; i < plan.stops.size(); ++i) {
                if (!plan.stops[i].completed) {
                    firstPending = static_cast<int>(i);
                    break;
                }
            }
            if (firstPending >= 0) {
                plan.activeStopIndex = firstPending;
            } else if (plan.activeStopIndex < 0 ||
                       plan.activeStopIndex >= static_cast<int>(plan.stops.size())) {
                plan.activeStopIndex = 0;
            }
            int carried = ctx.out.tracked.occupiedSlots;
            int peak = carried;
            for (size_t k = 0; k < plan.stops.size(); ++k) {
                RouteStop& st = plan.stops[k];
                st.stepNumber = static_cast<int>(k) + 1;
                carried = std::max(0, carried + st.deltaSlots);
                peak = std::max(peak, carried);
                st.overpackSlots =
                    (ctx.slotBudget > 0 && carried > ctx.slotBudget)
                        ? (carried - ctx.slotBudget)
                        : 0;
            }
            RefreshRouteLegCosts(ctx, plan);
            plan.peakSlots = peak;
        }
        return;
    }

    std::vector<RawStop> rawStops;
    float separateTripsMeters = 0.0f;
    CoalesceLegsIntoRawStops(ctx, legs, rawStops, separateTripsMeters);
    EvaluateRawStopCompletion(ctx, rawStops);

    // Partition completed pickups (already loaded) vs pending stops to optimize
    std::vector<int> doneStops;
    std::vector<int> pendingStops;
    for (int i = 0; i < static_cast<int>(rawStops.size()); ++i) {
        if (rawStops[static_cast<size_t>(i)].completed) doneStops.push_back(i);
        else pendingStops.push_back(i);
    }

    // Initial carried slots = max of live occupied slots and completed pickup deltas.
    int doneSlots = 0;
    for (int di : doneStops) {
        doneSlots += std::max(0, rawStops[static_cast<size_t>(di)].deltaSlots);
    }
    const int initCarried = std::max(ctx.out.tracked.occupiedSlots, doneSlots);

    const std::vector<int> bestOrder =
        SolvePrecedenceTspOrder(ctx, rawStops, doneStops, pendingStops, initCarried);

    // In Hauling mode the campaign trail may already hold the chosen bulk hub's
    // filler trip (pickup + dropoffs) composed in EvaluateOpportunities. Build
    // the normal tracked route first, then append that filler leg (deduped by
    // kind+zone) so tracked off-hub work and the bulk filler coexist.
    const std::vector<RouteStop> bulkStops =
        ctx.routeMode == RouteMode::Hauling ? ctx.out.route.stops : std::vector<RouteStop>{};
    ctx.out.route = AssembleFinalRoutePlan(
        ctx, rawStops, doneStops, pendingStops, bestOrder, initCarried, separateTripsMeters,
        bundledQuestIds, autoSuggestedRoute, autoSuggestedTitle, extraReloadHints);

    if (!bulkStops.empty()) {
        RoutePlan& plan = ctx.out.route;
        // Drop auto-suggested legacy cargo stops whose (cargo, quest) work is owned by the
        // chosen campaign trip, so its pickup/dropoff order (including an en-route second
        // pickup) and per-leg capacity are preserved. Tracked/off-hub work is never removed.
        std::set<std::pair<std::string, std::string>> bulkKeys;
        for (const RouteStop& bs : bulkStops) {
            if (bs.kind != RouteStopKind::Pickup && bs.kind != RouteStopKind::Dropoff) {
                continue;
            }
            for (const RouteStopItem& bi : bs.items) {
                bulkKeys.emplace(bi.cargoId, bi.questId);
            }
        }
        std::erase_if(plan.stops, [&](const RouteStop& rs) {
            if (rs.completed) return false;
            if (rs.kind != RouteStopKind::Pickup && rs.kind != RouteStopKind::Dropoff) {
                return false;
            }
            if (rs.items.empty()) return false;
            for (const RouteStopItem& ri : rs.items) {
                if (ri.isTracked) return false;
                if (bulkKeys.count(std::make_pair(ri.cargoId, ri.questId)) != 0) return true;
            }
            return false;
        });
        // The legacy optimizer may have produced a route with every stop already completed,
        // giving activeStopIndex == -1. Appended bulk stops are pending, so recompute the
        // active stop from completion state after the merge.
        auto refreshActiveStop = [&]() {
            int firstPending = -1;
            for (size_t i = 0; i < plan.stops.size(); ++i) {
                if (!plan.stops[i].completed) {
                    firstPending = static_cast<int>(i);
                    break;
                }
            }
            if (firstPending >= 0) {
                plan.activeStopIndex = firstPending;
            } else if (plan.stops.empty()) {
                plan.activeStopIndex = -1;
            } else if (plan.activeStopIndex < 0 ||
                       plan.activeStopIndex >= static_cast<int>(plan.stops.size())) {
                plan.activeStopIndex = 0;
            }
        };
        // Same-zone pickups merge into one load stop (one visit loads everything sold there).
        // Dropoffs/accepts are only skipped when an existing stop already covers their exact
        // cargo/quest items; two different jobs at one delivery zone keep separate stops.
        auto mergeOrCover = [&](const RouteStop& bs) -> bool {
            for (RouteStop& rs : plan.stops) {
                if (rs.completed || rs.kind != bs.kind || rs.zoneId != bs.zoneId) continue;
                if (bs.items.empty()) {
                    if (rs.items.empty() && rs.headline == bs.headline) return true;
                    continue;
                }
                // The chosen bulk trip load is authoritative for its pickup/dropoff stops:
                // reconcile overlapping legacy quantities (trim overpacked suggestions and
                // adopt missing campaign items) so route stops match loadPlan after the merge.
                if (rs.kind == RouteStopKind::Pickup || rs.kind == RouteStopKind::Dropoff) {
                    std::map<std::pair<std::string, std::string>, RouteStopItem> bulkItems;
                    for (const RouteStopItem& bi : bs.items) {
                        const auto key = std::make_pair(bi.cargoId, bi.questId);
                        auto [it, inserted] = bulkItems.emplace(key, bi);
                        if (!inserted) {
                            it->second.count += bi.count;
                            it->second.slots += bi.slots;
                        }
                    }
                    bool overlap = false;
                    for (const RouteStopItem& ri : rs.items) {
                        if (bulkItems.count(std::make_pair(ri.cargoId, ri.questId)) != 0) {
                            overlap = true;
                            break;
                        }
                    }
                    if (overlap) {
                        rs.items.clear();
                        for (const RouteStopItem& bi : bs.items) {
                            const auto key = std::make_pair(bi.cargoId, bi.questId);
                            auto it = bulkItems.find(key);
                            if (it == bulkItems.end()) continue;
                            rs.items.push_back(it->second);
                            bulkItems.erase(it);
                        }
                        int slotsSum = 0;
                        std::string detail;
                        for (const RouteStopItem& ri : rs.items) {
                            slotsSum += std::max(0, ri.slots);
                            if (!detail.empty()) detail += " + ";
                            detail += ri.cargoName + " x" + std::to_string(ri.count);
                            detail += ri.hasLogs ? " [log]" : (" [" + std::to_string(ri.slots) + "s]");
                        }
                        rs.deltaSlots =
                            (rs.kind == RouteStopKind::Pickup) ? slotsSum : -slotsSum;
                        rs.detail = std::move(detail);
                        rs.tentative = bs.tentative;
                        return true;
                    }
                }
                // A same-zone pickup with different cargo/quest belongs to another run:
                // appending it to this pickup would combine two trip loads. Keep it a
                // separate stop so the optimizer replays each run within capacity.
                if (rs.kind == RouteStopKind::Pickup) continue;
                // A dropoff at the same zone is only skipped when the existing stop
                // already covers its exact cargo/quest quantities.
                std::map<std::pair<std::string, std::string>, int> bulkCounts;
                for (const RouteStopItem& bi : bs.items) {
                    bulkCounts[std::make_pair(bi.cargoId, bi.questId)] +=
                        std::max(0, bi.count);
                }
                std::map<std::pair<std::string, std::string>, int> existingCounts;
                for (const RouteStopItem& ri : rs.items) {
                    existingCounts[std::make_pair(ri.cargoId, ri.questId)] +=
                        std::max(0, ri.count);
                }
                bool allCovered = true;
                for (const auto& [key, need] : bulkCounts) {
                    if (existingCounts[key] < need) {
                        allCovered = false;
                        break;
                    }
                }
                if (allCovered) return true;
            }
            return false;
        };
        for (RouteStop bs : bulkStops) {
            if (mergeOrCover(bs)) continue;
            if (plan.activeStopIndex < 0) {
                plan.activeStopIndex = static_cast<int>(plan.stops.size());
            }
            bs.stepNumber = static_cast<int>(plan.stops.size()) + 1;
            bs.hasLegStart = false;
            plan.stops.push_back(std::move(bs));
        }
        int carried = initCarried;
        int peak = carried;
        for (size_t k = 0; k < plan.stops.size(); ++k) {
            RouteStop& st = plan.stops[k];
            st.stepNumber = static_cast<int>(k) + 1;
            carried = std::max(0, carried + st.deltaSlots);
            peak = std::max(peak, carried);
            if (ctx.slotBudget > 0 && carried > ctx.slotBudget) {
                st.overpackSlots = carried - ctx.slotBudget;
            } else {
                st.overpackSlots = 0;
            }
        }
        RefreshRouteLegCosts(ctx, plan);
        plan.peakSlots = peak;
        plan.hasBundled = true;
        plan.active = !plan.stops.empty();
        refreshActiveStop();
    } else {
        return;
    }
}

}  // namespace logistics_detail

LockedPlan CaptureLockedPlan(const MapLogistics& logi, const std::string& levelId) {
    LockedPlan lp;
    lp.valid = true;
    lp.levelId = levelId;
    lp.trackedQuestId = logi.tracked.questId;
    lp.trackedTitle = logi.tracked.title;
    lp.lockCapacitySlots = logi.tracked.capacitySlots;
    lp.lockTrailerAttached = logi.tracked.trailerAttached;
    lp.tracked = logi.tracked;
    lp.route = logi.route;
    lp.loadPlan = logi.loadPlan;
    // Frozen plan only keeps delivery-only Quick Wins (already onboard, no new pickups).
    for (const TripSuggestion& ts : logi.quickWins) {
        if (!ts.hasPickup) lp.quickWins.push_back(ts);
    }
    lp.cargoDemand = logi.cargoDemand;
    return lp;
}

void ApplyLockedPlan(MapLogistics& logi, const LockedPlan& locked, const SaveState& save,
                     const RoutePlannerState* planner, const LevelInfo* level,
                     const StringTable* strings, const GameState* gs) {
    using namespace logistics_detail;
    if (!locked.valid) return;

    // Preserve monotonic step completion from the current frame when staying inside the same
    // locked plan (e.g., a pickup stays LOADED even after cargo is later delivered).
    const bool sameLockedCtx =
        logi.route.locked && logi.route.stops.size() == locked.route.stops.size() &&
        (locked.trackedQuestId.empty() || logi.tracked.questId == locked.trackedQuestId);
    std::vector<bool> priorCompleted(locked.route.stops.size(), false);
    std::vector<bool> priorManual(locked.route.stops.size(), false);
    if (sameLockedCtx) {
        for (size_t i = 0; i < locked.route.stops.size(); ++i) {
            priorCompleted[i] = logi.route.stops[i].completed;
            priorManual[i] = logi.route.stops[i].completedByManual;
        }
    }

    logi.route = locked.route;
    logi.route.locked = true;
    for (RouteStop& st : logi.route.stops) {
        RecheckRouteStopArrivalFlags(st, level, save);
        if (st.kind == RouteStopKind::Dropoff && !st.items.empty()) {
            bool allStage = true;
            for (const RouteStopItem& it : st.items) {
                if (it.cargoId.empty()) continue;
                if (it.action != RouteItemAction::StageNearby) {
                    allStage = false;
                    break;
                }
            }
            if (allStage) {
                if (st.headline.rfind("DROP OFF @ ", 0) == 0) {
                    st.headline = "STAGE NEARBY @ " + st.headline.substr(11);
                }
            }
        }
    }
    logi.route.capacityShrankWhileLocked = false;
    logi.route.capacityNotice.clear();
    logi.loadPlan = locked.loadPlan;
    logi.quickWins = locked.quickWins;
    logi.cargoDemand = locked.cargoDemand;
    // Locked plan: stop scanning the world for new work; upgrades stay visible.
    logi.warehouseAlert.active = false;
    logi.gatewayAlert.active = false;
    logi.nearbyItems.clear();

    // Sync live Mission Ledger counts & lock contract identity without reordering rows.
    const bool hasLockIdentity = !locked.trackedQuestId.empty() && !locked.tracked.questId.empty();
    if (hasLockIdentity) {
        logi.tracked = locked.tracked;
    }
    if (save.valid && !save.tracked.empty() && !locked.trackedQuestId.empty() &&
        !save.IsTrackedQuest(locked.trackedQuestId)) {
        logi.tracked.lockedContractMismatch = true;
        logi.tracked.lockedContractTitle = locked.trackedTitle;
    } else {
        logi.tracked.lockedContractMismatch = false;
        logi.tracked.lockedContractTitle.clear();
    }

    std::unordered_map<std::string, const ObjectiveState*> activeById;
    for (const ObjectiveState& o : save.active) {
        activeById.emplace(o.id, &o);
        activeById.try_emplace(UpperAscii(o.id), &o);
        activeById.try_emplace(LowerAscii(o.id), &o);
    }

    // Filter stationary off-bed warehouse yard stock (packed=0, loose>0, >6.5m away while
    // parked near a loading zone for this cargo) so locking a route and parking empty at a
    // warehouse yard does not falsely complete the pickup stop as LOADED.
    auto isLockedYardStock = [&](const std::string& cid, const CarriedCargo& cc) -> bool {
        if (cc.packedCount > 0 || cc.looseCount <= 0) return false;
        if (cc.rigEnvelope || cc.minDistMeters <= 6.5f) return false;
        if (gs != nullptr && gs->valid && gs->speedKmh >= 3.0f) return false;
        if (level == nullptr) return false;
        for (const Zone& z : level->zones) {
            bool supplies = false;
            for (const ZoneCargo& ld : z.loads) {
                if (ld.cargo == cid) {
                    supplies = true;
                    break;
                }
            }
            if (!supplies) continue;
            if (gs == nullptr || !gs->valid ||
                Dist2D(z.x - gs->position.x, z.z - gs->position.z) <= 35.0f) {
                return true;
            }
        }
        return false;
    };
    std::map<std::string, CarriedCargo> effectiveLockedCarried;
    for (const auto& [cid, cc] : save.carriedCargos) {
        if (cc.total() <= 0) continue;
        if (isLockedYardStock(cid, cc)) continue;
        // Off-bed loose cargo beyond the rig's onboard envelope is world/yard cargo,
        // not onboard cargo, even while the truck is moving.
        const CarriedCargo eff = SanitizeOnboardCarriedCargo(cc);
        if (eff.total() <= 0) continue;
        effectiveLockedCarried.emplace(cid, eff);
    }

    if (hasLockIdentity) {
        SyncLockedTrackedRowsAndCapacity(logi, locked, save, planner, strings, activeById,
                                         effectiveLockedCarried);
    }

    // Track carried crates in a mutable pool so two pickups never double-count the same load.
    std::unordered_map<std::string, int> carriedPool;
    for (const auto& [cid, cc] : effectiveLockedCarried) {
        if (cc.total() > 0) carriedPool[cid] = cc.total();
    }
    for (size_t i = 0; i < logi.route.stops.size(); ++i) {
        const RouteStop& st = logi.route.stops[i];
        if (st.kind != RouteStopKind::Pickup || st.completed ||
            (i < priorCompleted.size() && priorCompleted[i])) {
            continue;
        }
        for (const RouteStopItem& it : st.items) {
            if (!it.cargoId.empty() && it.baselineCarried > 0) {
                carriedPool[it.cargoId] = std::max(0, carriedPool[it.cargoId] - it.baselineCarried);
            }
        }
    }

    for (size_t i = 0; i < logi.route.stops.size(); ++i) {
        RouteStop& st = logi.route.stops[i];
        const bool manualStillPresent = (planner != nullptr && !st.visitKey.empty() &&
                                         planner->visitedPickupKeys.count(st.visitKey) != 0);
        if (i < priorCompleted.size() && priorCompleted[i]) {
            if (priorManual[i] && !manualStillPresent) {
                st.completed = false;
                st.completedByManual = false;
            } else {
                st.completed = true;
                if (priorManual[i]) st.completedByManual = true;
                continue;
            }
        }
        if (st.completedByManual && !manualStillPresent) {
            st.completed = false;
            st.completedByManual = false;
        }
        if (st.completed) continue;
        if (manualStillPresent) {
            st.completed = true;
            st.completedByManual = true;
            continue;
        }
        if (st.kind == RouteStopKind::Accept || st.kind == RouteStopKind::Dropoff ||
            st.kind == RouteStopKind::Visit) {
            if (IsLockedStopDeliveredInSave(st, locked, save, activeById)) {
                st.completed = true;
                continue;
            }
        }
        if (st.kind == RouteStopKind::Pickup) {
            if (st.zoneId.rfind("__veh_", 0) == 0) {
                if (LockedTrailerIsHitched(logi, save, st.zoneId.substr(6))) st.completed = true;
            } else if (save.cargoTelemetryValid) {
                std::unordered_map<std::string, int> reqByCargo;
                for (const RouteStopItem& it : st.items) {
                    if (it.cargoId.empty() || it.count <= 0) continue;
                    reqByCargo[it.cargoId] += it.count;
                }
                bool all = !reqByCargo.empty();
                for (const auto& [cid, req] : reqByCargo) {
                    if (carriedPool[cid] < req) {
                        all = false;
                        break;
                    }
                }
                if (all) {
                    st.completed = true;
                    for (const auto& [cid, req] : reqByCargo) {
                        carriedPool[cid] = std::max(0, carriedPool[cid] - req);
                    }
                }
            }
        }
    }

    // Second pass: if every item of an uncompleted Pickup was already delivered at downstream
    // stops (and no downstream stop for the same quest+cargo remains pending), mark completed.
    for (size_t i = 0; i < logi.route.stops.size(); ++i) {
        RouteStop& st = logi.route.stops[i];
        if (st.completed || st.kind != RouteStopKind::Pickup || st.items.empty()) continue;
        bool allDownstreamDone = true;
        for (const RouteStopItem& it : st.items) {
            if (save.HasFinishedQuest(it.questId)) continue;
            bool foundDoneDrop = false;
            bool foundPendingDrop = false;
            const bool isCraftInputItem = it.note.rfind("Craft input -> ", 0) == 0;
            for (size_t j = i + 1; j < logi.route.stops.size(); ++j) {
                const RouteStop& ds = logi.route.stops[j];
                if (isCraftInputItem) {
                    if (!ds.isCraft) continue;
                    for (const RouteStopItem& dit : ds.items) {
                        if (dit.questId == it.questId) {
                            if (ds.completed) foundDoneDrop = true;
                            else foundPendingDrop = true;
                        }
                    }
                    continue;
                }
                if (ds.kind != RouteStopKind::Dropoff && ds.kind != RouteStopKind::Visit) continue;
                for (const RouteStopItem& dit : ds.items) {
                    if (dit.questId == it.questId && dit.cargoId == it.cargoId) {
                        if (ds.completed) foundDoneDrop = true;
                        else foundPendingDrop = true;
                    }
                }
            }
            if (!foundDoneDrop || foundPendingDrop) {
                allDownstreamDone = false;
                break;
            }
        }
        if (allDownstreamDone) st.completed = true;
    }

    for (RouteStop& st : logi.route.stops) {
        if (!st.completed) continue;
        if (st.headline.rfind("PICK UP @ ", 0) == 0) {
            st.headline = "LOADED @ " + st.headline.substr(10);
        } else if (st.headline.rfind("CRAFT @ ", 0) == 0) {
            st.headline = "CRAFTED @ " + st.headline.substr(8);
        } else if (st.headline.rfind("TOW @ ", 0) == 0) {
            st.headline = "TOWED @ " + st.headline.substr(6);
        }
    }

    logi.route.activeStopIndex = -1;
    for (size_t i = 0; i < logi.route.stops.size(); ++i) {
        if (!logi.route.stops[i].completed) {
            logi.route.activeStopIndex = static_cast<int>(i);
            break;
        }
    }
}
