// SPDX-License-Identifier: MIT
// Stage 4: Road-corridor evaluation, open-job scanning, warehouse & gateway proximity alerts,
// map cargo demand manifest, bulk load plan, smart onboard hold, quick-win ranking & auto-bundling.
#include "internal.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace logistics_detail {

namespace {

GiverTripEval EvalPickupDropoffWithGiver(const LogisticsBuildContext& ctx, const Zone* gz,
                                         float pkX, float pkZ, float dpX, float dpZ, float pkDist,
                                         float haul, bool mustAcceptBeforePickup = false) {
    const float baseTrip = pkDist + haul;
    if (!gz) return GiverTripEval{false, baseTrip, 0.0f};
    if (Dist2D(gz->x - pkX, gz->z - pkZ) <= 60.0f ||
        Dist2D(gz->x - dpX, gz->z - dpZ) <= 60.0f) {
        return GiverTripEval{false, baseTrip, 0.0f};
    }
    const float dPtoG = Dist2D(gz->x - ctx.gs.position.x, gz->z - ctx.gs.position.z);
    const float dGtoPk = Dist2D(pkX - gz->x, pkZ - gz->z);
    const float dGtoDp = Dist2D(dpX - gz->x, dpZ - gz->z);
    const float viaGiverFirst = dPtoG + dGtoPk + haul;
    const float viaGiverMid = pkDist + dGtoPk + dGtoDp;
    const float bestTotal =
        mustAcceptBeforePickup ? viaGiverFirst : std::min(viaGiverFirst, viaGiverMid);
    return GiverTripEval{true, bestTotal, std::max(0.0f, bestTotal - baseTrip)};
}

void BuildActiveRouteCorridor(LogisticsBuildContext& ctx) {
    // Build multi-leg active route polyline (waypoints -> 2-leg tracked -> gateway/pickups ->
    // forward heading) and record any broken bridges/roadblocks forcing our tracked route to detour.
    const auto addSeg = [&](float x0, float z0, float x1, float z1) {
        const float len = Dist2D(x1 - x0, z1 - z0);
        if (len <= 25.0f) return;
        ctx.routeSegs.push_back(RouteSeg{x0, z0, x1, z1, len});
        if (ctx.haveRoadGrid && ctx.routeCache) {
            const bool isStaticLeg = !(std::fabs(x0 - ctx.gs.position.x) < 1e-3f &&
                                       std::fabs(z0 - ctx.gs.position.z) < 1e-3f);
            const RoadPathResult& rp = ctx.routeCache->GetOrComputeWithClearedMask(
                *ctx.level.roadGrid, x0, z0, x1, z1, ctx.levelClearedMask, true, isStaticLeg);
            if (rp.detouredAroundBlocker && !rp.avoidedBlockerQuestId.empty()) {
                ctx.trackedRouteBlockerIds.insert(rp.avoidedBlockerQuestId);
            }
            if (rp.valid && rp.points.size() >= 2) {
                for (size_t pi = 0; pi < rp.points.size(); ++pi) {
                    if (!ctx.activeRoadPolyline.empty() && pi == 0 &&
                        Dist2D(ctx.activeRoadPolyline.back().x - rp.points[0].x,
                               ctx.activeRoadPolyline.back().z - rp.points[0].z) < 2.0f) {
                        continue;
                    }
                    ctx.activeRoadPolyline.push_back(rp.points[pi]);
                }
            }
        }
    };

    if (!ctx.gs.valid) return;

    std::vector<Vec3> wps;
    for (const Waypoint& wp : ctx.save.waypoints) {
        if (wp.map == ctx.level.id) {
            wps.push_back(Vec3{wp.x * ctx.cfg.waypointScale, 0.0f, wp.z * ctx.cfg.waypointScale});
        }
    }
    if (!wps.empty()) {
        float px = ctx.gs.position.x;
        float pz = ctx.gs.position.z;
        for (const Vec3& wp : wps) {
            addSeg(px, pz, wp.x, wp.z);
            px = wp.x;
            pz = wp.z;
        }
        if (ctx.haveTrackedTarget &&
            Dist2D(ctx.trackedTargetX - px, ctx.trackedTargetZ - pz) > 80.0f) {
            addSeg(px, pz, ctx.trackedTargetX, ctx.trackedTargetZ);
        }
    } else if (ctx.out.tracked.hasTracked && ctx.out.tracked.onCurrentMap &&
               ctx.haveTrackedTarget) {
        const Zone* bestPk = nullptr;
        float bestPkDist = 1e30f;
        int addedSources = 0;
        for (const TrackedCargoRow& row : ctx.out.tracked.cargoRows) {
            if (row.kind != TrackedRowKind::Cargo) continue;
            if (row.cur >= row.aim) continue;
            const Zone* rowDrop =
                !row.dropoffZoneId.empty() ? ctx.level.FindZone(row.dropoffZoneId) : nullptr;
            const float dxTarget = rowDrop ? rowDrop->x : ctx.trackedTargetX;
            const float dzTarget = rowDrop ? rowDrop->z : ctx.trackedTargetZ;
            if (row.hasLocalSource) {
                const Zone* sz = ctx.level.FindZone(row.sourceZoneId);
                if (!sz) continue;
                if (Dist2D(sz->x - dxTarget, sz->z - dzTarget) <= 60.0f) continue;
                if (row.sourceDist < bestPkDist) {
                    bestPkDist = row.sourceDist;
                    bestPk = sz;
                }
                if (addedSources < 2) {
                    addSeg(ctx.gs.position.x, ctx.gs.position.z, sz->x, sz->z);
                    addSeg(sz->x, sz->z, dxTarget, dzTarget);
                    ++addedSources;
                }
            } else {
                // Dropped/world-spawn tracked cargo (e.g. Lost Cargo): trace player -> pallet -> dropoff
                const Quest* tq = ctx.level.FindQuest(ctx.out.tracked.questId);
                const std::string giverId = tq ? tq->giver : std::string{};
                for (const std::string& zn : ctx.out.tracked.stageZoneIds) {
                    if (zn == giverId || zn == row.dropoffZoneId ||
                        zn == ctx.out.tracked.targetZoneId) {
                        continue;
                    }
                    if (const Zone* pz = ctx.level.FindZone(zn)) {
                        addSeg(ctx.gs.position.x, ctx.gs.position.z, pz->x, pz->z);
                        addSeg(pz->x, pz->z, dxTarget, dzTarget);
                        ++addedSources;
                        break;
                    }
                }
            }
        }
        bool hasCargoRows = false;
        for (const TrackedCargoRow& tr : ctx.out.tracked.cargoRows) {
            if (tr.kind == TrackedRowKind::Cargo) {
                hasCargoRows = true;
                break;
            }
        }
        if (!hasCargoRows) {
            // Tracked vehicle/trailer recovery: trace player -> stuck vehicle -> dropoff
            const auto trActIt = ctx.activeById.find(ctx.save.tracked);
            if (trActIt != ctx.activeById.end() && !trActIt->second->trucks.empty()) {
                for (const TruckNeed& tn : trActIt->second->trucks) {
                    if (tn.delivered) continue;
                    if (!tn.map.empty() && tn.map != ctx.level.id) continue;
                    const WorldVehicleEntry* veh = FindWorldVehicle(ctx, tn.truckId);
                    const Zone* dz = ctx.level.FindZone(tn.zone);
                    if (veh && dz) {
                        addSeg(ctx.gs.position.x, ctx.gs.position.z, veh->x, veh->z);
                        addSeg(veh->x, veh->z, dz->x, dz->z);
                        ++addedSources;
                        break;
                    }
                }
            } else if (const Quest* tq = ctx.level.FindQuest(ctx.save.tracked);
                       tq && !tq->stages.empty()) {
                const size_t stIdx = std::min<size_t>(
                    static_cast<size_t>(std::max(0, ctx.out.tracked.stageIndex)),
                    tq->stages.size() - 1);
                const QuestStage& tst = tq->stages[stIdx];
                for (const StageTruck& tr : tst.trucks) {
                    if (!tr.map.empty() && tr.map != ctx.level.id) continue;
                    const WorldVehicleEntry* veh = FindWorldVehicle(ctx, tr.truckId);
                    const Zone* dz = ctx.level.FindZone(tr.zone);
                    if (veh && dz) {
                        addSeg(ctx.gs.position.x, ctx.gs.position.z, veh->x, veh->z);
                        addSeg(veh->x, veh->z, dz->x, dz->z);
                        ++addedSources;
                        break;
                    }
                }
            }
        }
        if ((!bestPk && addedSources == 0) || ctx.routeSegs.empty()) {
            addSeg(ctx.gs.position.x, ctx.gs.position.z, ctx.trackedTargetX, ctx.trackedTargetZ);
        }
    } else if (ctx.out.tracked.hasTracked && !ctx.out.tracked.onCurrentMap) {
        for (const TrackedCargoRow& row : ctx.out.tracked.cargoRows) {
            if (row.kind != TrackedRowKind::Cargo) continue;
            if (row.cur >= row.aim || !row.hasLocalSource) continue;
            if (const Zone* sz = ctx.level.FindZone(row.sourceZoneId)) {
                addSeg(ctx.gs.position.x, ctx.gs.position.z, sz->x, sz->z);
            }
        }
        const auto gwIt = ctx.gatewaysByDest.find(ctx.out.tracked.mapId);
        if (gwIt != ctx.gatewaysByDest.end() && gwIt->second.zone) {
            addSeg(ctx.gs.position.x, ctx.gs.position.z, gwIt->second.zone->x,
                   gwIt->second.zone->z);
        }
    }
    if (ctx.routeSegs.empty()) {
        const float flen = std::hypot(ctx.gs.forward.x, ctx.gs.forward.z);
        if (flen > 1e-3f) {
            const float fx = ctx.gs.forward.x / flen;
            const float fz = ctx.gs.forward.z / flen;
            addSeg(ctx.gs.position.x, ctx.gs.position.z, ctx.gs.position.x + fx * 650.0f,
                   ctx.gs.position.z + fz * 650.0f);
        }
    }
}

std::pair<bool, float> EvalRouteProximity(const LogisticsBuildContext& ctx, float zx, float zz) {
    if (ctx.activeRoadPolyline.size() >= 2) {
        const PolylineProximity prox =
            EvalPolylineProximity(ctx.activeRoadPolyline, zx, zz, ctx.cfg.routeCorridorMeters);
        return {prox.withinCorridor,
                prox.withinCorridor ? (prox.minDistanceMeters * 2.0f) : 0.0f};
    }
    bool onRoute = false;
    float bestDetour = 1e30f;
    for (const RouteSeg& seg : ctx.routeSegs) {
        const float rdx = seg.x1 - seg.x0;
        const float rdz = seg.z1 - seg.z0;
        const float rLenSq = seg.len * seg.len;
        if (rLenSq <= 1.0f) continue;
        const float t = ((zx - seg.x0) * rdx + (zz - seg.z0) * rdz) / rLenSq;
        if (t < -0.05f || t > 1.08f) continue;
        const float px = seg.x0 + t * rdx;
        const float pz = seg.z0 + t * rdz;
        const float perp = Dist2D(zx - px, zz - pz);
        if (perp <= ctx.cfg.routeCorridorMeters) {
            const float d0 = Dist2D(zx - seg.x0, zz - seg.z0);
            const float d1 = Dist2D(seg.x1 - zx, seg.z1 - zz);
            const float det = std::max(0.0f, d0 + d1 - seg.len);
            if (!onRoute || det < bestDetour) {
                onRoute = true;
                bestDetour = det;
            }
        }
    }
    return {onRoute, onRoute ? bestDetour : 0.0f};
}

struct ZoneAccum {
    const Zone* zone = nullptr;
    std::vector<PinCargoItem> cargos;
    int totalSlots = 0;
    bool hasLogs = false;
    std::string nonCargo;
};

struct QuestTruckLeg {
    std::string truckId;
    std::string vehName;
    const WorldVehicleEntry* veh = nullptr;
    const Zone* dropZone = nullptr;
};

struct QuestRepairLeg {
    std::string truckId;
    std::string vehName;
    const WorldVehicleEntry* veh = nullptr;
    bool needsRepair = true;
    bool needsRefuel = true;
};

struct CargoDropBest {
    std::string cargoId;
    std::string cargoName;
    int totalRemaining = 0;
    int perUnitSlots = 1;
    bool hasLogs = false;
    const Zone* nearestDrop = nullptr;
    float dropDist = 1e30f;
    float dropRelAngle = 0.0f;
    std::set<int> seenActions;
};

struct QuestScanData {
    // Zone accumulation is only ever addressed by name via zoneOrder (one entry per unique
    // zone), so an unordered map here was pure allocation overhead on large DLC maps.
    // zoneIndex keeps lookup O(1) for the common case where a quest touches many zones.
    std::vector<ZoneAccum> zones;
    std::vector<std::string> zoneOrder;
    std::unordered_map<std::string, size_t> zoneIndex;
    size_t ZoneIndex(const std::string& zn) const {
        const auto it = zoneIndex.find(zn);
        return it == zoneIndex.end() ? static_cast<size_t>(-1) : it->second;
    }
    ZoneAccum* FindZoneAccum(const std::string& zn) {
        const size_t i = ZoneIndex(zn);
        return i == static_cast<size_t>(-1) ? nullptr : &zones[i];
    }
    const ZoneAccum* FindZoneAccum(const std::string& zn) const {
        const size_t i = ZoneIndex(zn);
        return i == static_cast<size_t>(-1) ? nullptr : &zones[i];
    }
    bool HasZoneAccum(const std::string& zn) const {
        return ZoneIndex(zn) != static_cast<size_t>(-1);
    }
    std::vector<QuestTruckLeg> questTruckLegs;
    std::vector<QuestRepairLeg> questRepairLegs;
    std::vector<const Zone*> questVisitZones;
    bool hasUnresolvedCrossMapTruck = false;
    size_t currentStageIdx = 0;
    bool hasMoreStages = false;
};

struct QuestScoreBonuses {
    bool clearsDetour = false;
    bool unlocksTrackedCargo = false;
    std::string unlocksTrackedCargoName;
    int infraTierScore = 0;
    int statusBonus = 0;
};

void CollectQuestStageNeeds(LogisticsBuildContext& ctx, const Quest& q, bool isTracked,
                            const ObjectiveState* activeObj, QuestScanData& qd) {
    auto getAccum = [&](const std::string& zn) -> ZoneAccum* {
        if (const size_t existing = qd.ZoneIndex(zn); existing != static_cast<size_t>(-1)) {
            return &qd.zones[existing];
        }
        const Zone* z = ctx.level.FindZone(zn);
        if (!z) return nullptr;
        qd.zoneIndex.emplace(zn, qd.zones.size());
        qd.zoneOrder.push_back(zn);
        qd.zones.push_back(ZoneAccum{z, {}, 0, false, {}});
        return &qd.zones.back();
    };

    std::set<std::string> seenVisitZoneNames;
    if (!q.stages.empty() && activeObj != nullptr) {
        const int m = MatchStage(q, activeObj->zones, activeObj);
        if (m >= 0 && static_cast<size_t>(m) < q.stages.size()) {
            qd.currentStageIdx = static_cast<size_t>(m);
        }
    }
    qd.hasMoreStages = !q.stages.empty() && (qd.currentStageIdx + 1 < q.stages.size());

    if (activeObj != nullptr) {
        const ObjectiveState& st = *activeObj;
        std::set<int> seenAction;
        for (const CargoNeed& cn : st.cargos) {
            if (!cn.map.empty() && cn.map != ctx.level.id) continue;
            const int rem = std::max(0, cn.aim - cn.cur);
            if (rem <= 0) continue;
            if (!isTracked && (cn.actionId == 0 || seenAction.insert(cn.actionId).second)) {
                auto& dm = ctx.demandMap[cn.cargo];
                dm.cargoName = ctx.strings.CargoName(cn.cargo);
                dm.totalNeeded += rem;
                dm.jobs.insert(q.id);
            }
            if (ZoneAccum* za = getAccum(cn.zone)) {
                const int s = ctx.strings.CargoSlots(cn.cargo);
                za->cargos.push_back(PinCargoItem{cn.cargo, ctx.strings.CargoName(cn.cargo), rem,
                                                  cn.aim, s, cn.actionId});
                AccumulateSlotTotals(rem, s, za->totalSlots, za->hasLogs);
            }
        }
        for (const TruckNeed& tn : st.trucks) {
            if (tn.delivered) continue;
            if (!tn.map.empty() && tn.map != ctx.level.id) continue;
            if (ZoneAccum* za = getAccum(tn.zone)) {
                const WorldVehicleEntry* veh = FindWorldVehicle(ctx, tn.truckId);
                const std::string vLabel = FormatVehicleLabel(tn.truckId, veh);
                if (!za->nonCargo.empty()) za->nonCargo += ", ";
                za->nonCargo += veh ? ("Tow " + vLabel) : FormatTruckDelivery(tn.truckId);
                qd.questTruckLegs.push_back(QuestTruckLeg{tn.truckId, vLabel, veh, za->zone});
                if (!veh) qd.hasUnresolvedCrossMapTruck = true;
            }
        }
        for (const VisitNeed& vn : st.visits) {
            if (vn.visited) continue;
            if (!vn.map.empty() && vn.map != ctx.level.id) continue;
            if (ZoneAccum* za = getAccum(vn.zone)) {
                if (za->nonCargo.empty()) za->nonCargo = "Visit " + ctx.strings.ZoneName(*za->zone);
                if (seenVisitZoneNames.insert(za->zone->name).second) {
                    qd.questVisitZones.push_back(za->zone);
                }
            }
        }
        for (const RepairNeed& rn : st.repairs) {
            if (rn.repaired && rn.refueled) continue;
            const WorldVehicleEntry* veh = FindWorldVehicle(ctx, rn.truckId);
            if (!veh) continue;
            qd.questRepairLegs.push_back(QuestRepairLeg{
                rn.truckId, FormatVehicleLabel(rn.truckId, veh), veh, !rn.repaired, !rn.refueled});
        }
    } else if (!q.stages.empty()) {
        const QuestStage& st = q.stages.front();
        int nextSyntheticActionId = 1;
        for (const StageDelivery& sd : st.deliveries) {
            if (!sd.map.empty() && sd.map != ctx.level.id) continue;
            if (sd.count <= 0) continue;
            if (ZoneAccum* za = getAccum(sd.zone)) {
                const int s = ctx.strings.CargoSlots(sd.cargo);
                za->cargos.push_back(PinCargoItem{sd.cargo, ctx.strings.CargoName(sd.cargo),
                                                  sd.count, sd.count, s, nextSyntheticActionId++});
                AccumulateSlotTotals(sd.count, s, za->totalSlots, za->hasLogs);
                if (!isTracked) {
                    auto& dm = ctx.demandMap[sd.cargo];
                    dm.cargoName = ctx.strings.CargoName(sd.cargo);
                    dm.totalNeeded += sd.count;
                    dm.jobs.insert(q.id);
                }
            }
        }
        for (const StageTruck& tr : st.trucks) {
            if (!tr.map.empty() && tr.map != ctx.level.id) continue;
            if (ZoneAccum* za = getAccum(tr.zone)) {
                const WorldVehicleEntry* veh = FindWorldVehicle(ctx, tr.truckId);
                const std::string vLabel = FormatVehicleLabel(tr.truckId, veh);
                if (!za->nonCargo.empty()) za->nonCargo += ", ";
                za->nonCargo += veh ? ("Tow " + vLabel) : FormatTruckDelivery(tr.truckId);
                qd.questTruckLegs.push_back(QuestTruckLeg{tr.truckId, vLabel, veh, za->zone});
                if (!veh) qd.hasUnresolvedCrossMapTruck = true;
            }
        }
        for (const StageZoneRef& vr : st.visits) {
            if (!vr.map.empty() && vr.map != ctx.level.id) continue;
            if (ZoneAccum* za = getAccum(vr.zone)) {
                if (za->nonCargo.empty()) za->nonCargo = "Visit " + ctx.strings.ZoneName(*za->zone);
                if (seenVisitZoneNames.insert(za->zone->name).second) {
                    qd.questVisitZones.push_back(za->zone);
                }
            }
        }
        for (const StageZoneRef& ar : st.actions) {
            if (!ar.map.empty() && ar.map != ctx.level.id) continue;
            if (ZoneAccum* za = getAccum(ar.zone)) {
                if (za->nonCargo.empty()) {
                    za->nonCargo = "Action at " + ctx.strings.ZoneName(*za->zone);
                }
                if (seenVisitZoneNames.insert(za->zone->name).second) {
                    qd.questVisitZones.push_back(za->zone);
                }
            }
        }
        for (const StageTruck& rp : st.repairs) {
            if (!rp.map.empty() && rp.map != ctx.level.id) continue;
            const WorldVehicleEntry* veh = FindWorldVehicle(ctx, rp.truckId);
            if (!veh) continue;
            qd.questRepairLegs.push_back(
                QuestRepairLeg{rp.truckId, FormatVehicleLabel(rp.truckId, veh), veh, true, true});
        }
        // Unaccepted repair-first tasks (Stage 0 empty, Stage 1 tows the repaired truck):
        // surface the Stage 0 broken vehicle using Stage 1's truckId so repair tasks appear!
        if (qd.zoneOrder.empty() && qd.questRepairLegs.empty() && st.deliveries.empty() &&
            st.trucks.empty() && st.visits.empty() && st.actions.empty() &&
            q.stages.size() >= 2) {
            for (const StageTruck& tr : q.stages[1].trucks) {
                if (!tr.map.empty() && tr.map != ctx.level.id) continue;
                const WorldVehicleEntry* veh = FindWorldVehicle(ctx, tr.truckId);
                if (!veh) continue;
                qd.questRepairLegs.push_back(QuestRepairLeg{
                    tr.truckId, FormatVehicleLabel(tr.truckId, veh), veh, true, true});
            }
        }
    }
}

void EmitQuestCargoTrips(LogisticsBuildContext& ctx, const Quest& q,
                         const std::string& qTitle, QuestStatus status,
                         const ObjectiveState* activeObj, const Zone* taskGiverZone,
                         const QuestScanData& qd,
                         const std::unordered_map<std::string, CargoDropBest>& questCargoMap,
                         const QuestScoreBonuses& bonus,
                         std::vector<TripSuggestion>& tripCandidates, bool& emittedAnyForQuest) {
    const bool isActive = (activeObj != nullptr);
    const bool oneCargoLeft = (questCargoMap.size() == 1) && qd.questTruckLegs.empty() &&
                              qd.questVisitZones.empty() && qd.questRepairLegs.empty() &&
                              !qd.hasMoreStages;

    for (const auto& [ckey, cdb] : questCargoMap) {
        (void)ckey;
        const std::string& cid = cdb.cargoId;
        if (!cdb.nearestDrop || cdb.totalRemaining <= 0) continue;

        const Zone* dp = cdb.nearestDrop;
        const auto scIt = ctx.surplusCarriedForOnboard.find(cid);
        const int surplusNow = (scIt != ctx.surplusCarriedForOnboard.end()) ? scIt->second : 0;
        // SnowRunner allows dropping onboard cargo into ANY already-accepted parallel
        // mission even while another mission is focused/tracked on the top HUD.
        // Surface onboard delivery for parallel Active missions when they clear a
        // detour blocking the tracked route OR lie closer than the tracked dropoff.
        int carriedNow = surplusNow;
        if (status == QuestStatus::Active) {
            const float dpDistNow = Dist2D(dp->x - ctx.gs.position.x, dp->z - ctx.gs.position.z);
            const bool closerThanTracked =
                !ctx.out.tracked.hasTargetZone ||
                (dpDistNow <= 450.0f && dpDistNow + 80.0f < ctx.out.tracked.targetDist);
            if (bonus.clearsDetour || closerThanTracked) {
                carriedNow = std::max(surplusNow, GetEffectiveCarried(ctx, cid));
            }
        }
        const int stillMissing = std::max(0, cdb.totalRemaining - carriedNow);

        // Collect remaining unpicked spawn spots early so partial-carry missions know
        // whether more scattered pickups fit before heading to dropoff.
        int rawStageSpawnCount = 0;
        std::vector<SpawnSpotEntry> spawnSpots;
        float nearestSpawnDist = 1e30f;
        if (qd.currentStageIdx < q.stages.size()) {
            spawnSpots = CollectUnpickedSpawnSpots(ctx, q.stages[qd.currentStageIdx], cid,
                                                   isActive, carriedNow, stillMissing,
                                                   &rawStageSpawnCount);
            for (const SpawnSpotEntry& sp : spawnSpots) {
                const float d =
                    Dist2D(sp.zone->x - ctx.gs.position.x, sp.zone->z - ctx.gs.position.z);
                if (d < nearestSpawnDist) nearestSpawnDist = d;
            }
        }

        const int perUnit = cdb.hasLogs ? 0 : std::max(1, cdb.perUnitSlots);
        const int fitMore = cdb.hasLogs ? 0 : (ctx.freeCarrySlots / perUnit);
        const int canPickMore = std::min(stillMissing, fitMore);
        const std::string qckey = q.id + "\n" + cid;
        const bool isSelectedKey =
            (ctx.planner != nullptr && ctx.planner->selectedKeys.count(qckey) != 0);
        const bool isAutoRouting = (ctx.planner != nullptr && ctx.planner->autoBundle);
        const bool hasMultiSpots = (spawnSpots.size() > 1 || rawStageSpawnCount > 1);
        const bool shouldTopUpFirst =
            carriedNow > 0 && canPickMore > 0 && (isSelectedKey || isAutoRouting || hasMultiSpots);
        const bool overpackWouldFinish =
            !ctx.allowOverpack && ctx.slotBudget > 0 && !cdb.hasLogs &&
            stillMissing > canPickMore &&
            (ctx.out.tracked.occupiedSlots + stillMissing * perUnit) <=
                (ctx.slotBudget + kOverpackSlotAllowance);

        auto emitDeliveryOnly = [&]() {
            const int deliverable = std::min(carriedNow, cdb.totalRemaining);
            const auto [dpOnRoute, dpDet] = EvalRouteProximity(ctx, dp->x, dp->z);
            const bool sameDrop =
                ctx.haveTrackedTarget &&
                (dp->name == ctx.out.tracked.targetZoneId ||
                 Dist2D(dp->x - ctx.trackedTargetX, dp->z - ctx.trackedTargetZ) <= 150.0f);
            float totalDist = cdb.dropDist;
            int stops = 1;
            if (taskGiverZone &&
                Dist2D(taskGiverZone->x - dp->x, taskGiverZone->z - dp->z) > 60.0f) {
                totalDist = Dist2D(taskGiverZone->x - ctx.gs.position.x,
                                   taskGiverZone->z - ctx.gs.position.z) +
                            Dist2D(dp->x - taskGiverZone->x, dp->z - taskGiverZone->z);
                stops = 2;
            }
            TripSuggestion ts;
            ts.questId = q.id;
            ts.questTitle = qTitle;
            ts.infraTag = q.infraTag;
            ts.status = status;
            ts.badge = TripBadgeKind::Onboard;
            ts.hasPickup = false;
            ts.stopCount = stops;
            if (taskGiverZone) ts.giverZoneId = q.giver;
            ts.cargoId = cid;
            ts.cargoName = cdb.cargoName;
            ts.countNeeded = deliverable;
            ts.slots = 0;
            ts.hasLogs = cdb.hasLogs;
            ts.completesQuest = oneCargoLeft && deliverable >= cdb.totalRemaining;
            ts.couldOverpackFull = overpackWouldFinish;
            ts.dropoffZoneId = dp->name;
            ts.dropoffZoneName = ctx.strings.ZoneName(*dp);
            ts.dropoffX = dp->x;
            ts.dropoffZ = dp->z;
            ts.dropoffDist = cdb.dropDist;
            ts.dropoffRelAngle = cdb.dropRelAngle;
            ts.totalTripMeters = totalDist;
            ts.onRoute = dpOnRoute || sameDrop;
            ts.detourMeters = sameDrop ? 0.0f : dpDet;
            ts.sameDropoff = sameDrop;
            ts.clearsTrackedDetour = bonus.clearsDetour;
            ts.unlocksTrackedCargo = bonus.unlocksTrackedCargo;
            ts.actionHint =
                "Deliver onboard " + cdb.cargoName + " x" + std::to_string(deliverable);
            if (sameDrop) ts.actionHint += " (same dropoff)";
            else if (bonus.clearsDetour) ts.actionHint += " (clears route)";
            ts.score = 20000 + (sameDrop ? 2500 : 0) + (dpOnRoute ? 1200 : 0) +
                       std::min(2500, bonus.infraTierScore / 3) + bonus.statusBonus / 2 -
                       static_cast<int>(totalDist * 0.5f);
            tripCandidates.push_back(std::move(ts));
            emittedAnyForQuest = true;
        };

        if (carriedNow > 0 && !shouldTopUpFirst) {
            emitDeliveryOnly();
            continue;
        }

        const int pickTarget = shouldTopUpFirst ? canPickMore : cdb.totalRemaining;
        const int deliverTarget =
            shouldTopUpFirst ? (carriedNow + canPickMore) : cdb.totalRemaining;

        const Zone* pk = nullptr;
        bool hasPk = false;
        std::string pkZoneId;
        float pkX = 0.0f;
        float pkZ = 0.0f;
        std::string pkDisplayName;
        std::string primarySpotName;
        int primarySpotCount = pickTarget;
        float pkDist = 0.0f;
        float pkRelAngle = 0.0f;
        int pkStock = -1;
        float extraPalletHaul = 0.0f;
        int extraPalletStops = 0;
        bool pickupSpawnsOnAccept = false;
        bool usedSpawnPickup = false;
        bool usedWorldCargo = false;
        bool usedPreloadedTrailer = false;
        bool usedStagedPickup = false;
        const LocalSource* stagedToReserve = nullptr;
        std::vector<std::string> extraPalletZoneIds;
        std::vector<PickupSpot> extraPalletSpots;

        // Choose optimal warehouse for (player -> warehouse -> dropoff), preferring
        // co-loading at a warehouse the tracked mission is ALREADY visiting, and also
        // consider sufficient free pre-loaded trailers / live loose cargo on this map!
        const LocalSource* chosenSrc =
            ChooseBestSource(ctx, cid, true, dp->x, dp->z, pickTarget, ctx.trackedPickupZones);
        const std::vector<WorldCargoSpot> qwWorldSpots =
            spawnSpots.empty() ? CollectWorldCargoSpots(ctx, cid) : std::vector<WorldCargoSpot>{};
        const WorldCargoSpot* qwBestWorld =
            spawnSpots.empty()
                ? ChooseBestWorldSpot(ctx, qwWorldSpots, cid, pickTarget, true, dp->x, dp->z,
                                      ctx.trackedPickupZones, ctx.trackedCargos, false, chosenSrc)
                : nullptr;

        if (qwBestWorld != nullptr && qwBestWorld->count >= pickTarget) {
            hasPk = true;
            usedWorldCargo = true;
            usedPreloadedTrailer = qwBestWorld->isPreloadedTrailer;
            pkZoneId = qwBestWorld->zoneId;
            pkX = qwBestWorld->x;
            pkZ = qwBestWorld->z;
            pkDisplayName = qwBestWorld->label;
            primarySpotName = pkDisplayName;
            pkDist = qwBestWorld->dist;
            pkRelAngle = qwBestWorld->relAngle;
            pkStock = qwBestWorld->count;
        } else if (chosenSrc && chosenSrc->zone &&
                   (spawnSpots.empty() || chosenSrc->dist <= nearestSpawnDist)) {
            if (chosenSrc->isStaged) {
                usedStagedPickup = true;
                stagedToReserve = chosenSrc;
            }
            pk = chosenSrc->zone;
            hasPk = true;
            pkZoneId = pk->name;
            pkX = pk->x;
            pkZ = pk->z;
            pkDisplayName = chosenSrc->zoneDisplayName;
            primarySpotName = pkDisplayName;
            pkDist = chosenSrc->dist;
            pkRelAngle = chosenSrc->relAngle;
            pkStock = chosenSrc->stock;
        } else {
            bool usedStageSpawns = !spawnSpots.empty();
            std::vector<SpawnSpotEntry> droppedSpots = spawnSpots;
            if (droppedSpots.empty()) {
                // Fallback for dropped/world-spawn special cargo without explicit spawns[]:
                // look for non-dropoff, non-giver stage zones on this map.
                const std::vector<std::string>* stZones = nullptr;
                if (isActive && !activeObj->zones.empty()) {
                    stZones = &activeObj->zones;
                } else if (qd.currentStageIdx < q.stages.size()) {
                    stZones = &q.stages[qd.currentStageIdx].zones;
                }
                if (stZones) {
                    for (const std::string& zn : *stZones) {
                        if (zn == q.giver || qd.HasZoneAccum(zn)) continue;
                        if (const Zone* dz = ctx.level.FindZone(zn)) {
                            auto it = std::find_if(
                                droppedSpots.begin(), droppedSpots.end(),
                                [&](const SpawnSpotEntry& s) { return s.zone == dz; });
                            if (it == droppedSpots.end()) {
                                droppedSpots.push_back(SpawnSpotEntry{dz, 1});
                            }
                        }
                    }
                    if (!droppedSpots.empty()) usedStageSpawns = true;
                }
            }
            if (!droppedSpots.empty()) {
                usedSpawnPickup = true;
                if (usedStageSpawns && !isActive) pickupSpawnsOnAccept = true;
                // Order spots starting from giver when cargo spawns on accept, otherwise player.
                std::vector<bool> used(droppedSpots.size(), false);
                const bool startFromGiver = pickupSpawnsOnAccept && taskGiverZone != nullptr;
                float cx = startFromGiver ? taskGiverZone->x : ctx.gs.position.x;
                float cz = startFromGiver ? taskGiverZone->z : ctx.gs.position.z;
                const Zone* firstSpot = nullptr;
                const Zone* prevSpot = nullptr;
                int firstCount = pickTarget;
                int assignedUnits = 0;
                for (size_t step = 0; step < droppedSpots.size() && assignedUnits < pickTarget;
                     ++step) {
                    size_t bestI = droppedSpots.size();
                    float bestD = 1e30f;
                    for (size_t k = 0; k < droppedSpots.size(); ++k) {
                        if (used[k]) continue;
                        const float d =
                            Dist2D(droppedSpots[k].zone->x - cx, droppedSpots[k].zone->z - cz);
                        if (d < bestD) {
                            bestD = d;
                            bestI = k;
                        }
                    }
                    if (bestI >= droppedSpots.size()) break;
                    used[bestI] = true;
                    const Zone* curSpot = droppedSpots[bestI].zone;
                    const int curCnt = droppedSpots[bestI].count;
                    assignedUnits += std::max(1, curCnt);
                    if (!firstSpot) {
                        firstSpot = curSpot;
                        firstCount = curCnt;
                        pkDist = Dist2D(curSpot->x - ctx.gs.position.x,
                                        curSpot->z - ctx.gs.position.z);
                        pkRelAngle = RelativeBearingRad(ctx.gs, ctx.cfg,
                                                        curSpot->x - ctx.gs.position.x,
                                                        curSpot->z - ctx.gs.position.z);
                    } else if (prevSpot) {
                        extraPalletHaul += bestD;
                        ++extraPalletStops;
                        extraPalletZoneIds.push_back(curSpot->name);
                        extraPalletSpots.push_back(PickupSpot{curSpot->name, curCnt});
                    }
                    prevSpot = curSpot;
                    cx = curSpot->x;
                    cz = curSpot->z;
                }
                if (firstSpot && prevSpot) {
                    pk = firstSpot;
                    hasPk = true;
                    pkZoneId = pk->name;
                    pkX = pk->x;
                    pkZ = pk->z;
                    primarySpotName = ctx.strings.ZoneName(*firstSpot);
                    pkDisplayName = primarySpotName;
                    const size_t pickedSpotCount = 1 + extraPalletSpots.size();
                    primarySpotCount = (pickedSpotCount == 1)
                                           ? std::min(pickTarget, std::max(1, firstCount))
                                           : std::max(1, firstCount);
                    if (pickedSpotCount > 1) {
                        pkDisplayName += " (+" + std::to_string(pickedSpotCount - 1) + ")";
                    }
                    const float directHaul = Dist2D(dp->x - firstSpot->x, dp->z - firstSpot->z);
                    const float tailToDrop = Dist2D(dp->x - prevSpot->x, dp->z - prevSpot->z);
                    extraPalletHaul = std::max(0.0f, extraPalletHaul + tailToDrop - directHaul);
                }
            }
        }
        if (!hasPk) {
            if (carriedNow > 0) emitDeliveryOnly();
            continue;
        }

        if (pkZoneId == dp->name) continue;
        if (stagedToReserve != nullptr &&
            !ReserveStagedSource(ctx, *stagedToReserve, cid, pickTarget)) {
            if (carriedNow > 0) emitDeliveryOnly();
            continue;
        }
        const float haul = Dist2D(dp->x - pkX, dp->z - pkZ) + extraPalletHaul;
        const GiverTripEval gEval = EvalPickupDropoffWithGiver(
            ctx, taskGiverZone, pkX, pkZ, dp->x, dp->z, pkDist, haul, pickupSpawnsOnAccept);
        const float trip = gEval.totalMeters;
        const int legSlots = cdb.hasLogs ? 0 : (cdb.perUnitSlots * std::max(1, deliverTarget));
        const int extraSlotsNeeded = cdb.hasLogs ? 0 : (cdb.perUnitSlots * std::max(1, pickTarget));
        const bool shares = ctx.trackedCargos.count(cid) != 0;

        // Single-trip synergy multipliers:
        // - samePickupWarehouse: zero extra pickup stop (co-load at tracked warehouse/trailer!)
        // - sameDropoff: zero extra dropoff stop (deliver to same site as tracked!)
        // - isBackhaul: pickup sits right by tracked dropoff (chain after unloading!)
        const bool sameWh = extraPalletStops == 0 && !ctx.trackedPickupZones.empty() &&
                            ctx.trackedPickupZones.count(pkZoneId) != 0 &&
                            (pkStock < 0 || pkStock >= pickTarget);
        const bool sameDrop =
            ctx.haveTrackedTarget &&
            (dp->name == ctx.out.tracked.targetZoneId ||
             Dist2D(dp->x - ctx.trackedTargetX, dp->z - ctx.trackedTargetZ) <= 150.0f);
        const bool backhaul =
            ctx.haveTrackedTarget && !sameWh &&
            Dist2D(pkX - ctx.trackedTargetX, pkZ - ctx.trackedTargetZ) <= 320.0f;

        const auto [pkOnRoute, pkDet] = EvalRouteProximity(ctx, pkX, pkZ);
        const auto [dpOnRoute, dpDet] = EvalRouteProximity(ctx, dp->x, dp->z);
        // Passing only the dropoff does NOT make a task "on route" if you must drive
        // far out of your way to pick up the cargo first.
        const bool legOnRoute = pkOnRoute || sameWh || backhaul ||
                                (dpOnRoute && pkDist <= 650.0f && haul <= 650.0f);
        const float bestDet =
            sameWh ? 0.0f
                   : ((pkOnRoute && dpOnRoute) ? std::min(pkDet, dpDet)
                                               : (pkOnRoute ? pkDet : dpDet));

        const bool grabHere = (pkDist <= 260.0f && haul <= 950.0f &&
                               gEval.giverExtraMeters <= 220.0f && extraPalletStops == 0);
        const bool isQuickSmall = (!cdb.hasLogs && legSlots <= 2 && trip <= 850.0f &&
                                   !qd.hasMoreStages && extraPalletStops == 0);

        int score = 0;
        TripBadgeKind badge = TripBadgeKind::Nearby;
        if (shouldTopUpFirst) {
            score = (isSelectedKey || hasMultiSpots ? 20400 : 19400) + (sameDrop ? 1500 : 0) +
                    (legOnRoute ? 900 : 0) + std::min(2500, bonus.infraTierScore / 3) +
                    bonus.statusBonus / 2 - static_cast<int>(trip * 0.5f);
            badge = TripBadgeKind::Onboard;
        } else {
            if (shares) score += 9000;
            if (grabHere) score += 9500;
            if (sameWh) score += 3800;
            if (sameDrop) score += 3200;
            if (backhaul) score += 3000;
            if (isQuickSmall) score += 5500;
            if (legOnRoute) score += 4500 - std::min(1500, static_cast<int>(bestDet));
            if (oneCargoLeft) score += 1800;
            score += bonus.infraTierScore + (legOnRoute && !q.infraTag.empty() ? 800 : 0);
            score += bonus.statusBonus;
            if (cdb.hasLogs || legSlots > 4) score -= 2500;
            if (extraPalletStops > 0) score -= 450 * extraPalletStops;
            if (trip > 1500.0f && !bonus.clearsDetour && !bonus.unlocksTrackedCargo) score -= 1800;
            score -= std::min(4000, static_cast<int>(trip * 1.4f));

            if (bonus.clearsDetour || bonus.unlocksTrackedCargo) badge = TripBadgeKind::Infra;
            else if (grabHere) badge = TripBadgeKind::GrabHere;
            else if (shares) badge = TripBadgeKind::SameCargo;
            else if (legOnRoute) badge = TripBadgeKind::OnRoute;
            else if (isQuickSmall) badge = TripBadgeKind::QuickWin;
            else if (!q.infraTag.empty()) badge = TripBadgeKind::Infra;
        }

        TripSuggestion ts;
        ts.questId = q.id;
        ts.questTitle = qTitle;
        ts.infraTag = q.infraTag;
        ts.status = status;
        ts.badge = badge;
        ts.hasPickup = true;
        ts.pickupSpawnsOnAccept = pickupSpawnsOnAccept;
        ts.isOnboardTopUp = shouldTopUpFirst;
        ts.isSpawnPickup = usedSpawnPickup;
        ts.isWorldCargoPickup = usedWorldCargo;
        ts.isPreloadedTrailerPickup = usedPreloadedTrailer;
        ts.isStagedRetrieval = usedStagedPickup;
        ts.couldOverpackFull = overpackWouldFinish;
        ts.additionalSlots = extraSlotsNeeded;
        ts.stopCount = 2 + extraPalletStops + (gEval.needsGiverStop ? 1 : 0);
        if (taskGiverZone) ts.giverZoneId = q.giver;
        ts.cargoId = cid;
        ts.cargoName = cdb.cargoName;
        ts.countNeeded = deliverTarget;
        ts.primaryPickupCount = primarySpotCount;
        ts.slots = legSlots;
        ts.hasLogs = cdb.hasLogs;
        ts.completesQuest = oneCargoLeft && deliverTarget >= cdb.totalRemaining;
        ts.pickupZoneId = pkZoneId;
        ts.pickupZoneName = pkDisplayName;
        ts.primaryPickupSpotName = primarySpotName.empty() ? pkDisplayName : primarySpotName;
        ts.pickupX = pkX;
        ts.pickupZ = pkZ;
        ts.pickupDist = pkDist;
        ts.pickupRelAngle = pkRelAngle;
        ts.dropoffZoneId = dp->name;
        ts.dropoffZoneName = ctx.strings.ZoneName(*dp);
        ts.dropoffX = dp->x;
        ts.dropoffZ = dp->z;
        ts.dropoffDist = cdb.dropDist;
        ts.dropoffRelAngle = cdb.dropRelAngle;
        ts.haulDist = haul;
        ts.totalTripMeters = trip;
        ts.extraPickupZoneIds = std::move(extraPalletZoneIds);
        ts.extraPickupSpots = std::move(extraPalletSpots);
        ts.onRoute = legOnRoute;
        ts.detourMeters = bestDet;
        ts.sharesTrackedCargo = shares;
        ts.samePickupWarehouse = sameWh;
        ts.sameDropoff = sameDrop;
        ts.isBackhaul = backhaul;
        ts.clearsTrackedDetour = bonus.clearsDetour;
        ts.unlocksTrackedCargo = bonus.unlocksTrackedCargo;
        if (usedStagedPickup) {
            ts.actionHint = "Retrieve & pack " + cdb.cargoName + " x" +
                            std::to_string(deliverTarget);
            if (shouldTopUpFirst) {
                ts.actionHint += " (drop x" + std::to_string(deliverTarget) + ")";
            }
        } else if (shouldTopUpFirst) {
            ts.actionHint = "Collect +" + std::to_string(canPickMore) + " " + cdb.cargoName +
                            " (drop x" + std::to_string(deliverTarget) + ")";
        } else if (bonus.clearsDetour) {
            ts.actionHint = "Clears detour blocking tracked route";
        } else if (bonus.unlocksTrackedCargo) {
            ts.actionHint = "Unlocks " + bonus.unlocksTrackedCargoName + " locally";
        } else if (sameWh) ts.actionHint = "Co-load @ " + pkDisplayName;
        else if (sameDrop) ts.actionHint = "Same dropoff as tracked";
        else if (backhaul) ts.actionHint = "Backhaul from tracked dropoff";
        ts.score = score;
        tripCandidates.push_back(std::move(ts));
        emittedAnyForQuest = true;
    }
}

void EmitQuestNonCargoTrips(const LogisticsBuildContext& ctx, const Quest& q,
                            const std::string& qTitle, QuestStatus status,
                            const Zone* taskGiverZone, const QuestScanData& qd,
                            const std::unordered_map<std::string, CargoDropBest>& questCargoMap,
                            const std::string& questSummaryText, const QuestScoreBonuses& bonus,
                            std::vector<TripSuggestion>& tripCandidates,
                            bool& emittedAnyForQuest) {
    // B. Vehicle / Trailer recovery tasks (2-leg: drive to stuck vehicle -> tow to dropoff)
    for (const QuestTruckLeg& tleg : qd.questTruckLegs) {
        if (!tleg.dropZone || !tleg.veh) continue;
        const Zone* dp = tleg.dropZone;
        const float pkX = tleg.veh->x;
        const float pkZ = tleg.veh->z;
        const float pkDist = Dist2D(pkX - ctx.gs.position.x, pkZ - ctx.gs.position.z);
        const float dpDist = Dist2D(dp->x - ctx.gs.position.x, dp->z - ctx.gs.position.z);
        const float haul = Dist2D(dp->x - pkX, dp->z - pkZ);
        const GiverTripEval gEval =
            EvalPickupDropoffWithGiver(ctx, taskGiverZone, pkX, pkZ, dp->x, dp->z, pkDist, haul);
        const float trip = gEval.totalMeters;

        const bool backhaul =
            ctx.haveTrackedTarget &&
            Dist2D(pkX - ctx.trackedTargetX, pkZ - ctx.trackedTargetZ) <= 320.0f;
        const auto [pkOnRoute, pkDet] = EvalRouteProximity(ctx, pkX, pkZ);
        const auto [dpOnRoute, dpDet] = EvalRouteProximity(ctx, dp->x, dp->z);
        // Being near the dropoff farm does NOT make a swamp tow "on route" unless
        // the player passes the stuck vehicle itself or the whole round-trip is short.
        const bool legOnRoute =
            pkOnRoute || backhaul || (dpOnRoute && pkDist <= 450.0f && haul <= 450.0f);
        const float bestDet =
            (pkOnRoute && dpOnRoute) ? std::min(pkDet, dpDet) : (pkOnRoute ? pkDet : dpDet);

        const bool singleFinish = (qd.questTruckLegs.size() == 1 && questCargoMap.empty() &&
                                   qd.questVisitZones.empty() && qd.questRepairLegs.empty() &&
                                   !qd.hasMoreStages);
        const bool grabHere =
            (pkDist <= 220.0f && haul <= 850.0f && gEval.giverExtraMeters <= 200.0f);
        const bool isQuickSmall = (singleFinish && trip <= 850.0f);

        int score = 0;
        if (grabHere) score += 8200;
        if (backhaul) score += 2800;
        if (isQuickSmall) score += 5200;
        if (legOnRoute) score += 4200 - std::min(1500, static_cast<int>(bestDet));
        if (singleFinish) score += 1400;
        score += bonus.infraTierScore + (legOnRoute && !q.infraTag.empty() ? 800 : 0);
        score += bonus.statusBonus;
        if (trip > 1500.0f && !bonus.clearsDetour && !bonus.unlocksTrackedCargo) score -= 1800;
        score -= std::min(4000, static_cast<int>(trip * 1.4f));

        TripBadgeKind badge = TripBadgeKind::Nearby;
        if (bonus.clearsDetour || bonus.unlocksTrackedCargo) badge = TripBadgeKind::Infra;
        else if (grabHere) badge = TripBadgeKind::GrabHere;
        else if (legOnRoute) badge = TripBadgeKind::OnRoute;
        else if (isQuickSmall) badge = TripBadgeKind::QuickWin;
        else if (!q.infraTag.empty()) badge = TripBadgeKind::Infra;

        TripSuggestion ts;
        ts.questId = q.id;
        ts.questTitle = qTitle;
        ts.infraTag = q.infraTag;
        ts.status = status;
        ts.badge = badge;
        ts.hasPickup = true;
        ts.isVehicleRecovery = true;
        ts.isBackhaul = backhaul;
        ts.clearsTrackedDetour = bonus.clearsDetour;
        ts.unlocksTrackedCargo = bonus.unlocksTrackedCargo;
        ts.stopCount = 2 + (gEval.needsGiverStop ? 1 : 0);
        if (taskGiverZone) ts.giverZoneId = q.giver;
        ts.slots = 0;
        ts.completesQuest = singleFinish;
        ts.pickupZoneId = "__veh_" + tleg.truckId;
        ts.pickupZoneName = tleg.vehName;
        ts.pickupX = pkX;
        ts.pickupZ = pkZ;
        ts.pickupDist = pkDist;
        ts.pickupRelAngle =
            RelativeBearingRad(ctx.gs, ctx.cfg, pkX - ctx.gs.position.x, pkZ - ctx.gs.position.z);
        ts.dropoffZoneId = dp->name;
        ts.dropoffZoneName = ctx.strings.ZoneName(*dp);
        ts.dropoffX = dp->x;
        ts.dropoffZ = dp->z;
        ts.dropoffDist = dpDist;
        ts.dropoffRelAngle = RelativeBearingRad(ctx.gs, ctx.cfg, dp->x - ctx.gs.position.x,
                                                dp->z - ctx.gs.position.z);
        ts.haulDist = haul;
        ts.totalTripMeters = trip;
        ts.onRoute = legOnRoute;
        ts.detourMeters = bestDet;
        ts.actionHint = "Tow " + tleg.vehName;
        ts.score = score;
        tripCandidates.push_back(std::move(ts));
        emittedAnyForQuest = true;
    }

    // C. Pure Visit / Action tasks (chain ALL remaining visit zones + giver detour!)
    if (questCargoMap.empty() && qd.questTruckLegs.empty() && !qd.questVisitZones.empty()) {
        bool needsGiverStop = false;
        float startX = ctx.gs.position.x;
        float startZ = ctx.gs.position.z;
        float prefixMeters = 0.0f;
        if (taskGiverZone) {
            bool colocatedWithVisit = false;
            for (const Zone* vz : qd.questVisitZones) {
                if (Dist2D(taskGiverZone->x - vz->x, taskGiverZone->z - vz->z) <= 60.0f) {
                    colocatedWithVisit = true;
                    break;
                }
            }
            if (!colocatedWithVisit) {
                needsGiverStop = true;
                prefixMeters = Dist2D(taskGiverZone->x - ctx.gs.position.x,
                                      taskGiverZone->z - ctx.gs.position.z);
                startX = taskGiverZone->x;
                startZ = taskGiverZone->z;
            }
        }

        // Nearest-neighbor tour across all remaining visit/action zones
        std::vector<const Zone*> tour;
        tour.reserve(qd.questVisitZones.size());
        std::vector<bool> used(qd.questVisitZones.size(), false);
        float cx = startX, cz = startZ;
        float tourMeters = prefixMeters;
        for (size_t step = 0; step < qd.questVisitZones.size(); ++step) {
            size_t bestI = qd.questVisitZones.size();
            float bestD = 1e30f;
            for (size_t k = 0; k < qd.questVisitZones.size(); ++k) {
                if (used[k]) continue;
                const float d =
                    Dist2D(qd.questVisitZones[k]->x - cx, qd.questVisitZones[k]->z - cz);
                if (d < bestD) {
                    bestD = d;
                    bestI = k;
                }
            }
            if (bestI >= qd.questVisitZones.size()) break;
            used[bestI] = true;
            tour.push_back(qd.questVisitZones[bestI]);
            tourMeters += bestD;
            cx = qd.questVisitZones[bestI]->x;
            cz = qd.questVisitZones[bestI]->z;
        }

        if (!tour.empty()) {
            const Zone* firstVz = tour.front();
            const float firstDist =
                Dist2D(firstVz->x - ctx.gs.position.x, firstVz->z - ctx.gs.position.z);
            const bool backhaul =
                ctx.haveTrackedTarget &&
                Dist2D(firstVz->x - ctx.trackedTargetX, firstVz->z - ctx.trackedTargetZ) <= 320.0f;
            const auto [ncOnRouteRaw, ncDet] = EvalRouteProximity(ctx, firstVz->x, firstVz->z);
            const bool ncOnRoute = (ncOnRouteRaw || backhaul) && (tourMeters <= 950.0f) &&
                                   (tour.size() <= 2 || tourMeters <= 750.0f);
            const bool isQuickSmall =
                (tourMeters <= 550.0f && tour.size() <= 2 && !qd.hasMoreStages);

            const bool isSelectedVisit =
                ctx.planner != nullptr && ctx.planner->selectedKeys.count(q.id + "\n") != 0;
            if (isSelectedVisit || tourMeters <= 1250.0f ||
                (ncOnRoute && tourMeters <= 1600.0f) || bonus.clearsDetour ||
                bonus.unlocksTrackedCargo) {
                int score = 0;
                if (isQuickSmall) score += 5800;
                if (backhaul) score += 2600;
                if (ncOnRoute) score += 4200 - std::min(1500, static_cast<int>(ncDet));
                score += bonus.infraTierScore;
                score += bonus.statusBonus;
                if (tour.size() > 1) {
                    score -= 400 * static_cast<int>(tour.size() - 1);
                }
                if (tourMeters > 1500.0f && !bonus.clearsDetour && !bonus.unlocksTrackedCargo) {
                    score -= 1800;
                }
                score -= std::min(4000, static_cast<int>(tourMeters * 1.5f));

                TripBadgeKind badge = TripBadgeKind::Nearby;
                if (bonus.clearsDetour || bonus.unlocksTrackedCargo) badge = TripBadgeKind::Infra;
                else if (ncOnRoute) badge = TripBadgeKind::OnRoute;
                else if (isQuickSmall) badge = TripBadgeKind::QuickWin;
                else if (!q.infraTag.empty()) badge = TripBadgeKind::Infra;

                TripSuggestion ts;
                ts.questId = q.id;
                ts.questTitle = qTitle;
                ts.infraTag = q.infraTag;
                ts.status = status;
                ts.badge = badge;
                ts.hasPickup = false;
                ts.isBackhaul = backhaul;
                ts.clearsTrackedDetour = bonus.clearsDetour;
                ts.unlocksTrackedCargo = bonus.unlocksTrackedCargo;
                ts.stopCount = static_cast<int>(tour.size()) + (needsGiverStop ? 1 : 0);
                if (taskGiverZone) ts.giverZoneId = q.giver;
                ts.slots = 0;
                ts.completesQuest = !qd.hasMoreStages;
                ts.dropoffZoneId = firstVz->name;
                ts.dropoffZoneName = ctx.strings.ZoneName(*firstVz);
                ts.dropoffX = firstVz->x;
                ts.dropoffZ = firstVz->z;
                ts.dropoffDist = firstDist;
                ts.dropoffRelAngle = RelativeBearingRad(
                    ctx.gs, ctx.cfg, firstVz->x - ctx.gs.position.x,
                    firstVz->z - ctx.gs.position.z);
                ts.totalTripMeters = tourMeters;
                for (size_t k = 1; k < tour.size(); ++k) {
                    ts.extraVisitZoneIds.push_back(tour[k]->name);
                }
                ts.onRoute = ncOnRoute;
                ts.detourMeters = ncDet;
                if (tour.size() > 1) {
                    ts.actionHint = "Visit " + std::to_string(tour.size()) +
                                    " zones (1st: " + ts.dropoffZoneName + ")";
                } else {
                    const ZoneAccum* zit = qd.FindZoneAccum(firstVz->name);
                    ts.actionHint = (zit != nullptr && !zit->nonCargo.empty())
                                        ? zit->nonCargo
                                        : ("Visit " + ts.dropoffZoneName);
                    if (needsGiverStop) ts.actionHint += " (accept first)";
                }
                ts.score = score;
                tripCandidates.push_back(std::move(ts));
                emittedAnyForQuest = true;
            }
        }
    }

    // C2. Repair / Refuel missions anchored at broken vehicle world coordinates
    if (questCargoMap.empty() && qd.questTruckLegs.empty() && qd.questVisitZones.empty() &&
        !qd.questRepairLegs.empty()) {
        for (const QuestRepairLeg& rleg : qd.questRepairLegs) {
            if (!rleg.veh) continue;
            const float rx = rleg.veh->x;
            const float rz = rleg.veh->z;
            const float rDist = Dist2D(rx - ctx.gs.position.x, rz - ctx.gs.position.z);
            bool needsGiverStop = false;
            float totalDist = rDist;
            if (taskGiverZone && Dist2D(taskGiverZone->x - rx, taskGiverZone->z - rz) > 60.0f) {
                needsGiverStop = true;
                totalDist = Dist2D(taskGiverZone->x - ctx.gs.position.x,
                                   taskGiverZone->z - ctx.gs.position.z) +
                            Dist2D(rx - taskGiverZone->x, rz - taskGiverZone->z);
            }
            const bool backhaul =
                ctx.haveTrackedTarget &&
                Dist2D(rx - ctx.trackedTargetX, rz - ctx.trackedTargetZ) <= 320.0f;
            const auto [repOnRouteRaw, repDet] = EvalRouteProximity(ctx, rx, rz);
            const bool repOnRoute = (repOnRouteRaw || backhaul) && totalDist <= 1100.0f;
            const bool isQuickSmall = (totalDist <= 650.0f && !qd.hasMoreStages);
            const bool isSelectedRepair =
                ctx.planner != nullptr && ctx.planner->selectedKeys.count(q.id + "\n") != 0;
            if (isSelectedRepair || totalDist <= 1350.0f || repOnRoute || bonus.clearsDetour ||
                bonus.unlocksTrackedCargo) {
                int score = 0;
                if (isQuickSmall) score += 5200;
                if (backhaul) score += 2500;
                if (repOnRoute) score += 4000 - std::min(1500, static_cast<int>(repDet));
                score += bonus.infraTierScore + bonus.statusBonus;
                score -= std::min(4000, static_cast<int>(totalDist * 1.4f));

                TripBadgeKind badge = TripBadgeKind::Nearby;
                if (bonus.clearsDetour || bonus.unlocksTrackedCargo) badge = TripBadgeKind::Infra;
                else if (repOnRoute) badge = TripBadgeKind::OnRoute;
                else if (isQuickSmall) badge = TripBadgeKind::QuickWin;
                else if (!q.infraTag.empty()) badge = TripBadgeKind::Infra;

                const char* verb = (rleg.needsRepair && rleg.needsRefuel)
                                       ? "Repair & Refuel "
                                       : (rleg.needsRepair ? "Repair " : "Refuel ");
                TripSuggestion ts;
                ts.questId = q.id;
                ts.questTitle = qTitle;
                ts.infraTag = q.infraTag;
                ts.status = status;
                ts.badge = badge;
                ts.hasPickup = false;
                ts.isBackhaul = backhaul;
                ts.clearsTrackedDetour = bonus.clearsDetour;
                ts.unlocksTrackedCargo = bonus.unlocksTrackedCargo;
                ts.stopCount = 1 + (needsGiverStop ? 1 : 0);
                if (taskGiverZone) ts.giverZoneId = q.giver;
                ts.slots = 0;
                ts.completesQuest = !qd.hasMoreStages && qd.questRepairLegs.size() == 1;
                ts.dropoffZoneId = "__repair_" + rleg.truckId;
                ts.dropoffZoneName = rleg.vehName;
                ts.dropoffX = rx;
                ts.dropoffZ = rz;
                ts.dropoffDist = rDist;
                ts.dropoffRelAngle = RelativeBearingRad(ctx.gs, ctx.cfg, rx - ctx.gs.position.x,
                                                        rz - ctx.gs.position.z);
                ts.totalTripMeters = totalDist;
                ts.onRoute = repOnRoute;
                ts.detourMeters = repDet;
                ts.actionHint =
                    std::string(verb) + rleg.vehName + (needsGiverStop ? " (accept first)" : "");
                ts.score = score;
                tripCandidates.push_back(std::move(ts));
                emittedAnyForQuest = true;
                break;
            }
        }
    }

    // D. Standalone Accept-while-passing hint ONLY when no completable leg could be built
    // (e.g. cargo/vehicle comes from another map) and the player is right next to the giver.
    if (!emittedAnyForQuest && taskGiverZone && !qd.hasUnresolvedCrossMapTruck) {
        const float gdist =
            Dist2D(taskGiverZone->x - ctx.gs.position.x, taskGiverZone->z - ctx.gs.position.z);
        const auto [gOnRoute, gDet] = EvalRouteProximity(ctx, taskGiverZone->x, taskGiverZone->z);
        const bool isSelectedAccept =
            ctx.planner != nullptr && ctx.planner->selectedKeys.count(q.id + "\n") != 0;
        if (isSelectedAccept || gdist <= 180.0f || (gOnRoute && gdist <= 260.0f)) {
            TripSuggestion ts;
            ts.questId = q.id;
            ts.questTitle = qTitle;
            ts.infraTag = q.infraTag;
            ts.status = status;
            ts.badge = TripBadgeKind::Accept;
            ts.hasPickup = false;
            ts.stopCount = 1;
            ts.dropoffZoneId = taskGiverZone->name;
            ts.dropoffZoneName = ctx.strings.ZoneName(*taskGiverZone);
            ts.dropoffX = taskGiverZone->x;
            ts.dropoffZ = taskGiverZone->z;
            ts.dropoffDist = gdist;
            ts.dropoffRelAngle = RelativeBearingRad(
                ctx.gs, ctx.cfg, taskGiverZone->x - ctx.gs.position.x,
                taskGiverZone->z - ctx.gs.position.z);
            ts.totalTripMeters = gdist;
            ts.onRoute = gOnRoute;
            ts.detourMeters = gDet;
            ts.actionHint = "Accept while passing (" + questSummaryText + ")";
            ts.score = 1800 + (gdist <= 120.0f ? 800 : 0) + (gOnRoute ? 900 : 0) -
                       static_cast<int>(gdist * 2.0f);
            tripCandidates.push_back(std::move(ts));
        }
    }
}

void ScanOpenQuests(LogisticsBuildContext& ctx, std::vector<TripSuggestion>& tripCandidates) {
    std::set<std::string> processedQuests;
    for (const Quest& q : ctx.level.quests) {
        if (!processedQuests.insert(q.id).second) continue;
        if (ctx.save.HasFinishedQuest(q.id)) continue;

        const bool isTracked = ctx.save.IsTrackedQuest(q.id);
        const auto activeIt = ctx.activeById.find(q.id);
        const ObjectiveState* activeObj =
            (activeIt != ctx.activeById.end()) ? activeIt->second : nullptr;
        const bool isActive = (activeObj != nullptr);

        const HorizonUnlockStep* campaignUnlock = nullptr;
        if (ctx.out.campaign.valid && !isTracked && !isActive) {
            for (const HorizonUnlockStep& step : ctx.out.campaign.unlockSteps) {
                if (step.questId == q.id) {
                    campaignUnlock = &step;
                    break;
                }
            }
        }
        QuestStatus status = QuestStatus::Unaccepted;
        if (isTracked) {
            status = QuestStatus::Tracked;
        } else if (isActive) {
            status = QuestStatus::Active;
        } else {
            // Timed contests are optional separate challenges (not in the Tasks list and
            // cannot be bundled along the way until explicitly started at their trigger).
            if (q.kind == "contest") continue;
            if (QuestBlocked(q, ctx.save)) continue;
            if (!ctx.cfg.showUnacceptedQuests && campaignUnlock == nullptr) continue;
            if (q.kind == "contract") status = QuestStatus::Contract;
            else if (ctx.save.HasDiscoveredQuest(q.id)) status = QuestStatus::Discovered;
            else status = QuestStatus::Unaccepted;
        }

        QuestScanData qd;
        CollectQuestStageNeeds(ctx, q, isTracked, activeObj, qd);
        if (qd.zoneOrder.empty() && qd.questRepairLegs.empty()) continue;

        const std::string qTitle = ctx.strings.QuestName(q.id, q.name);

        float questMinDist = 1e30f;
        float questMinAngle = 0.0f;
        bool questShares = false;
        bool questOnRoute = false;
        int questTotalSlots = 0;
        bool questHasLogs = false;
        std::string questSummaryText;
        std::unordered_map<std::string, CargoDropBest> questCargoMap;

        for (size_t zi = 0; zi < qd.zoneOrder.size(); ++zi) {
            const ZoneAccum& za = qd.zones[zi];
            const float dx = za.zone->x - ctx.gs.position.x;
            const float dz = za.zone->z - ctx.gs.position.z;
            const float dist = Dist2D(dx, dz);
            const float relAng = RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz);

            bool shares = false;
            for (const PinCargoItem& ci : za.cargos) {
                if (ctx.trackedCargos.count(ci.cargoId)) {
                    shares = true;
                    break;
                }
            }

            const auto [onRoute, detour] =
                isTracked ? std::pair<bool, float>{false, 0.0f}
                          : EvalRouteProximity(ctx, za.zone->x, za.zone->z);

            if (dist < questMinDist) {
                questMinDist = dist;
                questMinAngle = relAng;
            }
            questShares = questShares || shares;
            questOnRoute = questOnRoute || onRoute;
            if (questSummaryText.empty()) {
                questSummaryText = FormatShortCargos(za.cargos, za.nonCargo);
            }

            if (!isTracked) {
                for (const PinCargoItem& ci : za.cargos) {
                    const std::string cdbKey =
                        (ci.actionId > 0) ? (ci.cargoId + "#" + std::to_string(ci.actionId))
                                          : (ci.cargoId + "@z:" + za.zone->name);
                    auto& cdb = questCargoMap[cdbKey];
                    if (!cdb.nearestDrop) {
                        cdb.cargoId = ci.cargoId;
                        cdb.cargoName = ci.cargoName;
                        cdb.perUnitSlots = ci.slots;
                        cdb.hasLogs = (ci.slots < 0);
                        cdb.totalRemaining = ci.remaining;
                        if (ci.actionId > 0) cdb.seenActions.insert(ci.actionId);
                        cdb.nearestDrop = za.zone;
                        cdb.dropDist = dist;
                        cdb.dropRelAngle = relAng;
                    } else {
                        if (ci.actionId > 0 && cdb.seenActions.insert(ci.actionId).second) {
                            cdb.totalRemaining += ci.remaining;
                        }
                        if (dist < cdb.dropDist) {
                            cdb.nearestDrop = za.zone;
                            cdb.dropDist = dist;
                            cdb.dropRelAngle = relAng;
                        }
                    }
                }
                OpenPin pin;
                pin.questId = q.id;
                pin.questTitle = qTitle;
                pin.questKind = q.kind;
                pin.infraTag = q.infraTag;
                pin.status = status;
                pin.zoneId = za.zone->name;
                pin.zoneName = ctx.strings.ZoneName(*za.zone);
                pin.giverZoneId = q.giver;
                pin.x = za.zone->x;
                pin.z = za.zone->z;
                pin.dist = dist;
                pin.relAngleRad = relAng;
                pin.cargos = za.cargos;
                pin.totalSlots = za.totalSlots;
                pin.hasLogs = za.hasLogs;
                pin.nonCargoSummary = za.nonCargo;
                pin.sharesTrackedCargo = shares;
                pin.onRoute = onRoute;
                pin.detourMeters = detour;
                pin.rewardMoney = q.money;
                pin.rewardExp = q.exp;
                ctx.out.pins.push_back(std::move(pin));
            }
        }

        // Repair/refuel pins for broken vehicles on this map (when no delivery/visit zone exists)
        for (const QuestRepairLeg& rleg : qd.questRepairLegs) {
            if (!rleg.veh) continue;
            const float dx = rleg.veh->x - ctx.gs.position.x;
            const float dz = rleg.veh->z - ctx.gs.position.z;
            const float dist = Dist2D(dx, dz);
            const float relAng = RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz);
            const auto [onRoute, detour] =
                isTracked ? std::pair<bool, float>{false, 0.0f}
                          : EvalRouteProximity(ctx, rleg.veh->x, rleg.veh->z);
            const char* verb = (rleg.needsRepair && rleg.needsRefuel)
                                   ? "Repair & Refuel "
                                   : (rleg.needsRepair ? "Repair " : "Refuel ");
            const std::string repSummary = std::string(verb) + rleg.vehName;
            if (dist < questMinDist) {
                questMinDist = dist;
                questMinAngle = relAng;
            }
            questOnRoute = questOnRoute || onRoute;
            if (questSummaryText.empty()) questSummaryText = repSummary;
            if (!isTracked) {
                OpenPin pin;
                pin.questId = q.id;
                pin.questTitle = qTitle;
                pin.questKind = q.kind;
                pin.infraTag = q.infraTag;
                pin.status = status;
                pin.zoneId = "__repair_" + rleg.truckId;
                pin.zoneName = rleg.vehName;
                pin.giverZoneId = q.giver;
                pin.x = rleg.veh->x;
                pin.z = rleg.veh->z;
                pin.dist = dist;
                pin.relAngleRad = relAng;
                pin.nonCargoSummary = repSummary;
                pin.onRoute = onRoute;
                pin.detourMeters = detour;
                pin.rewardMoney = q.money;
                pin.rewardExp = q.exp;
                ctx.out.pins.push_back(std::move(pin));
            }
        }

