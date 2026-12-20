// SPDX-License-Identifier: MIT
// Stage 3: Tracked mission resolution, multi-map filtering, stage matching, local/world/craft/
// remote-gateway sourcing, watchpoint/upgrade proximity, and after-drop next-step preview.
#include "internal.h"

#include <algorithm>
#include <cmath>

int MatchStage(const Quest& q, const std::vector<std::string>& zones,
               const ObjectiveState* active) {
    if (q.stages.empty()) return -1;
    // Ground-truth stage index read straight from SnowRunner's stagesState array when available.
    if (active && active->stageIndex >= 0 &&
        static_cast<size_t>(active->stageIndex) < q.stages.size()) {
        return active->stageIndex;
    }

    int best = -1;
    int bestScore = 0;
    for (size_t i = 0; i < q.stages.size(); ++i) {
        const QuestStage& st = q.stages[i];
        int score = 0;
        for (const std::string& z : st.zones) {
            if (std::find(zones.begin(), zones.end(), z) != zones.end()) score += 2;
        }
        if (active) {
            for (const CargoNeed& cn : active->cargos) {
                int bestMatch = 0;
                for (const StageDelivery& sd : st.deliveries) {
                    if (sd.cargo != cn.cargo) continue;
                    if (!cn.zone.empty() && sd.zone == cn.zone) bestMatch = std::max(bestMatch, 6);
                    else bestMatch = std::max(bestMatch, 3);
                }
                score += bestMatch;
            }
            for (const TruckNeed& tn : active->trucks) {
                int bestMatch = 0;
                for (const StageTruck& tr : st.trucks) {
                    if (!tn.truckId.empty() && tr.truckId == tn.truckId) {
                        bestMatch = std::max(bestMatch, 6);
                    } else if (!tn.zone.empty() && tr.zone == tn.zone) {
                        bestMatch = std::max(bestMatch, 3);
                    }
                }
                score += bestMatch;
            }
            for (const VisitNeed& vn : active->visits) {
                bool hit = false;
                for (const StageZoneRef& vr : st.visits) {
                    if (vr.zone == vn.zone) {
                        hit = true;
                        break;
                    }
                }
                if (!hit) {
                    for (const StageZoneRef& ar : st.actions) {
                        if (ar.zone == vn.zone) {
                            hit = true;
                            break;
                        }
                    }
                }
                if (hit) score += 4;
            }
            if (active->hasRepair && st.deliveries.empty() && st.trucks.empty() &&
                st.visits.empty() && st.actions.empty()) {
                score += 5;
                if (i + 1 < q.stages.size() && !active->repairs.empty()) {
                    for (const RepairNeed& rn : active->repairs) {
                        for (const StageTruck& tr : q.stages[i + 1].trucks) {
                            if (tr.truckId == rn.truckId) score += 4;
                        }
                    }
                }
            }
        }
        if (score > bestScore) {
            bestScore = score;
            best = static_cast<int>(i);
        }
    }
    return best;
}

namespace logistics_detail {

namespace {

void ScanWatchpointsAndUpgrades(LogisticsBuildContext& ctx) {
    const auto& discoveredWp = ctx.save.DiscoveredWatchpoints();
    const auto& collectedUpg = ctx.save.CollectedUpgrades();
    const std::string levelIdLower = LowerAscii(ctx.level.id);

    std::unordered_set<std::string> discoveredWpLower;
    for (const auto& [lvlKey, zset] : discoveredWp) {
        if (LowerAscii(lvlKey) != levelIdLower) continue;
        for (const std::string& zn : zset) {
            if (!zn.empty()) discoveredWpLower.insert(LowerAscii(zn));
        }
    }
    std::unordered_set<std::string> collectedUpgLower;
    for (const auto& [lvlKey, zset] : collectedUpg) {
        if (LowerAscii(lvlKey) != levelIdLower) continue;
        for (const std::string& zn : zset) {
            if (!zn.empty()) collectedUpgLower.insert(LowerAscii(zn));
        }
    }

    float bestNearbyUpgDist = 350.0f;
    float bestNearbyWpDist = 260.0f;
    for (const Zone& z : ctx.level.zones) {
        const float dx = z.x - ctx.gs.position.x;
        const float dz = z.z - ctx.gs.position.z;
        const float d = Dist2D(dx, dz);
        if (HasZoneBit(z, kZoneBitWatchpoint, "watchpoint")) {
            ++ctx.out.watchpointsTotal;
            if (discoveredWpLower.count(LowerAscii(z.name)) != 0) {
                ++ctx.out.watchpointsDone;
            } else if (ctx.gs.valid && d <= bestNearbyWpDist) {
                bestNearbyWpDist = d;
                ctx.out.hasNearbyWatchpoint = true;
                ctx.out.nearbyWatchpointLabel = ctx.strings.ZoneName(z);
                ctx.out.nearbyWatchpointX = z.x;
                ctx.out.nearbyWatchpointZ = z.z;
                ctx.out.nearbyWatchpointDist = d;
                ctx.out.nearbyWatchpointAngle = RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz);
            }
        }
        if (HasZoneBit(z, kZoneBitUpgrade, "upgrade")) {
            ++ctx.out.upgradesTotal;
            const bool collected = collectedUpgLower.count(LowerAscii(z.name)) != 0;
            if (collected) {
                ++ctx.out.upgradesDone;
            } else if (ctx.gs.valid && d <= bestNearbyUpgDist) {
                bestNearbyUpgDist = d;
                ctx.out.hasNearbyUpgrade = true;
                ctx.out.nearbyUpgradeLabel = ctx.strings.ZoneName(z);
                ctx.out.nearbyUpgradeX = z.x;
                ctx.out.nearbyUpgradeZ = z.z;
                ctx.out.nearbyUpgradeDist = d;
                ctx.out.nearbyUpgradeAngle = RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz);
            }
        }
    }
}

