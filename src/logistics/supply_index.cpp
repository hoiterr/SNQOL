// SPDX-License-Identifier: MIT
// Stage 1: Local & regional warehouse/craft indexing, dynamic zone unlocks, gateway graph BFS,
// world-cargo connected-component clustering, and save-revision regional memo cache.
#include "internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace logistics_detail {

namespace {

struct StaticRegionalMemo {
    std::string levelId;
    uint64_t saveRevision = 0;
    uint64_t saveFingerprint = 0;
    size_t siblingCount = 0;
    const LevelInfo* siblingsPtr = nullptr;
    uint64_t siblingsFingerprint = 0;
    std::unordered_map<std::string, EffectiveLevelSources> siblingSources;
    std::unordered_map<std::string, FutureAccum> futureMapDemand;
    std::unordered_map<std::string, FutureAccum> regionFutureDemand;
};

void BuildVehicleIndices(LogisticsBuildContext& ctx) {
    // Keep current-map and region vehicle indices strictly separated so foreign-map vehicles
    // never leak with wrong-map coordinates into current-map Quick Wins / corridors, while
    // tracked cross-map missions still locate mission trailers on sibling maps.
    if (ctx.worldVehicles) {
        for (const WorldVehicleEntry& v : *ctx.worldVehicles) {
            if (v.task.empty()) continue;
            WorldVehicleEntry resolved = ResolveLiveVehiclePos(ctx, v);
            if (!resolved.levelId.empty() && resolved.levelId != ctx.level.id) continue;
            const std::string key = LowerAscii(v.task);
            if (!ctx.currentVehiclesOwned.count(key)) {
                auto ins = ctx.currentVehiclesOwned.emplace(key, std::move(resolved)).first;
                ctx.currentMapVehicleByTask.emplace(key, &ins->second);
            }
        }
    }
    const std::vector<WorldVehicleEntry>* vehicleIndexSource =
        ctx.regionVehicles != nullptr ? ctx.regionVehicles : ctx.worldVehicles;
    if (vehicleIndexSource) {
        for (const WorldVehicleEntry& v : *vehicleIndexSource) {
            if (v.task.empty()) continue;
            const std::string key = LowerAscii(v.task);
            if (!ctx.regionVehiclesOwned.count(key)) {
                auto ins =
                    ctx.regionVehiclesOwned.emplace(key, ResolveLiveVehiclePos(ctx, v)).first;
                ctx.regionVehicleByTask.emplace(key, &ins->second);
            }
        }
    }
}

void ScanQuestFacilityUnlocks(LogisticsBuildContext& ctx) {
    // Track locked facilities (gateways, fuel stations, garages) unlocked by unfinished quests
    // across this map AND sibling maps (e.g. blocked tunnels unlocked from the opposite map),
    // plus downstream quest-unlock counts so high-leverage quests are prioritized.
    std::set<std::string> seenUnlQuests;
    auto scanQuestUnlocks = [&](const std::vector<Quest>& qs) {
        for (const Quest& q : qs) {
            if (!seenUnlQuests.insert(q.id).second) continue;
            const bool done = ctx.save.HasFinishedQuest(q.id);
            if (!done) {
                for (const std::string& b : q.blockers) {
                    if (!ctx.save.HasFinishedQuest(b)) {
                        ctx.directUnlocksCount[b]++;
                    }
                }
            }
            if (q.unlocks.empty()) continue;
            const std::string qTitle = ctx.strings.QuestName(q.id, q.name);

            // Paired cross-map gateway unlocks (e.g. blocked tunnels) list both ends'
            // maps/zones inside the same quest's unlocks array even when the static zone's
            // gwTo field is empty in the level JSON. Record mappings for both ends across
            // current map AND sibling maps so multi-hop gateway BFS can traverse them.
            struct GwEnd {
                std::string map;
                std::string zone;
            };
            std::vector<GwEnd> gwEnds;
            for (const QuestUnlock& u : q.unlocks) {
                if (u.kind != "gateway" || u.zone.empty()) continue;
                // Resolve an omitted map from the zone's owning level (current or sibling).
                std::string endMap = u.map;
                if (endMap.empty()) {
                    if (ctx.level.FindZone(u.zone) != nullptr) {
                        endMap = ctx.level.id;
                    } else {
                        for (const LevelInfo& sib : ctx.siblings) {
                            if (sib.FindZone(u.zone) != nullptr) {
                                endMap = sib.id;
                                break;
                            }
                        }
                    }
                }
                if (endMap.empty()) endMap = ctx.level.id;
                const auto dup = std::find_if(gwEnds.begin(), gwEnds.end(),
                                              [&](const GwEnd& e) {
                                                  return e.map == endMap && e.zone == u.zone;
                                              });
                if (dup == gwEnds.end()) gwEnds.push_back(GwEnd{endMap, u.zone});
            }
            // Pair only an explicit two-map tunnel gate (one end per map); multi-zone unlocks
            // on a single map use the static gwZone reciprocal edges instead of a clique.
            if (gwEnds.size() == 2 && gwEnds[0].map != gwEnds[1].map) {
                const GwEnd& ea = gwEnds[0];
                const GwEnd& eb = gwEnds[1];
                if (done) {
                    ctx.unlockedGatewayDest.try_emplace(ea.zone, eb.map);
                    ctx.unlockedGatewayDest.try_emplace(eb.zone, ea.map);
                } else {
                    if (ea.map == ctx.level.id) {
                        ctx.lockedGatewayByDest.try_emplace(eb.map,
                                                            LockedZoneInfo{q.id, qTitle});
                    }
                    if (eb.map == ctx.level.id) {
                        ctx.lockedGatewayByDest.try_emplace(ea.map,
                                                            LockedZoneInfo{q.id, qTitle});
                    }
                }
            }

            for (const QuestUnlock& u : q.unlocks) {
                if (!u.map.empty() && u.map != ctx.level.id) continue;
                if (u.zone.empty() || u.kind.empty()) continue;
                if (done) {
                    ctx.unlockedZoneKinds[u.zone].insert(u.kind);
                } else {
                    ctx.lockedZoneKinds[u.zone].try_emplace(u.kind, LockedZoneInfo{q.id, qTitle});
                }
            }
        }
    };
    scanQuestUnlocks(ctx.level.quests);
    for (const LevelInfo& sib : ctx.siblings) {
        if (sib.id != ctx.level.id) scanQuestUnlocks(sib.quests);
    }

    // A gateway quest often unlocks the paired arrival zone on the destination map; the
    // physical gateway zone on this map references that zone via gwZone. Propagate the
    // quest lock/unlock onto this map's gateway zone so locked-gateway routing sees it.
    std::unordered_map<std::string, LockedZoneInfo> gwLockedByAnyZone;
    std::unordered_set<std::string> gwUnlockedAnyZone;
    {
        std::set<std::string> seen;
        auto scanAny = [&](const std::vector<Quest>& qs) {
            for (const Quest& q : qs) {
                if (!seen.insert(q.id).second) continue;
                const bool done = ctx.save.HasFinishedQuest(q.id);
                const std::string qTitle = ctx.strings.QuestName(q.id, q.name);
                for (const QuestUnlock& u : q.unlocks) {
                    if (u.kind != "gateway" || u.zone.empty()) continue;
                    if (done) {
                        gwUnlockedAnyZone.insert(u.zone);
                    } else {
                        gwLockedByAnyZone.try_emplace(u.zone, LockedZoneInfo{q.id, qTitle});
                    }
                }
            }
        };
        scanAny(ctx.level.quests);
        for (const LevelInfo& sib : ctx.siblings) {
            if (sib.id != ctx.level.id) scanAny(sib.quests);
        }
    }
    for (const Zone& z : ctx.level.zones) {
        auto relevant = [&](const std::string& key) {
            return !key.empty() && (key == z.name || key == z.gatewayToZone);
        };
        bool unlocked = false;
        for (const std::string& uzone : gwUnlockedAnyZone) {
            if (relevant(uzone)) {
                unlocked = true;
                break;
            }
        }
        const LockedZoneInfo* lock = nullptr;
        for (const auto& [uzone, info] : gwLockedByAnyZone) {
            if (relevant(uzone)) {
                lock = &info;
                break;
            }
        }
        if (unlocked) {
            ctx.unlockedZoneKinds[z.name].insert("gateway");
        } else if (lock != nullptr) {
            ctx.lockedZoneKinds[z.name].try_emplace("gateway", *lock);
        }
    }
}

void ScanGatewaysFuelAndGarage(LogisticsBuildContext& ctx) {
    float bestFuelScore = 1e30f;

    for (const Zone& z : ctx.level.zones) {
        const float dx = z.x - ctx.gs.position.x;
        const float dz = z.z - ctx.gs.position.z;
        const float d = Dist2D(dx, dz);
        const bool isFuelZone = HasZoneBit(z, kZoneBitFuel, "fuel") ||
                                HasZoneBit(z, kZoneBitRefuel, "refuel") ||
                                IsZoneUnlocked(ctx, z.name, "fuel");
        if (isFuelZone && !IsZoneLocked(ctx, z.name, "fuel") && d < bestFuelScore) {
            bestFuelScore = d;
            ctx.out.hasNearestFuel = true;
            ctx.out.nearestFuelIsTrailer = false;
            ctx.out.nearestFuelX = z.x;
            ctx.out.nearestFuelZ = z.z;
            ctx.out.nearestFuelDist = d;
            ctx.out.nearestFuelAngle = RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz);
            const std::string zn = ctx.strings.ZoneName(z);
            ctx.out.nearestFuelLabel = zn.empty() ? "Fuel Station" : zn;
        }
        const bool isGarageZone =
            HasZoneBit(z, kZoneBitGarage, "garage") || IsZoneUnlocked(ctx, z.name, "garage");
        if (isGarageZone && !IsZoneLocked(ctx, z.name, "garage") && d < ctx.out.nearestGarageDist) {
            ctx.out.nearestGarageDist = d;
        }
        const std::string& gwDest = EffectiveGatewayDest(ctx, z);
        if (!gwDest.empty()) {
            if (const LockedZoneInfo* lock = FindZoneLock(ctx, z.name, "gateway")) {
                ctx.lockedGatewayByDest.try_emplace(gwDest, *lock);
            } else {
                const float ang = RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz);
                auto it = ctx.gatewaysByDest.find(gwDest);
                if (it == ctx.gatewaysByDest.end() || d < it->second.dist) {
                    ctx.gatewaysByDest[gwDest] = GatewayRef{&z, d, ang};
                }
                if (d < ctx.nearestAnyGwDist) {
                    ctx.nearestAnyGwDist = d;
                    ctx.nearestAnyGwAngle = ang;
                    ctx.nearestAnyGateway = &z;
                }
            }
        }
    }

    std::unordered_set<std::string> finishedDeliveredVehicleTags;
    for (const Quest& q : ctx.level.quests) {
        const bool finished = ctx.save.HasFinishedQuest(q.id);
        if (q.kind == "task") {
            ++ctx.out.tasksTotal;
            if (finished) ++ctx.out.tasksDone;
        }
        if (finished) {
            for (const QuestStage& st : q.stages) {
                for (const StageTruck& tr : st.trucks) {
                    if (!tr.truckId.empty()) {
                        finishedDeliveredVehicleTags.insert(LowerAscii(tr.truckId));
                    }
                }
            }
        }
    }

    // Also consider parked refuelable trailers (fuel tankers & maintenance trailers, excluding
    // water tanks and already-turned-in mission trailers) so fuel-station-less maps like Island
    // Lake, Pedro Bay, and Imandra guide the player to the nearest real fuel source.
    if (ctx.worldVehicles != nullptr) {
        for (const WorldVehicleEntry& rawV : *ctx.worldVehicles) {
            if (!IsRefuelableWorldVehicle(rawV)) continue;
            if (!rawV.task.empty()) {
                if (ctx.save.HasFinishedQuest(rawV.task) ||
                    finishedDeliveredVehicleTags.count(LowerAscii(rawV.task)) != 0) {
                    continue;
                }
            }
            WorldVehicleEntry v = ResolveLiveVehiclePos(ctx, rawV);
            if (!v.levelId.empty() && v.levelId != ctx.level.id) continue;
            const float dx = v.x - ctx.gs.position.x;
            const float dz = v.z - ctx.gs.position.z;
            const float d = Dist2D(dx, dz);
            // Prefer stations & free fuel trailers over active mission fuel trailers when nearby.
            const float score = v.task.empty() ? d : (d + 350.0f);
            if (score < bestFuelScore) {
                bestFuelScore = score;
                ctx.out.hasNearestFuel = true;
                ctx.out.nearestFuelIsTrailer = true;
                ctx.out.nearestFuelX = v.x;
                ctx.out.nearestFuelZ = v.z;
                ctx.out.nearestFuelDist = d;
                ctx.out.nearestFuelAngle = RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz);
                ctx.out.nearestFuelLabel = RefuelableVehicleLabel(v);
            }
        }
    }
}