        // Build Quick Wins & On-Route TripSuggestions for non-tracked open quests
        if (!isTracked) {
            const Zone* taskGiverZone =
                (status != QuestStatus::Active && q.kind == "task" && !q.giver.empty())
                    ? ctx.level.FindZone(q.giver)
                    : nullptr;
            bool emittedAnyForQuest = false;

            // SnowRunner progression force-multipliers:
            // 1. Clearing a bridge/roadblock that is CURRENTLY forcing our tracked route to detour!
            // 2. Unlocking a local warehouse/craft that supplies cargo our tracked mission lacks!
            // 3. Tiered infrastructure value (Garage > Gateway/Fuel > Bridge/Roadblock > Supply)
            //    plus downstream unlock count (quests waiting on this quest as a blocker).
            QuestScoreBonuses bonus;
            bonus.clearsDetour = ctx.trackedRouteBlockerIds.count(q.id) != 0;
            if (const auto unlocksTrackedIt = ctx.trackedUnlockableQuests.find(q.id);
                unlocksTrackedIt != ctx.trackedUnlockableQuests.end()) {
                bonus.unlocksTrackedCargo = true;
                bonus.unlocksTrackedCargoName = unlocksTrackedIt->second;
            }
            if (campaignUnlock != nullptr) {
                bonus.unlocksTrackedCargo = true;
                if (bonus.unlocksTrackedCargoName.empty()) {
                    bonus.unlocksTrackedCargoName = !campaignUnlock->cargoId.empty()
                        ? ctx.strings.CargoName(campaignUnlock->cargoId)
                        : campaignUnlock->reason;
                }
            }
            int unlocksDownstream = 0;
            if (const auto dit = ctx.directUnlocksCount.find(q.id);
                dit != ctx.directUnlocksCount.end()) {
                unlocksDownstream = dit->second;
            }
            int infraScore = std::min(6, unlocksDownstream) * 350;
            if (bonus.clearsDetour) infraScore += 8500;
            if (bonus.unlocksTrackedCargo) infraScore += 8200;
            if (q.infraTag == "UNLOCKS GARAGE") infraScore += 4200;
            else if (q.infraTag == "UNLOCKS GATEWAY" || q.infraTag == "UNLOCKS FUEL") {
                infraScore += 3400;
            } else if (q.infraTag == "BRIDGE" || q.infraTag == "ROADBLOCK") {
                infraScore += 2600;
            } else if (!q.infraTag.empty()) {
                infraScore += 2400;
            }
            bonus.infraTierScore = infraScore;
            bonus.statusBonus = (status == QuestStatus::Active)
                                    ? 1400
                                    : (status == QuestStatus::Contract
                                           ? 950
                                           : (status == QuestStatus::Discovered ? 500 : 200));

            EmitQuestCargoTrips(ctx, q, qTitle, status, activeObj, taskGiverZone, qd,
                                questCargoMap, bonus, tripCandidates, emittedAnyForQuest);
            EmitQuestNonCargoTrips(ctx, q, qTitle, status, taskGiverZone, qd, questCargoMap,
                                   questSummaryText, bonus, tripCandidates, emittedAnyForQuest);
        }