void PopulateTrackedCargoSource(LogisticsBuildContext& ctx, const Quest* tq,
                                const ObjectiveState* activeTracked, const Zone* preTargetZone,
                                TrackedCargoRow& row, std::set<std::string>& seenCarriedCargos,
                                std::unordered_map<std::string, int>& remainingPackedForTracked,
                                std::unordered_map<std::string, int>& remainingLooseForTracked,
                                const std::set<std::string>& trackedStageNeededCargos) {
    row.slots = ctx.strings.CargoSlots(row.cargoId);
    int totalPacked = 0, totalLoose = 0;
    if (const auto ecIt = ctx.effectiveCarried.find(row.cargoId);
        ecIt != ctx.effectiveCarried.end()) {
        totalPacked = ecIt->second.packedCount;
        totalLoose = ecIt->second.looseCount;
    }
    if (seenCarriedCargos.insert(row.cargoId).second) {
        ctx.out.tracked.totalOnTruckUnits += (totalPacked + totalLoose);
        ctx.out.tracked.totalOnTruckLoose += totalLoose;
    }
    const int rem = std::max(0, row.aim - row.cur);
    int& availPacked = remainingPackedForTracked[row.cargoId];
    int& availLoose = remainingLooseForTracked[row.cargoId];
    const int usePacked = std::min(rem, availPacked);
    availPacked -= usePacked;
    const int useLoose = std::min(rem - usePacked, availLoose);
    availLoose -= useLoose;
    row.onTruckPacked = usePacked;
    row.onTruckLoose = useLoose;
    const int toLoad = rem - (usePacked + useLoose);
    AccumulateSlotTotals(toLoad, row.slots, ctx.out.tracked.totalRemainingSlots,
                         ctx.out.tracked.hasLogs);

    const Zone* dropZ =
        !row.dropoffZoneId.empty() ? ctx.level.FindZone(row.dropoffZoneId) : preTargetZone;
    row.dropoffZoneName =
        dropZ != nullptr
            ? ctx.strings.ZoneName(*dropZ)
            : (row.dropoffZoneId.empty() ? std::string() : PrettifyName(row.dropoffZoneId));
    const LocalSource* chosen = ChooseBestSource(
        ctx, row.cargoId, dropZ != nullptr, dropZ ? dropZ->x : 0.0f, dropZ ? dropZ->z : 0.0f,
        std::max(1, toLoad), ctx.trackedPickupZones, true);

    // Check unpicked stage-spawned world cargo (spawnCargoOnStageActive / spawnCargoOnZoneActive)
    // for the active tracked stage so missions like Lost Bags show remaining spawn spots.
    std::vector<const Zone*> spawnZones;
    float bestSpawnDist = 1e30f;
    if (tq != nullptr && !tq->stages.empty()) {
        const size_t stIdx = std::min<size_t>(
            static_cast<size_t>(std::max(0, ctx.out.tracked.stageIndex)), tq->stages.size() - 1);
        const std::vector<SpawnSpotEntry> unpicked = CollectUnpickedSpawnSpots(
            ctx, tq->stages[stIdx], row.cargoId, activeTracked != nullptr, usePacked + useLoose,
            toLoad);
        for (const SpawnSpotEntry& sp : unpicked) {
            spawnZones.push_back(sp.zone);
            const float d = Dist2D(sp.zone->x - ctx.gs.position.x, sp.zone->z - ctx.gs.position.z);
            if (d < bestSpawnDist) bestSpawnDist = d;
        }
    }

    // Evaluate unified world cargo spots (live loose cargo + free pre-loaded trailers)
    // against local warehouses using road-aware total trip + sufficiency + synergy.
    const std::vector<WorldCargoSpot> worldSpots =
        spawnZones.empty() ? CollectWorldCargoSpots(ctx, row.cargoId)
                           : std::vector<WorldCargoSpot>{};
    int worldSpotsTotalUnits = 0;
    for (const WorldCargoSpot& ws : worldSpots) worldSpotsTotalUnits += ws.count;
    const WorldCargoSpot* bestWorld =
        spawnZones.empty()
            ? ChooseBestWorldSpot(ctx, worldSpots, row.cargoId, std::max(1, toLoad),
                                  dropZ != nullptr, dropZ ? dropZ->x : 0.0f,
                                  dropZ ? dropZ->z : 0.0f, ctx.trackedPickupZones,
                                  trackedStageNeededCargos, true, chosen)
            : nullptr;

    if (!spawnZones.empty() && (!chosen || !chosen->zone || bestSpawnDist < chosen->dist)) {
        const Zone* firstSpawn = nullptr;
        float firstDist = 1e30f;
        for (const Zone* sz : spawnZones) {
            const float d = Dist2D(sz->x - ctx.gs.position.x, sz->z - ctx.gs.position.z);
            if (d < firstDist) {
                firstDist = d;
                firstSpawn = sz;
            }
        }
        if (firstSpawn) {
            row.hasLocalSource = true;
            row.sourceIsCraft = false;
            row.sourceIsWorldCargo = false;
            row.sourceIsPreloadedTrailer = false;
            row.sourceZoneId = firstSpawn->name;
            row.sourceZoneName = ctx.strings.ZoneName(*firstSpawn);
            if (spawnZones.size() > 1) {
                row.sourceZoneName += " (+" + std::to_string(spawnZones.size() - 1) + ")";
            }
            row.sourceX = firstSpawn->x;
            row.sourceZ = firstSpawn->z;
            row.sourceDist = firstDist;
            row.sourceRelAngle = RelativeBearingRad(
                ctx.gs, ctx.cfg, firstSpawn->x - ctx.gs.position.x,
                firstSpawn->z - ctx.gs.position.z);
            row.sourceStock = -1;
            if (toLoad > 0) ctx.trackedPickupZones.insert(firstSpawn->name);
        }
    } else if (bestWorld != nullptr) {
        row.hasLocalSource = true;
        row.sourceIsCraft = false;
        row.sourceIsWorldCargo = true;
        row.sourceIsPreloadedTrailer = bestWorld->isPreloadedTrailer;
        row.sourceZoneId = bestWorld->zoneId;
        row.sourceZoneName = bestWorld->label;
        if (bestWorld->count < toLoad && worldSpots.size() > 1) {
            row.sourceZoneName += " (+" + std::to_string(worldSpots.size() - 1) + ")";
        }
        row.sourceX = bestWorld->x;
        row.sourceZ = bestWorld->z;
        row.sourceDist = bestWorld->dist;
        row.sourceRelAngle = bestWorld->relAngle;
        row.sourceStock =
            (bestWorld->count >= toLoad) ? bestWorld->count : worldSpotsTotalUnits;
        if (toLoad > 0) ctx.trackedPickupZones.insert(bestWorld->zoneId);
        if (worldSpotsTotalUnits < toLoad && (!chosen || !chosen->zone || chosen->isCraft)) {
            const RemoteCandidate rc = FindRemoteSource(ctx, row.cargoId);
            if (!rc.mapId.empty() && rc.unlockQuestTitle.empty()) {
                row.remoteMapName = rc.mapName;
                row.remoteZoneName = rc.zoneName;
                if (!rc.gatewayZoneName.empty()) {
                    row.hasGateway = true;
                    row.gatewayZoneId = rc.gatewayZoneId;
                    row.gatewayZoneName = rc.gatewayZoneName;
                    row.gatewayX = rc.gatewayX;
                    row.gatewayZ = rc.gatewayZ;
                    row.gatewayDist = rc.gatewayDist;
                    row.gatewayRelAngle = rc.gatewayAngle;
                }
            }
        }
    } else if (chosen && chosen->zone) {
        const int chosenStock = chosen->stock;
        if (chosen->isStaged &&
            !ReserveStagedSource(ctx, *chosen, row.cargoId,
                                 std::min(std::max(1, toLoad), chosenStock))) {
            return;  // staged stock cannot be claimed twice / not actually recoverable
        }
        row.hasLocalSource = true;
        row.sourceIsCraft = chosen->isCraft;
        row.sourceIsWorldCargo = false;
        row.sourceIsPreloadedTrailer = false;
        row.sourceIsStaged = chosen->isStaged;
        row.craftRecipeHint = chosen->craftHint;
        row.craftInputs = chosen->craftInputs;
        row.craftOutCount = chosen->craftOutCount;
        row.sourceZoneId = chosen->zone->name;
        row.sourceZoneName = chosen->zoneDisplayName;
        row.sourceX = chosen->zone->x;
        row.sourceZ = chosen->zone->z;
        row.sourceDist = chosen->dist;
        row.sourceRelAngle = chosen->relAngle;
        row.sourceStock = chosenStock;
        if (toLoad > 0) ctx.trackedPickupZones.insert(chosen->zone->name);
    } else {
        if (auto uit = ctx.sources.unlockableBy.find(row.cargoId);
            uit != ctx.sources.unlockableBy.end()) {
            row.unlockQuestTitle = uit->second;
            if (toLoad > 0) {
                if (auto qit = ctx.sources.unlockableQuestIdByCargo.find(row.cargoId);
                    qit != ctx.sources.unlockableQuestIdByCargo.end()) {
                    ctx.trackedUnlockableQuests.try_emplace(qit->second, row.cargoName);
                }
            }
        }
        const RemoteCandidate rc = FindRemoteSource(ctx, row.cargoId);
        if (!rc.mapId.empty() && rc.unlockQuestTitle.empty()) {
            row.remoteMapName = rc.mapName;
            row.remoteZoneName = rc.zoneName;
            if (!rc.gatewayZoneName.empty()) {
                row.hasGateway = true;
                row.gatewayZoneId = rc.gatewayZoneId;
                row.gatewayZoneName = rc.gatewayZoneName;
                row.gatewayX = rc.gatewayX;
                row.gatewayZ = rc.gatewayZ;
                row.gatewayDist = rc.gatewayDist;
                row.gatewayRelAngle = rc.gatewayAngle;
            } else if (row.unlockQuestTitle.empty()) {
                if (auto lgit = ctx.lockedGatewayByDest.find(rc.mapId);
                    lgit != ctx.lockedGatewayByDest.end()) {
                    row.unlockQuestTitle = lgit->second.questTitle;
                }
            }
        }
    }
}