void BuildActiveObjectiveIndex(LogisticsBuildContext& ctx) {
    // Index active ObjectiveState by quest id (exact + upper + lower for case-insensitive lookup)
    for (const ObjectiveState& o : ctx.save.active) {
        if (!o.finished) {
            ctx.activeById[o.id] = &o;
            ctx.activeById.try_emplace(UpperAscii(o.id), &o);
            ctx.activeById.try_emplace(LowerAscii(o.id), &o);
        }
    }
}

void BuildRegionalMemo(LogisticsBuildContext& ctx) {
    // Event-driven memoization for position-independent regional data:
    // siblingSources, futureMapDemand, and regionFutureDemand only change when the save
    // revision, active level, or level/sibling data changes (never on player movement).
    // The save content and level data structure are mixed into the key: the game may not
    // bump its save revision within one session, and unit harnesses reuse revision 7000
    // across different saves/maps in a single process.
    uint64_t sibFp = 14695981039346656037ULL;
    auto mixSib = [&](uint64_t v) {
        sibFp ^= v + 0x9e3779b97f4a7c15ULL + (sibFp << 6) + (sibFp >> 2);
    };
    for (const LevelInfo& sib : ctx.siblings) {
        uint64_t idh = 14695981039346656037ULL;
        for (unsigned char c : sib.id) {
            idh ^= c;
            idh *= 1099511628211ULL;
        }
        mixSib(idh);
        mixSib(reinterpret_cast<uintptr_t>(sib.zones.data()));
        mixSib(sib.zones.size());
        mixSib(sib.quests.size());
    }
    // Save-content fingerprint (finished/active/blocked quests + gateway unlocks). Cheap:
    // the save lists are small relative to the region scan and make the cache exact even
    // when SaveState.revision is stale or shared between distinct saves.
    uint64_t saveFp = 14695981039346656037ULL;
    auto mixStr = [&](const std::string& s) {
        for (unsigned char c : s) {
            saveFp ^= c;
            saveFp *= 1099511628211ULL;
        }
        saveFp ^= 0xff;
        saveFp *= 1099511628211ULL;
    };
    mixStr(ctx.level.id);
    mixStr(ctx.save.tracked);
    mixStr(ctx.save.trackedMap);
    mixStr(ctx.save.lastLevel);
    for (const std::string& s : ctx.save.finished) mixStr(s);
    for (const std::string& s : ctx.save.trackedMaps) mixStr(s);
    for (const std::string& s : ctx.save.discovered) mixStr(s);
    for (const std::string& s : ctx.save.trackedZones) mixStr(s);
    mixStr(ctx.save.trackedProgress);
    mixSib(static_cast<uint64_t>(ctx.save.liveCurrStageIdx));
    mixStr(ctx.save.liveCurrObjId);
    for (const ObjectiveState& o : ctx.save.active) {
        mixStr(o.id);
        mixStr(o.map);
        mixSib(static_cast<uint64_t>(o.stageIndex));
        for (const CargoNeed& cn : o.cargos) {
            mixStr(cn.cargo);
            mixStr(cn.zone);
            mixStr(cn.map);
            mixSib(static_cast<uint64_t>(cn.cur));
            mixSib(static_cast<uint64_t>(cn.aim));
        }
    }

    thread_local StaticRegionalMemo s_regionalMemo;
    const bool regionalCacheHit =
        (ctx.save.revision != 0 && s_regionalMemo.saveRevision == ctx.save.revision &&
         s_regionalMemo.saveFingerprint == saveFp &&
         s_regionalMemo.levelId == ctx.level.id &&
         s_regionalMemo.siblingCount == ctx.siblings.size() &&
         s_regionalMemo.siblingsPtr == ctx.siblings.data() &&
         s_regionalMemo.siblingsFingerprint == sibFp);
    if (!regionalCacheHit) {
        s_regionalMemo.levelId = ctx.level.id;
        s_regionalMemo.saveRevision = ctx.save.revision;
        s_regionalMemo.saveFingerprint = saveFp;
        s_regionalMemo.siblingCount = ctx.siblings.size();
        s_regionalMemo.siblingsPtr = ctx.siblings.data();
        s_regionalMemo.siblingsFingerprint = sibFp;
        s_regionalMemo.siblingSources.clear();
        for (const LevelInfo& sib : ctx.siblings) {
            s_regionalMemo.siblingSources.emplace(
                sib.id, IndexLevelSources(sib, ctx.gs, ctx.save, ctx.cfg, ctx.strings, false,
                                          nullptr, &ctx.siblings));
        }

        s_regionalMemo.futureMapDemand.clear();
        s_regionalMemo.regionFutureDemand.clear();
        std::set<std::string> seenFutureQ;
        for (const Quest& q : ctx.level.quests) {
            if (!seenFutureQ.insert(q.id).second) continue;
            if (ctx.save.HasFinishedQuest(q.id)) continue;
            const auto aIt = ctx.activeById.find(q.id);
            const bool isAct = (aIt != ctx.activeById.end());
            if (!isAct && q.kind == "contest") continue;
            const bool blocked = !isAct && QuestBlocked(q, ctx.save);
            size_t startStage = 0;
            if (!blocked) {
                if (isAct) {
                    const int curIdx = MatchStage(q, aIt->second->zones, aIt->second);
                    startStage = curIdx < 0 ? 1 : static_cast<size_t>(curIdx + 1);
                } else {
                    startStage = 1;  // stage 0 is emitted as the open-job candidate
                }
            }
            for (size_t si = startStage; si < q.stages.size(); ++si) {
                for (const StageDelivery& sd : q.stages[si].deliveries) {
                    if (!sd.map.empty() && sd.map != ctx.level.id) continue;
                    if (sd.count <= 0) continue;
                    auto& fa = s_regionalMemo.futureMapDemand[sd.cargo];
                    fa.total += sd.count;
                    fa.jobs.insert(q.id);
                    if (fa.nextZone.empty() && !sd.zone.empty()) {
                        fa.nextZone = sd.zone;
                        fa.nextStage = static_cast<int>(si) + 1;
                    }
                }
            }
        }
        for (const LevelInfo& sib : ctx.siblings) {
            if (sib.id == ctx.level.id) continue;
            std::set<std::string> seenSibQ;
            for (const Quest& q : sib.quests) {
                if (!seenSibQ.insert(q.id).second) continue;
                if (ctx.save.HasFinishedQuest(q.id)) continue;
                const auto aIt = ctx.activeById.find(q.id);
                if (aIt != ctx.activeById.end()) {
                    std::set<int> seenAct;
                    for (const CargoNeed& cn : aIt->second->cargos) {
                        if (!cn.map.empty() && cn.map != sib.id) continue;
                        if (cn.actionId > 0 && !seenAct.insert(cn.actionId).second) continue;
                        const int rem = std::max(0, cn.aim - cn.cur);
                        if (rem <= 0) continue;
                        auto& fa = s_regionalMemo.regionFutureDemand[cn.cargo];
                        fa.total += rem;
                        fa.jobs.insert(q.id);
                        fa.byMap[sib.id] += rem;
                    }
                    const int curIdx = MatchStage(q, aIt->second->zones, aIt->second);
                    for (size_t si = static_cast<size_t>(std::max(0, curIdx) + 1);
                         si < q.stages.size(); ++si) {
                        for (const StageDelivery& sd : q.stages[si].deliveries) {
                            if (!sd.map.empty() && sd.map != sib.id) continue;
                            if (sd.count <= 0) continue;
                            auto& fa = s_regionalMemo.regionFutureDemand[sd.cargo];
                            fa.total += sd.count;
                            fa.jobs.insert(q.id);
                            fa.byMap[sib.id] += sd.count;
                        }
                    }
                } else if (q.kind != "contest") {
                    for (const QuestStage& st : q.stages) {
                        for (const StageDelivery& sd : st.deliveries) {
                            if (!sd.map.empty() && sd.map != sib.id) continue;
                            if (sd.count <= 0) continue;
                            auto& fa = s_regionalMemo.regionFutureDemand[sd.cargo];
                            fa.total += sd.count;
                            fa.jobs.insert(q.id);
                            fa.byMap[sib.id] += sd.count;
                        }
                    }
                }
            }
        }
    }
    ctx.siblingSources = &s_regionalMemo.siblingSources;
    ctx.futureMapDemand = &s_regionalMemo.futureMapDemand;
    ctx.regionFutureDemand = &s_regionalMemo.regionFutureDemand;
}

}  // namespace