        for (const auto& [ckey, cdb] : questCargoMap) {
            (void)ckey;
            AccumulateSlotTotals(cdb.totalRemaining, cdb.perUnitSlots, questTotalSlots,
                                 questHasLogs);
        }

        OpenQuestSummary oqs;
        oqs.questId = q.id;
        oqs.title = qTitle;
        oqs.kind = q.kind;
        oqs.infraTag = q.infraTag;
        oqs.status = status;
        oqs.needsSummary = questSummaryText;
        oqs.totalSlots = questTotalSlots;
        oqs.hasLogs = questHasLogs;
        oqs.minDist = questMinDist;
        oqs.relAngle = questMinAngle;
        oqs.rewardMoney = q.money;
        oqs.rewardExp = q.exp;
        oqs.sharesTrackedCargo = questShares;
        oqs.onRoute = questOnRoute;
        ctx.out.allOpenQuests.push_back(std::move(oqs));
    }
}

void BackfillTrackedCrossJobStats(LogisticsBuildContext& ctx) {
    // Backfill "other jobs needing same cargo" + future demand counts on TrackedCargoRow
    for (TrackedCargoRow& row : ctx.out.tracked.cargoRows) {
        if (auto dit = ctx.demandMap.find(row.cargoId); dit != ctx.demandMap.end()) {
            const int totalOther =
                std::max(0, dit->second.totalNeeded - dit->second.trackedNeeded);
            int otherJobs = static_cast<int>(dit->second.jobs.size());
            if (dit->second.jobs.count(ctx.out.tracked.questId)) --otherJobs;
            row.otherJobsCount = std::max(0, otherJobs);
            row.otherJobsTotalNeeded = totalOther;
        }
        if (ctx.futureMapDemand) {
            if (auto fit = ctx.futureMapDemand->find(row.cargoId);
                fit != ctx.futureMapDemand->end()) {
                row.futureStageNeeded = fit->second.total;
            }
        }
        if (ctx.regionFutureDemand) {
            if (auto rit = ctx.regionFutureDemand->find(row.cargoId);
                rit != ctx.regionFutureDemand->end()) {
                row.regionFutureNeeded = rit->second.total;
            }
        }
    }

    // Nearest same-cargo source on map (for minimap green chevron); skip rows already covered
    // by onboard cargo so the chevron guides to remaining pickups or hides once fully loaded.
    std::unordered_map<std::string, int> carriedPool;
    for (const auto& [cid, cc] : ctx.effectiveCarried) {
        if (cc.total() > 0) carriedPool[cid] = cc.total();
    }
    for (const TrackedCargoRow& row : ctx.out.tracked.cargoRows) {
        if (row.kind != TrackedRowKind::Cargo) continue;
        const int rem = std::max(0, row.aim - row.cur);
        int& avail = carriedPool[row.cargoId];
        const int used = std::min(rem, avail);
        avail -= used;
        const int toLoad = rem - used;
        if (toLoad <= 0 || !row.hasLocalSource) continue;
        if (row.sourceDist < ctx.out.sameCargoSourceDist) {
            ctx.out.sameCargoSourceDist = row.sourceDist;
            if (const Zone* sz = ctx.level.FindZone(row.sourceZoneId)) {
                ctx.out.hasSameCargoSource = true;
                ctx.out.sameCargoSourceX = sz->x;
                ctx.out.sameCargoSourceZ = sz->z;
                ctx.out.sameCargoSourceLabel = row.cargoName;
            }
        }
    }
}