void PopulateTrackedNonCargoRows(LogisticsBuildContext& ctx, const Quest* tq,
                                 const ObjectiveState* activeTracked) {
    // Include non-cargo Trailer / Repair / Visit objectives in the tracked Mission Ledger
    // so mixed stages (e.g., Winter Stores) and pure vehicle tasks remain visible.
    if (activeTracked) {
        for (const TruckNeed& tn : activeTracked->trucks) {
            const WorldVehicleEntry* veh = FindRegionVehicle(ctx, tn.truckId);
            TrackedCargoRow row;
            row.kind = TrackedRowKind::Trailer;
            row.truckId = tn.truckId;
            row.cargoName = FormatVehicleLabel(tn.truckId, veh);
            row.dropoffZoneId = tn.zone;
            const Zone* dz = ctx.level.FindZone(tn.zone);
            row.dropoffZoneName =
                dz ? ctx.strings.ZoneName(*dz)
                   : (tn.zone.empty() ? std::string{} : PrettifyName(tn.zone));
            row.cur = tn.delivered ? 1 : 0;
            row.aim = 1;
            row.slots = 0;
            row.completed = tn.delivered;
            if (!tn.delivered && veh) {
                if (veh->levelId.empty() || veh->levelId == ctx.level.id) {
                    row.hasLocalSource = true;
                    row.sourceZoneId = "__veh_" + tn.truckId;
                    row.sourceZoneName = row.cargoName;
                    row.sourceX = veh->x;
                    row.sourceZ = veh->z;
                    row.sourceDist = Dist2D(veh->x - ctx.gs.position.x, veh->z - ctx.gs.position.z);
                    row.sourceRelAngle = RelativeBearingRad(
                        ctx.gs, ctx.cfg, veh->x - ctx.gs.position.x, veh->z - ctx.gs.position.z);
                } else {
                    row.remoteMapName = ctx.strings.LevelName(veh->levelId);
                    const GatewayHopResult gw = FindNextGatewayToward(ctx, veh->levelId);
                    if (gw.gateway) {
                        row.hasGateway = true;
                        row.gatewayZoneName = ctx.strings.ZoneName(*gw.gateway);
                        row.gatewayX = gw.gateway->x;
                        row.gatewayZ = gw.gateway->z;
                        row.gatewayDist = Dist2D(gw.gateway->x - ctx.gs.position.x,
                                                 gw.gateway->z - ctx.gs.position.z);
                        row.gatewayRelAngle = RelativeBearingRad(
                            ctx.gs, ctx.cfg, gw.gateway->x - ctx.gs.position.x,
                            gw.gateway->z - ctx.gs.position.z);
                    }
                }
                if (IsMissionTrailerHitched(ctx, tn.truckId, veh)) {
                    row.onTruckPacked = 1;
                }
            }
            ctx.out.tracked.cargoRows.push_back(std::move(row));
        }
        for (const RepairNeed& rn : activeTracked->repairs) {
            const WorldVehicleEntry* veh = FindRegionVehicle(ctx, rn.truckId);
            TrackedCargoRow row;
            row.kind = TrackedRowKind::Repair;
            row.truckId = rn.truckId;
            row.cargoName = ((!rn.repaired && !rn.refueled)
                                 ? "Repair & Refuel "
                                 : (!rn.repaired ? "Repair " : "Refuel ")) +
                            FormatVehicleLabel(rn.truckId, veh);
            row.cur = (rn.repaired && rn.refueled) ? 1 : 0;
            row.aim = 1;
            row.slots = 0;
            row.completed = (rn.repaired && rn.refueled);
            ctx.out.tracked.cargoRows.push_back(std::move(row));
        }
        for (const VisitNeed& vn : activeTracked->visits) {
            TrackedCargoRow row;
            row.kind = TrackedRowKind::Visit;
            row.cargoName = "Visit " + ctx.strings.ZoneIdName(vn.zone);
            row.dropoffZoneId = vn.zone;
            if (const Zone* vz = ctx.level.FindZone(vn.zone)) {
                row.dropoffZoneName = ctx.strings.ZoneName(*vz);
            } else {
                row.dropoffZoneName = PrettifyName(vn.zone);
            }
            row.cur = vn.visited ? 1 : 0;
            row.aim = 1;
            row.slots = 0;
            row.completed = vn.visited;
            ctx.out.tracked.cargoRows.push_back(std::move(row));
        }
    } else if (tq && !tq->stages.empty()) {
        const QuestStage& st = tq->stages[ctx.out.tracked.stageIndex];
        for (const StageTruck& tr : st.trucks) {
            if (!tr.map.empty() && tr.map != ctx.level.id) continue;
            const WorldVehicleEntry* veh = FindRegionVehicle(ctx, tr.truckId);
            TrackedCargoRow row;
            row.kind = TrackedRowKind::Trailer;
            row.truckId = tr.truckId;
            row.cargoName = FormatVehicleLabel(tr.truckId, veh);
            row.dropoffZoneId = tr.zone;
            const Zone* dz = ctx.level.FindZone(tr.zone);
            row.dropoffZoneName =
                dz ? ctx.strings.ZoneName(*dz)
                   : (tr.zone.empty() ? std::string{} : PrettifyName(tr.zone));
            row.aim = 1;
            ctx.out.tracked.cargoRows.push_back(std::move(row));
        }
        for (const StageTruck& rp : st.repairs) {
            if (!rp.map.empty() && rp.map != ctx.level.id) continue;
            const WorldVehicleEntry* veh = FindRegionVehicle(ctx, rp.truckId);
            TrackedCargoRow row;
            row.kind = TrackedRowKind::Repair;
            row.truckId = rp.truckId;
            row.cargoName = "Repair & Refuel " + FormatVehicleLabel(rp.truckId, veh);
            row.aim = 1;
            ctx.out.tracked.cargoRows.push_back(std::move(row));
        }
    }
}