EffectiveLevelSources IndexLevelSources(const LevelInfo& level, const GameState& gs,
                                        const SaveState& save, const Config& cfg,
                                        const StringTable& strings, bool usePlayerOrigin,
                                        RoadRouteCache* routeCache,
                                        const std::vector<LevelInfo>* siblings,
                                        uint64_t levelClearedMask) {
    EffectiveLevelSources res;

    // Collect unlocked zone loads/crafts from finished quests + unlockable hints from unfinished quests
    std::set<std::string> seenUnlQ;
    auto scanQuestSourceUnlocks = [&](const std::vector<Quest>& qs) {
        for (const Quest& q : qs) {
            if (!seenUnlQ.insert(q.id).second || q.unlocks.empty()) continue;
            const bool finished = save.HasFinishedQuest(q.id);
            if (finished) {
                for (const QuestUnlock& u : q.unlocks) {
                    if (!u.map.empty() && u.map != level.id) continue;
                    if (u.zone.empty()) continue;
                    auto& dloads = res.dynamicZoneLoads[u.zone];
                    dloads.insert(dloads.end(), u.loads.begin(), u.loads.end());
                    auto& dcrafts = res.dynamicZoneCrafts[u.zone];
                    dcrafts.insert(dcrafts.end(), u.crafts.begin(), u.crafts.end());
                }
            } else {
                const std::string qTitle = strings.QuestName(q.id, q.name);
                const bool blocked = QuestBlocked(q, save);
                for (const QuestUnlock& u : q.unlocks) {
                    if (!u.map.empty() && u.map != level.id) continue;
                    std::string zName;
                    if (!u.zone.empty()) {
                        if (const Zone* uz = level.FindZone(u.zone)) {
                            zName = strings.ZoneName(*uz);
                        } else {
                            zName = PrettifyName(u.zone);
                        }
                    }
                    auto recordUnlockCargo = [&](const std::string& cid) {
                        if (cid.empty()) return;
                        if (!blocked) {
                            res.unlockableBy.try_emplace(cid, qTitle);
                            res.unlockableQuestIdByCargo.try_emplace(cid, q.id);
                            if (!zName.empty()) res.unlockableZoneByCargo.try_emplace(cid, zName);
                        } else {
                            res.blockedUnlockableBy.try_emplace(cid, qTitle);
                            if (!zName.empty()) {
                                res.blockedUnlockableZoneByCargo.try_emplace(cid, zName);
                            }
                        }
                    };
                    for (const ZoneCargo& ld : u.loads) recordUnlockCargo(ld.cargo);
                    for (const CraftRecipe& cr : u.crafts) recordUnlockCargo(cr.output);
                }
            }
        }
    };
    scanQuestSourceUnlocks(level.quests);
    if (siblings != nullptr) {
        for (const LevelInfo& sib : *siblings) {
            if (sib.id != level.id) scanQuestSourceUnlocks(sib.quests);
        }
    }

    const bool useRoadDist =
        usePlayerOrigin && gs.valid && routeCache && level.roadGrid && level.roadGrid->loaded();
    const HeadingFrame heading = usePlayerOrigin ? HeadingFrame::From(gs, cfg) : HeadingFrame{};

    for (const Zone& z : level.zones) {
        const auto dynLoadIt = res.dynamicZoneLoads.find(z.name);
        const auto dynCraftIt = res.dynamicZoneCrafts.find(z.name);
        const bool hasDynLoads = dynLoadIt != res.dynamicZoneLoads.end();
        const bool hasDynCrafts = dynCraftIt != res.dynamicZoneCrafts.end();
        if (z.loads.empty() && z.crafts.empty() && !hasDynLoads && !hasDynCrafts) continue;

        // Avoid running road A* to warehouses whose stock is completely depleted and have no crafts.
        bool anyAvailable = !z.crafts.empty() || hasDynCrafts;
        if (!anyAvailable) {
            for (const ZoneCargo& ld : z.loads) {
                if (LookupZoneStock(save, level.id, z.name, ld.cargo, ld.count) != 0) {
                    anyAvailable = true;
                    break;
                }
            }
        }
        if (!anyAvailable && hasDynLoads) {
            for (const ZoneCargo& ld : dynLoadIt->second) {
                if (LookupZoneStock(save, level.id, z.name, ld.cargo, ld.count) != 0) {
                    anyAvailable = true;
                    break;
                }
            }
        }
        if (!anyAvailable) continue;

        const float dx = usePlayerOrigin ? (z.x - gs.position.x) : 0.0f;
        const float dz = usePlayerOrigin ? (z.z - gs.position.z) : 0.0f;
        float d = usePlayerOrigin ? Dist2D(dx, dz) : 0.0f;
        if (useRoadDist && d > 20.0f) {
            const RoadPathResult& rp = routeCache->GetOrComputeWithClearedMask(
                *level.roadGrid, gs.position.x, gs.position.z, z.x, z.z, levelClearedMask, true,
                false);
            if (rp.valid && rp.roadMeters > 0.0f) d = rp.roadMeters;
        }
        const float ang = usePlayerOrigin ? heading.BearingRad(dx, dz) : 0.0f;
        const std::string zDisplay = strings.ZoneName(z);

        auto addLoad = [&](const ZoneCargo& ld) {
            const int stock = LookupZoneStock(save, level.id, z.name, ld.cargo, ld.count);
            if (stock == 0) return;  // depleted warehouse
            res.availableCargos.insert(ld.cargo);
            const LocalSource src{&z, zDisplay, false, stock, d, ang, {}, {}, 1, false, {}};
            auto& vec = res.all[ld.cargo];
            bool dupZone = false;
            for (LocalSource& ex : vec) {
                if (ex.zone == &z && !ex.isCraft) {
                    if (stock < 0 || (ex.stock >= 0 && stock > ex.stock)) ex.stock = stock;
                    dupZone = true;
                    break;
                }
            }
            if (!dupZone) vec.push_back(src);
            auto it = res.best.find(ld.cargo);
            if (it == res.best.end() || it->second.isCraft || d < it->second.dist) {
                res.best[ld.cargo] = src;
            }
        };
        auto addCraft = [&](const CraftRecipe& cr) {
            res.availableCargos.insert(cr.output);
            const LocalSource src{&z,
                                  zDisplay,
                                  true,
                                  -1,
                                  d,
                                  ang,
                                  FormatCraftHint(cr, strings),
                                  cr.inputs,
                                  std::max(1, cr.outCount),
                                  false,
                                  {}};
            auto& vec = res.all[cr.output];
            bool dupZone = false;
            for (LocalSource& ex : vec) {
                if (ex.zone == &z && ex.isCraft) {
                    dupZone = true;
                    break;
                }
            }
            if (!dupZone) vec.push_back(src);
            auto it = res.best.find(cr.output);
            if (it == res.best.end() || (it->second.isCraft && d < it->second.dist)) {
                res.best[cr.output] = src;
            }
        };

        for (const ZoneCargo& ld : z.loads) addLoad(ld);
        if (hasDynLoads) {
            for (const ZoneCargo& ld : dynLoadIt->second) addLoad(ld);
        }
        for (const CraftRecipe& cr : z.crafts) addCraft(cr);
        if (hasDynCrafts) {
            for (const CraftRecipe& cr : dynCraftIt->second) addCraft(cr);
        }
    }
    return res;
}