void RankNearbyItems(LogisticsBuildContext& ctx) {
    // Rank nearbyItems: sharesTrackedCargo > onRoute (+ infra boost) > Active > Contract > Discovered
    std::vector<OpenPin> ranked = ctx.out.pins;
    auto pinScore = [](const OpenPin& p) -> int {
        int s = 0;
        if (p.sharesTrackedCargo) s += 10000;
        if (p.onRoute) s += 4000;
        if (p.infraTag == "BRIDGE" || p.infraTag == "ROADBLOCK") {
            s += p.onRoute ? 2500 : 900;
        } else if (!p.infraTag.empty()) {
            s += 1200;
        }
        if (p.status == QuestStatus::Active) s += 1500;
        else if (p.status == QuestStatus::Contract) s += 900;
        else if (p.status == QuestStatus::Discovered) s += 700;
        s -= static_cast<int>(std::min(p.dist, 5000.0f));
        return s;
    };
    std::sort(ranked.begin(), ranked.end(), [&](const OpenPin& a, const OpenPin& b) {
        const int sa = pinScore(a);
        const int sb = pinScore(b);
        if (sa != sb) return sa > sb;
        return a.dist < b.dist;
    });
    for (const OpenPin& p : ranked) {
        const bool relevant = p.sharesTrackedCargo || p.onRoute ||
                              p.dist <= ctx.cfg.nearbyRadiusMeters ||
                              (ctx.out.nearbyItems.size() < 2 && p.status == QuestStatus::Active);
        if (!relevant) continue;
        const bool dup = std::any_of(ctx.out.nearbyItems.begin(), ctx.out.nearbyItems.end(),
                                     [&](const OpenPin& x) { return x.questId == p.questId; });
        if (dup) continue;
        ctx.out.nearbyItems.push_back(p);
        if (ctx.out.nearbyItems.size() >= 4) break;
    }
    if (ctx.out.nearbyItems.empty() && !ranked.empty()) {
        for (size_t i = 0; i < ranked.size() && ctx.out.nearbyItems.size() < 3; ++i) {
            const bool dup = std::any_of(
                ctx.out.nearbyItems.begin(), ctx.out.nearbyItems.end(),
                [&](const OpenPin& x) { return x.questId == ranked[i].questId; });
            if (!dup) ctx.out.nearbyItems.push_back(ranked[i]);
        }
    }
}

void BuildWarehouseProximityAlert(LogisticsBuildContext& ctx) {
    // Warehouse / Supply proximity alert (including dynamically unlocked loads/crafts).
    // Skip completely depleted loading yards (0 remaining stock and no crafts) so an empty
    // warehouse never shadows a nearby stocked loading zone.
    const Zone* nearSupply = nullptr;
    float nearSupplyDist = ctx.cfg.warehouseAlertMeters;
    for (const Zone& z : ctx.level.zones) {
        const auto dynLoadIt = ctx.sources.dynamicZoneLoads.find(z.name);
        const auto dynCraftIt = ctx.sources.dynamicZoneCrafts.find(z.name);
        const bool hasDynLoads = dynLoadIt != ctx.sources.dynamicZoneLoads.end();
        const bool hasDynCrafts = dynCraftIt != ctx.sources.dynamicZoneCrafts.end();
        if (z.loads.empty() && z.crafts.empty() && !hasDynLoads && !hasDynCrafts) continue;
        bool hasAnySupply = !z.crafts.empty() || hasDynCrafts;
        if (!hasAnySupply) {
            for (const ZoneCargo& ld : z.loads) {
                if (LookupZoneStock(ctx.save, ctx.level.id, z.name, ld.cargo, ld.count) != 0) {
                    hasAnySupply = true;
                    break;
                }
            }
        }
        if (!hasAnySupply && hasDynLoads) {
            for (const ZoneCargo& ld : dynLoadIt->second) {
                if (LookupZoneStock(ctx.save, ctx.level.id, z.name, ld.cargo, ld.count) != 0) {
                    hasAnySupply = true;
                    break;
                }
            }
        }
        if (!hasAnySupply) continue;
        const float d = Dist2D(z.x - ctx.gs.position.x, z.z - ctx.gs.position.z);
        if (d <= nearSupplyDist) {
            nearSupplyDist = d;
            nearSupply = &z;
        }
    }
    if (!nearSupply) return;

    std::set<std::string> supplied;
    std::unordered_map<std::string, int> suppliedStock;  // -1 = unlimited/craft, >0 = finite
    auto recordSuppliedStock = [&](const std::string& cid, int stock) {
        supplied.insert(cid);
        auto it = suppliedStock.find(cid);
        if (it == suppliedStock.end()) {
            suppliedStock.emplace(cid, stock);
        } else if (stock < 0 || (it->second >= 0 && stock > it->second)) {
            it->second = stock;
        }
    };
    auto collectLoad = [&](const ZoneCargo& ld) {
        const int st = LookupZoneStock(ctx.save, ctx.level.id, nearSupply->name, ld.cargo, ld.count);
        if (st != 0) recordSuppliedStock(ld.cargo, st);
    };
    for (const ZoneCargo& ld : nearSupply->loads) collectLoad(ld);
    if (auto it = ctx.sources.dynamicZoneLoads.find(nearSupply->name);
        it != ctx.sources.dynamicZoneLoads.end()) {
        for (const ZoneCargo& ld : it->second) collectLoad(ld);
    }
    for (const CraftRecipe& cr : nearSupply->crafts) recordSuppliedStock(cr.output, -1);
    if (auto it = ctx.sources.dynamicZoneCrafts.find(nearSupply->name);
        it != ctx.sources.dynamicZoneCrafts.end()) {
        for (const CraftRecipe& cr : it->second) recordSuppliedStock(cr.output, -1);
    }
    if (supplied.empty()) return;

    std::unordered_map<std::string, WarehouseMatchJob> bestMatchByKey;
    std::unordered_map<std::string, std::set<int>> seenWhActions;
    std::vector<std::string> matchOrder;
    for (const OpenPin& p : ctx.out.pins) {
        for (const PinCargoItem& ci : p.cargos) {
            if (!supplied.count(ci.cargoId) || ci.remaining <= 0) continue;
            const std::string key =
                p.questId + "\n" + ci.cargoId + "\n" + std::to_string(ci.actionId);
            auto it = bestMatchByKey.find(key);
            if (it == bestMatchByKey.end()) {
                WarehouseMatchJob m;
                m.questId = p.questId;
                m.questTitle = p.questTitle;
                m.status = p.status;
                m.cargoId = ci.cargoId;
                m.cargoName = ci.cargoName;
                m.countNeeded = ci.remaining;
                m.slots = ci.slots;
                m.dropoffZoneName = p.zoneName;
                m.dropoffX = p.x;
                m.dropoffZ = p.z;
                m.dropoffDist = p.dist;
                m.dropoffRelAngle = p.relAngleRad;
                m.onRoute = p.onRoute;
                if (ci.actionId > 0) seenWhActions[key].insert(ci.actionId);
                bestMatchByKey.emplace(key, std::move(m));
                matchOrder.push_back(key);
            } else {
                if (ci.actionId > 0 && seenWhActions[key].insert(ci.actionId).second) {
                    it->second.countNeeded += ci.remaining;
                }
                if (p.dist < it->second.dropoffDist) {
                    it->second.dropoffZoneName = p.zoneName;
                    it->second.dropoffX = p.x;
                    it->second.dropoffZ = p.z;
                    it->second.dropoffDist = p.dist;
                    it->second.dropoffRelAngle = p.relAngleRad;
                    it->second.onRoute = it->second.onRoute || p.onRoute;
                }
            }
        }
    }
    if (ctx.out.tracked.hasTracked && ctx.out.tracked.onCurrentMap) {
        for (const TrackedCargoRow& r : ctx.out.tracked.cargoRows) {
            if (r.kind != TrackedRowKind::Cargo) continue;
            const int rem = std::max(0, r.aim - r.cur);
            if (rem > 0 && supplied.count(r.cargoId)) {
                const Zone* rdz =
                    !r.dropoffZoneId.empty() ? ctx.level.FindZone(r.dropoffZoneId) : nullptr;
                const float dx =
                    rdz ? (rdz->x - ctx.gs.position.x) : (ctx.trackedTargetX - ctx.gs.position.x);
                const float dz =
                    rdz ? (rdz->z - ctx.gs.position.z) : (ctx.trackedTargetZ - ctx.gs.position.z);
                const float dDist = rdz ? Dist2D(dx, dz) : ctx.out.tracked.targetDist;
                const float dAng = rdz ? RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz)
                                       : ctx.out.tracked.targetRelAngle;
                const std::string dName =
                    rdz ? ctx.strings.ZoneName(*rdz) : ctx.out.tracked.targetZoneName;
                const float dX = rdz ? rdz->x : ctx.trackedTargetX;
                const float dZ = rdz ? rdz->z : ctx.trackedTargetZ;

                const std::string key =
                    ctx.out.tracked.questId + "\n" + r.cargoId + "\n" + std::to_string(r.actionId);
                auto it = bestMatchByKey.find(key);
                if (it == bestMatchByKey.end()) {
                    WarehouseMatchJob m;
                    m.questId = ctx.out.tracked.questId;
                    m.questTitle = ctx.out.tracked.title;
                    m.status = QuestStatus::Tracked;
                    m.cargoId = r.cargoId;
                    m.cargoName = r.cargoName;
                    m.countNeeded = rem;
                    m.slots = r.slots;
                    m.dropoffZoneName = dName;
                    m.dropoffX = dX;
                    m.dropoffZ = dZ;
                    m.dropoffDist = dDist;
                    m.dropoffRelAngle = dAng;
                    m.onRoute = true;
                    bestMatchByKey.emplace(key, std::move(m));
                    matchOrder.push_back(key);
                } else {
                    it->second.countNeeded += rem;
                    if (dDist < it->second.dropoffDist) {
                        it->second.dropoffZoneName = dName;
                        it->second.dropoffX = dX;
                        it->second.dropoffZ = dZ;
                        it->second.dropoffDist = dDist;
                        it->second.dropoffRelAngle = dAng;
                    }
                }
            }
        }
    }

    std::vector<WarehouseMatchJob> matches;
    matches.reserve(matchOrder.size());
    for (const std::string& key : matchOrder) {
        matches.push_back(std::move(bestMatchByKey[key]));
    }
    if (matches.empty() && supplied.empty()) return;

    std::vector<FutureSupplyHint> futHints;
    if (ctx.futureMapDemand) {
        for (const std::string& cid : supplied) {
            auto fit = ctx.futureMapDemand->find(cid);
            if (fit == ctx.futureMapDemand->end() || fit->second.total <= 0) continue;
            FutureSupplyHint fh;
            fh.cargoId = cid;
            fh.cargoName = ctx.strings.CargoName(cid);
            fh.futureCount = fit->second.total;
            fh.jobCount = static_cast<int>(fit->second.jobs.size());
            fh.slots = ctx.strings.CargoSlots(cid);
            futHints.push_back(std::move(fh));
        }
    }
    std::sort(futHints.begin(), futHints.end(),
              [](const FutureSupplyHint& a, const FutureSupplyHint& b) {
                  if (a.futureCount != b.futureCount) return a.futureCount > b.futureCount;
                  return a.cargoName < b.cargoName;
              });

    if (matches.empty() && futHints.empty()) return;

    ctx.out.warehouseAlert.active = true;
    ctx.out.warehouseAlert.zoneId = nearSupply->name;
    ctx.out.warehouseAlert.zoneName = ctx.strings.ZoneName(*nearSupply);
    ctx.out.warehouseAlert.dist = nearSupplyDist;
    ctx.out.warehouseAlert.relAngle = RelativeBearingRad(
        ctx.gs, ctx.cfg, nearSupply->x - ctx.gs.position.x, nearSupply->z - ctx.gs.position.z);
    ctx.out.warehouseAlert.x = nearSupply->x;
    ctx.out.warehouseAlert.z = nearSupply->z;
    for (const std::string& cid : supplied) {
        ctx.out.warehouseAlert.suppliedCargoNames.push_back(ctx.strings.CargoName(cid));
    }

    // Sort warehouse matches: Tracked first -> On-Route -> Active -> nearest dropoff,
    // then subtract already-carried onboard units so we don't nag to re-load cargo
    // that is already on the truck.
    std::sort(matches.begin(), matches.end(),
              [](const WarehouseMatchJob& a, const WarehouseMatchJob& b) {
                  if (a.status == QuestStatus::Tracked || b.status == QuestStatus::Tracked) {
                      if (a.status != b.status) {
                          return a.status == QuestStatus::Tracked;
                      }
                  }
                  if (a.onRoute != b.onRoute) return a.onRoute;
                  if (a.status != b.status) {
                      if (a.status == QuestStatus::Active) return true;
                      if (b.status == QuestStatus::Active) return false;
                  }
                  return a.dropoffDist < b.dropoffDist;
              });
    if (ctx.save.cargoTelemetryValid && !ctx.carriedCargoIds.empty()) {
        std::unordered_map<std::string, int> whCarried;
        for (const auto& [cid, cc] : ctx.effectiveCarried) {
            if (cc.total() > 0) whCarried[cid] = cc.total();
        }
        std::vector<WarehouseMatchJob> trimmed;
        trimmed.reserve(matches.size());
        for (WarehouseMatchJob& m : matches) {
            int& avail = whCarried[m.cargoId];
            const int used = std::min(m.countNeeded, avail);
            avail -= used;
            m.countNeeded -= used;
            if (m.countNeeded > 0) trimmed.push_back(std::move(m));
        }
        matches = std::move(trimmed);
    }
    // Cap each warehouse match to the finite stock physically available here
    // so we never promise 4 units at a warehouse that only stocks 1.
    {
        std::unordered_map<std::string, int> stockPool = suppliedStock;
        std::vector<WarehouseMatchJob> capped;
        capped.reserve(matches.size());
        for (WarehouseMatchJob& m : matches) {
            const auto sit = stockPool.find(m.cargoId);
            if (sit != stockPool.end() && sit->second >= 0) {
                const int takeHere = std::min(m.countNeeded, sit->second);
                sit->second -= takeHere;
                m.countNeeded = takeHere;
            }
            if (m.countNeeded > 0) capped.push_back(std::move(m));
        }
        matches = std::move(capped);
    }
    if (!matches.empty() || !futHints.empty()) {
        ctx.out.warehouseAlert.matches = std::move(matches);
        ctx.out.warehouseAlert.futureNeeds = std::move(futHints);
    } else {
        ctx.out.warehouseAlert.active = false;
    }
}