void ResolveTrackedTargetAnchor(LogisticsBuildContext& ctx, const Zone* preTargetZone,
                                const ObjectiveState* activeTracked) {
    if (!ctx.out.tracked.onCurrentMap) return;
    if (preTargetZone) {
        const float bestDist =
            Dist2D(preTargetZone->x - ctx.gs.position.x, preTargetZone->z - ctx.gs.position.z);
        ctx.out.tracked.hasTargetZone = true;
        ctx.out.tracked.targetZoneId = preTargetZone->name;
        ctx.out.tracked.targetZoneName = ctx.strings.ZoneName(*preTargetZone);
        ctx.out.tracked.targetX = preTargetZone->x;
        ctx.out.tracked.targetZ = preTargetZone->z;
        ctx.out.tracked.targetDist = bestDist;
        ctx.out.tracked.targetRelAngle = RelativeBearingRad(
            ctx.gs, ctx.cfg, preTargetZone->x - ctx.gs.position.x,
            preTargetZone->z - ctx.gs.position.z);
        ctx.trackedTargetX = preTargetZone->x;
        ctx.trackedTargetZ = preTargetZone->z;
        ctx.haveTrackedTarget = true;
    } else if (activeTracked && !activeTracked->repairs.empty()) {
        // Tracked repair/refuel stage has no zone in SnowRunner; anchor directly at the
        // broken vehicle's world coordinates from trucks.json.
        for (const RepairNeed& rn : activeTracked->repairs) {
            if (rn.repaired && rn.refueled) continue;
            const WorldVehicleEntry* veh = FindWorldVehicle(ctx, rn.truckId);
            if (!veh) continue;
            const float dx = veh->x - ctx.gs.position.x;
            const float dz = veh->z - ctx.gs.position.z;
            const std::string vLabel = FormatVehicleLabel(rn.truckId, veh);
            const char* verb = (!rn.repaired && !rn.refueled)
                                   ? "Repair & Refuel "
                                   : (!rn.repaired ? "Repair " : "Refuel ");
            ctx.out.tracked.hasTargetZone = true;
            ctx.out.tracked.targetZoneId = "__repair_" + rn.truckId;
            ctx.out.tracked.targetZoneName = std::string(verb) + vLabel;
            ctx.out.tracked.targetX = veh->x;
            ctx.out.tracked.targetZ = veh->z;
            ctx.out.tracked.targetDist = Dist2D(dx, dz);
            ctx.out.tracked.targetRelAngle = RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz);
            ctx.trackedTargetX = veh->x;
            ctx.trackedTargetZ = veh->z;
            ctx.haveTrackedTarget = true;
            break;
        }
    }
}