static void AddStagedCargoSources(LogisticsBuildContext& ctx) {
    for (const StagedCargoRecord& rec : ctx.out.stagedCargo) {
        if (rec.mapId != ctx.level.id || rec.Available() <= 0) continue;
        const Zone* z = ctx.level.FindZone(rec.locationId);
        if (z == nullptr) continue;
        LocalSource src;
        src.zone = z;
        src.zoneDisplayName = rec.locationName.empty() ? ctx.strings.ZoneName(*z)
                                                       : rec.locationName;
        src.isCraft = false;
        src.isStaged = true;
        src.stagedLocationId = rec.locationId;
        src.stock = rec.Available();
        const float dx = z->x - ctx.gs.position.x;
        const float dz = z->z - ctx.gs.position.z;
        src.dist = ctx.gs.valid ? Dist2D(dx, dz) : 0.0f;
        src.relAngle = ctx.gs.valid ? RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz) : 0.0f;
        ctx.sources.availableCargos.insert(rec.cargoId);
        auto& vec = ctx.sources.all[rec.cargoId];
        bool dup = false;
        for (LocalSource& ex : vec) {
            if (ex.isStaged && ex.zone == z) {
                // Multiple confirmed lots at one spot share the same retrieval source.
                ex.stock += src.stock;
                src.stock = ex.stock;
                dup = true;
                break;
            }
        }
        if (!dup) vec.push_back(src);
        auto bit = ctx.sources.best.find(rec.cargoId);
        if (bit == ctx.sources.best.end() ||
            (!bit->second.isCraft && src.dist < bit->second.dist)) {
            ctx.sources.best[rec.cargoId] = src;
        } else if (bit->second.isStaged && bit->second.zone == z) {
            bit->second.stock = src.stock;
        }
    }
}

void BuildSupplyAndRegionIndex(LogisticsBuildContext& ctx) {
    BuildVehicleIndices(ctx);
    ScanQuestFacilityUnlocks(ctx);
    ScanGatewaysFuelAndGarage(ctx);
    BuildActiveObjectiveIndex(ctx);
    ctx.out.stagedCargo =
        ReconcileStagedCargo(ctx.save, ctx.level, ctx.strings, ctx.siblings);
    ctx.sources = IndexLevelSources(ctx.level, ctx.gs, ctx.save, ctx.cfg, ctx.strings, true,
                                    ctx.haveRoadGrid ? ctx.routeCache : nullptr, &ctx.siblings,
                                    ctx.levelClearedMask);
    AddStagedCargoSources(ctx);
    BuildRegionalMemo(ctx);
}

WorldVehicleEntry ResolveLiveVehiclePos(const LogisticsBuildContext& ctx,
                                        const WorldVehicleEntry& v) {
    WorldVehicleEntry copy = v;
    // The live ObjectiveTruckResolver is authoritative for which map a mission vehicle is
    // currently on; apply it before validating live marker coordinates on this map.
    auto applyLiveLevel = [&](const std::string& key) {
        if (key.empty()) return;
        if (const auto lit = ctx.save.liveObjectiveTruckLevels.find(key);
            lit != ctx.save.liveObjectiveTruckLevels.end() && !lit->second.empty()) {
            copy.levelId = lit->second;
        }
    };
    applyLiveLevel(copy.task);
    if (copy.task.empty() || copy.levelId.empty()) applyLiveLevel(copy.id);
    auto chkPos = [&](const std::string& key) {
        if (key.empty()) return false;
        if (const auto it = ctx.save.liveObjectivePositions.find(key);
            it != ctx.save.liveObjectivePositions.end()) {
            // Marker positions come from the current map's marker provider; never pull a
            // known off-map vehicle onto this map with an unverified marker coordinate.
            if (!copy.levelId.empty() && copy.levelId != ctx.level.id) return false;
            copy.x = it->second.x;
            copy.z = it->second.z;
            if (copy.levelId.empty()) copy.levelId = ctx.level.id;
            return true;
        }
        return false;
    };
    if (!chkPos(copy.task)) chkPos(copy.id);
    return copy;
}

const WorldVehicleEntry* FindWorldVehicle(const LogisticsBuildContext& ctx,
                                          const std::string& truckId) {
    if (truckId.empty()) return nullptr;
    const auto it = ctx.currentMapVehicleByTask.find(LowerAscii(truckId));
    return it != ctx.currentMapVehicleByTask.end() ? it->second : nullptr;
}

const WorldVehicleEntry* FindRegionVehicle(const LogisticsBuildContext& ctx,
                                           const std::string& truckId) {
    if (truckId.empty()) return nullptr;
    const auto it = ctx.regionVehicleByTask.find(LowerAscii(truckId));
    if (it != ctx.regionVehicleByTask.end()) return it->second;
    return FindWorldVehicle(ctx, truckId);
}