void BuildGatewayProximityAlert(LogisticsBuildContext& ctx) {
    // Gateway "Don't Go Empty-Handed" proximity alert (unlocked gateways ONLY)
    const Zone* nearGw = nullptr;
    std::string nearGwDest;
    float nearGwDist = ctx.cfg.gatewayAlertMeters;
    for (const Zone& z : ctx.level.zones) {
        const std::string& gwDest = EffectiveGatewayDest(ctx, z);
        if (gwDest.empty()) continue;
        if (IsZoneLocked(ctx, z.name, "gateway")) continue;
        const float d = Dist2D(z.x - ctx.gs.position.x, z.z - ctx.gs.position.z);
        if (d <= nearGwDist) {
            nearGwDist = d;
            nearGw = &z;
            nearGwDest = gwDest;
        }
    }
    if (!nearGw || nearGwDest.empty()) return;

    const LevelInfo* destLevel = nullptr;
    for (const LevelInfo& sib : ctx.siblings) {
        if (sib.id == nearGwDest) {
            destLevel = &sib;
            break;
        }
    }
    if (!destLevel || !ctx.siblingSources) return;

    const auto& siblingSources = *ctx.siblingSources;
    const auto destSrcIt = siblingSources.find(destLevel->id);
    const EffectiveLevelSources emptySrc;
    const EffectiveLevelSources& destSrc =
        destSrcIt != siblingSources.end() ? destSrcIt->second : emptySrc;

    struct GwAcc {
        int total = 0;
        std::set<std::string> jobs;
        bool directNeeded = false;
        std::string deeperMapName;
    };
    std::unordered_map<std::string, GwAcc> gwNeedMap;
    std::set<std::string> seenDestQuests;

    for (const Quest& q : destLevel->quests) {
        if (!seenDestQuests.insert(q.id).second) continue;
        if (ctx.save.HasFinishedQuest(q.id)) continue;
        const auto aIt = ctx.activeById.find(q.id);
        if (aIt != ctx.activeById.end()) {
            std::set<int> seenAction;
            for (const CargoNeed& cn : aIt->second->cargos) {
                if (!cn.map.empty() && cn.map != destLevel->id) continue;
                if (cn.actionId > 0 && !seenAction.insert(cn.actionId).second) continue;
                const int rem = std::max(0, cn.aim - cn.cur);
                if (rem <= 0) continue;
                if (destSrc.availableCargos.count(cn.cargo)) continue;
                auto& g = gwNeedMap[cn.cargo];
                g.total += rem;
                g.jobs.insert(q.id);
                g.directNeeded = true;
            }
        } else if (q.kind != "contest" && !QuestBlocked(q, ctx.save) && !q.stages.empty()) {
            for (const StageDelivery& sd : q.stages.front().deliveries) {
                if (!sd.map.empty() && sd.map != destLevel->id) continue;
                if (sd.count <= 0) continue;
                if (destSrc.availableCargos.count(sd.cargo)) continue;
                auto& g = gwNeedMap[sd.cargo];
                g.total += sd.count;
                g.jobs.insert(q.id);
                g.directNeeded = true;
            }
        }
    }

    // Multi-hop region lookahead: also check deeper chained maps whose shortest
    // unlocked gateway path from `level.id` exits via `destLevel->id`. Surface
    // cargos needed on those deeper maps that are unavailable along the chain
    // (neither on the deeper map nor on intermediate maps) and available HERE.
    if (ctx.siblings.size() >= 2) {
        std::unordered_map<std::string, std::vector<std::string>> gwAdj;
        for (const auto& [dest, gref] : ctx.gatewaysByDest) {
            if (gref.zone) gwAdj[ctx.level.id].push_back(dest);
        }
        std::unordered_map<std::string, const LevelInfo*> sibById;
        for (const LevelInfo& sib : ctx.siblings) {
            sibById[sib.id] = &sib;
            if (sib.id == ctx.level.id) continue;
            for (const Zone& z : sib.zones) {
                std::string dest = z.gatewayToMap;
                if (dest.empty()) {
                    const auto uit = ctx.unlockedGatewayDest.find(z.name);
                    if (uit != ctx.unlockedGatewayDest.end()) dest = uit->second;
                }
                if (!dest.empty()) gwAdj[sib.id].push_back(dest);
            }
        }
        std::unordered_map<std::string, std::string> firstHopOf;
        std::unordered_map<std::string, std::string> parentOf;
        std::unordered_map<std::string, int> hopDist;
        std::vector<std::string> bfsQ;
        hopDist[ctx.level.id] = 0;
        bfsQ.push_back(ctx.level.id);
        for (size_t qi = 0; qi < bfsQ.size(); ++qi) {
            const std::string cur = bfsQ[qi];
            const auto ait = gwAdj.find(cur);
            if (ait == gwAdj.end()) continue;
            for (const std::string& nxt : ait->second) {
                if (hopDist.count(nxt)) continue;
                hopDist[nxt] = hopDist[cur] + 1;
                parentOf[nxt] = cur;
                firstHopOf[nxt] = (cur == ctx.level.id) ? nxt : firstHopOf[cur];
                bfsQ.push_back(nxt);
            }
        }

        for (const LevelInfo& sib : ctx.siblings) {
            if (sib.id == ctx.level.id || sib.id == destLevel->id) continue;
            const auto hit = hopDist.find(sib.id);
            if (hit == hopDist.end() || hit->second < 2) continue;
            const auto fit = firstHopOf.find(sib.id);
            if (fit == firstHopOf.end() || fit->second != destLevel->id) continue;

            // Collect cargos available anywhere along the onward chain (dest -> ... -> sib).
            auto isSuppliedOnChain = [&](const std::string& cid) -> bool {
                std::string cur = sib.id;
                int guard = 0;
                while (!cur.empty() && cur != ctx.level.id && guard++ < 8) {
                    const auto sit = siblingSources.find(cur);
                    if (sit != siblingSources.end() &&
                        sit->second.availableCargos.count(cid) != 0) {
                        return true;
                    }
                    const auto pit = parentOf.find(cur);
                    cur = (pit != parentOf.end()) ? pit->second : std::string{};
                }
                return false;
            };

            const std::string deepName = ctx.strings.LevelName(sib.id);
            std::set<std::string> seenDeepQuests;
            for (const Quest& q : sib.quests) {
                if (!seenDeepQuests.insert(q.id).second) continue;
                if (ctx.save.HasFinishedQuest(q.id)) continue;
                const auto aIt = ctx.activeById.find(q.id);
                if (aIt != ctx.activeById.end()) {
                    std::set<int> seenAction;
                    for (const CargoNeed& cn : aIt->second->cargos) {
                        if (!cn.map.empty() && cn.map != sib.id) continue;
                        if (cn.actionId > 0 && !seenAction.insert(cn.actionId).second) continue;
                        const int rem = std::max(0, cn.aim - cn.cur);
                        if (rem <= 0) continue;
                        if (ctx.sources.availableCargos.count(cn.cargo) == 0) continue;
                        if (isSuppliedOnChain(cn.cargo)) continue;
                        auto& g = gwNeedMap[cn.cargo];
                        g.total += rem;
                        g.jobs.insert(q.id);
                        if (!g.directNeeded && g.deeperMapName.empty()) {
                            g.deeperMapName = deepName;
                        }
                    }
                } else if (q.kind != "contest" && !QuestBlocked(q, ctx.save) &&
                           !q.stages.empty()) {
                    for (const StageDelivery& sd : q.stages.front().deliveries) {
                        if (!sd.map.empty() && sd.map != sib.id) continue;
                        if (sd.count <= 0) continue;
                        if (ctx.sources.availableCargos.count(sd.cargo) == 0) continue;
                        if (isSuppliedOnChain(sd.cargo)) continue;
                        auto& g = gwNeedMap[sd.cargo];
                        g.total += sd.count;
                        g.jobs.insert(q.id);
                        if (!g.directNeeded && g.deeperMapName.empty()) {
                            g.deeperMapName = deepName;
                        }
                    }
                }
            }
        }
    }

    if (gwNeedMap.empty()) return;

    // Subtract cargo already carried on the truck so the "Don't Go Empty-Handed"
    // gateway alert only prompts for units still missing before crossing maps.
    std::vector<GatewayNeed> filteredNeeds;
    filteredNeeds.reserve(gwNeedMap.size());
    for (const auto& [cid, acc] : gwNeedMap) {
        const int carried = ctx.save.cargoTelemetryValid ? GetEffectiveCarried(ctx, cid) : 0;
        const int remNeed = std::max(0, acc.total - carried);
        if (remNeed <= 0) continue;
        GatewayNeed gn;
        gn.cargoId = cid;
        gn.cargoName = ctx.strings.CargoName(cid);
        gn.totalNeeded = remNeed;
        gn.jobCount = static_cast<int>(acc.jobs.size());
        gn.slots = ctx.strings.CargoSlots(cid);
        gn.availableHere = ctx.sources.availableCargos.count(cid) != 0;
        if (!acc.directNeeded) gn.viaDeeperMapName = acc.deeperMapName;
        filteredNeeds.push_back(std::move(gn));
    }
    if (filteredNeeds.empty()) return;

    std::sort(filteredNeeds.begin(), filteredNeeds.end(),
              [](const GatewayNeed& a, const GatewayNeed& b) {
                  if (a.availableHere != b.availableHere) return a.availableHere;
                  const bool aDirect = a.viaDeeperMapName.empty();
                  const bool bDirect = b.viaDeeperMapName.empty();
                  if (aDirect != bDirect) return aDirect;
                  if (a.totalNeeded != b.totalNeeded) {
                      return a.totalNeeded > b.totalNeeded;
                  }
                  return a.cargoName < b.cargoName;
              });
    ctx.out.gatewayAlert.active = true;
    ctx.out.gatewayAlert.zoneId = nearGw->name;
    ctx.out.gatewayAlert.gatewayZoneName = ctx.strings.ZoneName(*nearGw);
    ctx.out.gatewayAlert.destMapId = destLevel->id;
    ctx.out.gatewayAlert.destMapName = ctx.strings.LevelName(destLevel->id);
    ctx.out.gatewayAlert.x = nearGw->x;
    ctx.out.gatewayAlert.z = nearGw->z;
    ctx.out.gatewayAlert.dist = nearGwDist;
    ctx.out.gatewayAlert.relAngle = RelativeBearingRad(
        ctx.gs, ctx.cfg, nearGw->x - ctx.gs.position.x, nearGw->z - ctx.gs.position.z);
    ctx.out.gatewayAlert.needs = std::move(filteredNeeds);
}

void BuildCargoDemandManifest(LogisticsBuildContext& ctx) {
    // Build cargoDemand table (current open demand + future stages/locked/region demand)
    // Index unfinished mission-spawned cargos on this map & across sibling maps so cargos like
    // Oil Barrels or Lost Bags Cement show where they spawn instead of falsely saying "Off-map".
    struct SpawnSourceAccum {
        int units = 0;
        std::string firstTitle;
        int extraQuests = 0;
        std::set<std::string> quests;
    };
    std::unordered_map<std::string, SpawnSourceAccum> localSpawnIndex;
    {
        std::set<std::string> seenSpQ;
        for (const Quest& q : ctx.level.quests) {
            if (!seenSpQ.insert(q.id).second) continue;
            if (ctx.save.HasFinishedQuest(q.id)) continue;
            if (q.kind == "contest" && !ctx.activeById.count(q.id)) continue;
            const std::string qTitle = ctx.strings.QuestName(q.id, q.name);
            for (const QuestStage& st : q.stages) {
                for (const StageDelivery& sp : st.spawns) {
                    if (!sp.map.empty() && sp.map != ctx.level.id) continue;
                    auto& acc = localSpawnIndex[sp.cargo];
                    acc.units += std::max(1, sp.count);
                    if (acc.quests.insert(q.id).second) {
                        if (acc.firstTitle.empty()) acc.firstTitle = qTitle;
                        else ++acc.extraQuests;
                    }
                }
            }
        }
    }
    std::set<std::string> regionSpawnCargos;
    for (const LevelInfo& sib : ctx.siblings) {
        if (sib.id == ctx.level.id) continue;
        std::set<std::string> seenSibSpQ;
        for (const Quest& q : sib.quests) {
            if (!seenSibSpQ.insert(q.id).second) continue;
            if (ctx.save.HasFinishedQuest(q.id)) continue;
            for (const QuestStage& st : q.stages) {
                for (const StageDelivery& sp : st.spawns) {
                    if (!sp.map.empty() && sp.map != sib.id) continue;
                    regionSpawnCargos.insert(sp.cargo);
                }
            }
        }
    }

    std::set<std::string> allDemandCargos;
    for (const auto& [cid, _] : ctx.demandMap) allDemandCargos.insert(cid);
    if (ctx.futureMapDemand) {
        for (const auto& [cid, fa] : *ctx.futureMapDemand) {
            if (fa.total > 0) allDemandCargos.insert(cid);
        }
    }
    if (ctx.regionFutureDemand) {
        for (const auto& [cid, ra] : *ctx.regionFutureDemand) {
            if (ra.total > 0) allDemandCargos.insert(cid);
        }
    }

    for (const std::string& cid : allDemandCargos) {
        CargoDemandRow row;
        row.cargoId = cid;
        row.cargoName = ctx.strings.CargoName(cid);
        if (auto dit = ctx.demandMap.find(cid); dit != ctx.demandMap.end()) {
            row.totalNeeded = dit->second.totalNeeded;
            row.jobCount = static_cast<int>(dit->second.jobs.size());
            row.trackedNeeded = dit->second.trackedNeeded;
        }
        if (ctx.futureMapDemand) {
            if (auto fit = ctx.futureMapDemand->find(cid); fit != ctx.futureMapDemand->end()) {
                row.futureStageNeeded = fit->second.total;
                if (row.jobCount == 0) row.jobCount = static_cast<int>(fit->second.jobs.size());
                row.futureStageNumber = fit->second.nextStage;
                if (!fit->second.nextZone.empty()) {
                    if (const Zone* fz = ctx.level.FindZone(fit->second.nextZone)) {
                        row.futureStageZoneName = ctx.strings.ZoneName(*fz);
                    } else {
                        row.futureStageZoneName = PrettifyName(fit->second.nextZone);
                    }
                }
            }
        }
        if (ctx.regionFutureDemand) {
            if (auto rit = ctx.regionFutureDemand->find(cid);
                rit != ctx.regionFutureDemand->end()) {
                row.regionFutureNeeded = rit->second.total;
                if (!rit->second.byMap.empty()) {
                    std::vector<std::pair<std::string, int>> perMap;
                    for (const auto& [mid, cnt] : rit->second.byMap) {
                        if (cnt > 0) perMap.emplace_back(ctx.strings.LevelName(mid), cnt);
                    }
                    std::sort(perMap.begin(), perMap.end(), [](const auto& a, const auto& b) {
                        if (a.second != b.second) return a.second > b.second;
                        return a.first < b.first;
                    });
                    const size_t showN = std::min<size_t>(perMap.size(), 2);
                    for (size_t i = 0; i < showN; ++i) {
                        if (i > 0) row.otherMapsSummary += ", ";
                        row.otherMapsSummary +=
                            perMap[i].first + " " + std::to_string(perMap[i].second);
                    }
                    if (perMap.size() > showN) {
                        row.otherMapsSummary +=
                            ", +" + std::to_string(perMap.size() - showN) + " map";
                    }
                }
            }
        }
        if (auto lspIt = localSpawnIndex.find(cid); lspIt != localSpawnIndex.end()) {
            row.localSpawnUnits = lspIt->second.units;
            row.localSpawnSummary = lspIt->second.firstTitle;
            if (lspIt->second.extraQuests > 0) {
                row.localSpawnSummary +=
                    " (+" + std::to_string(lspIt->second.extraQuests) + ")";
            }
        }
        row.hasRegionSpawn = regionSpawnCargos.count(cid) != 0;
        row.slots = ctx.strings.CargoSlots(cid);
        row.onTruck = GetEffectiveCarried(ctx, cid);
        row.shortfall = std::max(0, row.totalNeeded + row.futureStageNeeded - row.onTruck);
        row.covered = row.shortfall == 0;

        const LocalSource* bulkLocal = nullptr;
        const int hereTotalNeed = row.totalNeeded + row.futureStageNeeded;
        if (auto ait = ctx.sources.all.find(cid);
            ait != ctx.sources.all.end() && !ait->second.empty()) {
            for (const LocalSource& src : ait->second) {
                if (!bulkLocal) {
                    bulkLocal = &src;
                    continue;
                }
                if (src.isCraft != bulkLocal->isCraft) {
                    if (!src.isCraft) bulkLocal = &src;
                    continue;
                }
                const bool sCovers = (src.stock < 0) || (src.stock >= std::max(1, hereTotalNeed));
                const bool bCovers =
                    (bulkLocal->stock < 0) || (bulkLocal->stock >= std::max(1, hereTotalNeed));
                if (sCovers != bCovers) {
                    if (sCovers) bulkLocal = &src;
                    continue;
                }
                const bool sUnl = (src.stock < 0);
                const bool bUnl = (bulkLocal->stock < 0);
                if (sUnl != bUnl) {
                    if (sUnl) bulkLocal = &src;
                    continue;
                }
                if (!sUnl && src.stock != bulkLocal->stock) {
                    if (src.stock > bulkLocal->stock) bulkLocal = &src;
                    continue;
                }
                if (src.dist < bulkLocal->dist) bulkLocal = &src;
            }
        }
        const std::vector<WorldCargoSpot> looseSpots = CollectWorldCargoSpots(ctx, cid);
        if (!looseSpots.empty()) {
            int totalWorldHere = 0;
            for (const WorldCargoSpot& ws : looseSpots) totalWorldHere += ws.count;
            row.localSpawnUnits = std::max(row.localSpawnUnits, totalWorldHere);
            if (row.localSpawnSummary.empty()) {
                row.localSpawnSummary = looseSpots.front().label;
                if (looseSpots.size() > 1) {
                    row.localSpawnSummary += " (+" + std::to_string(looseSpots.size() - 1) + ")";
                }
            }
        }
        if (bulkLocal && bulkLocal->zone) {
            row.hasLocalSource = true;
            row.sourceIsCraft = bulkLocal->isCraft;
            row.craftRecipeHint = bulkLocal->craftHint;
            row.sourceZoneId = bulkLocal->zone->name;
            row.sourceZoneName = bulkLocal->zoneDisplayName;
            row.sourceX = bulkLocal->zone->x;
            row.sourceZ = bulkLocal->zone->z;
            row.sourceDist = bulkLocal->dist;
            row.sourceStock = bulkLocal->stock;
        } else {
            if (auto uit = ctx.sources.unlockableBy.find(cid);
                uit != ctx.sources.unlockableBy.end()) {
                row.unlockQuestTitle = uit->second;
                if (auto zit = ctx.sources.unlockableZoneByCargo.find(cid);
                    zit != ctx.sources.unlockableZoneByCargo.end()) {
                    row.unlockZoneName = zit->second;
                }
            } else if (auto bit = ctx.sources.blockedUnlockableBy.find(cid);
                       bit != ctx.sources.blockedUnlockableBy.end()) {
                row.unlockQuestTitle = bit->second;
                row.unlockBlocked = true;
                if (auto zit = ctx.sources.blockedUnlockableZoneByCargo.find(cid);
                    zit != ctx.sources.blockedUnlockableZoneByCargo.end()) {
                    row.unlockZoneName = zit->second;
                }
            }
            const RemoteCandidate rc = FindRemoteSource(ctx, cid);
            if (!rc.mapId.empty()) {
                if (rc.unlockQuestTitle.empty()) {
                    row.remoteMapName = rc.mapName;
                    row.remoteZoneName = rc.zoneName;
                    row.remoteStock = rc.stock;
                } else if (row.unlockQuestTitle.empty()) {
                    row.unlockQuestTitle = rc.unlockQuestTitle;
                    row.unlockZoneName = rc.mapName + " (" + rc.zoneName + ")";
                    row.unlockBlocked = rc.unlockBlocked;
                }
            }
        }
        ctx.out.cargoDemand.push_back(std::move(row));
    }
    std::sort(ctx.out.cargoDemand.begin(), ctx.out.cargoDemand.end(),
              [](const CargoDemandRow& a, const CargoDemandRow& b) {
                  const bool aHere = (a.totalNeeded + a.futureStageNeeded) > 0;
                  const bool bHere = (b.totalNeeded + b.futureStageNeeded) > 0;
                  if (aHere != bHere) return aHere;
                  if (a.trackedNeeded != b.trackedNeeded) return a.trackedNeeded > b.trackedNeeded;
                  if (a.totalNeeded != b.totalNeeded) return a.totalNeeded > b.totalNeeded;
                  if (a.futureStageNeeded != b.futureStageNeeded) {
                      return a.futureStageNeeded > b.futureStageNeeded;
                  }
                  if (a.regionFutureNeeded != b.regionFutureNeeded) {
                      return a.regionFutureNeeded > b.regionFutureNeeded;
                  }
                  return a.cargoName < b.cargoName;
              });
}

