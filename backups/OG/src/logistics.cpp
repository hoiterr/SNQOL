// SPDX-License-Identifier: MIT
#include "logistics.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>

namespace {

constexpr float kDegToRad = 0.01745329252f;

bool HasType(const Zone& z, const char* type) {
    return std::find(z.types.begin(), z.types.end(), type) != z.types.end();
}

float Dist2D(float dx, float dz) { return std::sqrt(dx * dx + dz * dz); }

bool QuestBlocked(const Quest& q, const SaveState& save) {
    for (const std::string& b : q.blockers) {
        if (!save.finished.count(b)) return true;
    }
    return false;
}

struct LocalSource {
    const Zone* zone = nullptr;
    bool isCraft = false;
    int stock = -1;
    float dist = 1e30f;
    float relAngle = 0.0f;
    std::string craftHint;
};

struct EffectiveLevelSources {
    std::unordered_map<std::string, LocalSource> best;
    std::set<std::string> availableCargos;
    std::unordered_map<std::string, std::string> unlockableBy;  // cargoId -> questTitle
    std::unordered_map<std::string, std::vector<ZoneCargo>> dynamicZoneLoads;
    std::unordered_map<std::string, std::vector<CraftRecipe>> dynamicZoneCrafts;
};

int LookupZoneStock(const SaveState& save, const std::string& levelId, const std::string& zoneName,
                    const std::string& cargoId, int defaultCount) {
    const std::string key = levelId + " || " + zoneName;
    if (const auto it = save.cargoStock.find(key); it != save.cargoStock.end()) {
        if (const auto cit = it->second.find(cargoId); cit != it->second.end()) {
            return cit->second;
        }
    }
    return defaultCount;
}

std::string FormatCraftHint(const CraftRecipe& cr, const StringTable& strings) {
    std::string out;
    for (size_t i = 0; i < cr.inputs.size(); ++i) {
        if (i > 0) out += " + ";
        out += std::to_string(cr.inputs[i].count) + "x " + strings.CargoName(cr.inputs[i].cargo);
    }
    return out.empty() ? std::string{} : ("needs " + out);
}

EffectiveLevelSources IndexLevelSources(const LevelInfo& level, const GameState& gs,
                                        const SaveState& save, const Config& cfg,
                                        const StringTable& strings, bool usePlayerOrigin) {
    EffectiveLevelSources res;

    // Collect unlocked zone loads/crafts from finished quests + unlockable hints from unfinished quests
    for (const Quest& q : level.quests) {
        if (q.unlocks.empty()) continue;
        const bool finished = save.finished.count(q.id) != 0;
        if (finished) {
            for (const QuestUnlock& u : q.unlocks) {
                if (!u.map.empty() && u.map != level.id) continue;
                if (u.zone.empty()) continue;
                auto& dloads = res.dynamicZoneLoads[u.zone];
                dloads.insert(dloads.end(), u.loads.begin(), u.loads.end());
                auto& dcrafts = res.dynamicZoneCrafts[u.zone];
                dcrafts.insert(dcrafts.end(), u.crafts.begin(), u.crafts.end());
            }
        } else if (!QuestBlocked(q, save)) {
            const std::string qTitle = strings.QuestName(q.id, q.name);
            for (const QuestUnlock& u : q.unlocks) {
                if (!u.map.empty() && u.map != level.id) continue;
                for (const ZoneCargo& ld : u.loads) {
                    res.unlockableBy.try_emplace(ld.cargo, qTitle);
                }
                for (const CraftRecipe& cr : u.crafts) {
                    res.unlockableBy.try_emplace(cr.output, qTitle);
                }
            }
        }
    }

    for (const Zone& z : level.zones) {
        const float dx = usePlayerOrigin ? (z.x - gs.position.x) : 0.0f;
        const float dz = usePlayerOrigin ? (z.z - gs.position.z) : 0.0f;
        const float d = usePlayerOrigin ? Dist2D(dx, dz) : 0.0f;
        const float ang = usePlayerOrigin ? RelativeBearingRad(gs, cfg, dx, dz) : 0.0f;

        auto addLoad = [&](const ZoneCargo& ld) {
            const int stock = LookupZoneStock(save, level.id, z.name, ld.cargo, ld.count);
            if (stock == 0) return;  // depleted warehouse
            res.availableCargos.insert(ld.cargo);
            auto it = res.best.find(ld.cargo);
            if (it == res.best.end() || it->second.isCraft || d < it->second.dist) {
                res.best[ld.cargo] = LocalSource{&z, false, stock, d, ang, {}};
            }
        };
        auto addCraft = [&](const CraftRecipe& cr) {
            res.availableCargos.insert(cr.output);
            auto it = res.best.find(cr.output);
            if (it == res.best.end() || (it->second.isCraft && d < it->second.dist)) {
                res.best[cr.output] =
                    LocalSource{&z, true, -1, d, ang, FormatCraftHint(cr, strings)};
            }
        };

        for (const ZoneCargo& ld : z.loads) addLoad(ld);
        if (auto it = res.dynamicZoneLoads.find(z.name); it != res.dynamicZoneLoads.end()) {
            for (const ZoneCargo& ld : it->second) addLoad(ld);
        }
        for (const CraftRecipe& cr : z.crafts) addCraft(cr);
        if (auto it = res.dynamicZoneCrafts.find(z.name); it != res.dynamicZoneCrafts.end()) {
            for (const CraftRecipe& cr : it->second) addCraft(cr);
        }
    }
    return res;
}

std::string FormatShortCargos(const std::vector<PinCargoItem>& cargos,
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

std::string FormatTruckDelivery(const std::string& truckId) {
    std::string pretty = PrettifyName(truckId);
    if (pretty.empty() || pretty == "Dropped" || pretty == "Fragile" || pretty == "Sideboard" ||
        pretty == "Rig" || pretty == "Ecogroup" || pretty == "Service") {
        return "Deliver Vehicle (" + (pretty.empty() ? truckId : pretty) + ")";
    }
    return "Deliver " + pretty;
}

void AccumulateSlotTotals(int count, int slotSize, int& totalSlots, bool& hasLogs) {
    if (count <= 0) return;
    if (slotSize < 0) {
        hasLogs = true;
    } else {
        totalSlots += count * slotSize;
    }
}

struct RemoteCandidate {
    std::string mapId;
    std::string mapName;
    std::string zoneName;
    bool directGateway = false;
    std::string gatewayZoneName;
    float gatewayDist = 0.0f;
    float gatewayAngle = 0.0f;
};

}  // namespace

float RelativeBearingRad(const GameState& gs, const Config& cfg, float dx, float dz) {
    if (!gs.valid) return 0.0f;
    const float mirrorX = cfg.mirrorMapX ? -1.0f : 1.0f;
    const float ang = std::atan2(gs.forward.x, -gs.forward.z) + cfg.headingOffsetDeg * kDegToRad;
    const float c = std::cos(ang);
    const float s = std::sin(ang);
    const float sx = mirrorX * (c * dx + s * dz);
    const float sy = -s * dx + c * dz;
    if (std::fabs(sx) < 1e-4f && std::fabs(sy) < 1e-4f) return 0.0f;
    return std::atan2(sx, -sy);
}

int MatchStage(const Quest& q, const std::vector<std::string>& zones) {
    int best = -1;
    size_t bestOverlap = 0;
    for (size_t i = 0; i < q.stages.size(); ++i) {
        size_t overlap = 0;
        for (const std::string& z : q.stages[i].zones) {
            if (std::find(zones.begin(), zones.end(), z) != zones.end()) ++overlap;
        }
        if (overlap > bestOverlap) {
            bestOverlap = overlap;
            best = static_cast<int>(i);
        }
    }
    return best;
}

MapLogistics BuildMapLogistics(const LevelInfo& level, const GameState& gs, const SaveState& save,
                               const Config& cfg, const StringTable& strings,
                               const std::vector<LevelInfo>& siblings,
                               const RoutePlannerState* planner) {
    MapLogistics out;

    // Nearest fuel, garage, gateways, and completion stats
    struct GatewayRef {
        const Zone* zone = nullptr;
        float dist = 1e30f;
        float angle = 0.0f;
    };
    std::unordered_map<std::string, GatewayRef> gatewaysByDest;
    const Zone* nearestAnyGateway = nullptr;
    float nearestAnyGwDist = 1e30f;
    float nearestAnyGwAngle = 0.0f;

    const auto wpIt = save.discoveredWatchpoints.find(level.id);
    const auto upgIt = save.collectedUpgrades.find(level.id);
    float bestNearbyUpgDist = 350.0f;

    for (const Zone& z : level.zones) {
        const float dx = z.x - gs.position.x;
        const float dz = z.z - gs.position.z;
        const float d = Dist2D(dx, dz);
        if ((HasType(z, "fuel") || HasType(z, "refuel")) && d < out.nearestFuelDist) {
            out.nearestFuelDist = d;
        }
        if (HasType(z, "garage") && d < out.nearestGarageDist) {
            out.nearestGarageDist = d;
        }
        if (!z.gatewayToMap.empty()) {
            const float ang = RelativeBearingRad(gs, cfg, dx, dz);
            auto it = gatewaysByDest.find(z.gatewayToMap);
            if (it == gatewaysByDest.end() || d < it->second.dist) {
                gatewaysByDest[z.gatewayToMap] = GatewayRef{&z, d, ang};
            }
            if (d < nearestAnyGwDist) {
                nearestAnyGwDist = d;
                nearestAnyGwAngle = ang;
                nearestAnyGateway = &z;
            }
        }
        if (HasType(z, "watchpoint")) {
            ++out.watchpointsTotal;
            if (wpIt != save.discoveredWatchpoints.end() && wpIt->second.count(z.name)) {
                ++out.watchpointsDone;
            }
        }
        if (HasType(z, "upgrade")) {
            ++out.upgradesTotal;
            const bool collected =
                upgIt != save.collectedUpgrades.end() && upgIt->second.count(z.name);
            if (collected) {
                ++out.upgradesDone;
            } else if (gs.valid && d <= bestNearbyUpgDist) {
                bestNearbyUpgDist = d;
                out.hasNearbyUpgrade = true;
                out.nearbyUpgradeLabel = strings.ZoneName(z);
                out.nearbyUpgradeDist = d;
                out.nearbyUpgradeAngle = RelativeBearingRad(gs, cfg, dx, dz);
            }
        }
    }

    for (const Quest& q : level.quests) {
        if (q.kind == "task") {
            ++out.tasksTotal;
            if (save.finished.count(q.id)) ++out.tasksDone;
        }
    }

    const EffectiveLevelSources sources =
        IndexLevelSources(level, gs, save, cfg, strings, true);

    // Index sibling level sources for cross-map sourcing
    std::unordered_map<std::string, EffectiveLevelSources> siblingSources;
    for (const LevelInfo& sib : siblings) {
        siblingSources.emplace(sib.id, IndexLevelSources(sib, gs, save, cfg, strings, false));
    }

    auto findRemoteSource = [&](const std::string& cargoId) -> RemoteCandidate {
        RemoteCandidate best;
        for (const LevelInfo& sib : siblings) {
            const auto sit = siblingSources.find(sib.id);
            if (sit == siblingSources.end()) continue;
            const auto cit = sit->second.best.find(cargoId);
            if (cit == sit->second.best.end()) continue;
            const auto gwIt = gatewaysByDest.find(sib.id);
            const bool direct = gwIt != gatewaysByDest.end();
            if (!best.mapId.empty() && best.directGateway && !direct) continue;
            if (!best.mapId.empty() && best.directGateway == direct &&
                (!direct || gwIt->second.dist >= best.gatewayDist)) {
                continue;
            }
            best.mapId = sib.id;
            best.mapName = strings.LevelName(sib.id);
            best.zoneName = strings.ZoneName(*cit->second.zone);
            best.directGateway = direct;
            if (direct) {
                best.gatewayZoneName = strings.ZoneName(*gwIt->second.zone);
                best.gatewayDist = gwIt->second.dist;
                best.gatewayAngle = gwIt->second.angle;
            } else if (nearestAnyGateway) {
                best.gatewayZoneName = strings.ZoneName(*nearestAnyGateway);
                best.gatewayDist = nearestAnyGwDist;
                best.gatewayAngle = nearestAnyGwAngle;
            }
        }
        return best;
    };

    // Index active ObjectiveState by quest id
    std::unordered_map<std::string, const ObjectiveState*> activeById;
    for (const ObjectiveState& o : save.active) {
        if (!o.finished) activeById[o.id] = &o;
    }

    std::set<std::string> trackedCargos;
    float trackedTargetX = 0.0f;
    float trackedTargetZ = 0.0f;
    bool haveTrackedTarget = false;

    if (save.valid && !save.tracked.empty()) {
        out.tracked.hasTracked = true;
        out.tracked.questId = save.tracked;
        const Quest* tq = level.FindQuest(save.tracked);
        out.tracked.title = strings.QuestName(save.tracked, tq ? tq->name : std::string{});
        out.tracked.kind = tq ? tq->kind : std::string{};
        out.tracked.infraTag = tq ? tq->infraTag : std::string{};
        const ObjectiveState* activeTracked = nullptr;
        if (auto it = activeById.find(save.tracked); it != activeById.end()) {
            activeTracked = it->second;
        }
        std::string resolvedMap = save.trackedMap;
        if (resolvedMap.empty() && activeTracked) resolvedMap = activeTracked->map;
        if (resolvedMap.empty() && tq) resolvedMap = level.id;
        out.tracked.mapId = resolvedMap;
        out.tracked.mapName = resolvedMap.empty() ? std::string{} : strings.LevelName(resolvedMap);
        out.tracked.onCurrentMap = !resolvedMap.empty() && resolvedMap == level.id;

        if (tq) {
            out.tracked.stageCount = static_cast<int>(tq->stages.size());
            const int match = MatchStage(*tq, save.trackedZones);
            if (match >= 0) out.tracked.stageIndex = match;
            else if (!tq->stages.empty()) out.tracked.stageIndex = 0;

            out.tracked.blockersTotal = static_cast<int>(tq->blockers.size());
            for (const std::string& b : tq->blockers) {
                if (save.finished.count(b)) ++out.tracked.blockersDone;
            }
            if (!tq->stages.empty()) {
                out.tracked.stageZoneIds = tq->stages[out.tracked.stageIndex].zones;
            }
        } else {
            out.tracked.stageZoneIds = save.trackedZones;
        }

        auto populateTrackedSource = [&](TrackedCargoRow& row) {
            row.slots = strings.CargoSlots(row.cargoId);
            const int rem = std::max(0, row.aim - row.cur);
            AccumulateSlotTotals(rem, row.slots, out.tracked.totalRemainingSlots,
                                 out.tracked.hasLogs);
            if (auto sit = sources.best.find(row.cargoId); sit != sources.best.end()) {
                row.hasLocalSource = true;
                row.sourceIsCraft = sit->second.isCraft;
                row.craftRecipeHint = sit->second.craftHint;
                row.sourceZoneId = sit->second.zone->name;
                row.sourceZoneName = strings.ZoneName(*sit->second.zone);
                row.sourceDist = sit->second.dist;
                row.sourceRelAngle = sit->second.relAngle;
                row.sourceStock = sit->second.stock;
            } else {
                if (auto uit = sources.unlockableBy.find(row.cargoId);
                    uit != sources.unlockableBy.end()) {
                    row.unlockQuestTitle = uit->second;
                }
                const RemoteCandidate rc = findRemoteSource(row.cargoId);
                if (!rc.mapId.empty()) {
                    row.remoteMapName = rc.mapName;
                    row.remoteZoneName = rc.zoneName;
                    if (!rc.gatewayZoneName.empty()) {
                        row.hasGateway = true;
                        row.gatewayZoneName = rc.gatewayZoneName;
                        row.gatewayDist = rc.gatewayDist;
                        row.gatewayRelAngle = rc.gatewayAngle;
                    }
                }
            }
        };

        if (activeTracked && !activeTracked->cargos.empty()) {
            std::set<int> seenAction;
            for (const CargoNeed& cn : activeTracked->cargos) {
                if (cn.actionId > 0 && !seenAction.insert(cn.actionId).second) continue;
                trackedCargos.insert(cn.cargo);
                TrackedCargoRow row;
                row.cargoId = cn.cargo;
                row.cargoName = strings.CargoName(cn.cargo);
                row.cur = cn.cur;
                row.aim = cn.aim;
                populateTrackedSource(row);
                out.tracked.cargoRows.push_back(std::move(row));
            }
        } else if (tq && !tq->stages.empty()) {
            const QuestStage& st = tq->stages[out.tracked.stageIndex];
            for (const StageDelivery& sd : st.deliveries) {
                trackedCargos.insert(sd.cargo);
                TrackedCargoRow row;
                row.cargoId = sd.cargo;
                row.cargoName = strings.CargoName(sd.cargo);
                row.cur = 0;
                row.aim = sd.count;
                populateTrackedSource(row);
                out.tracked.cargoRows.push_back(std::move(row));
            }
        }
        if (out.tracked.cargoRows.empty() && !save.trackedProgress.empty()) {
            out.tracked.fallbackSummary = save.trackedProgress;
        }

        if (out.tracked.onCurrentMap) {
            const Zone* bestZone = nullptr;
            float bestDist = 1e30f;
            const auto considerZone = [&](const std::string& zn) {
                const Zone* z = level.FindZone(zn);
                if (!z) return;
                const float d = Dist2D(z->x - gs.position.x, z->z - gs.position.z);
                if (d < bestDist) {
                    bestDist = d;
                    bestZone = z;
                }
            };
            for (const std::string& zn : save.trackedZones) considerZone(zn);
            if (!bestZone) {
                for (const std::string& zn : out.tracked.stageZoneIds) considerZone(zn);
            }
            if (bestZone) {
                out.tracked.hasTargetZone = true;
                out.tracked.targetZoneId = bestZone->name;
                out.tracked.targetZoneName = strings.ZoneName(*bestZone);
                out.tracked.targetDist = bestDist;
                out.tracked.targetRelAngle = RelativeBearingRad(
                    gs, cfg, bestZone->x - gs.position.x, bestZone->z - gs.position.z);
                trackedTargetX = bestZone->x;
                trackedTargetZ = bestZone->z;
                haveTrackedTarget = true;
            }
        }
    }

    // Build multi-leg active route polyline (waypoints -> 2-leg tracked -> gateway/pickups -> forward heading)
    struct RouteSeg {
        float x0 = 0.0f;
        float z0 = 0.0f;
        float x1 = 0.0f;
        float z1 = 0.0f;
        float len = 0.0f;
    };
    std::vector<RouteSeg> routeSegs;
    const auto addSeg = [&](float x0, float z0, float x1, float z1) {
        const float len = Dist2D(x1 - x0, z1 - z0);
        if (len > 25.0f) routeSegs.push_back(RouteSeg{x0, z0, x1, z1, len});
    };

    if (gs.valid) {
        std::vector<Vec3> wps;
        for (const Waypoint& wp : save.waypoints) {
            if (wp.map == level.id) {
                wps.push_back(Vec3{wp.x * cfg.waypointScale, 0.0f, wp.z * cfg.waypointScale});
            }
        }
        if (!wps.empty()) {
            float px = gs.position.x;
            float pz = gs.position.z;
            for (const Vec3& wp : wps) {
                addSeg(px, pz, wp.x, wp.z);
                px = wp.x;
                pz = wp.z;
            }
            if (haveTrackedTarget && Dist2D(trackedTargetX - px, trackedTargetZ - pz) > 80.0f) {
                addSeg(px, pz, trackedTargetX, trackedTargetZ);
            }
        } else if (out.tracked.hasTracked && out.tracked.onCurrentMap && haveTrackedTarget) {
            const Zone* bestPk = nullptr;
            float bestPkDist = 1e30f;
            int addedSources = 0;
            for (const TrackedCargoRow& row : out.tracked.cargoRows) {
                if (row.cur >= row.aim || !row.hasLocalSource) continue;
                const Zone* sz = level.FindZone(row.sourceZoneId);
                if (!sz) continue;
                if (Dist2D(sz->x - trackedTargetX, sz->z - trackedTargetZ) <= 60.0f) continue;
                if (row.sourceDist < bestPkDist) {
                    bestPkDist = row.sourceDist;
                    bestPk = sz;
                }
                if (addedSources < 2) {
                    addSeg(gs.position.x, gs.position.z, sz->x, sz->z);
                    addSeg(sz->x, sz->z, trackedTargetX, trackedTargetZ);
                    ++addedSources;
                }
            }
            if (!bestPk || routeSegs.empty()) {
                addSeg(gs.position.x, gs.position.z, trackedTargetX, trackedTargetZ);
            }
        } else if (out.tracked.hasTracked && !out.tracked.onCurrentMap) {
            for (const TrackedCargoRow& row : out.tracked.cargoRows) {
                if (row.cur >= row.aim || !row.hasLocalSource) continue;
                if (const Zone* sz = level.FindZone(row.sourceZoneId)) {
                    addSeg(gs.position.x, gs.position.z, sz->x, sz->z);
                }
            }
            const auto gwIt = gatewaysByDest.find(out.tracked.mapId);
            if (gwIt != gatewaysByDest.end() && gwIt->second.zone) {
                addSeg(gs.position.x, gs.position.z, gwIt->second.zone->x, gwIt->second.zone->z);
            }
        }
        if (routeSegs.empty()) {
            const float flen = std::hypot(gs.forward.x, gs.forward.z);
            if (flen > 1e-3f) {
                const float fx = gs.forward.x / flen;
                const float fz = gs.forward.z / flen;
                addSeg(gs.position.x, gs.position.z, gs.position.x + fx * 650.0f,
                       gs.position.z + fz * 650.0f);
            }
        }
    }

    const auto evalRouteProximity = [&](float zx, float zz) -> std::pair<bool, float> {
        bool onRoute = false;
        float bestDetour = 1e30f;
        for (const RouteSeg& seg : routeSegs) {
            const float rdx = seg.x1 - seg.x0;
            const float rdz = seg.z1 - seg.z0;
            const float rLenSq = seg.len * seg.len;
            if (rLenSq <= 1.0f) continue;
            const float t = ((zx - seg.x0) * rdx + (zz - seg.z0) * rdz) / rLenSq;
            if (t < -0.05f || t > 1.08f) continue;
            const float px = seg.x0 + t * rdx;
            const float pz = seg.z0 + t * rdz;
            const float perp = Dist2D(zx - px, zz - pz);
            if (perp <= cfg.routeCorridorMeters) {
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
    };

    struct DemandAccum {
        std::string cargoName;
        int totalNeeded = 0;
        int trackedNeeded = 0;
        std::set<std::string> jobs;
    };
    std::unordered_map<std::string, DemandAccum> demandMap;
    if (out.tracked.hasTracked && out.tracked.onCurrentMap) {
        for (const TrackedCargoRow& r : out.tracked.cargoRows) {
            const int rem = std::max(0, r.aim - r.cur);
            if (rem <= 0) continue;
            auto& d = demandMap[r.cargoId];
            d.cargoName = r.cargoName;
            d.totalNeeded += rem;
            d.trackedNeeded += rem;
            d.jobs.insert(out.tracked.questId);
        }
    }

    std::vector<TripSuggestion> tripCandidates;

    std::set<std::string> processedQuests;
    for (const Quest& q : level.quests) {
        if (!processedQuests.insert(q.id).second) continue;
        if (save.finished.count(q.id)) continue;

        const bool isTracked = (q.id == save.tracked);
        const auto activeIt = activeById.find(q.id);
        const bool isActive = (activeIt != activeById.end());

        QuestStatus status = QuestStatus::Unaccepted;
        if (isTracked) {
            status = QuestStatus::Tracked;
        } else if (isActive) {
            status = QuestStatus::Active;
        } else {
            // Timed contests are optional separate challenges (not in the Tasks list and
            // cannot be bundled along the way until explicitly started at their trigger).
            if (q.kind == "contest") continue;
            if (QuestBlocked(q, save)) continue;
            if (!cfg.showUnacceptedQuests) continue;
            if (q.kind == "contract") status = QuestStatus::Contract;
            else if (save.discovered.count(q.id)) status = QuestStatus::Discovered;
            else status = QuestStatus::Unaccepted;
        }

        struct ZoneAccum {
            const Zone* zone = nullptr;
            std::vector<PinCargoItem> cargos;
            int totalSlots = 0;
            bool hasLogs = false;
            std::string nonCargo;
        };
        std::unordered_map<std::string, ZoneAccum> zoneNeeds;
        std::vector<std::string> zoneOrder;
        auto getAccum = [&](const std::string& zn) -> ZoneAccum* {
            const Zone* z = level.FindZone(zn);
            if (!z) return nullptr;
            auto it = zoneNeeds.find(zn);
            if (it == zoneNeeds.end()) {
                zoneOrder.push_back(zn);
                it = zoneNeeds.emplace(zn, ZoneAccum{z, {}, 0, false, {}}).first;
            }
            return &it->second;
        };

        if (isActive) {
            const ObjectiveState& st = *activeIt->second;
            std::set<int> seenAction;
            for (const CargoNeed& cn : st.cargos) {
                if (!cn.map.empty() && cn.map != level.id) continue;
                const int rem = std::max(0, cn.aim - cn.cur);
                if (rem <= 0) continue;
                if (!isTracked && (cn.actionId == 0 || seenAction.insert(cn.actionId).second)) {
                    auto& dm = demandMap[cn.cargo];
                    dm.cargoName = strings.CargoName(cn.cargo);
                    dm.totalNeeded += rem;
                    dm.jobs.insert(q.id);
                }
                if (ZoneAccum* za = getAccum(cn.zone)) {
                    const int s = strings.CargoSlots(cn.cargo);
                    za->cargos.push_back(PinCargoItem{cn.cargo, strings.CargoName(cn.cargo), rem,
                                                      cn.aim, s, cn.actionId});
                    AccumulateSlotTotals(rem, s, za->totalSlots, za->hasLogs);
                }
            }
            for (const TruckNeed& tn : st.trucks) {
                if (tn.delivered) continue;
                if (!tn.map.empty() && tn.map != level.id) continue;
                if (ZoneAccum* za = getAccum(tn.zone)) {
                    if (!za->nonCargo.empty()) za->nonCargo += ", ";
                    za->nonCargo += FormatTruckDelivery(tn.truckId);
                }
            }
            for (const VisitNeed& vn : st.visits) {
                if (vn.visited) continue;
                if (!vn.map.empty() && vn.map != level.id) continue;
                if (ZoneAccum* za = getAccum(vn.zone)) {
                    if (za->nonCargo.empty()) za->nonCargo = "Visit " + strings.ZoneName(*za->zone);
                }
            }
        } else if (!q.stages.empty()) {
            const QuestStage& st = q.stages.front();
            for (const StageDelivery& sd : st.deliveries) {
                if (!sd.map.empty() && sd.map != level.id) continue;
                if (sd.count <= 0) continue;
                if (ZoneAccum* za = getAccum(sd.zone)) {
                    const int s = strings.CargoSlots(sd.cargo);
                    za->cargos.push_back(
                        PinCargoItem{sd.cargo, strings.CargoName(sd.cargo), sd.count, sd.count, s});
                    AccumulateSlotTotals(sd.count, s, za->totalSlots, za->hasLogs);
                    if (!isTracked) {
                        auto& dm = demandMap[sd.cargo];
                        dm.cargoName = strings.CargoName(sd.cargo);
                        dm.totalNeeded += sd.count;
                        dm.jobs.insert(q.id);
                    }
                }
            }
            for (const StageTruck& tr : st.trucks) {
                if (!tr.map.empty() && tr.map != level.id) continue;
                if (ZoneAccum* za = getAccum(tr.zone)) {
                    if (!za->nonCargo.empty()) za->nonCargo += ", ";
                    za->nonCargo += FormatTruckDelivery(tr.truckId);
                }
            }
            for (const StageZoneRef& vr : st.visits) {
                if (!vr.map.empty() && vr.map != level.id) continue;
                if (ZoneAccum* za = getAccum(vr.zone)) {
                    if (za->nonCargo.empty()) za->nonCargo = "Visit " + strings.ZoneName(*za->zone);
                }
            }
            for (const StageZoneRef& ar : st.actions) {
                if (!ar.map.empty() && ar.map != level.id) continue;
                if (ZoneAccum* za = getAccum(ar.zone)) {
                    if (za->nonCargo.empty()) za->nonCargo = "Action at " + strings.ZoneName(*za->zone);
                }
            }
        }

        if (zoneOrder.empty()) continue;

        const std::string qTitle = strings.QuestName(q.id, q.name);

        float questMinDist = 1e30f;
        float questMinAngle = 0.0f;
        bool questShares = false;
        bool questOnRoute = false;
        int questTotalSlots = 0;
        bool questHasLogs = false;
        std::string questSummaryText;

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
        std::unordered_map<std::string, CargoDropBest> questCargoMap;
        const Zone* nonCargoBestZone = nullptr;
        float nonCargoBestDist = 1e30f;
        float nonCargoBestAngle = 0.0f;
        std::string nonCargoBestSummary;

        for (const std::string& zn : zoneOrder) {
            const ZoneAccum& za = zoneNeeds[zn];
            const float dx = za.zone->x - gs.position.x;
            const float dz = za.zone->z - gs.position.z;
            const float dist = Dist2D(dx, dz);
            const float relAng = RelativeBearingRad(gs, cfg, dx, dz);

            bool shares = false;
            for (const PinCargoItem& ci : za.cargos) {
                if (trackedCargos.count(ci.cargoId)) {
                    shares = true;
                    break;
                }
            }

            const auto [onRoute, detour] =
                isTracked ? std::pair<bool, float>{false, 0.0f}
                          : evalRouteProximity(za.zone->x, za.zone->z);

            if (dist < questMinDist) {
                questMinDist = dist;
                questMinAngle = relAng;
            }
            questShares = questShares || shares;
            questOnRoute = questOnRoute || onRoute;
            questTotalSlots += za.totalSlots;
            questHasLogs = questHasLogs || za.hasLogs;
            if (questSummaryText.empty()) {
                questSummaryText = FormatShortCargos(za.cargos, za.nonCargo);
            }

            if (!isTracked) {
                for (const PinCargoItem& ci : za.cargos) {
                    auto& cdb = questCargoMap[ci.cargoId];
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
                if (za.cargos.empty() && !za.nonCargo.empty() && dist < nonCargoBestDist) {
                    nonCargoBestDist = dist;
                    nonCargoBestAngle = relAng;
                    nonCargoBestZone = za.zone;
                    nonCargoBestSummary = za.nonCargo;
                }

                OpenPin pin;
                pin.questId = q.id;
                pin.questTitle = qTitle;
                pin.questKind = q.kind;
                pin.infraTag = q.infraTag;
                pin.status = status;
                pin.zoneId = za.zone->name;
                pin.zoneName = strings.ZoneName(*za.zone);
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
                out.pins.push_back(std::move(pin));
            }
        }

        // Build Quick Wins & On-Route TripSuggestions for non-tracked open quests
        if (!isTracked) {
            const bool oneCargoLeft =
                (questCargoMap.size() == 1) && (nonCargoBestZone == nullptr) &&
                (!isActive || activeIt->second->trucks.empty());
            for (const auto& [cid, cdb] : questCargoMap) {
                if (!cdb.nearestDrop || cdb.totalRemaining <= 0) continue;
                const auto sit = sources.best.find(cid);
                if (sit == sources.best.end() || !sit->second.zone) continue;

                const Zone* pk = sit->second.zone;
                const Zone* dp = cdb.nearestDrop;
                if (pk->name == dp->name) continue;
                const float pkDist = sit->second.dist;
                const float haul = Dist2D(dp->x - pk->x, dp->z - pk->z);
                const float trip = pkDist + haul;
                const int legSlots =
                    cdb.hasLogs ? 0 : (cdb.perUnitSlots * std::max(1, cdb.totalRemaining));
                const bool shares = trackedCargos.count(cid) != 0;

                const auto [pkOnRoute, pkDet] = evalRouteProximity(pk->x, pk->z);
                const auto [dpOnRoute, dpDet] = evalRouteProximity(dp->x, dp->z);
                const bool legOnRoute = pkOnRoute || dpOnRoute;
                const float bestDet =
                    (pkOnRoute && dpOnRoute) ? std::min(pkDet, dpDet)
                                             : (pkOnRoute ? pkDet : dpDet);

                const bool grabHere = (pkDist <= 260.0f && haul <= 950.0f);
                const bool isQuickSmall = (!cdb.hasLogs && legSlots <= 2 && trip <= 850.0f);

                int score = 0;
                if (shares) score += 9000;
                if (grabHere) score += 9500;
                if (isQuickSmall) score += 5500;
                if (legOnRoute) score += 4500 - std::min(1500, static_cast<int>(bestDet));
                if (oneCargoLeft) score += 1800;
                if (!q.infraTag.empty()) score += legOnRoute ? 3200 : 2200;
                if (status == QuestStatus::Active) score += 1200;
                else if (status == QuestStatus::Contract) score += 700;
                else score += 300;
                if (cdb.hasLogs || legSlots > 4) score -= 2500;
                if (trip > 1500.0f) score -= 1800;
                score -= std::min(4000, static_cast<int>(trip * 1.4f));

                TripBadgeKind badge = TripBadgeKind::QuickWin;
                if (grabHere) badge = TripBadgeKind::GrabHere;
                else if (shares) badge = TripBadgeKind::SameCargo;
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
                ts.cargoId = cid;
                ts.cargoName = cdb.cargoName;
                ts.countNeeded = cdb.totalRemaining;
                ts.slots = legSlots;
                ts.hasLogs = cdb.hasLogs;
                ts.completesQuest = oneCargoLeft;
                ts.pickupZoneId = pk->name;
                ts.pickupZoneName = strings.ZoneName(*pk);
                ts.pickupX = pk->x;
                ts.pickupZ = pk->z;
                ts.pickupDist = pkDist;
                ts.pickupRelAngle = sit->second.relAngle;
                ts.dropoffZoneId = dp->name;
                ts.dropoffZoneName = strings.ZoneName(*dp);
                ts.dropoffX = dp->x;
                ts.dropoffZ = dp->z;
                ts.dropoffDist = cdb.dropDist;
                ts.dropoffRelAngle = cdb.dropRelAngle;
                ts.haulDist = haul;
                ts.totalTripMeters = trip;
                ts.onRoute = legOnRoute;
                ts.detourMeters = bestDet;
                ts.sharesTrackedCargo = shares;
                ts.score = score;
                tripCandidates.push_back(std::move(ts));
            }

            if (questCargoMap.empty() && nonCargoBestZone != nullptr) {
                const auto [ncOnRoute, ncDet] =
                    evalRouteProximity(nonCargoBestZone->x, nonCargoBestZone->z);
                if (nonCargoBestDist <= 750.0f || ncOnRoute) {
                    int score = 0;
                    if (nonCargoBestDist <= 300.0f) score += 5800;
                    if (ncOnRoute) score += 4200 - std::min(1500, static_cast<int>(ncDet));
                    if (!q.infraTag.empty()) score += 2200;
                    if (status == QuestStatus::Active) score += 1200;
                    score -= std::min(3000, static_cast<int>(nonCargoBestDist * 1.5f));

                    TripBadgeKind badge = TripBadgeKind::QuickWin;
                    if (ncOnRoute) badge = TripBadgeKind::OnRoute;
                    else if (!q.infraTag.empty()) badge = TripBadgeKind::Infra;

                    TripSuggestion ts;
                    ts.questId = q.id;
                    ts.questTitle = qTitle;
                    ts.infraTag = q.infraTag;
                    ts.status = status;
                    ts.badge = badge;
                    ts.hasPickup = false;
                    ts.slots = 0;
                    ts.completesQuest = true;
                    ts.dropoffZoneId = nonCargoBestZone->name;
                    ts.dropoffZoneName = strings.ZoneName(*nonCargoBestZone);
                    ts.dropoffX = nonCargoBestZone->x;
                    ts.dropoffZ = nonCargoBestZone->z;
                    ts.dropoffDist = nonCargoBestDist;
                    ts.dropoffRelAngle = nonCargoBestAngle;
                    ts.totalTripMeters = nonCargoBestDist;
                    ts.onRoute = ncOnRoute;
                    ts.detourMeters = ncDet;
                    ts.actionHint = nonCargoBestSummary;
                    ts.score = score;
                    tripCandidates.push_back(std::move(ts));
                }
            } else if (!isActive && q.kind == "task" && !q.giver.empty()) {
                if (const Zone* gz = level.FindZone(q.giver)) {
                    const float gdist = Dist2D(gz->x - gs.position.x, gz->z - gs.position.z);
                    const auto [gOnRoute, gDet] = evalRouteProximity(gz->x, gz->z);
                    if (gdist <= 260.0f || (gOnRoute && gdist <= 450.0f)) {
                        TripSuggestion ts;
                        ts.questId = q.id;
                        ts.questTitle = qTitle;
                        ts.infraTag = q.infraTag;
                        ts.status = status;
                        ts.badge = TripBadgeKind::Accept;
                        ts.hasPickup = false;
                        ts.dropoffZoneId = gz->name;
                        ts.dropoffZoneName = strings.ZoneName(*gz);
                        ts.dropoffX = gz->x;
                        ts.dropoffZ = gz->z;
                        ts.dropoffDist = gdist;
                        ts.dropoffRelAngle = RelativeBearingRad(
                            gs, cfg, gz->x - gs.position.x, gz->z - gs.position.z);
                        ts.totalTripMeters = gdist;
                        ts.onRoute = gOnRoute;
                        ts.detourMeters = gDet;
                        ts.actionHint = "Accept task (" + questSummaryText + ")";
                        ts.score = 3200 + (gdist <= 180.0f ? 2200 : 0) + (gOnRoute ? 1800 : 0) -
                                   static_cast<int>(gdist * 2.0f);
                        tripCandidates.push_back(std::move(ts));
                    }
                }
            }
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
        out.allOpenQuests.push_back(std::move(oqs));
    }

    // Compute future cargo demand:
    //  - futureMapDemand: later stages of unlocked/active quests + all stages of blocked quests on this map
    //  - regionFutureDemand: unfinished quests across sibling maps in the same region
    struct FutureAccum {
        int total = 0;
        std::set<std::string> jobs;
    };
    std::unordered_map<std::string, FutureAccum> futureMapDemand;
    std::unordered_map<std::string, FutureAccum> regionFutureDemand;
    {
        std::set<std::string> seenFutureQ;
        for (const Quest& q : level.quests) {
            if (!seenFutureQ.insert(q.id).second) continue;
            if (save.finished.count(q.id)) continue;
            const auto aIt = activeById.find(q.id);
            const bool isAct = (aIt != activeById.end());
            if (!isAct && q.kind == "contest") continue;
            const bool blocked = !isAct && QuestBlocked(q, save);
            size_t startStage = 0;
            if (!blocked) {
                const int curIdx = isAct ? MatchStage(q, aIt->second->zones) : 0;
                startStage = static_cast<size_t>(std::max(0, curIdx) + 1);
            }
            for (size_t si = startStage; si < q.stages.size(); ++si) {
                for (const StageDelivery& sd : q.stages[si].deliveries) {
                    if (!sd.map.empty() && sd.map != level.id) continue;
                    if (sd.count <= 0) continue;
                    auto& fa = futureMapDemand[sd.cargo];
                    fa.total += sd.count;
                    fa.jobs.insert(q.id);
                }
            }
        }
        for (const LevelInfo& sib : siblings) {
            if (sib.id == level.id) continue;
            std::set<std::string> seenSibQ;
            for (const Quest& q : sib.quests) {
                if (!seenSibQ.insert(q.id).second) continue;
                if (save.finished.count(q.id)) continue;
                const auto aIt = activeById.find(q.id);
                if (aIt != activeById.end()) {
                    std::set<int> seenAct;
                    for (const CargoNeed& cn : aIt->second->cargos) {
                        if (!cn.map.empty() && cn.map != sib.id) continue;
                        if (cn.actionId > 0 && !seenAct.insert(cn.actionId).second) continue;
                        const int rem = std::max(0, cn.aim - cn.cur);
                        if (rem <= 0) continue;
                        auto& fa = regionFutureDemand[cn.cargo];
                        fa.total += rem;
                        fa.jobs.insert(q.id);
                    }
                    const int curIdx = MatchStage(q, aIt->second->zones);
                    for (size_t si = static_cast<size_t>(std::max(0, curIdx) + 1);
                         si < q.stages.size(); ++si) {
                        for (const StageDelivery& sd : q.stages[si].deliveries) {
                            if (!sd.map.empty() && sd.map != sib.id) continue;
                            if (sd.count <= 0) continue;
                            auto& fa = regionFutureDemand[sd.cargo];
                            fa.total += sd.count;
                            fa.jobs.insert(q.id);
                        }
                    }
                } else if (q.kind != "contest") {
                    for (const QuestStage& st : q.stages) {
                        for (const StageDelivery& sd : st.deliveries) {
                            if (!sd.map.empty() && sd.map != sib.id) continue;
                            if (sd.count <= 0) continue;
                            auto& fa = regionFutureDemand[sd.cargo];
                            fa.total += sd.count;
                            fa.jobs.insert(q.id);
                        }
                    }
                }
            }
        }
    }

    // Backfill "other jobs needing same cargo" + future demand counts on TrackedCargoRow
    for (TrackedCargoRow& row : out.tracked.cargoRows) {
        if (auto dit = demandMap.find(row.cargoId); dit != demandMap.end()) {
            const int totalOther =
                std::max(0, dit->second.totalNeeded - std::max(0, row.aim - row.cur));
            int otherJobs = static_cast<int>(dit->second.jobs.size());
            if (dit->second.jobs.count(out.tracked.questId)) --otherJobs;
            row.otherJobsCount = std::max(0, otherJobs);
            row.otherJobsTotalNeeded = totalOther;
        }
        if (auto fit = futureMapDemand.find(row.cargoId); fit != futureMapDemand.end()) {
            row.futureStageNeeded = fit->second.total;
        }
        if (auto rit = regionFutureDemand.find(row.cargoId); rit != regionFutureDemand.end()) {
            row.regionFutureNeeded = rit->second.total;
        }
    }

    // Nearest same-cargo source on map (for minimap green chevron)
    for (const TrackedCargoRow& row : out.tracked.cargoRows) {
        if (row.cur >= row.aim || !row.hasLocalSource) continue;
        if (row.sourceDist < out.sameCargoSourceDist) {
            out.sameCargoSourceDist = row.sourceDist;
            if (const Zone* sz = level.FindZone(row.sourceZoneId)) {
                out.hasSameCargoSource = true;
                out.sameCargoSourceX = sz->x;
                out.sameCargoSourceZ = sz->z;
                out.sameCargoSourceLabel = row.cargoName;
            }
        }
    }

    // Rank nearbyItems: sharesTrackedCargo > onRoute (+ infra boost) > Active > Contract > Discovered
    std::vector<OpenPin> ranked = out.pins;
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
                              p.dist <= cfg.nearbyRadiusMeters ||
                              (out.nearbyItems.size() < 2 && p.status == QuestStatus::Active);
        if (!relevant) continue;
        const bool dup = std::any_of(out.nearbyItems.begin(), out.nearbyItems.end(),
                                     [&](const OpenPin& x) { return x.questId == p.questId; });
        if (dup) continue;
        out.nearbyItems.push_back(p);
        if (out.nearbyItems.size() >= 4) break;
    }
    if (out.nearbyItems.empty() && !ranked.empty()) {
        for (size_t i = 0; i < ranked.size() && out.nearbyItems.size() < 3; ++i) {
            const bool dup = std::any_of(
                out.nearbyItems.begin(), out.nearbyItems.end(),
                [&](const OpenPin& x) { return x.questId == ranked[i].questId; });
            if (!dup) out.nearbyItems.push_back(ranked[i]);
        }
    }

    // Warehouse / Supply proximity alert (including dynamically unlocked loads/crafts)
    const Zone* nearSupply = nullptr;
    float nearSupplyDist = cfg.warehouseAlertMeters;
    for (const Zone& z : level.zones) {
        const bool hasDyn = sources.dynamicZoneLoads.count(z.name) ||
                            sources.dynamicZoneCrafts.count(z.name);
        if (z.loads.empty() && z.crafts.empty() && !hasDyn) continue;
        const float d = Dist2D(z.x - gs.position.x, z.z - gs.position.z);
        if (d <= nearSupplyDist) {
            nearSupplyDist = d;
            nearSupply = &z;
        }
    }
    if (nearSupply) {
        std::set<std::string> supplied;
        auto collectLoad = [&](const ZoneCargo& ld) {
            if (LookupZoneStock(save, level.id, nearSupply->name, ld.cargo, ld.count) != 0) {
                supplied.insert(ld.cargo);
            }
        };
        for (const ZoneCargo& ld : nearSupply->loads) collectLoad(ld);
        if (auto it = sources.dynamicZoneLoads.find(nearSupply->name);
            it != sources.dynamicZoneLoads.end()) {
            for (const ZoneCargo& ld : it->second) collectLoad(ld);
        }
        for (const CraftRecipe& cr : nearSupply->crafts) supplied.insert(cr.output);
        if (auto it = sources.dynamicZoneCrafts.find(nearSupply->name);
            it != sources.dynamicZoneCrafts.end()) {
            for (const CraftRecipe& cr : it->second) supplied.insert(cr.output);
        }

        if (!supplied.empty()) {
            std::unordered_map<std::string, WarehouseMatchJob> bestMatchByKey;
            std::unordered_map<std::string, std::set<int>> seenWhActions;
            std::vector<std::string> matchOrder;
            for (const OpenPin& p : out.pins) {
                for (const PinCargoItem& ci : p.cargos) {
                    if (!supplied.count(ci.cargoId) || ci.remaining <= 0) continue;
                    const std::string key = p.questId + "\n" + ci.cargoId;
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
            if (out.tracked.hasTracked && out.tracked.onCurrentMap) {
                for (const TrackedCargoRow& r : out.tracked.cargoRows) {
                    const int rem = std::max(0, r.aim - r.cur);
                    if (rem > 0 && supplied.count(r.cargoId)) {
                        const std::string key = out.tracked.questId + "\n" + r.cargoId;
                        if (bestMatchByKey.find(key) == bestMatchByKey.end()) {
                            WarehouseMatchJob m;
                            m.questId = out.tracked.questId;
                            m.questTitle = out.tracked.title;
                            m.status = QuestStatus::Tracked;
                            m.cargoId = r.cargoId;
                            m.cargoName = r.cargoName;
                            m.countNeeded = rem;
                            m.slots = r.slots;
                            m.dropoffZoneName = out.tracked.targetZoneName;
                            m.dropoffX = trackedTargetX;
                            m.dropoffZ = trackedTargetZ;
                            m.dropoffDist = out.tracked.targetDist;
                            m.dropoffRelAngle = out.tracked.targetRelAngle;
                            m.onRoute = true;
                            bestMatchByKey.emplace(key, std::move(m));
                            matchOrder.push_back(key);
                        }
                    }
                }
            }
            std::vector<WarehouseMatchJob> matches;
            matches.reserve(matchOrder.size());
            for (const std::string& key : matchOrder) {
                matches.push_back(std::move(bestMatchByKey[key]));
            }
            if (!matches.empty() || !supplied.empty()) {
                std::vector<FutureSupplyHint> futHints;
                for (const std::string& cid : supplied) {
                    auto fit = futureMapDemand.find(cid);
                    if (fit == futureMapDemand.end() || fit->second.total <= 0) continue;
                    FutureSupplyHint fh;
                    fh.cargoId = cid;
                    fh.cargoName = strings.CargoName(cid);
                    fh.futureCount = fit->second.total;
                    fh.jobCount = static_cast<int>(fit->second.jobs.size());
                    fh.slots = strings.CargoSlots(cid);
                    futHints.push_back(std::move(fh));
                }
                std::sort(futHints.begin(), futHints.end(),
                          [](const FutureSupplyHint& a, const FutureSupplyHint& b) {
                              if (a.futureCount != b.futureCount) return a.futureCount > b.futureCount;
                              return a.cargoName < b.cargoName;
                          });

                if (!matches.empty() || !futHints.empty()) {
                    out.warehouseAlert.active = true;
                    out.warehouseAlert.zoneId = nearSupply->name;
                    out.warehouseAlert.zoneName = strings.ZoneName(*nearSupply);
                    out.warehouseAlert.dist = nearSupplyDist;
                    out.warehouseAlert.relAngle = RelativeBearingRad(
                        gs, cfg, nearSupply->x - gs.position.x, nearSupply->z - gs.position.z);
                    out.warehouseAlert.x = nearSupply->x;
                    out.warehouseAlert.z = nearSupply->z;
                    for (const std::string& cid : supplied) {
                        out.warehouseAlert.suppliedCargoNames.push_back(strings.CargoName(cid));
                    }
                    std::sort(matches.begin(), matches.end(),
                              [](const WarehouseMatchJob& a, const WarehouseMatchJob& b) {
                                  if (a.status != b.status) {
                                      if (a.status == QuestStatus::Tracked) return true;
                                      if (b.status == QuestStatus::Tracked) return false;
                                      if (a.status == QuestStatus::Active) return true;
                                      if (b.status == QuestStatus::Active) return false;
                                  }
                                  return a.dropoffDist < b.dropoffDist;
                              });
                    out.warehouseAlert.matches = std::move(matches);
                    out.warehouseAlert.futureNeeds = std::move(futHints);
                }
            }
        }
    }

    // Gateway "Don't Go Empty-Handed" proximity alert
    const Zone* nearGw = nullptr;
    float nearGwDist = cfg.gatewayAlertMeters;
    for (const Zone& z : level.zones) {
        if (z.gatewayToMap.empty()) continue;
        const float d = Dist2D(z.x - gs.position.x, z.z - gs.position.z);
        if (d <= nearGwDist) {
            nearGwDist = d;
            nearGw = &z;
        }
    }
    if (nearGw) {
        const LevelInfo* destLevel = nullptr;
        for (const LevelInfo& sib : siblings) {
            if (sib.id == nearGw->gatewayToMap) {
                destLevel = &sib;
                break;
            }
        }
        if (destLevel) {
            const auto destSrcIt = siblingSources.find(destLevel->id);
            const EffectiveLevelSources emptySrc;
            const EffectiveLevelSources& destSrc =
                destSrcIt != siblingSources.end() ? destSrcIt->second : emptySrc;

            struct GwAcc {
                int total = 0;
                std::set<std::string> jobs;
            };
            std::unordered_map<std::string, GwAcc> gwNeedMap;
            std::set<std::string> seenDestQuests;

            for (const Quest& q : destLevel->quests) {
                if (!seenDestQuests.insert(q.id).second) continue;
                if (save.finished.count(q.id)) continue;
                const auto aIt = activeById.find(q.id);
                if (aIt != activeById.end()) {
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
                    }
                } else if (q.kind != "contest" && !QuestBlocked(q, save) && !q.stages.empty()) {
                    for (const StageDelivery& sd : q.stages.front().deliveries) {
                        if (!sd.map.empty() && sd.map != destLevel->id) continue;
                        if (sd.count <= 0) continue;
                        if (destSrc.availableCargos.count(sd.cargo)) continue;
                        auto& g = gwNeedMap[sd.cargo];
                        g.total += sd.count;
                        g.jobs.insert(q.id);
                    }
                }
            }

            if (!gwNeedMap.empty()) {
                out.gatewayAlert.active = true;
                out.gatewayAlert.zoneId = nearGw->name;
                out.gatewayAlert.gatewayZoneName = strings.ZoneName(*nearGw);
                out.gatewayAlert.destMapId = destLevel->id;
                out.gatewayAlert.destMapName = strings.LevelName(destLevel->id);
                out.gatewayAlert.dist = nearGwDist;
                out.gatewayAlert.relAngle = RelativeBearingRad(
                    gs, cfg, nearGw->x - gs.position.x, nearGw->z - gs.position.z);
                for (const auto& [cid, acc] : gwNeedMap) {
                    GatewayNeed gn;
                    gn.cargoId = cid;
                    gn.cargoName = strings.CargoName(cid);
                    gn.totalNeeded = acc.total;
                    gn.jobCount = static_cast<int>(acc.jobs.size());
                    gn.slots = strings.CargoSlots(cid);
                    gn.availableHere = sources.availableCargos.count(cid) != 0;
                    out.gatewayAlert.needs.push_back(std::move(gn));
                }
                std::sort(out.gatewayAlert.needs.begin(), out.gatewayAlert.needs.end(),
                          [](const GatewayNeed& a, const GatewayNeed& b) {
                              if (a.availableHere != b.availableHere) return a.availableHere;
                              if (a.totalNeeded != b.totalNeeded) return a.totalNeeded > b.totalNeeded;
                              return a.cargoName < b.cargoName;
                          });
            }
        }
    }

    // Build cargoDemand table (current open demand + future stages/locked/region demand)
    std::set<std::string> allDemandCargos;
    for (const auto& [cid, _] : demandMap) allDemandCargos.insert(cid);
    for (const auto& [cid, fa] : futureMapDemand) {
        if (fa.total > 0) allDemandCargos.insert(cid);
    }
    for (const std::string& cid : allDemandCargos) {
        CargoDemandRow row;
        row.cargoId = cid;
        row.cargoName = strings.CargoName(cid);
        if (auto dit = demandMap.find(cid); dit != demandMap.end()) {
            row.totalNeeded = dit->second.totalNeeded;
            row.jobCount = static_cast<int>(dit->second.jobs.size());
            row.trackedNeeded = dit->second.trackedNeeded;
        }
        if (auto fit = futureMapDemand.find(cid); fit != futureMapDemand.end()) {
            row.futureStageNeeded = fit->second.total;
            if (row.jobCount == 0) row.jobCount = static_cast<int>(fit->second.jobs.size());
        }
        if (auto rit = regionFutureDemand.find(cid); rit != regionFutureDemand.end()) {
            row.regionFutureNeeded = rit->second.total;
        }
        row.slots = strings.CargoSlots(cid);
        if (auto sit = sources.best.find(cid); sit != sources.best.end()) {
            row.hasLocalSource = true;
            row.sourceIsCraft = sit->second.isCraft;
            row.craftRecipeHint = sit->second.craftHint;
            row.sourceZoneName = strings.ZoneName(*sit->second.zone);
            row.sourceDist = sit->second.dist;
            row.sourceStock = sit->second.stock;
        } else {
            if (auto uit = sources.unlockableBy.find(cid); uit != sources.unlockableBy.end()) {
                row.unlockQuestTitle = uit->second;
            }
            const RemoteCandidate rc = findRemoteSource(cid);
            if (!rc.mapId.empty()) {
                row.remoteMapName = rc.mapName;
                row.remoteZoneName = rc.zoneName;
            }
        }
        out.cargoDemand.push_back(std::move(row));
    }
    std::sort(out.cargoDemand.begin(), out.cargoDemand.end(),
              [](const CargoDemandRow& a, const CargoDemandRow& b) {
                  if (a.trackedNeeded != b.trackedNeeded) return a.trackedNeeded > b.trackedNeeded;
                  if (a.totalNeeded != b.totalNeeded) return a.totalNeeded > b.totalNeeded;
                  if (a.futureStageNeeded != b.futureStageNeeded)
                      return a.futureStageNeeded > b.futureStageNeeded;
                  return a.cargoName < b.cargoName;
              });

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
    std::sort(out.allOpenQuests.begin(), out.allOpenQuests.end(),
              [&](const OpenQuestSummary& a, const OpenQuestSummary& b) {
                  const int ra = statusRank(a.status);
                  const int rb = statusRank(b.status);
                  if (ra != rb) return ra < rb;
                  if (a.sharesTrackedCargo != b.sharesTrackedCargo) return a.sharesTrackedCargo;
                  return a.minDist < b.minDist;
              });

    // Deduplicate and rank ALL trip candidates, assigning stable keys
    std::sort(tripCandidates.begin(), tripCandidates.end(),
              [](const TripSuggestion& a, const TripSuggestion& b) {
                  if (a.score != b.score) return a.score > b.score;
                  return a.totalTripMeters < b.totalTripMeters;
              });
    std::vector<TripSuggestion> uniqueCandidates;
    {
        std::unordered_map<std::string, int> perQuestCount;
        std::set<std::string> seenQuestCargo;
        for (TripSuggestion& ts : tripCandidates) {
            const std::string qckey = ts.questId + "\n" + ts.cargoId;
            if (!seenQuestCargo.insert(qckey).second) continue;
            if (ts.badge == TripBadgeKind::Accept && perQuestCount[ts.questId] > 0) continue;
            if (perQuestCount[ts.questId] >= 2) continue;
            perQuestCount[ts.questId]++;
            ts.key = qckey;
            uniqueCandidates.push_back(std::move(ts));
        }
    }

    // Determine which suggestions are bundled into the multi-stop route plan
    const int slotBudget = planner ? planner->slotBudget : cfg.routeSlotBudget;
    const bool autoBundle = planner && planner->autoBundle;
    std::set<std::string> activeBundledKeys;
    if (planner) {
        for (const TripSuggestion& ts : uniqueCandidates) {
            if (planner->selectedKeys.count(ts.key)) activeBundledKeys.insert(ts.key);
        }
    }

    int baseTrackedSlots =
        (out.tracked.hasTracked && out.tracked.onCurrentMap) ? out.tracked.totalRemainingSlots : 0;
    int bundledSlotsUsed = baseTrackedSlots;
    for (const TripSuggestion& ts : uniqueCandidates) {
        if (activeBundledKeys.count(ts.key)) bundledSlotsUsed += ts.slots;
    }

    if (autoBundle) {
        int autoAdded = static_cast<int>(activeBundledKeys.size());
        for (const TripSuggestion& ts : uniqueCandidates) {
            if (autoAdded >= 3) break;
            if (activeBundledKeys.count(ts.key)) continue;
            if (ts.hasLogs) continue;
            const bool goodFit = ts.badge == TripBadgeKind::GrabHere ||
                                 ts.badge == TripBadgeKind::SameCargo ||
                                 ts.badge == TripBadgeKind::OnRoute ||
                                 (ts.badge == TripBadgeKind::QuickWin && ts.totalTripMeters <= 950.0f) ||
                                 (ts.badge == TripBadgeKind::Accept && ts.dropoffDist <= 280.0f);
            if (!goodFit) continue;
            if (slotBudget > 0 && ts.slots > 0 && bundledSlotsUsed + ts.slots > slotBudget) continue;
            activeBundledKeys.insert(ts.key);
            bundledSlotsUsed += ts.slots;
            ++autoAdded;
        }
    }

    // Select top 4 Quick Wins & On-Route trip suggestions for the HUD panel
    for (TripSuggestion& ts : uniqueCandidates) {
        ts.selected = activeBundledKeys.count(ts.key) != 0;
        if (out.quickWins.size() < 4) {
            TripSuggestion copy = ts;
            copy.rank = static_cast<int>(out.quickWins.size()) + 1;
            out.quickWins.push_back(std::move(copy));
        }
    }

    // ========================================================================
    // Precedence-Constrained Multi-Stop Route Optimizer
    // Builds a clear, ordered trip (PICK UP -> DROP OFF / ACCEPT / VISIT)
    // combining the tracked mission + any user-selected or auto-bundled stops.
    // ========================================================================
    {
        struct LegSpec {
            bool hasPickup = false;
            RouteStopKind dropKind = RouteStopKind::Dropoff;
            std::string pickupZoneId;
            std::string pickupZoneName;
            float pickupX = 0.0f, pickupZ = 0.0f;
            std::string dropoffZoneId;
            std::string dropoffZoneName;
            float dropoffX = 0.0f, dropoffZ = 0.0f;
            RouteStopItem item;
        };
        std::vector<LegSpec> legs;
        std::set<std::string> bundledQuestIds;

        // 1. Tracked mission legs on the current map
        if (out.tracked.hasTracked && out.tracked.onCurrentMap) {
            const Quest* tq = level.FindQuest(out.tracked.questId);
            const auto actIt = activeById.find(out.tracked.questId);
            const bool haveAct = (actIt != activeById.end());

            // Map each tracked cargoId -> exact dropoff zone on this map (fallback: tracked.targetZoneId)
            std::unordered_map<std::string, const Zone*> trackedCargoDrop;
            if (haveAct) {
                for (const CargoNeed& cn : actIt->second->cargos) {
                    if (!cn.map.empty() && cn.map != level.id) continue;
                    if (cn.cur >= cn.aim && cn.aim > 0) continue;
                    if (const Zone* z = level.FindZone(cn.zone)) {
                        auto it = trackedCargoDrop.find(cn.cargo);
                        if (it == trackedCargoDrop.end() ||
                            Dist2D(z->x - gs.position.x, z->z - gs.position.z) <
                                Dist2D(it->second->x - gs.position.x,
                                       it->second->z - gs.position.z)) {
                            trackedCargoDrop[cn.cargo] = z;
                        }
                    }
                }
            } else if (tq && !tq->stages.empty()) {
                const size_t si =
                    static_cast<size_t>(std::clamp(out.tracked.stageIndex, 0,
                                                   static_cast<int>(tq->stages.size()) - 1));
                for (const StageDelivery& sd : tq->stages[si].deliveries) {
                    if (!sd.map.empty() && sd.map != level.id) continue;
                    if (const Zone* z = level.FindZone(sd.zone)) {
                        trackedCargoDrop.emplace(sd.cargo, z);
                    }
                }
            }
            const Zone* fallbackDrop = out.tracked.hasTargetZone
                                           ? level.FindZone(out.tracked.targetZoneId)
                                           : nullptr;

            bool addedTrackedLeg = false;
            for (const TrackedCargoRow& row : out.tracked.cargoRows) {
                const int rem = std::max(0, row.aim - row.cur);
                if (rem <= 0) continue;
                const Zone* dz = fallbackDrop;
                if (auto dit = trackedCargoDrop.find(row.cargoId); dit != trackedCargoDrop.end()) {
                    dz = dit->second;
                }
                if (!dz) continue;

                LegSpec leg;
                leg.dropKind = RouteStopKind::Dropoff;
                leg.dropoffZoneId = dz->name;
                leg.dropoffZoneName = strings.ZoneName(*dz);
                leg.dropoffX = dz->x;
                leg.dropoffZ = dz->z;
                leg.item.cargoId = row.cargoId;
                leg.item.cargoName = row.cargoName;
                leg.item.count = rem;
                leg.item.hasLogs = (row.slots < 0);
                leg.item.slots = leg.item.hasLogs ? 0 : (row.slots * rem);
                leg.item.questId = out.tracked.questId;
                leg.item.questTitle = out.tracked.title;
                leg.item.isTracked = true;

                if (row.hasLocalSource) {
                    if (const Zone* pz = level.FindZone(row.sourceZoneId);
                        pz && pz->name != dz->name) {
                        leg.hasPickup = true;
                        leg.pickupZoneId = pz->name;
                        leg.pickupZoneName = strings.ZoneName(*pz);
                        leg.pickupX = pz->x;
                        leg.pickupZ = pz->z;
                    }
                }
                legs.push_back(std::move(leg));
                addedTrackedLeg = true;
            }

            if (!addedTrackedLeg && fallbackDrop) {
                LegSpec leg;
                leg.hasPickup = false;
                leg.dropKind = RouteStopKind::Visit;
                leg.dropoffZoneId = fallbackDrop->name;
                leg.dropoffZoneName = strings.ZoneName(*fallbackDrop);
                leg.dropoffX = fallbackDrop->x;
                leg.dropoffZ = fallbackDrop->z;
                leg.item.questId = out.tracked.questId;
                leg.item.questTitle = out.tracked.title;
                leg.item.isTracked = true;
                leg.item.note =
                    out.tracked.fallbackSummary.empty() ? "Objective" : out.tracked.fallbackSummary;
                legs.push_back(std::move(leg));
            }
        }

        // 2. Selected / Auto-Bundled suggestion legs
        for (const TripSuggestion& ts : uniqueCandidates) {
            if (!activeBundledKeys.count(ts.key)) continue;
            bundledQuestIds.insert(ts.questId);

            LegSpec leg;
            leg.hasPickup = ts.hasPickup;
            leg.dropKind = (ts.badge == TripBadgeKind::Accept)
                               ? RouteStopKind::Accept
                               : (ts.hasPickup ? RouteStopKind::Dropoff : RouteStopKind::Visit);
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
            legs.push_back(std::move(leg));
        }

        if (!legs.empty()) {
            // Coalesce stops at the same (kind, zoneId) and build precedence masks
            struct RawStop {
                RouteStopKind kind = RouteStopKind::Dropoff;
                bool completed = false;
                std::string zoneId;
                std::string zoneName;
                float x = 0.0f, z = 0.0f;
                int deltaSlots = 0;
                std::vector<RouteStopItem> items;
                std::set<int> prereqIndices;  // indices into rawStops
            };
            std::vector<RawStop> rawStops;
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
                if (kind == RouteStopKind::Pickup && planner &&
                    planner->visitedPickupZones.count(zid)) {
                    rs.completed = true;
                }
                rawStops.push_back(std::move(rs));
                stopMap.emplace(k, idx);
                return idx;
            };

            for (const LegSpec& leg : legs) {
                int pkIdx = -1;
                if (leg.hasPickup && !leg.pickupZoneId.empty()) {
                    pkIdx = findOrCreateStop(RouteStopKind::Pickup, leg.pickupZoneId,
                                             leg.pickupZoneName, leg.pickupX, leg.pickupZ);
                    rawStops[static_cast<size_t>(pkIdx)].items.push_back(leg.item);
                    rawStops[static_cast<size_t>(pkIdx)].deltaSlots += leg.item.slots;
                }
                if (!leg.dropoffZoneId.empty()) {
                    const int dpIdx = findOrCreateStop(leg.dropKind, leg.dropoffZoneId,
                                                       leg.dropoffZoneName, leg.dropoffX,
                                                       leg.dropoffZ);
                    rawStops[static_cast<size_t>(dpIdx)].items.push_back(leg.item);
                    if (leg.dropKind == RouteStopKind::Dropoff) {
                        rawStops[static_cast<size_t>(dpIdx)].deltaSlots -= leg.item.slots;
                    }
                    if (pkIdx >= 0 && pkIdx != dpIdx) {
                        rawStops[static_cast<size_t>(dpIdx)].prereqIndices.insert(pkIdx);
                    }
                }
            }

            // Partition completed pickups (already loaded) vs pending stops to optimize
            std::vector<int> doneStops;
            std::vector<int> pendingStops;
            for (int i = 0; i < static_cast<int>(rawStops.size()); ++i) {
                if (rawStops[static_cast<size_t>(i)].completed) doneStops.push_back(i);
                else pendingStops.push_back(i);
            }

            // Map pending raw indices to 0..K-1 and compute pending precedence bitmasks
            const int K = static_cast<int>(pendingStops.size());
            std::unordered_map<int, int> rawToPend;
            for (int i = 0; i < K; ++i) rawToPend[pendingStops[static_cast<size_t>(i)]] = i;

            std::vector<uint32_t> prereqMask(static_cast<size_t>(K), 0);
            for (int i = 0; i < K; ++i) {
                const RawStop& rs = rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
                for (int pr : rs.prereqIndices) {
                    auto it = rawToPend.find(pr);
                    if (it != rawToPend.end() && it->second < 30) {
                        prereqMask[static_cast<size_t>(i)] |= (1u << it->second);
                    }
                }
            }

            // Initial carried slots = slots from already-completed pickups
            int initCarried = 0;
            for (int di : doneStops) initCarried += std::max(0, rawStops[static_cast<size_t>(di)].deltaSlots);

            std::vector<int> bestOrder;
            if (K > 0 && K <= 10) {
                // Exact branch-and-bound precedence-constrained TSP
                float bestCost = 1e30f;
                std::vector<int> curOrder;
                curOrder.reserve(static_cast<size_t>(K));

                auto dfs = [&](auto&& self, uint32_t visitedMask, float cx, float cz, float cost,
                               int carried) -> void {
                    if (cost >= bestCost) return;
                    if (static_cast<int>(curOrder.size()) == K) {
                        bestCost = cost;
                        bestOrder = curOrder;
                        return;
                    }
                    // Try eligible stops in nearest-first order to tighten bound rapidly
                    int cands[10];
                    float cdists[10];
                    int nc = 0;
                    for (int i = 0; i < K; ++i) {
                        const uint32_t bit = 1u << i;
                        if (visitedMask & bit) continue;
                        if ((visitedMask & prereqMask[static_cast<size_t>(i)]) !=
                            prereqMask[static_cast<size_t>(i)]) {
                            continue;
                        }
                        const RawStop& rs =
                            rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
                        cands[nc] = i;
                        cdists[nc] = Dist2D(rs.x - cx, rs.z - cz);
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
                        if (slotBudget > 0 && rs.kind == RouteStopKind::Pickup &&
                            nextCarried > slotBudget) {
                            stepCost += 220.0f * static_cast<float>(nextCarried - slotBudget);
                        }
                        curOrder.push_back(i);
                        self(self, visitedMask | (1u << i), rs.x, rs.z, cost + stepCost,
                             nextCarried);
                        curOrder.pop_back();
                    }
                };
                dfs(dfs, 0u, gs.position.x, gs.position.z, 0.0f, initCarried);
            } else if (K > 10) {
                // Greedy nearest-eligible fallback for very large stop lists
                uint32_t visitedMask = 0;
                float cx = gs.position.x, cz = gs.position.z;
                for (int step = 0; step < K; ++step) {
                    int bestI = -1;
                    float bestD = 1e30f;
                    for (int i = 0; i < K; ++i) {
                        if (i < 30 && (visitedMask & (1u << i))) continue;
                        if (std::find(bestOrder.begin(), bestOrder.end(), i) != bestOrder.end())
                            continue;
                        if (i < 30 &&
                            (visitedMask & prereqMask[static_cast<size_t>(i)]) !=
                                prereqMask[static_cast<size_t>(i)]) {
                            continue;
                        }
                        const RawStop& rs =
                            rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
                        const float d = Dist2D(rs.x - cx, rs.z - cz);
                        if (d < bestD) {
                            bestD = d;
                            bestI = i;
                        }
                    }
                    if (bestI < 0) break;
                    if (bestI < 30) visitedMask |= (1u << bestI);
                    const RawStop& rs =
                        rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(bestI)])];
                    cx = rs.x;
                    cz = rs.z;
                    bestOrder.push_back(bestI);
                }
            }

            // Build final RouteStop list with clear human-readable instructions
            auto formatStop = [&](const RawStop& rs, int stepNum, float prevX, float prevZ) {
                RouteStop st;
                st.stepNumber = stepNum;
                st.kind = rs.kind;
                st.completed = rs.completed;
                st.zoneId = rs.zoneId;
                st.zoneName = rs.zoneName;
                st.x = rs.x;
                st.z = rs.z;
                st.distFromPrev = Dist2D(rs.x - prevX, rs.z - prevZ);
                st.distFromPlayer = Dist2D(rs.x - gs.position.x, rs.z - gs.position.z);
                st.relAngleFromPlayer =
                    RelativeBearingRad(gs, cfg, rs.x - gs.position.x, rs.z - gs.position.z);
                st.deltaSlots = rs.deltaSlots;
                st.items = rs.items;

                const char* verb = "VISIT";
                if (rs.kind == RouteStopKind::Pickup) verb = rs.completed ? "LOADED" : "PICK UP";
                else if (rs.kind == RouteStopKind::Dropoff) verb = "DROP OFF";
                else if (rs.kind == RouteStopKind::Accept) verb = "ACCEPT";
                st.headline = std::string(verb) + " @ " + rs.zoneName;

                // Merge identical cargo types at the same stop for crisp readability
                std::string det;
                if (rs.kind == RouteStopKind::Pickup || rs.kind == RouteStopKind::Dropoff) {
                    struct MergedCargo {
                        std::string name;
                        int count = 0;
                        int slots = 0;
                        bool hasLogs = false;
                        bool hasTracked = false;
                        std::vector<std::string> quests;
                    };
                    std::unordered_map<std::string, MergedCargo> mc;
                    std::vector<std::string> order;
                    for (const RouteStopItem& it : rs.items) {
                        const std::string key = it.cargoId.empty() ? it.note : it.cargoId;
                        auto mit = mc.find(key);
                        if (mit == mc.end()) {
                            order.push_back(key);
                            mit = mc.emplace(key, MergedCargo{}).first;
                            mit->second.name = it.cargoName.empty() ? it.note : it.cargoName;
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
            };

            RoutePlan plan;
            plan.slotBudget = slotBudget;
            plan.autoBundled = autoBundle && !activeBundledKeys.empty();
            plan.hasBundled = !activeBundledKeys.empty();
            plan.bundledJobCount = static_cast<int>(bundledQuestIds.size());

            // Emit already-loaded pickups first (compact completed state) if dropoffs remain
            for (int di : doneStops) {
                plan.stops.push_back(formatStop(rawStops[static_cast<size_t>(di)], 0, gs.position.x,
                                                gs.position.z));
            }

            float prevX = gs.position.x;
            float prevZ = gs.position.z;
            int carried = initCarried;
            int peak = carried;
            int stepNum = 1;
            for (int pendIdx : bestOrder) {
                const RawStop& rs =
                    rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(pendIdx)])];
                if (plan.activeStopIndex < 0) {
                    plan.activeStopIndex = static_cast<int>(plan.stops.size());
                }
                RouteStop st = formatStop(rs, stepNum++, prevX, prevZ);
                plan.totalMeters += st.distFromPrev;
                carried = std::max(0, carried + rs.deltaSlots);
                peak = std::max(peak, carried);
                prevX = rs.x;
                prevZ = rs.z;
                plan.stops.push_back(std::move(st));
            }
            plan.peakSlots = peak;
            plan.active = !plan.stops.empty();
            out.route = std::move(plan);
        }
    }

    return out;
}