bool IsMissionTrailerHitched(const LogisticsBuildContext& ctx, const std::string& truckId,
                             const WorldVehicleEntry* veh) {
    if (ctx.save.attachedTrailerName.empty()) return false;
    const std::string att = LowerAscii(ctx.save.attachedTrailerName);
    if (veh && !veh->id.empty()) {
        const std::string vid = LowerAscii(veh->id);
        if (att == vid || att.find(vid) != std::string::npos ||
            vid.find(att) != std::string::npos) {
            return true;
        }
    }
    if (!truckId.empty()) {
        const std::string tid = LowerAscii(truckId);
        if (att == tid || att.find(tid) != std::string::npos ||
            tid.find(att) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string FormatVehicleLabel(const std::string& truckId, const WorldVehicleEntry* veh) {
    if (veh && !veh->displayName.empty()) return veh->displayName;
    if (veh && !veh->id.empty()) return PrettifyName(veh->id);
    return PrettifyName(truckId);
}

std::string BlockerTitleOf(const LogisticsBuildContext& ctx, const std::string& qid) {
    if (qid.empty()) return {};
    const Quest* bq = ctx.level.FindQuest(qid);
    return ctx.strings.QuestName(qid, bq ? bq->name : std::string{});
}

const LockedZoneInfo* FindZoneLock(const LogisticsBuildContext& ctx, const std::string& zoneName,
                                   const char* kind) {
    const auto zit = ctx.lockedZoneKinds.find(zoneName);
    if (zit == ctx.lockedZoneKinds.end()) return nullptr;
    const auto kit = zit->second.find(kind);
    return kit != zit->second.end() ? &kit->second : nullptr;
}

bool IsZoneLocked(const LogisticsBuildContext& ctx, const std::string& zoneName, const char* kind) {
    return FindZoneLock(ctx, zoneName, kind) != nullptr;
}

bool IsZoneUnlocked(const LogisticsBuildContext& ctx, const std::string& zoneName,
                    const char* kind) {
    const auto zit = ctx.unlockedZoneKinds.find(zoneName);
    return zit != ctx.unlockedZoneKinds.end() && zit->second.count(kind) != 0;
}

const std::string& EffectiveGatewayDest(const LogisticsBuildContext& ctx, const Zone& z) {
    if (!z.gatewayToMap.empty()) return z.gatewayToMap;
    const auto it = ctx.unlockedGatewayDest.find(z.name);
    static const std::string kEmptyStr;
    return it != ctx.unlockedGatewayDest.end() ? it->second : kEmptyStr;
}

GatewayHopResult FindNextGatewayToward(const LogisticsBuildContext& ctx,
                                       const std::string& targetMapId) {
    // Multi-hop region gateway BFS: returns the first-hop unlocked (or fallback locked)
    // gateway on `level.id` toward `targetMapId`, handling 1-hop unlocked & 2-hop chains.
    GatewayHopResult res;
    if (targetMapId.empty() || targetMapId == ctx.level.id) return res;
    if (const auto directIt = ctx.gatewaysByDest.find(targetMapId);
        directIt != ctx.gatewaysByDest.end() && directIt->second.zone != nullptr) {
        res.gateway = directIt->second.zone;
        return res;
    }

    struct Edge {
        std::string toMap;
        const Zone* firstHop = nullptr;
        float dist = 0.0f;
        bool locked = false;
        std::string lockTitle;
    };
    std::unordered_map<std::string, std::vector<Edge>> adj;
    for (const auto& [dest, gref] : ctx.gatewaysByDest) {
        if (gref.zone) adj[ctx.level.id].push_back(Edge{dest, gref.zone, gref.dist, false, {}});
    }
    for (const Zone& z : ctx.level.zones) {
        const std::string& gwDest = EffectiveGatewayDest(ctx, z);
        if (gwDest.empty()) continue;
        if (const LockedZoneInfo* lock = FindZoneLock(ctx, z.name, "gateway")) {
            const float d = Dist2D(z.x - ctx.gs.position.x, z.z - ctx.gs.position.z);
            adj[ctx.level.id].push_back(Edge{gwDest, &z, d, true, lock->questTitle});
        }
    }
    for (const LevelInfo& sib : ctx.siblings) {
        if (sib.id == ctx.level.id) continue;
        for (const Zone& z : sib.zones) {
            const std::string& dest = EffectiveGatewayDest(ctx, z);
            if (dest.empty()) continue;
            adj[sib.id].push_back(Edge{dest, nullptr, 0.0f, false, {}});
        }
    }

    auto runBfs = [&](bool allowLocked) -> GatewayHopResult {
        std::unordered_map<std::string, GatewayHopResult> firstHopOf;
        std::vector<std::string> q;
        firstHopOf[ctx.level.id] = GatewayHopResult{};
        q.push_back(ctx.level.id);
        for (size_t qi = 0; qi < q.size(); ++qi) {
            const std::string cur = q[qi];
            const auto eit = adj.find(cur);
            if (eit == adj.end()) continue;
            auto edges = eit->second;
            std::sort(edges.begin(), edges.end(),
                      [](const Edge& a, const Edge& b) { return a.dist < b.dist; });
            for (const Edge& e : edges) {
                if (e.locked && !allowLocked) continue;
                if (firstHopOf.count(e.toMap)) continue;
                GatewayHopResult step = (cur == ctx.level.id)
                                            ? GatewayHopResult{e.firstHop, e.locked, e.lockTitle}
                                            : firstHopOf[cur];
                firstHopOf[e.toMap] = step;
                if (e.toMap == targetMapId) return step;
                q.push_back(e.toMap);
            }
        }
        return {};
    };
    res = runBfs(false);
    if (res.gateway != nullptr) return res;
    return runBfs(true);
}

RemoteCandidate FindRemoteSource(const LogisticsBuildContext& ctx, const std::string& cargoId) {
    RemoteCandidate best;
    if (!ctx.siblingSources) return best;
    const auto& siblingSources = *ctx.siblingSources;

    auto pickBulkOnSibling = [](const std::vector<LocalSource>& vec) -> const LocalSource* {
        const LocalSource* b = nullptr;
        for (const LocalSource& src : vec) {
            if (!b) {
                b = &src;
                continue;
            }
            if (src.isCraft != b->isCraft) {
                if (!src.isCraft) b = &src;
                continue;
            }
            const bool srcUnl = (src.stock < 0);
            const bool bUnl = (b->stock < 0);
            if (srcUnl != bUnl) {
                if (srcUnl) b = &src;
                continue;
            }
            if (!srcUnl && src.stock != b->stock) {
                if (src.stock > b->stock) b = &src;
                continue;
            }
            if (src.dist < b->dist) b = &src;
        }
        return b;
    };

    for (const LevelInfo& sib : ctx.siblings) {
        if (sib.id == ctx.level.id) continue;
        const auto sit = siblingSources.find(sib.id);
        if (sit == siblingSources.end()) continue;
        const auto allIt = sit->second.all.find(cargoId);
        const LocalSource* bulk = (allIt != sit->second.all.end() && !allIt->second.empty())
                                      ? pickBulkOnSibling(allIt->second)
                                      : nullptr;
        if (!bulk) {
            const auto cit = sit->second.best.find(cargoId);
            if (cit == sit->second.best.end()) continue;
            bulk = &cit->second;
        }
        const auto gwIt = ctx.gatewaysByDest.find(sib.id);
        const bool direct = gwIt != ctx.gatewaysByDest.end();
        if (!best.mapId.empty()) {
            if (best.directGateway && !direct) continue;
            if (best.directGateway == direct) {
                const bool bUnl = (best.stock < 0);
                const bool cUnl = (bulk->stock < 0);
                if (bUnl != cUnl) {
                    if (bUnl) continue;
                } else if (direct) {
                    if (gwIt->second.dist > best.gatewayDist + 1e-3f) continue;
                    if (std::fabs(gwIt->second.dist - best.gatewayDist) <= 1e-3f &&
                        sib.id >= best.mapId) {
                        continue;
                    }
                } else if (sib.id >= best.mapId) {
                    continue;
                }
            }
        }
        best.mapId = sib.id;
        best.mapName = ctx.strings.LevelName(sib.id);
        best.zoneName = bulk->zoneDisplayName;
        best.stock = bulk->stock;
        best.directGateway = direct;
        if (direct) {
            best.gatewayZoneId = gwIt->second.zone->name;
            best.gatewayZoneName = ctx.strings.ZoneName(*gwIt->second.zone);
            best.gatewayX = gwIt->second.zone->x;
            best.gatewayZ = gwIt->second.zone->z;
            best.gatewayDist = gwIt->second.dist;
            best.gatewayAngle = gwIt->second.angle;
        } else {
            // Multi-hop source: use the first-hop gateway that actually leads toward this
            // sibling map, never an arbitrary nearest gateway that may point elsewhere.
            const GatewayHopResult hop = FindNextGatewayToward(ctx, sib.id);
            if (hop.gateway != nullptr) {
                const float dx = hop.gateway->x - ctx.gs.position.x;
                const float dz = hop.gateway->z - ctx.gs.position.z;
                best.gatewayZoneId = hop.gateway->name;
                best.gatewayZoneName = ctx.strings.ZoneName(*hop.gateway);
                best.gatewayX = hop.gateway->x;
                best.gatewayZ = hop.gateway->z;
                best.gatewayDist = Dist2D(dx, dz);
                best.gatewayAngle = RelativeBearingRad(ctx.gs, ctx.cfg, dx, dz);
            }
        }
    }
    if (!best.mapId.empty()) return best;

    // Second pass: if no sibling currently stocks this cargo, report an unlockable remote source.
    for (int pass = 0; pass < 2 && best.mapId.empty(); ++pass) {
        const bool allowBlocked = (pass == 1);
        for (const LevelInfo& sib : ctx.siblings) {
            if (sib.id == ctx.level.id) continue;
            const auto sit = siblingSources.find(sib.id);
            if (sit == siblingSources.end()) continue;
            const auto& uMap =
                allowBlocked ? sit->second.blockedUnlockableBy : sit->second.unlockableBy;
            const auto& zMap = allowBlocked ? sit->second.blockedUnlockableZoneByCargo
                                            : sit->second.unlockableZoneByCargo;
            const auto uit = uMap.find(cargoId);
            if (uit == uMap.end()) continue;
            best.mapId = sib.id;
            best.mapName = ctx.strings.LevelName(sib.id);
            const auto zit = zMap.find(cargoId);
            best.zoneName = (zit != zMap.end()) ? zit->second : std::string("Warehouse");
            best.unlockQuestTitle = uit->second;
            best.unlockBlocked = allowBlocked;
            break;
        }
    }
    return best;
}

static bool ReserveStagedAtLocation(LogisticsBuildContext& ctx, const std::string& locationId,
                                    const std::string& cargoId, int quantity) {
    if (quantity <= 0) return true;
    if (!ReserveStagedCargo(ctx.out.stagedCargo, ctx.level.id, locationId, cargoId, quantity)) {
        return false;
    }
    int avail = 0;
    for (const StagedCargoRecord& rec : ctx.out.stagedCargo) {
        if (rec.mapId == ctx.level.id && rec.locationId == locationId &&
            rec.cargoId == cargoId) {
            avail += rec.Available();
        }
    }
    if (auto it = ctx.sources.all.find(cargoId); it != ctx.sources.all.end()) {
        for (LocalSource& ls : it->second) {
            if (ls.isStaged && ls.zone != nullptr && ls.zone->name == locationId) {
                ls.stock = avail;
            }
        }
    }
    if (auto bit = ctx.sources.best.find(cargoId);
        bit != ctx.sources.best.end() && bit->second.isStaged && bit->second.zone != nullptr &&
        bit->second.zone->name == locationId) {
        bit->second.stock = avail;
    }
    return true;
}

bool ReserveStagedSource(LogisticsBuildContext& ctx, const LocalSource& src,
                         const std::string& cargoId, int quantity) {
    if (!src.isStaged || src.zone == nullptr || quantity <= 0) return false;
    const std::string locationId =
        src.stagedLocationId.empty() ? src.zone->name : src.stagedLocationId;
    return ReserveStagedAtLocation(ctx, locationId, cargoId, quantity);
}

bool ReserveStagedTripPickup(LogisticsBuildContext& ctx, const std::string& mapId,
                             const std::string& locationId, const std::string& cargoId,
                             int quantity) {
    if (quantity <= 0) return true;
    if (mapId != ctx.level.id) return false;
    return ReserveStagedAtLocation(ctx, locationId, cargoId, quantity);
}

const LocalSource* ChooseBestSource(const LogisticsBuildContext& ctx, const std::string& cargoId,
                                    bool hasDrop, float dropX, float dropZ, int neededCount,
                                    const std::set<std::string>& preferredZones, bool useRoadHaul) {
    // Multi-warehouse optimal source selector: instead of tunnel-visioning on the single
    // player-nearest warehouse, pick the warehouse minimizing total trip (player -> wh -> drop),
    // with strong preference for co-loading at a warehouse already visited by the tracked job
    // and sufficient stock (conserving limited-stock warehouses when unlimited stock is close).
    const auto ait = ctx.sources.all.find(cargoId);
    if (ait == ctx.sources.all.end() || ait->second.empty()) return nullptr;
    const auto& cands = ait->second;
    auto stagedInsufficient = [&](const LocalSource& src) {
        return src.isStaged && neededCount > 0 && src.stock >= 0 && src.stock < neededCount;
    };
    if (cands.size() == 1) {
        if (!cands[0].zone || stagedInsufficient(cands[0])) return nullptr;
        return &cands[0];
    }

    const LocalSource* bestSrc = nullptr;
    float bestCost = 1e30f;
    // Road haul estimates dominate the cost when many warehouses compete for one cargo, and
    // full A* per (warehouse, dropoff) pair was the single biggest cost in region builds on
    // large maps. Bound the number of road evaluations per call: keep Euclidean screening for
    // every candidate, and only run road paths for the best few straight-line candidates.
    if (useRoadHaul && hasDrop && ctx.haveRoadGrid && ctx.routeCache && cands.size() > 3) {
        std::vector<size_t> order;
        order.reserve(cands.size());
        for (size_t i = 0; i < cands.size(); ++i) {
            if (cands[i].zone && !stagedInsufficient(cands[i])) order.push_back(i);
        }
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            const float da = Dist2D(dropX - cands[a].zone->x, dropZ - cands[a].zone->z) +
                             cands[a].dist;
            const float db = Dist2D(dropX - cands[b].zone->x, dropZ - cands[b].zone->z) +
                             cands[b].dist;
            if (da != db) return da < db;
            return a < b;
        });
        const size_t kRoadEvalLimit = 4;
        std::vector<float> roadEst(cands.size(), -1.0f);
        for (size_t k = 0; k < std::min(order.size(), kRoadEvalLimit); ++k) {
            const LocalSource& src = cands[order[k]];
            const float straight = Dist2D(dropX - src.zone->x, dropZ - src.zone->z);
            if (straight <= 25.0f) {
                roadEst[order[k]] = straight;
                continue;
            }
            const RoadPathResult& rp = ctx.routeCache->GetOrComputeWithClearedMask(
                *ctx.level.roadGrid, src.zone->x, src.zone->z, dropX, dropZ,
                ctx.levelClearedMask, true, true);
            roadEst[order[k]] = (rp.valid && rp.roadMeters > 0.0f) ? rp.roadMeters : straight;
        }
        const LocalSource* bestSrc = nullptr;
        float bestCost = 1e30f;
        for (size_t i = 0; i < cands.size(); ++i) {
            const LocalSource& src = cands[i];
            if (!src.zone || stagedInsufficient(src)) continue;
            const float straight = Dist2D(dropX - src.zone->x, dropZ - src.zone->z);
            const float haulEst = roadEst[i] >= 0.0f ? roadEst[i] : straight;
            float cost = src.dist + haulEst;
            if (!preferredZones.empty() && preferredZones.count(src.zone->name)) cost -= 450.0f;
            if (src.isCraft) cost += 420.0f;
            if (neededCount > 0 && src.stock > 0) {
                if (src.stock < neededCount) cost += 1450.0f;
                else if (src.stock <= neededCount) cost += 45.0f;
            }
            if (cost < bestCost) {
                bestCost = cost;
                bestSrc = &src;
            }
        }
        return bestSrc;
    }
    for (const LocalSource& src : cands) {
        if (!src.zone || stagedInsufficient(src)) continue;
        float haulEst = 0.0f;
        if (hasDrop) {
            const float straight = Dist2D(dropX - src.zone->x, dropZ - src.zone->z);
            if (useRoadHaul && ctx.haveRoadGrid && ctx.routeCache && straight > 25.0f) {
                const RoadPathResult& rp = ctx.routeCache->GetOrComputeWithClearedMask(
                    *ctx.level.roadGrid, src.zone->x, src.zone->z, dropX, dropZ,
                    ctx.levelClearedMask, true, true);
                haulEst = (rp.valid && rp.roadMeters > 0.0f) ? rp.roadMeters : straight;
            } else {
                haulEst = straight;
            }
        }
        float cost = src.dist + haulEst;
        if (!preferredZones.empty() && preferredZones.count(src.zone->name)) {
            cost -= 450.0f;  // co-load at an already-visited warehouse (saves an entire stop)
        }
        if (src.isCraft) {
            cost += 420.0f;  // ready warehouse beats crafting unless crafting is far closer
        }
        if (neededCount > 0 && src.stock > 0) {
            if (src.stock < neededCount) {
                cost += 1450.0f;  // insufficient stock forces a second warehouse stop
            } else if (src.stock <= neededCount) {
                cost += 45.0f;  // gentle tie-breaker to conserve finite-stock warehouses
            }
        }
        if (cost < bestCost) {
            bestCost = cost;
            bestSrc = &src;
        }
    }
    return bestSrc;
}

std::vector<SpawnSpotEntry> CollectUnpickedSpawnSpots(const LogisticsBuildContext& ctx,
                                                      const QuestStage& st,
                                                      const std::string& cargoId,
                                                      bool isQuestActive, int carriedTotal,
                                                      int neededTotal, int* rawSpotCountOut) {
    std::vector<SpawnSpotEntry> spots;
    for (const StageDelivery& sp : st.spawns) {
        if (!sp.map.empty() && sp.map != ctx.level.id) continue;
        if (sp.cargo != cargoId) continue;
        if (const Zone* sz = ctx.level.FindZone(sp.zone)) {
            auto it = std::find_if(spots.begin(), spots.end(),
                                   [&](const SpawnSpotEntry& e) { return e.zone == sz; });
            if (it != spots.end()) it->count += std::max(1, sp.count);
            else spots.push_back(SpawnSpotEntry{sz, std::max(1, sp.count)});
        }
    }
    if (rawSpotCountOut) *rawSpotCountOut = static_cast<int>(spots.size());
    if (spots.empty()) return spots;

    bool liveMatched = false;
    if (isQuestActive && ctx.save.worldCargoPositionsValid) {
        std::vector<Vec3> worldPts;
        if (const auto wIt = ctx.save.worldCargoPositions.find(cargoId);
            wIt != ctx.save.worldCargoPositions.end()) {
            worldPts = wIt->second;
        }
        int skipOnRig = 0;
        if (const auto ecIt = ctx.effectiveCarried.find(cargoId);
            ecIt != ctx.effectiveCarried.end()) {
            const int trunksPerLoad = LogTrunksPerLoadFor(cargoId);
            const int looseTrunks = std::max(0, ecIt->second.looseCount) * trunksPerLoad;
            const int packedTrunks = trunksPerLoad > 1
                                         ? std::max(0, ecIt->second.packedCount) * trunksPerLoad
                                         : 0;
            skipOnRig = looseTrunks + packedTrunks;
        }
        if (skipOnRig > 0 && !worldPts.empty() && ctx.gs.valid) {
            int erased = 0;
            for (auto it = worldPts.begin(); it != worldPts.end() && erased < skipOnRig;) {
                if (IsPointInRigLooseEnvelope(*it, ctx.gs.position, ctx.gs.forward,
                                              ctx.save.trailerAttached)) {
                    it = worldPts.erase(it);
                    ++erased;
                } else {
                    ++it;
                }
            }
        }
        std::vector<SpawnSpotEntry> alive;
        for (const SpawnSpotEntry& sp : spots) {
            int nearCount = 0;
            for (const Vec3& wp : worldPts) {
                if (Dist2D(wp.x - sp.zone->x, wp.z - sp.zone->z) <= 45.0f) {
                    ++nearCount;
                }
            }
            if (nearCount > 0) {
                alive.push_back(SpawnSpotEntry{sp.zone, std::min(sp.count, nearCount)});
            }
        }
        if (!alive.empty()) {
            spots = std::move(alive);
            liveMatched = true;
        }
    }

    if (!liveMatched && carriedTotal > 0 && neededTotal > 0) {
        int totalUnits = 0;
        for (const SpawnSpotEntry& sp : spots) totalUnits += sp.count;
        if (totalUnits > neededTotal && ctx.planner && !ctx.planner->visitedPickupKeys.empty()) {
            for (auto it = spots.begin(); it != spots.end() && totalUnits > neededTotal;) {
                const std::string prefix = it->zone->name + "|";
                bool vis = false;
                for (const std::string& vk : ctx.planner->visitedPickupKeys) {
                    if (vk.rfind(prefix, 0) == 0) {
                        vis = true;
                        break;
                    }
                }
                if (vis && totalUnits - it->count >= neededTotal) {
                    totalUnits -= it->count;
                    it = spots.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (totalUnits > neededTotal && ctx.gs.valid) {
            std::vector<std::pair<float, const Zone*>> nearSpots;
            for (const SpawnSpotEntry& sp : spots) {
                const float d = Dist2D(sp.zone->x - ctx.gs.position.x,
                                       sp.zone->z - ctx.gs.position.z);
                if (d <= 25.0f) nearSpots.emplace_back(d, sp.zone);
            }
            std::sort(nearSpots.begin(), nearSpots.end());
            for (const auto& [d, nZone] : nearSpots) {
                (void)d;
                if (totalUnits <= neededTotal) break;
                auto it = std::find_if(spots.begin(), spots.end(),
                                       [&](const SpawnSpotEntry& e) { return e.zone == nZone; });
                if (it != spots.end() && totalUnits - it->count >= neededTotal) {
                    totalUnits -= it->count;
                    spots.erase(it);
                }
            }
        }
    }
    return spots;
}

namespace {

bool IsWorldSpotSkipped(const LogisticsBuildContext& ctx, const std::string& spotZoneId) {
    if (!ctx.planner || ctx.planner->visitedPickupKeys.empty() || spotZoneId.empty()) return false;
    const std::string prefix = spotZoneId + "|";
    for (const std::string& vk : ctx.planner->visitedPickupKeys) {
        if (vk == spotZoneId || vk.rfind(prefix, 0) == 0) return true;
    }
    return false;
}

int DeliveredOnMap(const LogisticsBuildContext& ctx, const std::string& cargoId) {
    if (auto it = ctx.deliveredOnMapCache.find(cargoId); it != ctx.deliveredOnMapCache.end()) {
        return it->second;
    }
    int total = 0;
    std::set<std::string> seenQ;
    for (const Quest& q : ctx.level.quests) {
        if (!seenQ.insert(q.id).second) continue;
        if (ctx.save.HasFinishedQuest(q.id)) {
            for (const QuestStage& st : q.stages) {
                for (const StageDelivery& sd : st.deliveries) {
                    if (sd.cargo != cargoId) continue;
                    if (!sd.map.empty() && sd.map != ctx.level.id) continue;
                    total += std::max(0, sd.count);
                }
            }
        } else if (auto aIt = ctx.activeById.find(q.id); aIt != ctx.activeById.end()) {
            const ObjectiveState* act = aIt->second;
            const int curStage = MatchStage(q, act->zones, act);
            for (int si = 0; si < curStage && si < static_cast<int>(q.stages.size()); ++si) {
                for (const StageDelivery& sd : q.stages[static_cast<size_t>(si)].deliveries) {
                    if (sd.cargo != cargoId) continue;
                    if (!sd.map.empty() && sd.map != ctx.level.id) continue;
                    total += std::max(0, sd.count);
                }
            }
            std::set<int> seenAct;
            for (const CargoNeed& cn : act->cargos) {
                if (cn.cargo != cargoId) continue;
                if (!cn.map.empty() && cn.map != ctx.level.id) continue;
                if (cn.actionId > 0 && !seenAct.insert(cn.actionId).second) continue;
                total += std::max(0, cn.cur);
            }
        }
    }
    ctx.deliveredOnMapCache.emplace(cargoId, total);
    return total;
}

float EstimateSegDist(const LogisticsBuildContext& ctx, float x0, float z0, float x1, float z1,
                      bool useRoad, bool staticEndpoints) {
    const float straight = Dist2D(x1 - x0, z1 - z0);
    if (!useRoad || !ctx.haveRoadGrid || !ctx.routeCache || straight <= 25.0f) return straight;
    const RoadPathResult& rp = ctx.routeCache->GetOrComputeWithClearedMask(
        *ctx.level.roadGrid, x0, z0, x1, z1, ctx.levelClearedMask, true, staticEndpoints);
    return (rp.valid && rp.roadMeters > 0.0f) ? rp.roadMeters : straight;
}

}  // namespace

std::vector<WorldCargoSpot> CollectWorldCargoSpots(const LogisticsBuildContext& ctx,
                                                   const std::string& cargoId) {
    // Unified world cargo spots: combines live unpacked cargo clusters
    // (levelSpawnedCargoById / MrNetEntityManager) AND free pre-loaded map trailers
    // (from data/roads/trucks.json `cargo` field), with dedup, skip, and consumption guards.
    std::vector<WorldCargoSpot> spots;
    if (cargoId.empty()) return spots;

    // Part A: Live loose/unpacked world cargo clusters from game memory.
    if (ctx.save.worldCargoPositionsValid) {
        const auto wIt = ctx.save.worldCargoPositions.find(cargoId);
        if (wIt != ctx.save.worldCargoPositions.end() && !wIt->second.empty()) {
            std::vector<Vec3> pts = wIt->second;
            const int trunksPerLoad = LogTrunksPerLoadFor(cargoId);

            // Exclude loose crates/logs already counted on the player's own rig (truck +
            // attached trailer). Log entities may include the physical trunks backing HUD
            // packed slots, so erase packed + loose load-equivalents from points inside the
            // rig envelope; otherwise the same logs leak back as "Loose Cargo" pickups.
            int looseOnTruck = 0;
            int packedOnTruck = 0;
            if (const auto ecIt = ctx.effectiveCarried.find(cargoId);
                ecIt != ctx.effectiveCarried.end()) {
                looseOnTruck = std::max(0, ecIt->second.looseCount) * trunksPerLoad;
                packedOnTruck = std::max(0, ecIt->second.packedCount);
            }
            const int eraseOnRig =
                looseOnTruck + (trunksPerLoad > 1 ? packedOnTruck * trunksPerLoad : 0);
            if (eraseOnRig > 0 && ctx.gs.valid && !pts.empty()) {
                int erased = 0;
                for (auto it = pts.begin(); it != pts.end() && erased < eraseOnRig;) {
                    if (IsPointInRigLooseEnvelope(*it, ctx.gs.position, ctx.gs.forward,
                                                  ctx.save.trailerAttached)) {
                        it = pts.erase(it);
                        ++erased;
                    } else {
                        ++it;
                    }
                }
            }

            // Exclude warehouse yard display crates sitting inside an active local supply zone.
            if (!pts.empty()) {
                if (const auto sit = ctx.sources.all.find(cargoId); sit != ctx.sources.all.end()) {
                    std::erase_if(pts, [&](const Vec3& p) {
                        for (const LocalSource& src : sit->second) {
                            if (src.zone && !src.isCraft &&
                                Dist2D(p.x - src.zone->x, p.z - src.zone->z) <= 35.0f) {
                                return true;
                            }
                        }
                        return false;
                    });
                }
            }

            // Connected-component clustering within 22m so multiple crates on one bed/trailer
            // form a single clean pickup stop.
            constexpr float kClusterRadius = 22.0f;
            const size_t n = pts.size();
            std::vector<bool> visited(n, false);
            for (size_t i = 0; i < n; ++i) {
                if (visited[i]) continue;
                visited[i] = true;
                std::vector<size_t> comp{i};
                for (size_t q = 0; q < comp.size(); ++q) {
                    const Vec3& cur = pts[comp[q]];
                    for (size_t j = 0; j < n; ++j) {
                        if (visited[j]) continue;
                        if (Dist2D(pts[j].x - cur.x, pts[j].z - cur.z) <= kClusterRadius) {
                            visited[j] = true;
                            comp.push_back(j);
                        }
                    }
                }
                const int units = static_cast<int>(comp.size()) / trunksPerLoad;
                if (units <= 0) continue;

                float sumX = 0.0f, sumZ = 0.0f;
                for (size_t idx : comp) {
                    sumX += pts[idx].x;
                    sumZ += pts[idx].z;
                }
                const float cx = sumX / static_cast<float>(comp.size());
                const float cz = sumZ / static_cast<float>(comp.size());

                const long qx = std::lround(cx / 20.0f);
                const long qz = std::lround(cz / 20.0f);
                const std::string zid = "__world_cargo_" + cargoId + "_" + std::to_string(qx) +
                                        "_" + std::to_string(qz);
                if (IsWorldSpotSkipped(ctx, zid)) continue;

                // Check if this loose cargo sits on/beside a parked trailer or truck on this map.
                std::string label = "Loose Cargo";
                if (ctx.worldVehicles != nullptr) {
                    float bestVehD = 22.0f;
                    const WorldVehicleEntry* nearVeh = nullptr;
                    for (const WorldVehicleEntry& rawV : *ctx.worldVehicles) {
                        WorldVehicleEntry v = ResolveLiveVehiclePos(ctx, rawV);
                        if (!v.levelId.empty() && v.levelId != ctx.level.id) continue;
                        const float vd = Dist2D(v.x - cx, v.z - cz);
                        if (vd <= bestVehD) {
                            bestVehD = vd;
                            nearVeh = &rawV;
                        }
                    }
                    if (nearVeh != nullptr) {
                        std::string vname =
                            (nearVeh->kind.find("trailer") != std::string::npos)
                                ? ShortTrailerLabel(*nearVeh)
                                : (!nearVeh->displayName.empty() ? nearVeh->displayName
                                                                 : PrettifyName(nearVeh->id));
                        if (!vname.empty()) {
                            label = "Loose Cargo (" + vname + ")";
                        } else if (nearVeh->kind.find("trailer") != std::string::npos) {
                            label = "Loose Cargo (Trailer)";
                        }
                    }
                }

                WorldCargoSpot spot;
                spot.zoneId = zid;
                spot.label = std::move(label);
                spot.x = cx;
                spot.z = cz;
                spot.dist =
                    ctx.gs.valid ? Dist2D(cx - ctx.gs.position.x, cz - ctx.gs.position.z) : 0.0f;
                spot.relAngle = ctx.gs.valid
                                    ? RelativeBearingRad(ctx.gs, ctx.cfg, cx - ctx.gs.position.x,
                                                         cz - ctx.gs.position.z)
                                    : 0.0f;
                spot.count = units;
                spot.isPreloadedTrailer = false;
                spots.push_back(std::move(spot));
            }
        }
    }

    // Part B: Free pre-loaded map trailers with packed cargo (data/roads/trucks.json).
    if (ctx.worldVehicles != nullptr) {
        std::vector<WorldCargoSpot> trailerSpots;
        const int carriedNow = GetEffectiveCarried(ctx, cargoId);
        for (const WorldVehicleEntry& rawV : *ctx.worldVehicles) {
            if (!rawV.levelId.empty() && rawV.levelId != ctx.level.id) continue;
            if (!IsFreePreloadedTrailer(rawV)) continue;
            const int trailerUnits = PreloadedCargoCount(rawV, cargoId);
            if (trailerUnits <= 0) continue;

            WorldVehicleEntry v = ResolveLiveVehiclePos(ctx, rawV);
            const long qx = std::lround(rawV.x / 20.0f);
            const long qz = std::lround(rawV.z / 20.0f);
            // Shared zoneId across all cargo types on this trailer so multi-cargo trailers
            // coalesce into a single pickup stop!
            const std::string zid =
                "__trailer_cargo_" + std::to_string(qx) + "_" + std::to_string(qz);
            if (IsWorldSpotSkipped(ctx, zid)) continue;

            // Dedup against Part A live loose clusters within 40m (unpacked from this trailer).
            bool coveredByLoose = false;
            for (const WorldCargoSpot& ls : spots) {
                if (Dist2D(ls.x - v.x, ls.z - v.z) <= 40.0f) {
                    coveredByLoose = true;
                    break;
                }
            }
            if (coveredByLoose) continue;

            // Skip if sitting inside a local non-craft supply warehouse yard.
            if (const auto sit = ctx.sources.all.find(cargoId); sit != ctx.sources.all.end()) {
                bool inWhYard = false;
                for (const LocalSource& src : sit->second) {
                    if (src.zone && !src.isCraft &&
                        Dist2D(v.x - src.zone->x, v.z - src.zone->z) <= 35.0f) {
                        inWhYard = true;
                        break;
                    }
                }
                if (inWhYard) continue;
            }

            const float dist =
                ctx.gs.valid ? Dist2D(v.x - ctx.gs.position.x, v.z - ctx.gs.position.z) : 0.0f;
            // Player-at-trailer guard: if sitting right on this trailer already carrying >= its stock.
            if (ctx.gs.valid && dist <= 35.0f && carriedNow >= trailerUnits) continue;

            WorldCargoSpot spot;
            spot.zoneId = zid;
            spot.label = ShortTrailerLabel(rawV);
            spot.x = v.x;
            spot.z = v.z;
            spot.dist = dist;
            spot.relAngle = ctx.gs.valid
                                ? RelativeBearingRad(ctx.gs, ctx.cfg, v.x - ctx.gs.position.x,
                                                     v.z - ctx.gs.position.z)
                                : 0.0f;
            spot.count = trailerUnits;
            spot.isPreloadedTrailer = true;
            spot.vehicle = &rawV;
            trailerSpots.push_back(std::move(spot));
        }

        // Deterministic ordering before consumption accounting.
        std::sort(trailerSpots.begin(), trailerSpots.end(),
                  [](const WorldCargoSpot& a, const WorldCargoSpot& b) {
                      if (std::fabs(a.dist - b.dist) > 1e-3f) return a.dist < b.dist;
                      return a.zoneId < b.zoneId;
                  });

        // Conservative consumption accounting: deduct units already delivered on this map or
        // currently carried from static pre-loaded trailer stock so emptied trailers are
        // never routed to. On maps with a warehouse, the warehouse still covers later demand.
        if (!trailerSpots.empty()) {
            int remainingConsumed = DeliveredOnMap(ctx, cargoId) + carriedNow;
            if (remainingConsumed > 0) {
                for (WorldCargoSpot& ts : trailerSpots) {
                    if (remainingConsumed <= 0) break;
                    const int deduct = std::min(ts.count, remainingConsumed);
                    ts.count -= deduct;
                    remainingConsumed -= deduct;
                }
                std::erase_if(trailerSpots, [](const WorldCargoSpot& ts) { return ts.count <= 0; });
            }
        }

        for (WorldCargoSpot& ts : trailerSpots) {
            spots.push_back(std::move(ts));
        }
    }

    std::sort(spots.begin(), spots.end(), [](const WorldCargoSpot& a, const WorldCargoSpot& b) {
        if (std::fabs(a.dist - b.dist) > 1e-3f) return a.dist < b.dist;
        return a.zoneId < b.zoneId;
    });
    return spots;
}

const WorldCargoSpot* ChooseBestWorldSpot(const LogisticsBuildContext& ctx,
                                          const std::vector<WorldCargoSpot>& spots,
                                          const std::string& cargoId, int neededCount, bool hasDrop,
                                          float dropX, float dropZ,
                                          const std::set<std::string>& preferredZones,
                                          const std::set<std::string>& wantedCargos, bool useRoad,
                                          const LocalSource* warehouseSrc) {
    if (spots.empty()) return nullptr;
    const int need = std::max(1, neededCount);
    const bool haveLocalWh =
        (warehouseSrc != nullptr && warehouseSrc->zone != nullptr && !warehouseSrc->isCraft);
    const bool whSufficient =
        haveLocalWh && (warehouseSrc->stock < 0 || warehouseSrc->stock >= need);

    float whCost = 1e30f;
    if (haveLocalWh) {
        const float whPtoSrc =
            ctx.gs.valid ? EstimateSegDist(ctx, ctx.gs.position.x, ctx.gs.position.z,
                                           warehouseSrc->zone->x, warehouseSrc->zone->z, useRoad,
                                           false)
                         : warehouseSrc->dist;
        const float whSrcToDrop =
            hasDrop ? EstimateSegDist(ctx, warehouseSrc->zone->x, warehouseSrc->zone->z, dropX,
                                      dropZ, useRoad, true)
                    : 0.0f;
        whCost = whPtoSrc + whSrcToDrop;
        if (!preferredZones.empty() && preferredZones.count(warehouseSrc->zone->name)) {
            whCost -= 450.0f;
        }
        if (!whSufficient) whCost += 1450.0f;
    }

    const WorldCargoSpot* bestSpot = nullptr;
    float bestCost = 1e30f;
    for (const WorldCargoSpot& spot : spots) {
        if (spot.count <= 0) continue;
        if (whSufficient && spot.count < need) {
            continue;  // Never split a load onto an under-stocked trailer when a full warehouse exists.
        }
        const float pToSpot =
            ctx.gs.valid
                ? EstimateSegDist(ctx, ctx.gs.position.x, ctx.gs.position.z, spot.x, spot.z,
                                  useRoad, false)
                : spot.dist;
        const float spotToDrop =
            hasDrop ? EstimateSegDist(ctx, spot.x, spot.z, dropX, dropZ, useRoad, true) : 0.0f;
        float cost = pToSpot + spotToDrop;

        // Multi-cargo synergy: zero extra stop if already visiting this exact trailer,
        // or strong bonus when one pre-loaded trailer satisfies multiple needed cargoes.
        if (!preferredZones.empty() && preferredZones.count(spot.zoneId)) {
            cost -= 450.0f;
        } else if (spot.isPreloadedTrailer && spot.vehicle != nullptr && !wantedCargos.empty()) {
            int extraMatched = 0;
            for (const std::string& otherCid : wantedCargos) {
                if (otherCid == cargoId) continue;
                if (PreloadedCargoCount(*spot.vehicle, otherCid) > 0) ++extraMatched;
            }
            cost -= 350.0f * static_cast<float>(extraMatched);
        }

        // When no local warehouse exists, prefer spots that cover the full demand in 1 stop.
        if (!whSufficient && spot.count < need) {
            cost += 220.0f * static_cast<float>(need - spot.count);
        }

        if (cost < bestCost) {
            bestCost = cost;
            bestSpot = &spot;
        }
    }
    if (!bestSpot) return nullptr;
    // Require a clear >120m net trip advantage (including synergy) to beat a full warehouse.
    if (whSufficient && bestCost >= whCost - 120.0f) return nullptr;
    return bestSpot;
}

}  // namespace logistics_detail