void BuildBulkLoadPlan(LogisticsBuildContext& ctx) {
    // Collapse every shortfall into the single best loading stop: aggregate ALL shortfall
    // cargos across EVERY non-craft warehouse that physically stocks them (so multi-cargo
    // hubs never omit co-stocked items), respecting haulScope, refining top hub candidates
    // with Tier-2 road distance, surfacing top-3 BulkHubOptions, and attaching exact
    // mission-by-mission LoadPlanAllocation receipts ("why am I loading X crates?").
    struct BulkZoneItem {
        const CargoDemandRow* row = nullptr;
        int stock = -1;
        int scopedShortfall = 0;
        int openShortfall = 0;
        int futureShortfall = 0;
    };
    struct BulkZoneCandidate {
        const Zone* zone = nullptr;
        std::string zoneName;
        float dist = 1e30f;
        float roadDist = 1e30f;
        int trackedUnits = 0;
        int nowUnits = 0;
        int totalUnits = 0;
        int nowSlots = 0;
        int futureSlots = 0;
        int totalSlots = 0;
        std::vector<BulkZoneItem> items;
        std::unordered_set<std::string> seenCargos;
    };

    const bool isHaulingMode = (ctx.routeMode == RouteMode::Hauling);
    const int scope = std::clamp(ctx.haulScope, 0, 2);  // 0=Open+Future, 1=Open Only, 2=Incl. Locked
    const bool manualBudget = (ctx.planner != nullptr) && ctx.planner->slotBudgetManual;
    const int budget =
        (ctx.out.tracked.capacityKnown && ctx.out.tracked.capacitySlots > 0 && !manualBudget)
            ? ctx.out.tracked.capacitySlots
            : ((ctx.planner != nullptr) ? ctx.planner->slotBudget : ctx.cfg.routeSlotBudget);
    const bool overpack = (ctx.planner != nullptr) && ctx.planner->allowOverpack;
    const int cap = (budget > 0 && overpack) ? budget + kOverpackSlotAllowance : budget;
    const int freeCap = (cap > 0) ? std::max(0, cap - ctx.out.tracked.occupiedSlots) : 0;

    // 1. Collect mission-by-mission delivery allocations on this level for receipt generation
    //    and exact haulScope demand filtering.
    std::unordered_map<std::string, std::vector<LoadPlanAllocation>> rawAllocsByCargo;
    std::unordered_map<std::string, int> scopedDemandByCargo;
    std::unordered_map<std::string, int> openDemandByCargo;
    {
        std::set<std::string> seenQ;
        for (const Quest& q : ctx.level.quests) {
            if (!seenQ.insert(q.id).second) continue;
            if (ctx.save.HasFinishedQuest(q.id)) continue;
            if (q.kind == "contest") continue;

            const bool isTracked = ctx.save.IsTrackedQuest(q.id);
            const auto aIt = ctx.activeById.find(q.id);
            const ObjectiveState* activeObj = (aIt != ctx.activeById.end()) ? aIt->second : nullptr;
            const bool isAct = (activeObj != nullptr);
            const bool blocked = !isAct && QuestBlocked(q, ctx.save);
            if (!isAct && !blocked && !ctx.cfg.showUnacceptedQuests && q.kind != "contract") {
                continue;
            }
            const std::string qTitle = ctx.strings.QuestName(q.id, q.name);

            auto pushAlloc = [&](const std::string& cid, const std::string& zid, int count,
                                 const std::string& stageLbl, bool isPreStage, bool isLocked) {
                if (cid.empty() || count <= 0) return;
                const Zone* dz = ctx.level.FindZone(zid);
                LoadPlanAllocation a;
                a.questId = q.id;
                a.questTitle = qTitle;
                a.dropoffZoneId = zid;
                a.dropoffZoneName = dz ? ctx.strings.ZoneName(*dz) : PrettifyName(zid);
                a.stageLabel = stageLbl;
                a.tripKey = q.id + "\n" + cid;
                a.count = count;
                const int spu = ctx.strings.CargoSlots(cid);
                a.slots = (spu < 0) ? 0 : (count * std::max(1, spu));
                a.isTracked = isTracked;
                a.isPreStage = isPreStage;
                a.isLocked = isLocked;
                rawAllocsByCargo[cid].push_back(std::move(a));
                scopedDemandByCargo[cid] += count;
                if (!isPreStage && !isLocked) openDemandByCargo[cid] += count;
            };

            if (blocked) {
                // Locked quests only enter Hauling demand when scope == 2 (Include Locked),
                // or in Mission mode (where CargoDemandRow::futureStageNeeded includes them).
                if (isHaulingMode && scope < 2) continue;
                if (!isHaulingMode && scope == 1) continue;
                for (size_t si = 0; si < q.stages.size(); ++si) {
                    for (const StageDelivery& sd : q.stages[si].deliveries) {
                        if (!sd.map.empty() && sd.map != ctx.level.id) continue;
                        pushAlloc(sd.cargo, sd.zone, sd.count, "Locked", true, true);
                    }
                }
                continue;
            }

            // Open current stage
            int curIdx = 0;
            if (isAct) {
                curIdx = std::max(0, MatchStage(q, activeObj->zones, activeObj));
                std::set<int> seenActIds;
                for (const CargoNeed& cn : activeObj->cargos) {
                    if (!cn.map.empty() && cn.map != ctx.level.id) continue;
                    if (cn.actionId > 0 && !seenActIds.insert(cn.actionId).second) continue;
                    const int rem = std::max(0, cn.aim - cn.cur);
                    if (rem <= 0) continue;
                    pushAlloc(cn.cargo, cn.zone, rem, isTracked ? "Tracked" : "Open", false, false);
                }
            } else if (!q.stages.empty()) {
                for (const StageDelivery& sd : q.stages[0].deliveries) {
                    if (!sd.map.empty() && sd.map != ctx.level.id) continue;
                    pushAlloc(sd.cargo, sd.zone, sd.count, "Open", false, false);
                }
            }

            // Future stages on this map (scope 0 = Open+Future, scope 2 = Incl. Locked)
            if (scope != 1) {
                for (size_t si = static_cast<size_t>(curIdx) + 1; si < q.stages.size(); ++si) {
                    const std::string stgLbl = "Stg " + std::to_string(si + 1);
                    for (const StageDelivery& sd : q.stages[si].deliveries) {
                        if (!sd.map.empty() && sd.map != ctx.level.id) continue;
                        pushAlloc(sd.cargo, sd.zone, sd.count, stgLbl, true, false);
                    }
                }
            }
        }
    }

    // 2. Aggregate shortfalls across every physical non-craft warehouse on this map.
    std::unordered_map<std::string, BulkZoneCandidate> byZone;
    for (const CargoDemandRow& row : ctx.out.cargoDemand) {
        const int trackedShort = std::max(0, row.trackedNeeded - row.onTruck);
        const int openNeedRaw = (openDemandByCargo.count(row.cargoId) != 0)
                                    ? openDemandByCargo[row.cargoId]
                                    : row.totalNeeded;
        const int nowShort = std::max(0, openNeedRaw - row.onTruck);
        int scopedShort = row.shortfall;
        if (scope == 1) {
            scopedShort = nowShort;
        } else if (isHaulingMode) {
            const auto sdIt = scopedDemandByCargo.find(row.cargoId);
            const int totScoped = (sdIt != scopedDemandByCargo.end()) ? sdIt->second : 0;
            scopedShort = std::max(0, totScoped - row.onTruck);
        }
        if (scopedShort <= 0) continue;
        const int futureShort = std::max(0, scopedShort - nowShort);

        const auto ait = ctx.sources.all.find(row.cargoId);
        if (ait == ctx.sources.all.end() || ait->second.empty()) continue;
        const int perSlot = (row.slots < 0) ? 0 : std::max(1, row.slots);
        for (const LocalSource& src : ait->second) {
            if (src.isCraft || src.isStaged || !src.zone || src.stock == 0) continue;
            auto& cand = byZone[src.zone->name];
            if (!cand.zone) {
                cand.zone = src.zone;
                cand.zoneName = src.zoneDisplayName;
                cand.dist = src.dist;
                cand.roadDist = src.dist;
            } else {
                cand.dist = std::min(cand.dist, src.dist);
                cand.roadDist = cand.dist;
            }
            if (!cand.seenCargos.insert(row.cargoId).second) continue;
            auto capTake = [&](int need) {
                return (src.stock > 0) ? std::min(need, src.stock) : need;
            };
            const int takeTracked = capTake(trackedShort);
            const int takeNow = capTake(nowShort);
            const int takeAll = capTake(scopedShort);
            const int takeFuture = std::max(0, takeAll - takeNow);
            cand.trackedUnits += takeTracked;
            cand.nowUnits += takeNow;
            cand.totalUnits += takeAll;
            if (perSlot > 0) {
                cand.nowSlots += takeNow * perSlot;
                cand.futureSlots += takeFuture * perSlot;
                cand.totalSlots += takeAll * perSlot;
            }
            cand.items.push_back(
                BulkZoneItem{&row, src.stock, scopedShort, nowShort, futureShort});
        }
    }

    std::vector<BulkZoneCandidate*> ranked;
    ranked.reserve(byZone.size());
    for (auto& [_, cand] : byZone) {
        if (cand.items.empty() || cand.totalUnits <= 0 || !cand.zone) continue;
        ranked.push_back(&cand);
    }
    if (ranked.empty()) return;

    auto compareHubs = [&](const BulkZoneCandidate* a, const BulkZoneCandidate* b,
                           bool useRoadDist) -> bool {
        const float da = useRoadDist ? a->roadDist : a->dist;
        const float db = useRoadDist ? b->roadDist : b->dist;
        if (isHaulingMode) {
            const int aFill = (freeCap > 0) ? std::min(freeCap, a->totalSlots) : a->totalSlots;
            const int bFill = (freeCap > 0) ? std::min(freeCap, b->totalSlots) : b->totalSlots;
            if (aFill != bFill) return aFill > bFill;
            if (a->totalSlots != b->totalSlots) return a->totalSlots > b->totalSlots;
            if (a->nowSlots != b->nowSlots) return a->nowSlots > b->nowSlots;
            if (a->items.size() != b->items.size()) return a->items.size() > b->items.size();
            return da < db;
        }
        const bool aTracked = a->trackedUnits > 0;
        const bool bTracked = b->trackedUnits > 0;
        if (aTracked != bTracked) return aTracked;
        if (aTracked && a->trackedUnits != b->trackedUnits) return a->trackedUnits > b->trackedUnits;
        const bool aNow = a->nowUnits > 0;
        const bool bNow = b->nowUnits > 0;
        if (aNow != bNow) return aNow;
        if (a->nowUnits != b->nowUnits) return a->nowUnits > b->nowUnits;
        if (a->totalUnits != b->totalUnits) return a->totalUnits > b->totalUnits;
        return da < db;
    };

    // Rough sort by Euclidean distance, then refine top 8 hubs (plus any override hub) with
    // real Tier-2 road distance so cross-river / broken-bridge hubs rank accurately.
    std::sort(ranked.begin(), ranked.end(),
              [&](const BulkZoneCandidate* a, const BulkZoneCandidate* b) {
                  return compareHubs(a, b, false);
              });
    if (ctx.haveRoadGrid && ctx.routeCache && ctx.gs.valid) {
        const size_t roadLimit = std::min<size_t>(ranked.size(), 8);
        for (size_t i = 0; i < roadLimit; ++i) {
            BulkZoneCandidate* c = ranked[i];
            const RoadPathResult& rp = ctx.routeCache->GetOrComputeWithClearedMask(
                *ctx.level.roadGrid, ctx.gs.position.x, ctx.gs.position.z, c->zone->x, c->zone->z,
                ctx.levelClearedMask, true, false);
            if (rp.valid && rp.roadMeters > 0.0f) c->roadDist = rp.roadMeters;
        }
        if (!ctx.bulkHubOverrideZoneId.empty()) {
            if (auto oit = byZone.find(ctx.bulkHubOverrideZoneId);
                oit != byZone.end() && oit->second.zone != nullptr) {
                const RoadPathResult& rp = ctx.routeCache->GetOrComputeWithClearedMask(
                    *ctx.level.roadGrid, ctx.gs.position.x, ctx.gs.position.z,
                    oit->second.zone->x, oit->second.zone->z, ctx.levelClearedMask, true, false);
                if (rp.valid && rp.roadMeters > 0.0f) oit->second.roadDist = rp.roadMeters;
            }
        }
        std::sort(ranked.begin(), ranked.end(),
                  [&](const BulkZoneCandidate* a, const BulkZoneCandidate* b) {
                      return compareHubs(a, b, true);
                  });
    }

    const BulkZoneCandidate* best = ranked.front();
    bool usedOverride = false;
    if (!ctx.bulkHubOverrideZoneId.empty()) {
        for (const BulkZoneCandidate* c : ranked) {
            if (c->zone && c->zone->name == ctx.bulkHubOverrideZoneId) {
                best = c;
                usedOverride = true;
                break;
            }
        }
    }
    if (best == nullptr || best->zone == nullptr || best->items.empty()) return;

    // 3. Populate top-3 BulkHubOptions for F12 Route Builder hub switching.
    ctx.out.bulkHubOptions.clear();
    auto pushHubOpt = [&](const BulkZoneCandidate* c, bool active, bool ovr) {
        BulkHubOption opt;
        opt.zoneId = c->zone->name;
        opt.zoneName = c->zoneName;
        opt.roadMeters = c->roadDist;
        opt.fillableSlots = (freeCap > 0) ? std::min(freeCap, c->totalSlots) : c->totalSlots;
        opt.totalDemandSlots = c->totalSlots;
        opt.openSlots = c->nowSlots;
        opt.futureSlots = c->futureSlots;
        opt.cargoTypes = static_cast<int>(c->items.size());
        opt.isActive = active;
        opt.isOverride = ovr;
        ctx.out.bulkHubOptions.push_back(std::move(opt));
    };
    const size_t maxOpts = std::min<size_t>(ranked.size(), 3);
    bool activeInTop = false;
    for (size_t i = 0; i < maxOpts; ++i) {
        const bool isAct = (ranked[i] == best);
        if (isAct) activeInTop = true;
        pushHubOpt(ranked[i], isAct, isAct && usedOverride);
    }
    if (!activeInTop) {
        if (ctx.out.bulkHubOptions.size() >= 3) ctx.out.bulkHubOptions.pop_back();
        pushHubOpt(best, true, usedOverride);
    }

    ctx.out.loadPlan.valid = true;
    ctx.out.loadPlan.zoneId = best->zone->name;
    ctx.out.loadPlan.zoneName = best->zoneName;
    ctx.out.loadPlan.zoneX = best->zone->x;
    ctx.out.loadPlan.zoneZ = best->zone->z;
    ctx.out.loadPlan.dist = best->roadDist;
    ctx.bulkHubZoneId = best->zone->name;
    ctx.bulkHubZoneName = best->zoneName;
    ctx.out.loadPlan.slotBudget = budget;
    ctx.out.loadPlan.overpack = overpack;
    for (const BulkZoneItem& bzi : best->items) {
        const CargoDemandRow* r = bzi.row;
        const int take =
            (bzi.stock > 0) ? std::min(bzi.scopedShortfall, bzi.stock) : bzi.scopedShortfall;
        if (take <= 0) continue;
        if (r->slots < 0) {
            ctx.out.loadPlan.hasLogs = true;
            continue;
        }
        const int per = std::max(1, r->slots);
        ctx.out.loadPlan.requiredSlots += take * per;
    }
    ctx.out.loadPlan.overCapacity =
        budget > 0 && (ctx.out.loadPlan.requiredSlots + ctx.out.tracked.occupiedSlots) > budget;
    ctx.out.loadPlan.needsLogTrailer =
        !ctx.out.loadPlan.overCapacity && ctx.out.loadPlan.hasLogs &&
        ctx.out.loadPlan.requiredSlots == 0;
    if (ctx.out.loadPlan.overCapacity || ctx.out.loadPlan.needsLogTrailer) {
        // Point at the nearest suitable free trailer or trailer store so the player knows
        // how to carry the overflow or log load instead of silently truncating it.
        const bool wantLogOnly = ctx.out.loadPlan.needsLogTrailer;
        float bestTrailerDist = 1e30f;
        float bestTrailerX = 0.0f;
        float bestTrailerZ = 0.0f;
        std::string bestTrailer;
        if (ctx.worldVehicles != nullptr) {
            for (const WorldVehicleEntry& v : *ctx.worldVehicles) {
                if (!v.levelId.empty() && v.levelId != ctx.level.id) continue;
                if (!IsUsableFreeCargoTrailer(v, wantLogOnly)) continue;
                if (wantLogOnly) {
                    const std::string idLow = LowerAscii(v.id);
                    if (idLow.find("log") == std::string::npos) continue;
                }
                const float d = Dist2D(v.x - ctx.gs.position.x, v.z - ctx.gs.position.z);
                if (d < bestTrailerDist) {
                    bestTrailerDist = d;
                    bestTrailerX = v.x;
                    bestTrailerZ = v.z;
                    bestTrailer = v.displayName.empty() ? v.id : v.displayName;
                }
            }
        }
        if (bestTrailer.empty()) {
            for (const Zone& z : ctx.level.zones) {
                if (!HasZoneBit(z, kZoneBitTrailer, "trailer")) continue;
                const float d = Dist2D(z.x - ctx.gs.position.x, z.z - ctx.gs.position.z);
                if (d < bestTrailerDist) {
                    bestTrailerDist = d;
                    bestTrailerX = z.x;
                    bestTrailerZ = z.z;
                    bestTrailer = ctx.strings.ZoneName(z);
                }
            }
        }
        if (!bestTrailer.empty()) {
            ctx.out.loadPlan.trailerName = std::move(bestTrailer);
            ctx.out.loadPlan.hasTrailerPos = true;
            ctx.out.loadPlan.trailerX = bestTrailerX;
            ctx.out.loadPlan.trailerZ = bestTrailerZ;
            ctx.out.loadPlan.trailerDist = bestTrailerDist;
        }
    }

    int remainingSlots = cap > 0 ? std::max(0, cap - ctx.out.tracked.occupiedSlots) : -1;
    // Order items so open-stage demand claims rig slots before future-stage pre-staging filler.
    std::vector<BulkZoneItem> orderedItems = best->items;
    std::sort(orderedItems.begin(), orderedItems.end(),
              [](const BulkZoneItem& a, const BulkZoneItem& b) {
                  const bool aOpen = a.openShortfall > 0;
                  const bool bOpen = b.openShortfall > 0;
                  if (aOpen != bOpen) return aOpen;
                  if (a.row->trackedNeeded != b.row->trackedNeeded) {
                      return a.row->trackedNeeded > b.row->trackedNeeded;
                  }
                  if (a.openShortfall != b.openShortfall) return a.openShortfall > b.openShortfall;
                  return a.scopedShortfall > b.scopedShortfall;
              });

    for (const BulkZoneItem& bzi : orderedItems) {
        const CargoDemandRow* r = bzi.row;
        LoadPlanItem it;
        it.cargoId = r->cargoId;
        it.cargoName = r->cargoName;
        it.stock = bzi.stock;
        it.slotsPerUnit = r->slots;
        it.take =
            (bzi.stock > 0) ? std::min(bzi.scopedShortfall, bzi.stock) : bzi.scopedShortfall;
        const bool isLog = (r->slots < 0);
        const int perUnit = isLog ? 0 : std::max(1, r->slots);
        if (!isLog && remainingSlots >= 0) {
            it.take = std::min(it.take, remainingSlots / perUnit);
            if (it.take <= 0) continue;
            remainingSlots -= it.take * perUnit;
        }
        it.forLater = (bzi.openShortfall == 0 && bzi.futureShortfall > 0);
        if (it.take <= 0) continue;

        // Attach exact mission-by-mission "Why This Load?" allocation receipt.
        if (auto alIt = rawAllocsByCargo.find(r->cargoId); alIt != rawAllocsByCargo.end()) {
            std::vector<LoadPlanAllocation> cands = alIt->second;
            for (LoadPlanAllocation& a : cands) {
                const Zone* dz = ctx.level.FindZone(a.dropoffZoneId);
                if (dz) {
                    a.roadMeters = Dist2D(dz->x - best->zone->x, dz->z - best->zone->z);
                }
            }
            std::sort(cands.begin(), cands.end(),
                      [](const LoadPlanAllocation& a, const LoadPlanAllocation& b) {
                          if (a.isTracked != b.isTracked) return a.isTracked;
                          if (a.isPreStage != b.isPreStage) return !a.isPreStage;
                          if (a.isLocked != b.isLocked) return !a.isLocked;
                          if (std::fabs(a.roadMeters - b.roadMeters) > 5.0f) {
                              return a.roadMeters < b.roadMeters;
                          }
                          return a.questTitle < b.questTitle;
                      });
            int remAlloc = it.take;
            int roadRefined = 0;
            for (LoadPlanAllocation& a : cands) {
                if (remAlloc <= 0) break;
                if (a.dropoffZoneId == best->zone->name) continue;
                const int useCnt = std::min(remAlloc, a.count);
                if (useCnt <= 0) continue;
                if (ctx.haveRoadGrid && ctx.routeCache && roadRefined < 4) {
                    if (const Zone* dz = ctx.level.FindZone(a.dropoffZoneId)) {
                        const RoadPathResult& rp = ctx.routeCache->GetOrComputeWithClearedMask(
                            *ctx.level.roadGrid, best->zone->x, best->zone->z, dz->x, dz->z,
                            ctx.levelClearedMask, true, true);
                        if (rp.valid && rp.roadMeters > 0.0f) a.roadMeters = rp.roadMeters;
                        ++roadRefined;
                    }
                }
                a.count = useCnt;
                a.slots = isLog ? 0 : (useCnt * perUnit);
                remAlloc -= useCnt;
                it.allocations.push_back(std::move(a));
            }
        }

        ctx.out.loadPlan.units += it.take;
        if (isLog) {
            ctx.out.loadPlan.hasLogs = true;
        } else {
            ctx.out.loadPlan.slots += it.take * perUnit;
        }
        ctx.out.loadPlan.items.push_back(std::move(it));
    }
    std::sort(ctx.out.loadPlan.items.begin(), ctx.out.loadPlan.items.end(),
              [](const LoadPlanItem& a, const LoadPlanItem& b) {
                  if (a.forLater != b.forLater) return !a.forLater;
                  if (a.take != b.take) return a.take > b.take;
                  return a.cargoName < b.cargoName;
              });
    if (ctx.out.loadPlan.items.empty()) ctx.out.loadPlan = LoadPlan{};
}