void EvaluateStageReadiness(LogisticsBuildContext& ctx) {
    // "Ready to deliver": every remaining unit of a job's current stage is already on the
    // truck, so the next action is a drop-off instead of another pickup.
    auto stageNeeds = [&](const ObjectiveState& o, std::unordered_map<std::string, int>& need) {
        need.clear();
        std::set<int> seenAct;
        for (const CargoNeed& c : o.cargos) {
            if (!c.map.empty() && c.map != ctx.level.id) continue;
            if (c.actionId > 0 && !seenAct.insert(c.actionId).second) continue;
            const int rem = std::max(0, c.aim - c.cur);
            if (rem > 0) need[c.cargo] += rem;
        }
        return !need.empty();
    };
    auto isReady = [&](const ObjectiveState& o, std::unordered_map<std::string, int>& need) {
        if (!stageNeeds(o, need)) return false;
        // A stage is only fully ready-to-deliver if it has no remaining local truck
        // recoveries, visits, or repairs blocking stage completion.
        for (const TruckNeed& tn : o.trucks) {
            if (!tn.delivered && (tn.map.empty() || tn.map == ctx.level.id)) return false;
        }
        for (const VisitNeed& vn : o.visits) {
            if (!vn.visited && (vn.map.empty() || vn.map == ctx.level.id)) return false;
        }
        for (const RepairNeed& rn : o.repairs) {
            if (!rn.repaired || !rn.refueled) return false;
        }
        if (o.hasRepair && o.repairs.empty()) return false;
        for (const auto& [cid, n] : need) {
            if (GetEffectiveCarried(ctx, cid) < n) return false;
        }
        return true;
    };

    std::unordered_map<std::string, int> need;
    if (!ctx.save.tracked.empty()) {
        if (auto it = ctx.activeById.find(ctx.save.tracked); it != ctx.activeById.end()) {
            if (isReady(*it->second, need)) {
                ctx.out.tracked.readyNow = true;
                const Zone* rz = nullptr;
                for (const CargoNeed& c : it->second->cargos) {
                    if (!c.map.empty() && c.map != ctx.level.id) continue;
                    if (c.aim <= c.cur) continue;
                    rz = ctx.level.FindZone(c.zone);
                    if (rz != nullptr) break;
                }
                if (rz != nullptr) {
                    ctx.out.tracked.readyZoneName = ctx.strings.ZoneName(*rz);
                    ctx.out.tracked.readyDist =
                        Dist2D(rz->x - ctx.gs.position.x, rz->z - ctx.gs.position.z);
                } else if (ctx.out.tracked.hasTargetZone) {
                    ctx.out.tracked.readyZoneName = ctx.out.tracked.targetZoneName;
                    ctx.out.tracked.readyDist = ctx.out.tracked.targetDist;
                }
            }
        }
    }
    for (const ObjectiveState& o : ctx.save.active) {
        if (o.finished || ctx.save.IsTrackedQuest(o.id) || ctx.save.HasFinishedQuest(o.id)) {
            continue;
        }
        if (isReady(o, need)) ++ctx.out.otherReadyJobs;
    }
}

void SeedTrackedDemandAndSurplus(LogisticsBuildContext& ctx) {
    for (const auto& [cid, cc] : ctx.effectiveCarried) {
        if (cc.total() > 0) ctx.surplusCarriedForOnboard[cid] = cc.total();
    }
    if (ctx.out.tracked.hasTracked && ctx.out.tracked.onCurrentMap) {
        for (const TrackedCargoRow& r : ctx.out.tracked.cargoRows) {
            if (r.kind != TrackedRowKind::Cargo) continue;
            const int rem = std::max(0, r.aim - r.cur);
            if (rem <= 0) continue;
            auto& d = ctx.demandMap[r.cargoId];
            d.cargoName = r.cargoName;
            d.totalNeeded += rem;
            d.trackedNeeded += rem;
            d.jobs.insert(ctx.out.tracked.questId);
            if (auto sit = ctx.surplusCarriedForOnboard.find(r.cargoId);
                sit != ctx.surplusCarriedForOnboard.end()) {
                sit->second = std::max(0, sit->second - rem);
            }
        }
    }
}

void FillAfterDropNextStopPreview(const LogisticsBuildContext& ctx, const RouteStop& finalStop,
                                  const RouteStop& nextQueuedStop,
                                  MapLogistics::AfterDropPreview& preview) {
    preview.valid = true;
    preview.isNextStage = false;
    preview.hasNextPos = true;
    preview.nextX = nextQueuedStop.x;
    preview.nextZ = nextQueuedStop.z;
    preview.distFromDropMeters = Dist2D(nextQueuedStop.x - finalStop.x,
                                        nextQueuedStop.z - finalStop.z);
    preview.nextRelAngle = RelativeBearingRad(ctx.gs, ctx.cfg, preview.nextX - ctx.gs.position.x,
                                              preview.nextZ - ctx.gs.position.z);
    std::string itemLbl;
    if (!nextQueuedStop.items.empty()) {
        const RouteStopItem& ni = nextQueuedStop.items.front();
        preview.questId = ni.questId;
        if (!ni.cargoName.empty()) {
            itemLbl = ni.cargoName;
            if (ni.count > 1) itemLbl += " x" + std::to_string(ni.count);
        } else if (!ni.questTitle.empty()) {
            itemLbl = ShortenUtf8(ni.questTitle, 22);
        }
    }
    if (nextQueuedStop.isGateway) {
        preview.summary = "GATEWAY -> " + ShortenUtf8(nextQueuedStop.zoneName, 20) +
                          (itemLbl.empty() ? std::string{} : (" (" + itemLbl + ")"));
    } else if (nextQueuedStop.isCraft) {
        preview.summary = "CRAFT " + (itemLbl.empty() ? std::string("cargo") : itemLbl) + " @ " +
                          ShortenUtf8(nextQueuedStop.zoneName, 18);
    } else if (nextQueuedStop.kind == RouteStopKind::Pickup) {
        preview.summary = "PICKUP " + (itemLbl.empty() ? std::string("cargo") : itemLbl) + " @ " +
                          ShortenUtf8(nextQueuedStop.zoneName, 18);
    } else if (nextQueuedStop.kind == RouteStopKind::Dropoff) {
        preview.summary = "DELIVER " + (itemLbl.empty() ? std::string("cargo") : itemLbl) + " @ " +
                          ShortenUtf8(nextQueuedStop.zoneName, 18);
    } else if (nextQueuedStop.kind == RouteStopKind::Accept) {
        preview.summary =
            "ACCEPT " + (itemLbl.empty() ? ShortenUtf8(nextQueuedStop.zoneName, 22) : itemLbl);
    } else {
        preview.summary = "VISIT " + ShortenUtf8(nextQueuedStop.zoneName, 22);
    }
}

void FillAfterDropNextStagePreview(const LogisticsBuildContext& ctx, const RouteStop& finalStop,
                                   const Quest& fq, int curStageIdx,
                                   MapLogistics::AfterDropPreview& preview) {
    const QuestStage& nextSt = fq.stages[static_cast<size_t>(curStageIdx + 1)];
    preview.isNextStage = true;
    preview.questId = fq.id;
    if (!nextSt.deliveries.empty()) {
        const StageDelivery& sd = nextSt.deliveries.front();
        std::string cargoLbl = ctx.strings.CargoName(sd.cargo);
        if (sd.count > 1) cargoLbl += " x" + std::to_string(sd.count);
        if (nextSt.deliveries.size() > 1) {
            cargoLbl += " +" + std::to_string(nextSt.deliveries.size() - 1);
        }
        if (!sd.map.empty() && sd.map != ctx.level.id) {
            preview.summary =
                "NEXT STAGE: " + cargoLbl + " (" + ctx.strings.LevelName(sd.map) + ")";
            preview.valid = true;
        } else {
            const LocalSource* bestSrc = nullptr;
            float bestSrcDist = 1e30f;
            if (const auto sit = ctx.sources.all.find(sd.cargo); sit != ctx.sources.all.end()) {
                for (const LocalSource& ls : sit->second) {
                    if (!ls.zone || ls.stock == 0) continue;
                    const float d = Dist2D(ls.zone->x - finalStop.x, ls.zone->z - finalStop.z);
                    if (d < bestSrcDist) {
                        bestSrcDist = d;
                        bestSrc = &ls;
                    }
                }
            }
            if (bestSrc && bestSrc->zone) {
                preview.hasNextPos = true;
                preview.nextX = bestSrc->zone->x;
                preview.nextZ = bestSrc->zone->z;
                preview.distFromDropMeters = bestSrcDist;
                preview.nextRelAngle = RelativeBearingRad(
                    ctx.gs, ctx.cfg, preview.nextX - ctx.gs.position.x,
                    preview.nextZ - ctx.gs.position.z);
                preview.summary = "NEXT STAGE: " + cargoLbl + " @ " +
                                  ShortenUtf8(bestSrc->zoneDisplayName, 18);
            } else if (const Zone* dz = ctx.level.FindZone(sd.zone)) {
                preview.hasNextPos = true;
                preview.nextX = dz->x;
                preview.nextZ = dz->z;
                preview.distFromDropMeters = Dist2D(dz->x - finalStop.x, dz->z - finalStop.z);
                preview.nextRelAngle = RelativeBearingRad(
                    ctx.gs, ctx.cfg, preview.nextX - ctx.gs.position.x,
                    preview.nextZ - ctx.gs.position.z);
                preview.summary =
                    "NEXT STAGE: " + cargoLbl + " -> " + ShortenUtf8(ctx.strings.ZoneName(*dz), 18);
            } else {
                preview.summary = "NEXT STAGE: " + cargoLbl;
            }
            preview.valid = true;
        }
    } else if (!nextSt.trucks.empty()) {
        const StageTruck& tr = nextSt.trucks.front();
        preview.summary = "NEXT STAGE: Deliver vehicle";
        if (const Zone* dz = ctx.level.FindZone(tr.zone)) {
            preview.hasNextPos = true;
            preview.nextX = dz->x;
            preview.nextZ = dz->z;
            preview.distFromDropMeters = Dist2D(dz->x - finalStop.x, dz->z - finalStop.z);
            preview.nextRelAngle = RelativeBearingRad(
                ctx.gs, ctx.cfg, preview.nextX - ctx.gs.position.x,
                preview.nextZ - ctx.gs.position.z);
            preview.summary += " -> " + ShortenUtf8(ctx.strings.ZoneName(*dz), 18);
        }
        preview.valid = true;
    } else if (!nextSt.repairs.empty()) {
        preview.summary = "NEXT STAGE: Repair & refuel vehicle";
        preview.valid = true;
    } else if (!nextSt.visits.empty() || !nextSt.actions.empty()) {
        const StageZoneRef& ref =
            !nextSt.visits.empty() ? nextSt.visits.front() : nextSt.actions.front();
        if (const Zone* vz = ctx.level.FindZone(ref.zone)) {
            preview.hasNextPos = true;
            preview.nextX = vz->x;
            preview.nextZ = vz->z;
            preview.distFromDropMeters = Dist2D(vz->x - finalStop.x, vz->z - finalStop.z);
            preview.nextRelAngle = RelativeBearingRad(
                ctx.gs, ctx.cfg, preview.nextX - ctx.gs.position.x,
                preview.nextZ - ctx.gs.position.z);
            preview.summary = "NEXT STAGE: Visit " + ShortenUtf8(ctx.strings.ZoneName(*vz), 20);
        } else {
            preview.summary = "NEXT STAGE: Visit " + ShortenUtf8(PrettifyName(ref.zone), 20);
        }
        preview.valid = true;
    } else if (!nextSt.desc.empty()) {
        preview.summary = "NEXT STAGE: " + ShortenUtf8(nextSt.desc, 30);
        preview.valid = true;
    }
}

void FillAfterDropBackhaulPreview(const LogisticsBuildContext& ctx, const RouteStop& finalStop,
                                  const std::string& finishingQid,
                                  MapLogistics::AfterDropPreview& preview) {
    const std::vector<TripSuggestion>& backhaulPool =
        !ctx.postUnloadCandidates.empty() ? ctx.postUnloadCandidates : ctx.uniqueCandidates;
    if (backhaulPool.empty()) return;

    std::set<std::string> finishingIds;
    if (!finishingQid.empty()) finishingIds.insert(finishingQid);
    for (const RouteStopItem& it : finalStop.items) {
        if (!it.questId.empty()) finishingIds.insert(it.questId);
    }
    const TripSuggestion* bestCand = nullptr;
    float bestScore = 1e30f;
    float bestNextX = 0.0f;
    float bestNextZ = 0.0f;
    float bestDistFromDrop = 0.0f;
    for (const TripSuggestion& ts : backhaulPool) {
        if (finishingIds.count(ts.questId) != 0) continue;
        const bool usePickup = ts.hasPickup && ts.badge != TripBadgeKind::Accept;
        const float nx = usePickup ? ts.pickupX : ts.dropoffX;
        const float nz = usePickup ? ts.pickupZ : ts.dropoffZ;
        const float dDrop = Dist2D(nx - finalStop.x, nz - finalStop.z);
        float score = dDrop;
        if (!ts.hasLogs) score -= 220.0f;
        if (!ts.infraTag.empty()) score -= 140.0f;
        if (ctx.slotBudget > 0 && ts.slots > ctx.slotBudget) score += 180.0f;
        if (score < bestScore) {
            bestScore = score;
            bestCand = &ts;
            bestNextX = nx;
            bestNextZ = nz;
            bestDistFromDrop = dDrop;
        }
    }
    if (bestCand == nullptr) return;

    preview.valid = true;
    preview.isNextStage = false;
    preview.questId = bestCand->questId;
    preview.hasNextPos = true;
    preview.nextX = bestNextX;
    preview.nextZ = bestNextZ;
    preview.distFromDropMeters = bestDistFromDrop;
    preview.nextRelAngle = RelativeBearingRad(ctx.gs, ctx.cfg, bestNextX - ctx.gs.position.x,
                                              bestNextZ - ctx.gs.position.z);
    if (bestCand->badge == TripBadgeKind::Accept) {
        preview.summary = "ACCEPT " + ShortenUtf8(bestCand->questTitle, 24);
    } else if (bestCand->hasPickup && !bestCand->cargoName.empty()) {
        std::string cLbl = bestCand->cargoName;
        if (bestCand->countNeeded > 1) {
            cLbl += " x" + std::to_string(bestCand->countNeeded);
        }
        preview.summary = "PICKUP " + cLbl + " @ " + ShortenUtf8(bestCand->pickupZoneName, 18);
    } else {
        preview.summary = ShortenUtf8(bestCand->questTitle, 20) + " @ " +
                          ShortenUtf8(bestCand->dropoffZoneName, 18);
    }
}

}  // namespace