void SortAllOpenQuests(LogisticsBuildContext& ctx) {
    auto statusRank = [](QuestStatus s) {
        switch (s) {
            case QuestStatus::Tracked: return 0;
            case QuestStatus::Active: return 1;
            case QuestStatus::Contract: return 2;
            case QuestStatus::Discovered: return 3;
            case QuestStatus::Unaccepted: return 4;
        }
        return 5;
    };
    std::sort(ctx.out.allOpenQuests.begin(), ctx.out.allOpenQuests.end(),
              [&](const OpenQuestSummary& a, const OpenQuestSummary& b) {
                  const int ra = statusRank(a.status);
                  const int rb = statusRank(b.status);
                  if (ra != rb) return ra < rb;
                  if (a.sharesTrackedCargo != b.sharesTrackedCargo) return a.sharesTrackedCargo;
                  return a.minDist < b.minDist;
              });
}

void ApplySmartOnboardMode(LogisticsBuildContext& ctx,
                           std::vector<TripSuggestion>& tripCandidates) {
    // Smart Onboard Mode: while cargo is on/near the truck, prioritize current-stage delivery
    // legs for that cargo, AND if you have surplus units (or loaded cargo "in advance" for a
    // later stage, locked contract, or connected sibling map), surface those pre-stage & open
    // gateway destinations so you always know where every loaded crate can go!
    // Preserve full open-job candidates before onboardHold filters them out, so After-Drop
    // backhaul preview can see pickups/tasks sitting right next to where the truck will unload.
    if (!ctx.out.onboardHold) return;

    ctx.postUnloadCandidates = tripCandidates;
    std::erase_if(tripCandidates, [&](const TripSuggestion& ts) {
        // Never discard a job the player explicitly pinned into their route!
        if (ctx.planner != nullptr) {
            const std::string subKey = !ts.cargoId.empty() ? ts.cargoId : ts.pickupZoneId;
            if (ctx.planner->selectedKeys.count(ts.questId + "\n" + subKey) != 0 ||
                ctx.planner->selectedKeys.count(ts.questId + "\n*") != 0) {
                return false;
            }
        }
        if (ts.cargoId.empty() || !ctx.carriedCargoIds.count(ts.cargoId)) return true;
        return ts.hasPickup && !ts.isOnboardTopUp;
    });

    // Compute surplus onboard units after tracked mission + current-stage open dropoffs
    std::unordered_map<std::string, int> surplusCarried;
    std::unordered_map<std::string, int> currentStageMatchesByCargo;
    for (const auto& [cid, cc] : ctx.effectiveCarried) {
        if (cc.total() > 0) surplusCarried[cid] = cc.total();
    }
    if (ctx.out.tracked.hasTracked && ctx.out.tracked.onCurrentMap) {
        for (const TrackedCargoRow& r : ctx.out.tracked.cargoRows) {
            if (r.kind != TrackedRowKind::Cargo) continue;
            const int rem = std::max(0, r.aim - r.cur);
            auto it = surplusCarried.find(r.cargoId);
            if (it != surplusCarried.end()) it->second = std::max(0, it->second - rem);
        }
    }
    for (const TripSuggestion& ts : tripCandidates) {
        currentStageMatchesByCargo[ts.cargoId]++;
        auto it = surplusCarried.find(ts.cargoId);
        if (it != surplusCarried.end()) it->second = std::max(0, it->second - ts.countNeeded);
    }

    // 1. Pre-stage / advance dropoffs for later stages or locked quests on this map.
    //    Hauling scope gates this even for onboard cargo: 1 = open only, 0 = open + future,
    //    2 = also locked. Mission mode keeps its existing broad hints.
    const int onboardHaulScope = std::clamp(ctx.haulScope, 0, 2);
    const bool onboardHauling = (ctx.routeMode == RouteMode::Hauling);
    std::set<std::string> seenPreStageKey;
    for (const Quest& q : ctx.level.quests) {
        if (ctx.save.HasFinishedQuest(q.id)) continue;
        if (q.kind == "contest") continue;
        const auto aIt = ctx.activeById.find(q.id);
        const bool isAct = (aIt != ctx.activeById.end());
        const bool blocked = !isAct && QuestBlocked(q, ctx.save);
        if (onboardHauling) {
            if (onboardHaulScope == 1) continue;
            if (blocked && onboardHaulScope < 2) continue;
        }
        size_t startStage = 0;
        if (!blocked) {
            if (isAct) {
                const int curIdx = MatchStage(q, aIt->second->zones, aIt->second);
                startStage = curIdx < 0 ? 1 : static_cast<size_t>(curIdx + 1);
            } else {
                startStage = 1;  // stage 0 is emitted as the open-job candidate
            }
        }
        const std::string qTitle = ctx.strings.QuestName(q.id, q.name);
        for (size_t si = startStage; si < q.stages.size(); ++si) {
            for (const StageDelivery& sd : q.stages[si].deliveries) {
                if (!sd.map.empty() && sd.map != ctx.level.id) continue;
                if (sd.count <= 0) continue;
                if (!ctx.carriedCargoIds.count(sd.cargo)) continue;
                if (surplusCarried[sd.cargo] <= 0) continue;
                const Zone* dp = ctx.level.FindZone(sd.zone);
                if (!dp) continue;
                const std::string pkey = q.id + "\n" + sd.cargo;
                if (!seenPreStageKey.insert(pkey).second) continue;

                const int carried = surplusCarried[sd.cargo];
                const int deliverable = std::min(carried, sd.count);
                const float dist = Dist2D(dp->x - ctx.gs.position.x, dp->z - ctx.gs.position.z);
                const auto [dpOnRoute, dpDet] = EvalRouteProximity(ctx, dp->x, dp->z);

                TripSuggestion ts;
                ts.questId = q.id;
                ts.questTitle = qTitle;
                ts.infraTag = q.infraTag;
                ts.status = isAct ? QuestStatus::Active : QuestStatus::Contract;
                ts.badge = TripBadgeKind::Onboard;
                ts.isPreStage = true;
                ts.isLocked = blocked;
                ts.hasPickup = false;
                ts.stopCount = 1;
                ts.cargoId = sd.cargo;
                ts.cargoName = ctx.strings.CargoName(sd.cargo);
                ts.countNeeded = deliverable;
                ts.slots = 0;
                ts.hasLogs = (ctx.strings.CargoSlots(sd.cargo) < 0);
                ts.completesQuest = false;
                ts.dropoffZoneId = dp->name;
                ts.dropoffZoneName = ctx.strings.ZoneName(*dp);
                ts.dropoffX = dp->x;
                ts.dropoffZ = dp->z;
                ts.dropoffDist = dist;
                ts.dropoffRelAngle = RelativeBearingRad(ctx.gs, ctx.cfg, dp->x - ctx.gs.position.x,
                                                        dp->z - ctx.gs.position.z);
                ts.totalTripMeters = dist;
                ts.onRoute = dpOnRoute;
                ts.detourMeters = dpDet;
                if (blocked) {
                    std::string bName;
                    for (const std::string& bid : q.blockers) {
                        if (!ctx.save.HasFinishedQuest(bid)) {
                            bName = BlockerTitleOf(ctx, bid);
                            break;
                        }
                    }
                    ts.actionHint = "Stage nearby " + ts.cargoName + " x" +
                                    std::to_string(deliverable) +
                                    (bName.empty() ? " (locked)" : (" (after " + bName + ")"));
                } else {
                    ts.actionHint = "Stage nearby " + ts.cargoName + " x" +
                                    std::to_string(deliverable) + " (Stg " +
                                    std::to_string(si + 1) + ")";
                }
                ts.score = (blocked ? 13800 : 15200) + (dpOnRoute ? 900 : 0) -
                           static_cast<int>(dist * 0.5f);
                tripCandidates.push_back(std::move(ts));
            }
        }
    }

    // 2. Sibling-map demand via UNLOCKED direct gateways for surplus onboard cargo
    for (const auto& [cid, cc] : ctx.effectiveCarried) {
        if (cc.total() <= 0) continue;
        if (surplusCarried[cid] <= 0) continue;
        for (const LevelInfo& sib : ctx.siblings) {
            if (sib.id == ctx.level.id) continue;
            const auto gwIt = ctx.gatewaysByDest.find(sib.id);
            if (gwIt == ctx.gatewaysByDest.end() || !gwIt->second.zone) continue;
            int sibNeed = 0;
            int sibJobs = 0;
            std::set<std::string> seenSibQ;
            for (const Quest& sq : sib.quests) {
                if (!seenSibQ.insert(sq.id).second || ctx.save.HasFinishedQuest(sq.id)) continue;
                if (sq.kind == "contest") continue;
                int qNeed = 0;
                const auto saIt = ctx.activeById.find(sq.id);
                if (saIt != ctx.activeById.end()) {
                    std::set<int> seenAct;
                    for (const CargoNeed& cn : saIt->second->cargos) {
                        if (!cn.map.empty() && cn.map != sib.id) continue;
                        if (cn.cargo != cid) continue;
                        if (cn.actionId > 0 && !seenAct.insert(cn.actionId).second) continue;
                        qNeed += std::max(0, cn.aim - cn.cur);
                    }
                } else if (!QuestBlocked(sq, ctx.save) && !sq.stages.empty()) {
                    for (const StageDelivery& sd : sq.stages.front().deliveries) {
                        if (!sd.map.empty() && sd.map != sib.id) continue;
                        if (sd.cargo == cid && sd.count > 0) qNeed += sd.count;
                    }
                }
                if (qNeed > 0) {
                    sibNeed += qNeed;
                    ++sibJobs;
                }
            }
            if (sibNeed <= 0) continue;
            const Zone* gwz = gwIt->second.zone;
            const int deliverable = std::min(surplusCarried[cid], sibNeed);
            TripSuggestion ts;
            ts.questId = "__gw_" + sib.id;
            ts.questTitle = "Haul -> " + ctx.strings.LevelName(sib.id);
            ts.status = QuestStatus::Contract;
            ts.badge = TripBadgeKind::Onboard;
            ts.hasPickup = false;
            ts.stopCount = 1;
            ts.cargoId = cid;
            ts.cargoName = ctx.strings.CargoName(cid);
            ts.countNeeded = deliverable;
            ts.slots = 0;
            ts.dropoffZoneId = gwz->name;
            ts.dropoffZoneName = ctx.strings.ZoneName(*gwz);
            ts.dropoffX = gwz->x;
            ts.dropoffZ = gwz->z;
            ts.dropoffDist = gwIt->second.dist;
            ts.dropoffRelAngle = gwIt->second.angle;
            ts.totalTripMeters = gwIt->second.dist;
            ts.actionHint = "Via " + ts.dropoffZoneName + " (" + std::to_string(sibNeed) +
                            " needed across " + std::to_string(sibJobs) +
                            (sibJobs == 1 ? " job)" : " jobs)");
            ts.score = 13200 - static_cast<int>(gwIt->second.dist * 0.5f);
            tripCandidates.push_back(std::move(ts));
        }
    }
}

void ApplyBulkHaulingMode(LogisticsBuildContext& ctx,
                          std::vector<TripSuggestion>& tripCandidates) {
    if (ctx.routeMode != RouteMode::Hauling) return;

    // 1. Cargo-only focus: strip non-cargo missions unless explicitly pinned by the player.
    std::erase_if(tripCandidates, [&](const TripSuggestion& ts) {
        if (ctx.planner != nullptr) {
            const std::string subKey = !ts.cargoId.empty() ? ts.cargoId : ts.pickupZoneId;
            if (ctx.planner->selectedKeys.count(ts.questId + "\n" + subKey) != 0 ||
                ctx.planner->selectedKeys.count(ts.questId + "\n*") != 0) {
                return false;
            }
        }
        return ts.cargoId.empty() || ts.isVehicleRecovery || ts.badge == TripBadgeKind::Accept;
    });

    // When cargo is already onboard, ApplySmartOnboardMode already routes current + future
    // pre-stage + sibling-map drops cleanly — let the truck empty its bed first.
    if (ctx.out.onboardHold) return;

    const Zone* hubZone =
        !ctx.bulkHubZoneId.empty() ? ctx.level.FindZone(ctx.bulkHubZoneId) : nullptr;
    if (!hubZone) return;

    // Collect every cargo stocked at the single chosen Bulk Hub (non-craft stock > 0 or unlimited).
    std::unordered_map<std::string, int> hubStock;
    for (const auto& [cid, vec] : ctx.sources.all) {
        for (const LocalSource& src : vec) {
            if (src.isCraft || src.isStaged || !src.zone ||
                src.zone->name != hubZone->name) {
                continue;
            }
            if (src.stock == 0) continue;
            auto it = hubStock.find(cid);
            if (it == hubStock.end() || src.stock < 0 ||
                (it->second >= 0 && src.stock > it->second)) {
                hubStock[cid] = src.stock;
            }
        }
    }
    if (hubStock.empty()) return;

    const float hubDist = Dist2D(hubZone->x - ctx.gs.position.x, hubZone->z - ctx.gs.position.z);
    const float hubRelAngle =
        RelativeBearingRad(ctx.gs, ctx.cfg, hubZone->x - ctx.gs.position.x,
                           hubZone->z - ctx.gs.position.z);

    // 2. Consolidate open cargo candidates stocked at the Bulk Hub onto this ONE hub stop.
    //    If a multi-unit open job exceeds the truck's free slot capacity (e.g. 2-slot flatbed vs
    //    3x Wooden Planks), trim this Bulk Hauling leg to a partial load that fits the rig so
    //    smaller trucks still get an actionable 1-stop fill & drop plan instead of an empty bundle.
    const bool hasCapForOpen = (ctx.bundleBudget > 0);
    const int rigFreeForOpen =
        hasCapForOpen ? std::max(0, ctx.bundleBudget - ctx.out.tracked.occupiedSlots) : 0;
    std::set<std::string> seenQuestCargo;
    for (TripSuggestion& ts : tripCandidates) {
        if (ts.isStagedRetrieval) continue;  // staged pickup already normalized at its spot
        seenQuestCargo.insert(ts.questId + "\n" + ts.cargoId);
        if (ts.hasLogs) continue;
        if (!ts.hasPickup || ts.isSpawnPickup || ts.isWorldCargoPickup ||
            !ts.extraPickupZoneIds.empty()) {
            continue;
        }
        const auto sit = hubStock.find(ts.cargoId);
        if (sit == hubStock.end()) continue;
        if (sit->second == 0) continue;
        if (ts.dropoffZoneId == hubZone->name) continue;

        const int perUnit = std::max(1, ctx.strings.CargoSlots(ts.cargoId));
        int take = ts.countNeeded;
        if (sit->second > 0) take = std::min(take, sit->second);
        if (hasCapForOpen) {
            const int maxFit = rigFreeForOpen / perUnit;
            if (maxFit <= 0) continue;  // truck bed full or single unit exceeds free capacity
            if (take > maxFit) take = maxFit;
        }
        if (take <= 0) continue;

        const bool isPartialLoad = (take < ts.countNeeded);
        ts.countNeeded = take;
        ts.primaryPickupCount = take;
        ts.slots = take * perUnit;
        if (isPartialLoad) {
            ts.completesQuest = false;
            ts.actionHint = "Haul " + ts.cargoName + " x" + std::to_string(take) + " (load 1)";
        }

        ts.pickupZoneId = hubZone->name;
        ts.pickupZoneName = ctx.bulkHubZoneName;
        ts.pickupX = hubZone->x;
        ts.pickupZ = hubZone->z;
        ts.pickupDist = hubDist;
        ts.pickupRelAngle = hubRelAngle;
        ts.haulDist = Dist2D(ts.dropoffX - hubZone->x, ts.dropoffZ - hubZone->z);
        ts.totalTripMeters = ts.pickupDist + ts.haulDist;
        ts.samePickupWarehouse = true;
        ts.fromBulkHub = true;
    }

    // 3. Emit future-stage & locked-quest pre-staging candidates stocked at this same Bulk Hub
    //    according to haulScope (0 = Open + Future Stages, 1 = Open Only, 2 = Include Locked).
    const int scope = std::clamp(ctx.haulScope, 0, 2);
    const bool hasCapForPre = (ctx.bundleBudget > 0);
    const int rigFree =
        hasCapForPre ? std::max(0, ctx.bundleBudget - ctx.out.tracked.occupiedSlots) : 8;
    for (const Quest& q : ctx.level.quests) {
        if (scope == 1) break;
        if (hasCapForPre && rigFree <= 0) break;
        if (ctx.save.HasFinishedQuest(q.id)) continue;
        if (q.kind == "contest") continue;
        const auto aIt = ctx.activeById.find(q.id);
        const bool isAct = (aIt != ctx.activeById.end());
        const bool blocked = !isAct && QuestBlocked(q, ctx.save);
        if (blocked && scope < 2) continue;
        size_t startStage = 0;
        if (!blocked) {
            if (isAct) {
                const int curIdx = MatchStage(q, aIt->second->zones, aIt->second);
                startStage = curIdx < 0 ? 1 : static_cast<size_t>(curIdx + 1);
            } else {
                startStage = 1;  // stage 0 is emitted as the open-job candidate
            }
        }
        if (startStage >= q.stages.size()) continue;

        const std::string qTitle = ctx.strings.QuestName(q.id, q.name);
        for (size_t si = startStage; si < q.stages.size(); ++si) {
            for (const StageDelivery& sd : q.stages[si].deliveries) {
                if (!sd.map.empty() && sd.map != ctx.level.id) continue;
                if (sd.count <= 0) continue;
                const int perUnit = ctx.strings.CargoSlots(sd.cargo);
                if (perUnit < 0) continue;  // skip dedicated log loads
                const int unitSlots = std::max(1, perUnit);
                const auto sit = hubStock.find(sd.cargo);
                if (sit == hubStock.end()) continue;
                const Zone* dp = ctx.level.FindZone(sd.zone);
                if (!dp || dp->name == hubZone->name) continue;
                const std::string qckey = q.id + "\n" + sd.cargo;
                if (!seenQuestCargo.insert(qckey).second) continue;

                int take = sd.count;
                if (sit->second > 0) take = std::min(take, sit->second);
                const int maxFit = rigFree / unitSlots;
                if (maxFit <= 0) continue;
                take = std::min(take, maxFit);
                if (take <= 0) continue;

                const float haul = Dist2D(dp->x - hubZone->x, dp->z - hubZone->z);
                TripSuggestion ts;
                ts.questId = q.id;
                ts.questTitle = qTitle;
                ts.infraTag = q.infraTag;
                ts.status = isAct ? QuestStatus::Active : QuestStatus::Contract;
                ts.badge = TripBadgeKind::SameCargo;
                ts.hasPickup = true;
                ts.isBulkPreStage = true;
                ts.isPreStage = true;
                ts.isLocked = blocked;
                ts.fromBulkHub = true;
                ts.samePickupWarehouse = true;
                ts.stopCount = 2;
                ts.cargoId = sd.cargo;
                ts.cargoName = ctx.strings.CargoName(sd.cargo);
                ts.countNeeded = take;
                ts.primaryPickupCount = take;
                ts.slots = take * unitSlots;
                ts.hasLogs = false;
                ts.completesQuest = false;
                ts.pickupZoneId = hubZone->name;
                ts.pickupZoneName = ctx.bulkHubZoneName;
                ts.primaryPickupSpotName = ctx.bulkHubZoneName;
                ts.pickupX = hubZone->x;
                ts.pickupZ = hubZone->z;
                ts.pickupDist = hubDist;
                ts.pickupRelAngle = hubRelAngle;
                ts.dropoffZoneId = dp->name;
                ts.dropoffZoneName = ctx.strings.ZoneName(*dp);
                ts.dropoffX = dp->x;
                ts.dropoffZ = dp->z;
                ts.dropoffDist = Dist2D(dp->x - ctx.gs.position.x, dp->z - ctx.gs.position.z);
                ts.dropoffRelAngle =
                    RelativeBearingRad(ctx.gs, ctx.cfg, dp->x - ctx.gs.position.x,
                                       dp->z - ctx.gs.position.z);
                ts.haulDist = haul;
                ts.totalTripMeters = hubDist + haul;
                ts.onRoute = true;
                ts.sharesTrackedCargo = ctx.trackedCargos.count(sd.cargo) != 0;
                if (blocked) {
                    ts.actionHint = "Stage nearby " + ts.cargoName + " x" +
                                    std::to_string(take) + " (locked)";
                } else {
                    ts.actionHint = "Stage nearby " + ts.cargoName + " x" +
                                    std::to_string(take) + " (Stg " +
                                    std::to_string(si + 1) + ")";
                }
                tripCandidates.push_back(std::move(ts));
            }
        }
    }

    // 4. Re-score every cargo candidate for bulk hauling efficiency:
    //    - Massive bonus for co-loading at the single chosen Bulk Hub
    //    - Priority for open/active jobs first, then future-stage pre-staging to top off empty slots
    //    - High reward for slot-packing density and clustered drop-offs along one delivery run
    for (size_t i = 0; i < tripCandidates.size(); ++i) {
        TripSuggestion& ts = tripCandidates[i];
        int clusterNeighbors = 0;
        if (ts.fromBulkHub) {
            for (size_t j = 0; j < tripCandidates.size(); ++j) {
                if (i == j || !tripCandidates[j].fromBulkHub) continue;
                const float dd = Dist2D(ts.dropoffX - tripCandidates[j].dropoffX,
                                        ts.dropoffZ - tripCandidates[j].dropoffZ);
                if (dd <= 260.0f) ++clusterNeighbors;
            }
        }
        int s = 0;
        if (ts.fromBulkHub) s += 16000;
        if (!ts.isBulkPreStage) s += 2600;
        if (ts.sharesTrackedCargo) s += 1800;
        if (ts.sameDropoff) s += 1800;
        if (!ts.hasLogs) s += std::min(4, std::max(1, ts.slots)) * 950;
        else s -= 4000;
        s += std::min(3, clusterNeighbors) * 850;
        s -= std::min(3500, static_cast<int>(ts.haulDist * 1.1f));
        if (!ts.fromBulkHub) s -= std::min(2500, static_cast<int>(ts.pickupDist * 0.8f));
        ts.score = s;
        if (ts.fromBulkHub) {
            ts.badge = (hubDist <= 280.0f) ? TripBadgeKind::GrabHere : TripBadgeKind::SameCargo;
        }
    }
}

void RefineAndSelectQuickWins(LogisticsBuildContext& ctx,
                              std::vector<TripSuggestion>& tripCandidates) {
    // Deduplicate and rank ALL trip candidates, assigning stable keys
    std::sort(tripCandidates.begin(), tripCandidates.end(),
              [](const TripSuggestion& a, const TripSuggestion& b) {
                  if (a.score != b.score) return a.score > b.score;
                  return a.totalTripMeters < b.totalTripMeters;
              });
    {
        std::unordered_map<std::string, int> perQuestCount;
        std::set<std::string> seenQuestCargo;
        for (TripSuggestion& ts : tripCandidates) {
            const std::string subKey = !ts.cargoId.empty() ? ts.cargoId : ts.pickupZoneId;
            const std::string qckey = ts.questId + "\n" + subKey;
            if (!seenQuestCargo.insert(qckey).second) continue;
            const bool isPinned =
                ctx.planner != nullptr &&
                (ctx.planner->selectedKeys.count(qckey) != 0 ||
                 ctx.planner->selectedKeys.count(ts.questId + "\n*") != 0);
            if (!isPinned && ts.badge == TripBadgeKind::Accept && perQuestCount[ts.questId] > 0) {
                continue;
            }
            if (!isPinned && perQuestCount[ts.questId] >= 2) continue;
            perQuestCount[ts.questId]++;
            ts.key = qckey;
            ctx.uniqueCandidates.push_back(std::move(ts));
        }
    }

    // Refine top candidates with road-following paths & broken-bridge detours BEFORE autoBundle
    // so broken-bridge detours are downgraded before autoBundle decides what to bundle!
    const size_t refineLimit = std::min<size_t>(ctx.uniqueCandidates.size(), 8);
    if (ctx.haveRoadGrid && ctx.routeCache && ctx.gs.valid) {
        auto roadLenBetween = [&](float x0, float z0, float x1, float z1, bool staticEndpoints) {
            const float straight = Dist2D(x1 - x0, z1 - z0);
            if (straight < 12.0f) return straight;
            const RoadPathResult& rp = ctx.routeCache->GetOrComputeWithClearedMask(
                *ctx.level.roadGrid, x0, z0, x1, z1, ctx.levelClearedMask, true, staticEndpoints);
            return (rp.valid && rp.roadMeters > 0.0f) ? rp.roadMeters : straight;
        };

        for (size_t i = 0; i < refineLimit; ++i) {
            TripSuggestion& ts = ctx.uniqueCandidates[i];
            const float prevTripMeters = ts.totalTripMeters;
            const Zone* gz = !ts.giverZoneId.empty() ? ctx.level.FindZone(ts.giverZoneId) : nullptr;

            if (ts.hasPickup) {
                const float prePrimary = ts.pickupDist + ts.haulDist;
                const float extraTail = std::max(0.0f, prevTripMeters - prePrimary);

                if (!ts.isVehicleRecovery && !ts.isSpawnPickup && !ts.isWorldCargoPickup &&
                    !ts.fromBulkHub && ts.extraPickupZoneIds.empty() && !ts.cargoId.empty()) {
                    const auto ait = ctx.sources.all.find(ts.cargoId);
                    if (ait != ctx.sources.all.end() && ait->second.size() > 1) {
                        if (const LocalSource* bestRoadWh = ChooseBestSource(
                                ctx, ts.cargoId, true, ts.dropoffX, ts.dropoffZ, ts.countNeeded,
                                ctx.trackedPickupZones, true);
                            bestRoadWh && bestRoadWh->zone &&
                            bestRoadWh->zone->name != ts.pickupZoneId) {
                            ts.pickupZoneId = bestRoadWh->zone->name;
                            ts.pickupZoneName = bestRoadWh->zoneDisplayName;
                            ts.pickupX = bestRoadWh->zone->x;
                            ts.pickupZ = bestRoadWh->zone->z;
                            ts.pickupDist = bestRoadWh->dist;
                            ts.pickupRelAngle = bestRoadWh->relAngle;
                            ts.haulDist = Dist2D(ts.dropoffX - ts.pickupX, ts.dropoffZ - ts.pickupZ);
                            ts.samePickupWarehouse =
                                ctx.trackedPickupZones.count(ts.pickupZoneId) != 0;
                        }
                    }
                }

                const RoadPathResult& p1 = ctx.routeCache->GetOrComputeWithClearedMask(
                    *ctx.level.roadGrid, ctx.gs.position.x, ctx.gs.position.z, ts.pickupX,
                    ts.pickupZ, ctx.levelClearedMask, true, false);
                // Static zone-to-zone haul uses symmetric 4m caching (reused in reverse legs & TSP).
                const RoadPathResult& p2 = ctx.routeCache->GetOrComputeWithClearedMask(
                    *ctx.level.roadGrid, ts.pickupX, ts.pickupZ, ts.dropoffX, ts.dropoffZ,
                    ctx.levelClearedMask, true, true);
                const float straightHaul =
                    Dist2D(ts.dropoffX - ts.pickupX, ts.dropoffZ - ts.pickupZ);
                const float extraPalletOnly = std::max(0.0f, ts.haulDist - straightHaul);

                if (p1.valid && p1.points.size() >= 2) {
                    ts.pickupDist = p1.roadMeters;
                    ts.pickupRoadPoints = p1.points;
                    if (p1.detouredAroundBlocker) {
                        ts.detouredBridge = true;
                        ts.avoidedBlockerTitle = BlockerTitleOf(ctx, p1.avoidedBlockerQuestId);
                    }
                }
                if (p2.valid && p2.points.size() >= 2) {
                    ts.haulDist = p2.roadMeters + extraPalletOnly;
                    ts.haulRoadPoints = p2.points;
                    if (p2.detouredAroundBlocker) {
                        ts.detouredBridge = true;
                        if (ts.avoidedBlockerTitle.empty()) {
                            ts.avoidedBlockerTitle = BlockerTitleOf(ctx, p2.avoidedBlockerQuestId);
                        }
                    }
                }
                if (gz && Dist2D(gz->x - ts.pickupX, gz->z - ts.pickupZ) > 60.0f &&
                    Dist2D(gz->x - ts.dropoffX, gz->z - ts.dropoffZ) > 60.0f) {
                    const float rPtoG =
                        roadLenBetween(ctx.gs.position.x, ctx.gs.position.z, gz->x, gz->z, false);
                    const float rGtoPk =
                        roadLenBetween(gz->x, gz->z, ts.pickupX, ts.pickupZ, true);
                    const float rGtoDp =
                        roadLenBetween(gz->x, gz->z, ts.dropoffX, ts.dropoffZ, true);
                    const float viaGiverFirst = rPtoG + rGtoPk + ts.haulDist;
                    const float viaGiverMid = ts.pickupDist + rGtoPk + rGtoDp + extraPalletOnly;
                    ts.totalTripMeters =
                        ts.pickupSpawnsOnAccept ? viaGiverFirst
                                                : std::min(viaGiverFirst, viaGiverMid);
                } else {
                    ts.totalTripMeters = ts.pickupDist + ts.haulDist + extraTail;
                }
            } else {
                const RoadPathResult& p = ctx.routeCache->GetOrComputeWithClearedMask(
                    *ctx.level.roadGrid, ctx.gs.position.x, ctx.gs.position.z, ts.dropoffX,
                    ts.dropoffZ, ctx.levelClearedMask, true, false);
                if (p.valid && p.points.size() >= 2) {
                    ts.dropoffDist = p.roadMeters;
                    ts.haulRoadPoints = p.points;
                    if (p.detouredAroundBlocker) {
                        ts.detouredBridge = true;
                        ts.avoidedBlockerTitle = BlockerTitleOf(ctx, p.avoidedBlockerQuestId);
                    }
                }
                // Compute full multi-stop road tour (including separate giver + extra visit zones)
                float totalRoad = ts.dropoffDist;
                if (gz && ts.badge != TripBadgeKind::Accept &&
                    Dist2D(gz->x - ts.dropoffX, gz->z - ts.dropoffZ) > 60.0f) {
                    const float rPtoG =
                        roadLenBetween(ctx.gs.position.x, ctx.gs.position.z, gz->x, gz->z, false);
                    const float rGtoFirst =
                        roadLenBetween(gz->x, gz->z, ts.dropoffX, ts.dropoffZ, true);
                    totalRoad = rPtoG + rGtoFirst;
                }
                float cx = ts.dropoffX, cz = ts.dropoffZ;
                for (const std::string& extraZid : ts.extraVisitZoneIds) {
                    if (const Zone* ez = ctx.level.FindZone(extraZid)) {
                        totalRoad += roadLenBetween(cx, cz, ez->x, ez->z, true);
                        cx = ez->x;
                        cz = ez->z;
                    }
                }
                ts.totalTripMeters = totalRoad;
            }

            // Downgrade QuickWin / OnRoute badges if actual road routing (e.g. broken bridge
            // or river detour) proves the full trip is much longer than straight-line.
            if (ts.badge == TripBadgeKind::QuickWin && ts.totalTripMeters > 1100.0f) {
                ts.badge = !ts.infraTag.empty() ? TripBadgeKind::Infra : TripBadgeKind::Nearby;
                ts.score -= 3000;
            } else if (ts.badge == TripBadgeKind::OnRoute && !ts.hasPickup &&
                       ts.totalTripMeters > 1250.0f) {
                ts.badge = !ts.infraTag.empty() ? TripBadgeKind::Infra : TripBadgeKind::Nearby;
                ts.onRoute = false;
                ts.score -= 2400;
            }
            // Adjust score when actual road distance diverges from the Euclidean pre-filter
            // (e.g., cross-lake or broken-bridge detours) and re-rank the refined shortlist.
            const float deltaMeters = ts.totalTripMeters - prevTripMeters;
            if (std::fabs(deltaMeters) > 25.0f) {
                ts.score -= static_cast<int>(std::clamp(deltaMeters, -400.0f, 1800.0f) * 1.4f);
            }
        }
        std::stable_sort(ctx.uniqueCandidates.begin(),
                         ctx.uniqueCandidates.begin() + static_cast<std::ptrdiff_t>(refineLimit),
                         [](const TripSuggestion& a, const TripSuggestion& b) {
                             if (a.score != b.score) return a.score > b.score;
                             return a.totalTripMeters < b.totalTripMeters;
                         });
    }

    // Determine which road-verified suggestions are bundled into the multi-stop route plan.
    // Haul mode does not silently turn auto-bundle on when the user disabled it.
    const bool haulAutoFill = (ctx.routeMode == RouteMode::Hauling) && !ctx.out.onboardHold;
    ctx.autoBundle = (ctx.planner != nullptr && ctx.planner->autoBundle);
    ctx.overpackCandidates = 0;
    ctx.overpackTripMeters = 0.0f;
    std::set<std::string> overpackCounted;
    if (ctx.planner) {
        for (const TripSuggestion& ts : ctx.uniqueCandidates) {
            if (IsPlannerKeyExcluded(ctx.planner, ts.questId, ts.cargoId) ||
                ctx.planner->excludedKeys.count(ts.key) != 0) {
                continue;
            }
            if (ctx.planner->selectedKeys.count(ts.key) ||
                ctx.planner->selectedKeys.count(ts.questId + "\n*")) {
                ctx.activeBundledKeys.insert(ts.key);
            }
        }
    }

    int trackedSlotsForBase = 0;
    if (ctx.out.tracked.hasTracked && ctx.out.tracked.onCurrentMap) {
        // Bulk Hauling preserves all tracked mission legs (including off-hub sources), so their
        // remaining pickup slots must be reserved before bulk-hub filler is bundled.
        trackedSlotsForBase = ctx.out.tracked.totalRemainingSlots;
    }
    const int baseTrackedSlots = ctx.out.tracked.occupiedSlots + trackedSlotsForBase;
    int bundledSlotsUsed = baseTrackedSlots;
    int backhaulSlotsUsed = 0;
    std::unordered_map<std::string, int> remainingHubStock;
    if (haulAutoFill && !ctx.bulkHubZoneId.empty()) {
        for (const auto& [cid, vec] : ctx.sources.all) {
            for (const LocalSource& src : vec) {
                if (!src.isCraft && !src.isStaged && src.zone &&
                    src.zone->name == ctx.bulkHubZoneId && src.stock > 0) {
                    remainingHubStock[cid] = std::max(remainingHubStock[cid], src.stock);
                }
            }
        }
    }
    for (const TripSuggestion& ts : ctx.uniqueCandidates) {
        if (!ctx.activeBundledKeys.count(ts.key)) continue;
        const int needSlots = ts.isOnboardTopUp ? ts.additionalSlots : ts.slots;
        if (ts.isBackhaul) backhaulSlotsUsed += needSlots;
        else bundledSlotsUsed += needSlots;
        if (ts.fromBulkHub && !ts.cargoId.empty()) {
            if (auto sit = remainingHubStock.find(ts.cargoId); sit != remainingHubStock.end()) {
                sit->second = std::max(0, sit->second - ts.countNeeded);
            }
        }
        if (ts.couldOverpackFull && overpackCounted.insert(ts.key).second) {
            ++ctx.overpackCandidates;
            ctx.overpackTripMeters += ts.totalTripMeters;
        }
    }

    // An authoritative campaign first trip owns the visible load; auto-fill must not add
    // cargo from another run into it. Explicitly selected keys still get their own legs.
    if (ctx.autoBundle && !ctx.campaignRouteAuthoritative) {
        const int maxBundleLegs = haulAutoFill ? 6 : 3;
        int autoAdded = static_cast<int>(ctx.activeBundledKeys.size());
        auto tryBundleCandidate = [&](const TripSuggestion& ts, bool allowSiblingFinish) -> bool {
            if (autoAdded >= maxBundleLegs) return false;
            if (ctx.activeBundledKeys.count(ts.key)) return false;
            if (IsPlannerKeyExcluded(ctx.planner, ts.questId, ts.cargoId) ||
                (ctx.planner != nullptr &&
                 ctx.planner->excludedKeys.count(ts.key) != 0)) {
                return false;
            }
            if (ts.hasLogs) return false;
            if (haulAutoFill && !ts.fromBulkHub) return false;
            if (haulAutoFill && !ts.cargoId.empty()) {
                if (auto sit = remainingHubStock.find(ts.cargoId);
                    sit != remainingHubStock.end() && sit->second < ts.countNeeded) {
                    return false;
                }
            }
            const bool goodFit =
                allowSiblingFinish || (haulAutoFill && ts.fromBulkHub) ||
                ts.badge == TripBadgeKind::Onboard || ts.badge == TripBadgeKind::GrabHere ||
                ts.badge == TripBadgeKind::SameCargo || ts.badge == TripBadgeKind::OnRoute ||
                ts.samePickupWarehouse || ts.sameDropoff || ts.isBackhaul ||
                ts.clearsTrackedDetour || ts.unlocksTrackedCargo ||
                (ts.badge == TripBadgeKind::QuickWin && ts.totalTripMeters <= 950.0f) ||
                (ts.badge == TripBadgeKind::Accept && ts.dropoffDist <= 180.0f);
            if (!goodFit) return false;
            const int needSlots = ts.isOnboardTopUp ? ts.additionalSlots : ts.slots;
            // Backhaul legs load AFTER the tracked dropoff frees slots, so check against
            // backhaulSlotsUsed rather than adding on top of outbound baseTrackedSlots!
            if (ctx.slotBudget > 0 && needSlots > 0) {
                const int used = ts.isBackhaul ? backhaulSlotsUsed : bundledSlotsUsed;
                if (used + needSlots > ctx.bundleBudget) {
                    // Only the slot cap blocks this job: with overpack it would fit and save
                    // the separate trip. Report it once so the HUD can offer Alt+O.
                    if (!ctx.allowOverpack &&
                        used + needSlots <= ctx.slotBudget + kOverpackSlotAllowance &&
                        overpackCounted.insert(ts.key).second) {
                        ++ctx.overpackCandidates;
                        ctx.overpackTripMeters += ts.totalTripMeters;
                    }
                    return false;
                }
            }
            ctx.activeBundledKeys.insert(ts.key);
            if (ts.isBackhaul) backhaulSlotsUsed += needSlots;
            else bundledSlotsUsed += needSlots;
            if (haulAutoFill && !ts.cargoId.empty()) {
                if (auto sit = remainingHubStock.find(ts.cargoId);
                    sit != remainingHubStock.end()) {
                    sit->second = std::max(0, sit->second - ts.countNeeded);
                }
            }
            if (ts.couldOverpackFull && overpackCounted.insert(ts.key).second) {
                ++ctx.overpackCandidates;
                ctx.overpackTripMeters += ts.totalTripMeters;
            }
            ++autoAdded;
            return true;
        };

        for (const TripSuggestion& ts : ctx.uniqueCandidates) {
            if (autoAdded >= maxBundleLegs) break;
            if (!tryBundleCandidate(ts, false)) continue;
            // Multi-cargo quest co-bundling: if we just bundled 1 cargo of a multi-cargo quest,
            // also grab its sibling cargo leg(s) if they fit in remaining bed slots so the whole
            // task/contract finishes in ONE trip!
            if (!haulAutoFill && !ts.completesQuest && !ts.cargoId.empty()) {
                for (const TripSuggestion& sib : ctx.uniqueCandidates) {
                    if (autoAdded >= maxBundleLegs) break;
                    if (sib.questId != ts.questId || sib.key == ts.key) continue;
                    if (sib.totalTripMeters <= 1350.0f) {
                        tryBundleCandidate(sib, true);
                    }
                }
            }
        }
    }

    for (TripSuggestion& ts : ctx.uniqueCandidates) {
        ts.selected = ctx.activeBundledKeys.count(ts.key) != 0;
    }

    // Build the 4-slot Quick Wins list in STABLE candidate rank order so toggling Alt+1..4
    // never jumps an item from slot #3 into slot #1 (which caused mis-toggles in live play).
    // Any selected candidate beyond index 3 replaces the lowest-priority unselected slot,
    // while keeping all 4 items ordered by their deterministic uniqueCandidates index.
    std::vector<size_t> qwIndices;
    qwIndices.reserve(4);
    const size_t baseN = std::min<size_t>(ctx.uniqueCandidates.size(), 4);
    for (size_t i = 0; i < baseN; ++i) qwIndices.push_back(i);
    for (size_t i = baseN; i < ctx.uniqueCandidates.size(); ++i) {
        if (!ctx.uniqueCandidates[i].selected) continue;
        // Find the last unselected slot in qwIndices to replace
        int replacePos = -1;
        for (int k = static_cast<int>(qwIndices.size()) - 1; k >= 0; --k) {
            if (!ctx.uniqueCandidates[qwIndices[static_cast<size_t>(k)]].selected) {
                replacePos = k;
                break;
            }
        }
        if (replacePos < 0) break;
        qwIndices[static_cast<size_t>(replacePos)] = i;
    }
    std::sort(qwIndices.begin(), qwIndices.end());
    for (size_t idx : qwIndices) {
        TripSuggestion copy = ctx.uniqueCandidates[idx];
        copy.rank = static_cast<int>(ctx.out.quickWins.size()) + 1;
        ctx.out.quickWins.push_back(std::move(copy));
    }

    // Backfill selected state onto LoadPlanAllocation receipts so F12 Route Builder shows
    // exact active/excluded checkboxes per destination leg.
    const bool campaignLoadActive = ctx.campaignRouteAuthoritative &&
        ctx.out.campaign.valid && ctx.out.campaign.mode == RouteMode::Hauling;
    for (LoadPlanItem& li : ctx.out.loadPlan.items) {
        for (LoadPlanAllocation& alloc : li.allocations) {
            const bool excluded =
                IsPlannerKeyExcluded(ctx.planner, alloc.questId, li.cargoId) ||
                (ctx.planner != nullptr &&
                 ctx.planner->excludedKeys.count(alloc.tripKey) != 0);
            alloc.selected =
                !excluded &&
                (alloc.isTracked || campaignLoadActive ||
                 ctx.activeBundledKeys.count(alloc.tripKey) != 0 ||
                 (ctx.planner != nullptr && ctx.planner->selectedKeys.count(alloc.tripKey) != 0));
        }
    }
}

}  // namespace

void EvaluateOpportunities(LogisticsBuildContext& ctx) {
    BuildActiveRouteCorridor(ctx);

    std::vector<TripSuggestion> tripCandidates;
    ScanOpenQuests(ctx, tripCandidates);

    BackfillTrackedCrossJobStats(ctx);
    RankNearbyItems(ctx);
    BuildWarehouseProximityAlert(ctx);
    BuildGatewayProximityAlert(ctx);
    BuildCargoDemandManifest(ctx);
    BuildBulkLoadPlan(ctx);
    SortAllOpenQuests(ctx);
    ApplySmartOnboardMode(ctx, tripCandidates);
    ApplyBulkHaulingMode(ctx, tripCandidates);
    // Horizon multi-trip plan: replace the load plan with the chosen hub's primary
    // same-map trip and materialize its stops for OptimizeRoutePlan's bulk merge.
    ApplyCampaignHaulPlanToOutput(ctx);
    ApplyCampaignRouteToOutput(ctx);
    RefineAndSelectQuickWins(ctx, tripCandidates);
}

}  // namespace logistics_detail