void SolveTrackedMission(LogisticsBuildContext& ctx) {
    ScanWatchpointsAndUpgrades(ctx);

    if (ctx.save.valid && !ctx.save.tracked.empty()) {
        ctx.out.tracked.hasTracked = true;
        ctx.out.tracked.questId = ctx.save.tracked;
        const Quest* tq = ctx.level.FindQuest(ctx.save.tracked);
        ctx.out.tracked.title = ctx.strings.QuestName(ctx.save.tracked, tq ? tq->name : std::string{});
        ctx.out.tracked.kind = tq ? tq->kind : std::string{};
        ctx.out.tracked.infraTag = tq ? tq->infraTag : std::string{};
        const ObjectiveState* activeTracked = nullptr;
        if (auto it = ctx.activeById.find(ctx.save.tracked); it != ctx.activeById.end()) {
            activeTracked = it->second;
        }
        std::string resolvedMap = ctx.save.trackedMap;
        if (!ctx.save.tracked.empty() && ctx.save.trackedMaps.count(ctx.level.id)) {
            resolvedMap = ctx.level.id;
        }
        if (resolvedMap.empty() && activeTracked) resolvedMap = activeTracked->map;
        if (resolvedMap.empty() && tq) resolvedMap = ctx.level.id;
        ctx.out.tracked.mapId = resolvedMap;
        ctx.out.tracked.mapName =
            resolvedMap.empty() ? std::string{} : ctx.strings.LevelName(resolvedMap);
        ctx.out.tracked.onCurrentMap = !resolvedMap.empty() && resolvedMap == ctx.level.id;

        if (tq) {
            ctx.out.tracked.stageCount = static_cast<int>(tq->stages.size());
            const int match = MatchStage(*tq, ctx.save.trackedZones, activeTracked);
            if (match >= 0) ctx.out.tracked.stageIndex = match;
            else if (!tq->stages.empty()) ctx.out.tracked.stageIndex = 0;

            ctx.out.tracked.blockersTotal = static_cast<int>(tq->blockers.size());
            for (const std::string& b : tq->blockers) {
                if (ctx.save.HasFinishedQuest(b)) ++ctx.out.tracked.blockersDone;
            }
            if (!tq->stages.empty()) {
                ctx.out.tracked.stageZoneIds = tq->stages[ctx.out.tracked.stageIndex].zones;
            }
        } else {
            ctx.out.tracked.stageZoneIds = ctx.save.trackedZones;
        }

        // Resolve tracked target zone early so multi-warehouse source selection can optimize
        // player -> warehouse -> dropoff instead of only player -> warehouse.
        const Zone* preTargetZone = nullptr;
        if (ctx.out.tracked.onCurrentMap) {
            float preBestDist = 1e30f;
            const auto considerPre = [&](const std::string& zn) {
                const Zone* z = ctx.level.FindZone(zn);
                if (!z) return;
                const float d = Dist2D(z->x - ctx.gs.position.x, z->z - ctx.gs.position.z);
                if (d < preBestDist) {
                    preBestDist = d;
                    preTargetZone = z;
                }
            };
            for (const std::string& zn : ctx.save.trackedZones) considerPre(zn);
            if (!preTargetZone) {
                for (const std::string& zn : ctx.out.tracked.stageZoneIds) considerPre(zn);
            }
        }

        std::set<std::string> seenCarriedCargos;
        std::unordered_map<std::string, int> remainingPackedForTracked;
        std::unordered_map<std::string, int> remainingLooseForTracked;
        for (const auto& [cid, cc] : ctx.effectiveCarried) {
            if (cc.packedCount > 0) remainingPackedForTracked[cid] = cc.packedCount;
            if (cc.looseCount > 0) remainingLooseForTracked[cid] = cc.looseCount;
        }

        // Pre-collect all needed cargo IDs for the tracked stage so multi-cargo trailer
        // synergy is order-independent across rows.
        std::set<std::string> trackedStageNeededCargos;
        if (activeTracked && !activeTracked->cargos.empty()) {
            for (const CargoNeed& cn : activeTracked->cargos) {
                if (ctx.out.tracked.onCurrentMap && !cn.map.empty() && cn.map != ctx.level.id) {
                    continue;
                }
                if (cn.cur < cn.aim) trackedStageNeededCargos.insert(cn.cargo);
            }
        } else if (tq && !tq->stages.empty()) {
            for (const StageDelivery& sd : tq->stages[ctx.out.tracked.stageIndex].deliveries) {
                if (ctx.out.tracked.onCurrentMap && !sd.map.empty() && sd.map != ctx.level.id) {
                    continue;
                }
                if (sd.count > 0) trackedStageNeededCargos.insert(sd.cargo);
            }
        }

        if (activeTracked && !activeTracked->cargos.empty()) {
            // For multi-map contracts active on this map, filter out foreign-map cargo rows
            // so they don't inflate local slot counts or get routed to a local fallback zone.
            bool filterToCurrentMap = false;
            if (ctx.out.tracked.onCurrentMap) {
                for (const CargoNeed& cn : activeTracked->cargos) {
                    if (cn.map.empty() || cn.map == ctx.level.id) {
                        filterToCurrentMap = true;
                        break;
                    }
                }
            }
            // Resolve nearest valid dropoff zone on this map per actionId so multi-zone
            // actions preserve their exact dropoff target instead of collapsing by cargoId.
            std::unordered_map<int, const Zone*> bestZoneByAction;
            for (const CargoNeed& cn : activeTracked->cargos) {
                if (filterToCurrentMap && !cn.map.empty() && cn.map != ctx.level.id) continue;
                if (cn.actionId <= 0) continue;
                if (const Zone* z = ctx.level.FindZone(cn.zone)) {
                    auto it = bestZoneByAction.find(cn.actionId);
                    if (it == bestZoneByAction.end() ||
                        Dist2D(z->x - ctx.gs.position.x, z->z - ctx.gs.position.z) <
                            Dist2D(it->second->x - ctx.gs.position.x,
                                   it->second->z - ctx.gs.position.z)) {
                        bestZoneByAction[cn.actionId] = z;
                    }
                }
            }
            std::set<int> seenAction;
            for (const CargoNeed& cn : activeTracked->cargos) {
                if (filterToCurrentMap && !cn.map.empty() && cn.map != ctx.level.id) continue;
                if (cn.actionId > 0 && !seenAction.insert(cn.actionId).second) continue;
                if (cn.cur < cn.aim) ctx.trackedCargos.insert(cn.cargo);
                TrackedCargoRow row;
                row.cargoId = cn.cargo;
                row.actionId = cn.actionId;
                row.cargoName = ctx.strings.CargoName(cn.cargo);
                if (cn.actionId > 0) {
                    if (auto zit = bestZoneByAction.find(cn.actionId);
                        zit != bestZoneByAction.end() && zit->second) {
                        row.dropoffZoneId = zit->second->name;
                    }
                } else if (const Zone* z = ctx.level.FindZone(cn.zone)) {
                    row.dropoffZoneId = z->name;
                }
                row.cur = cn.cur;
                row.aim = cn.aim;
                PopulateTrackedCargoSource(ctx, tq, activeTracked, preTargetZone, row,
                                           seenCarriedCargos, remainingPackedForTracked,
                                           remainingLooseForTracked, trackedStageNeededCargos);
                ctx.out.tracked.cargoRows.push_back(std::move(row));
            }
        } else if (tq && !tq->stages.empty()) {
            const QuestStage& st = tq->stages[ctx.out.tracked.stageIndex];
            bool filterToCurrentMap = false;
            if (ctx.out.tracked.onCurrentMap) {
                for (const StageDelivery& sd : st.deliveries) {
                    if (sd.map.empty() || sd.map == ctx.level.id) {
                        filterToCurrentMap = true;
                        break;
                    }
                }
            }
            for (const StageDelivery& sd : st.deliveries) {
                if (filterToCurrentMap && !sd.map.empty() && sd.map != ctx.level.id) continue;
                ctx.trackedCargos.insert(sd.cargo);
                TrackedCargoRow row;
                row.cargoId = sd.cargo;
                row.cargoName = ctx.strings.CargoName(sd.cargo);
                if (const Zone* z = ctx.level.FindZone(sd.zone)) {
                    row.dropoffZoneId = z->name;
                }
                row.cur = 0;
                row.aim = sd.count;
                PopulateTrackedCargoSource(ctx, tq, activeTracked, preTargetZone, row,
                                           seenCarriedCargos, remainingPackedForTracked,
                                           remainingLooseForTracked, trackedStageNeededCargos);
                ctx.out.tracked.cargoRows.push_back(std::move(row));
            }
        }

        PopulateTrackedNonCargoRows(ctx, tq, activeTracked);
        if (ctx.out.tracked.cargoRows.empty() && !ctx.save.trackedProgress.empty()) {
            ctx.out.tracked.fallbackSummary = ctx.save.trackedProgress;
        }
        ResolveTrackedTargetAnchor(ctx, preTargetZone, activeTracked);
    }

    EvaluateStageReadiness(ctx);
    SeedTrackedDemandAndSurplus(ctx);
}

void BuildAfterDropPreview(LogisticsBuildContext& ctx) {
    // Contextual "After Drop" Seamless Next-Step Preview:
    // Precomputed whenever the active stop is a Dropoff (or final Visit), and displayed
    // by the HUD strictly within <=95m of the dropoff so it stays invisible on the road.
    if (!ctx.out.route.active || !ctx.gs.valid || ctx.out.route.activeStopIndex < 0 ||
        ctx.out.route.activeStopIndex >= static_cast<int>(ctx.out.route.stops.size())) {
        return;
    }

    int remainingUncompleted = 0;
    const RouteStop* nextQueuedStop = nullptr;
    for (size_t i = static_cast<size_t>(ctx.out.route.activeStopIndex);
         i < ctx.out.route.stops.size(); ++i) {
        if (ctx.out.route.stops[i].completed) continue;
        ++remainingUncompleted;
        if (remainingUncompleted == 2) nextQueuedStop = &ctx.out.route.stops[i];
    }

    const RouteStop& finalStop =
        ctx.out.route.stops[static_cast<size_t>(ctx.out.route.activeStopIndex)];
    const bool canPreviewAfterDrop =
        (finalStop.kind == RouteStopKind::Dropoff) ||
        (remainingUncompleted == 1 && finalStop.kind == RouteStopKind::Visit);
    if (!canPreviewAfterDrop) return;

    MapLogistics::AfterDropPreview preview;
    preview.dropX = finalStop.x;
    preview.dropZ = finalStop.z;
    preview.dropDistMeters = Dist2D(finalStop.x - ctx.gs.position.x,
                                    finalStop.z - ctx.gs.position.z);

    // Priority 0: If a follow-up stop (e.g. auto-bundled backhaul pickup or
    // second dropoff) is already queued right after this dropoff, preview it!
    if (nextQueuedStop != nullptr) {
        FillAfterDropNextStopPreview(ctx, finalStop, *nextQueuedStop, preview);
    }

    // Priority 1: Next stage of a multi-stage contract/task finishing this stage
    std::string finishingQid;
    int curStageIdx = -1;
    for (const RouteStopItem& it : finalStop.items) {
        if (!it.questId.empty()) {
            finishingQid = it.questId;
            if (it.stageIndex >= 0) curStageIdx = it.stageIndex;
            if (it.isTracked) break;
        }
    }
    if (finishingQid.empty() && ctx.out.tracked.hasTracked) {
        finishingQid = ctx.out.tracked.questId;
    }
    if (curStageIdx < 0 && ctx.out.tracked.hasTracked &&
        finishingQid == ctx.out.tracked.questId) {
        curStageIdx = ctx.out.tracked.stageIndex;
    }
    if (!preview.valid) {
        if (const Quest* fq = finishingQid.empty() ? nullptr : ctx.level.FindQuest(finishingQid);
            fq != nullptr && curStageIdx >= 0 &&
            static_cast<size_t>(curStageIdx + 1) < fq->stages.size()) {
            FillAfterDropNextStagePreview(ctx, finalStop, *fq, curStageIdx, preview);
        }
    }

    // Priority 2: Nearest backhaul / next actionable job anchored at the dropoff
    if (!preview.valid) {
        FillAfterDropBackhaulPreview(ctx, finalStop, finishingQid, preview);
    }

    if (preview.valid) {
        ctx.out.afterDrop = std::move(preview);
    }
}

}  // namespace logistics_detail
