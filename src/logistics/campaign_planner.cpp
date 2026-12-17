// SPDX-License-Identifier: MIT
// Stage 3.5: Region-wide campaign horizon forecast, map/gateway graph, dependency & unlock
// chain resolution, cargo/non-cargo future demand projection, and mode-specific multi-trip
// / campaign itinerary planning.
#include "internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <queue>
#include <set>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace logistics_detail {
namespace {

struct MapEdge {
    std::string toMap;
    std::string fromZone;
    std::string lockedByQuest;
    bool locked = false;
};

struct MapPath {
    bool reachable = false;
    int hops = 0;
    std::vector<std::string> gatewayZones;
    std::vector<std::string> gatewayMaps;
    std::vector<std::string> lockedGatewayQuests;
};

struct QuestLoc {
    const Quest* quest = nullptr;
    std::string homeMap;
};

struct UnlockInfo {
    std::string questId;
    std::string questTitle;
    std::string mapId;
    std::string zoneId;
    bool blocked = false;
};

struct QuestUnlockSummary {
    std::vector<std::string> cargoIds;
    std::vector<std::string> maps;
    bool gateway = false;
    bool trailer = false;
    bool garage = false;
};

struct MapSourceIndex {
    std::unordered_map<std::string, std::set<std::string>> nonCraftByCargo;
    std::unordered_map<std::string, std::set<std::string>> craftByCargo;
    std::unordered_map<std::string, std::set<std::string>> spawnByCargo;
    std::unordered_map<std::string, LocalSource> bestCraft;
};

std::string MapDisplayName(const LogisticsBuildContext& ctx, const std::string& mapId) {
    if (mapId.empty()) return {};
    std::string n = ctx.strings.LevelName(mapId);
    return n.empty() ? PrettifyName(mapId) : n;
}

std::string ZoneDisplayNameFor(const LogisticsBuildContext& ctx, const LevelInfo* lv,
                               const std::string& zoneId) {
    if (zoneId.empty()) return {};
    if (lv != nullptr) {
        if (const Zone* z = lv->FindZone(zoneId)) return ctx.strings.ZoneName(*z);
    }
    std::string n = ctx.strings.ZoneIdName(zoneId);
    return n.empty() ? PrettifyName(zoneId) : n;
}

const ObjectiveState* FindActiveObjective(const LogisticsBuildContext& ctx,
                                          const std::string& questId) {
    if (questId.empty()) return nullptr;
    auto it = ctx.activeById.find(LowerAscii(questId));
    if (it != ctx.activeById.end()) return it->second;
    it = ctx.activeById.find(questId);
    if (it != ctx.activeById.end()) return it->second;
    it = ctx.activeById.find(UpperAscii(questId));
    if (it != ctx.activeById.end()) return it->second;
    return nullptr;
}

bool IsTrailerStoreZone(const Zone& z) {
    if (HasType(z, "trailer") || (z.typeMask & kZoneBitTrailer) != 0) return true;
    const std::string low = LowerAscii(z.name + " " + z.label);
    return low.find("trailer_store") != std::string::npos ||
           low.find("trailer_shop") != std::string::npos ||
           low.find("trailer_garage") != std::string::npos;
}

bool IsTrailerStorePreferred(const Zone& z) {
    const std::string low = LowerAscii(z.name + " " + z.label);
    return low.find("store") != std::string::npos || low.find("shop") != std::string::npos ||
           low.find("trailer_garage") != std::string::npos;
}

HorizonNeedPhase PhaseForStage(bool locked, bool active, bool tracked, int currentStage,
                               int stageIdx) {
    if (locked) return HorizonNeedPhase::Locked;
    if (active || tracked) {
        if (stageIdx == currentStage) return HorizonNeedPhase::Now;
        if (stageIdx == currentStage + 1) return HorizonNeedPhase::NextStage;
        return HorizonNeedPhase::FutureStage;
    }
    if (stageIdx <= 0) return HorizonNeedPhase::Now;
    if (stageIdx == 1) return HorizonNeedPhase::NextStage;
    return HorizonNeedPhase::FutureStage;
}

int PhaseRank(HorizonNeedPhase p) {
    switch (p) {
        case HorizonNeedPhase::Now: return 0;
        case HorizonNeedPhase::NextStage: return 1;
        case HorizonNeedPhase::FutureStage: return 2;
        case HorizonNeedPhase::Locked: return 3;
    }
    return 4;
}

} // namespace

// Forward declaration for the trip/action planning half (added below in this translation unit).
namespace {
void PlanCampaignFromForecast(LogisticsBuildContext& ctx, CampaignHorizonPlan& plan);
} // namespace

void BuildCampaignHorizon(LogisticsBuildContext& ctx) {
    CampaignHorizonPlan plan;
    plan.valid = true;
    plan.mode = ctx.routeMode;
    plan.haulScope = std::clamp(ctx.haulScope, 0, 2);
    plan.currentMapId = ctx.level.id;
    plan.currentMapName = MapDisplayName(ctx, ctx.level.id);
    plan.capacitySlots = ctx.slotBudget;
    plan.freeSlots = ctx.freeCarrySlots;
    plan.capacityKnown = ctx.out.tracked.capacityKnown;

    // ---- Region map set (current map first, then siblings, unique) ----
    std::vector<const LevelInfo*> regionLevels;
    std::unordered_map<std::string, const LevelInfo*> mapById;
    auto addRegionLevel = [&](const LevelInfo& lv) {
        if (lv.id.empty() || mapById.count(lv.id)) return;
        mapById.emplace(lv.id, &lv);
        regionLevels.push_back(&lv);
    };
    addRegionLevel(ctx.level);
    for (const LevelInfo& sib : ctx.siblings) addRegionLevel(sib);

    // ---- Zone lookup helpers ----
    auto findLevel = [&](const std::string& mapId) -> const LevelInfo* {
        const auto it = mapById.find(mapId);
        return it == mapById.end() ? nullptr : it->second;
    };
    auto findZoneAnyMap = [&](const std::string& zoneId, const std::string& preferMap) -> std::pair<std::string, const Zone*> {
        if (zoneId.empty()) return {{}, nullptr};
        if (const LevelInfo* lv = findLevel(preferMap)) {
            if (const Zone* z = lv->FindZone(zoneId)) return {lv->id, z};
        }
        for (const LevelInfo* lv : regionLevels) {
            if (const Zone* z = lv->FindZone(zoneId)) return {lv->id, z};
        }
        return {{}, nullptr};
    };
    auto locateZoneMap = [&](const std::string& zoneId, const std::string& preferMap) {
        const auto [m, z] = findZoneAnyMap(zoneId, preferMap);
        return z != nullptr ? m : std::string{};
    };
    // Region contracts are injected into every level of the region. Resolve the map that
    // actually owns the quest instead of assuming the copy on the current level.
    auto resolveQuestHomeMap = [&](const Quest& q, const std::string& copiedMap) {
        if (!q.giver.empty()) {
            if (std::string m = locateZoneMap(q.giver, copiedMap); !m.empty()) return m;
        }
        for (const QuestStage& st : q.stages) {
            for (const StageDelivery& sd : st.deliveries) if (!sd.map.empty()) return sd.map;
            for (const StageDelivery& sd : st.spawns) if (!sd.map.empty()) return sd.map;
            for (const StageTruck& tr : st.trucks) if (!tr.map.empty()) return tr.map;
            for (const StageTruck& rp : st.repairs) if (!rp.map.empty()) return rp.map;
            for (const StageZoneRef& vr : st.visits) if (!vr.map.empty()) return vr.map;
            for (const StageZoneRef& ar : st.actions) if (!ar.map.empty()) return ar.map;
        }
        for (const QuestStage& st : q.stages) {
            for (const std::string& zid : st.zones) {
                if (std::string m = locateZoneMap(zid, copiedMap); !m.empty()) return m;
            }
            for (const StageDelivery& sd : st.deliveries) {
                if (std::string m = locateZoneMap(sd.zone, copiedMap); !m.empty()) return m;
            }
        }
        for (const QuestUnlock& u : q.unlocks) {
            if (!u.map.empty()) return u.map;
            if (std::string m = locateZoneMap(u.zone, copiedMap); !m.empty()) return m;
        }
        return copiedMap;
    };

    // ---- Unique quests across the region (contracts are duplicated on every region map) ----
    std::unordered_map<std::string, QuestLoc> allQuests;
    for (const LevelInfo* lv : regionLevels) {
        for (const Quest& q : lv->quests) {
            if (q.id.empty() || allQuests.count(q.id)) continue;
            allQuests.emplace(q.id, QuestLoc{&q, resolveQuestHomeMap(q, lv->id)});
        }
    }
    std::vector<std::string> sortedQuestIds;
    sortedQuestIds.reserve(allQuests.size());
    for (const auto& [qid, loc] : allQuests) sortedQuestIds.push_back(qid);
    std::sort(sortedQuestIds.begin(), sortedQuestIds.end());

    // ---- Unlock maps pre-scan ----
    std::unordered_map<std::string, UnlockInfo> cargoUnlockByCargo;
    std::unordered_map<std::string, std::string> gatewayUnlockByZone;
    std::unordered_map<std::string, std::string> trailerUnlockByZone;
    std::unordered_map<std::string, QuestUnlockSummary> unlockSummaryByQuest;
    auto missingBlockerCount = [&](const Quest& qq) {
        int n = 0;
        for (const std::string& b : qq.blockers) {
            if (!ctx.save.HasFinishedQuest(b)) ++n;
        }
        return n;
    };
    for (const std::string& qid : sortedQuestIds) {
        const QuestLoc& loc = allQuests.at(qid);
        const Quest& q = *loc.quest;
        const bool finished = ctx.save.HasFinishedQuest(q.id);
        const bool blocked = !finished && QuestBlocked(q, ctx.save);
        const int missingBlockers = blocked ? missingBlockerCount(q) : 0;
        const std::string qTitle = ctx.strings.QuestName(q.id, q.name);
        QuestUnlockSummary& sum = unlockSummaryByQuest[q.id];
        for (const QuestUnlock& u : q.unlocks) {
            std::string m = u.map;
            if (m.empty() && !u.zone.empty()) {
                const auto [zm, z] = findZoneAnyMap(u.zone, loc.homeMap);
                (void)z;
                if (!zm.empty()) m = zm;
            }
            if (m.empty()) m = loc.homeMap;
            const bool isGateway = (u.kind == "gateway");
            if (isGateway && !u.zone.empty()) {
                if (!finished && !gatewayUnlockByZone.count(u.zone)) {
                    gatewayUnlockByZone.emplace(u.zone, q.id);
                }
                sum.gateway = true;
            }
            if (u.kind == "trailer" && !u.zone.empty()) {
                if (!finished && !trailerUnlockByZone.count(u.zone)) {
                    trailerUnlockByZone.emplace(u.zone, q.id);
                }
                sum.trailer = true;
            }
            if (u.kind == "garage") sum.garage = true;
            auto recordCargo = [&](const std::string& cid) {
                if (cid.empty()) return;
                if (std::find(sum.cargoIds.begin(), sum.cargoIds.end(), cid) == sum.cargoIds.end()) {
                    sum.cargoIds.push_back(cid);
                }
                if (!m.empty() &&
                    std::find(sum.maps.begin(), sum.maps.end(), m) == sum.maps.end()) {
                    sum.maps.push_back(m);
                }
                if (!finished && !cid.empty()) {
                    const auto it = cargoUnlockByCargo.find(cid);
                    bool better = (it == cargoUnlockByCargo.end());
                    if (!better) {
                        if (it->second.blocked != blocked) {
                            better = it->second.blocked && !blocked;
                        } else if (it->second.questId != q.id) {
                            const Quest* prevQ = nullptr;
                            if (const auto pit = allQuests.find(it->second.questId);
                                pit != allQuests.end()) {
                                prevQ = pit->second.quest;
                            }
                            const int prevMissing =
                                prevQ != nullptr ? missingBlockerCount(*prevQ) : 999;
                            if (missingBlockers != prevMissing) {
                                better = missingBlockers < prevMissing;
                            } else {
                                better = q.id < it->second.questId;
                            }
                        }
                    }
                    if (better) {
                        cargoUnlockByCargo[cid] =
                            UnlockInfo{q.id, qTitle, m, u.zone, blocked};
                    }
                }
            };
            for (const ZoneCargo& ld : u.loads) recordCargo(ld.cargo);
            for (const CraftRecipe& cr : u.crafts) recordCargo(cr.output);
        }
    }

    // ---- Map/gateway graph (static gwTo/gwZone pairs + paired cross-map quest unlocks) ----
    std::unordered_map<std::string, std::vector<MapEdge>> adj;
    auto addEdge = [&](const std::string& from, const std::string& to, const std::string& zone,
                       const std::string& lockQuest) {
        if (from.empty() || to.empty() || from == to) return;
        if (!mapById.count(from) || !mapById.count(to)) return;
        auto& edges = adj[from];
        for (MapEdge& e : edges) {
            if (e.toMap == to && e.fromZone == zone) {
                if (!lockQuest.empty() && e.lockedByQuest.empty()) {
                    e.lockedByQuest = lockQuest;
                    e.locked = true;
                }
                return;
            }
        }
        edges.push_back(MapEdge{to, zone, lockQuest, !lockQuest.empty()});
    };
    auto gatewayLockFor = [&](const std::string& zoneA, const std::string& zoneB) {
        if (const auto it = gatewayUnlockByZone.find(zoneA);
            it != gatewayUnlockByZone.end()) {
            return it->second;
        }
        if (const auto it = gatewayUnlockByZone.find(zoneB);
            it != gatewayUnlockByZone.end()) {
            return it->second;
        }
        return std::string{};
    };
    for (const LevelInfo* lv : regionLevels) {
        for (const Zone& z : lv->zones) {
            if (z.gatewayToMap.empty()) continue;
            const std::string lock = gatewayLockFor(z.name, z.gatewayToZone);
            addEdge(lv->id, z.gatewayToMap, z.name, lock);
            // gwZone names the paired gateway/arrival zone on the destination map; the
            // dataset stores gwTo on one side only, so synthesize the reciprocal edge.
            if (!z.gatewayToZone.empty()) {
                if (const LevelInfo* destLv = findLevel(z.gatewayToMap)) {
                    if (const Zone* destZone = destLv->FindZone(z.gatewayToZone)) {
                        addEdge(destLv->id, lv->id, destZone->name, lock);
                    }
                }
            }
        }
    }
    for (const std::string& qid : sortedQuestIds) {
        const Quest& q = *allQuests.at(qid).quest;
        std::vector<std::pair<std::string, std::string>> ends; // map, zone
        for (const QuestUnlock& u : q.unlocks) {
            if (u.kind != "gateway" || u.zone.empty()) continue;
            std::string m = u.map;
            if (m.empty()) {
                const auto [zm, z] = findZoneAnyMap(u.zone, allQuests.at(qid).homeMap);
                (void)z;
                m = zm.empty() ? allQuests.at(qid).homeMap : zm;
            }
            const auto dup = std::find(ends.begin(), ends.end(), std::make_pair(m, u.zone));
            if (dup == ends.end()) ends.emplace_back(m, u.zone);
        }
        // Only explicit two-map tunnel pairs are linked here; multi-zone unlocks on one map
        // are already covered by the reciprocal gwZone edges above.
        if (ends.size() != 2 || ends[0].first == ends[1].first) continue;
        const bool finished = ctx.save.HasFinishedQuest(q.id);
        const std::string lock = finished ? std::string{} : q.id;
        addEdge(ends[0].first, ends[1].first, ends[0].second, lock);
        addEdge(ends[1].first, ends[0].first, ends[1].second, lock);
    }

    // ---- Shortest path from current map to every region map ----
    std::unordered_map<std::string, MapPath> pathsByMap;
    {
        struct Node {
            int cost = 0;
            int hops = 0;
            std::string mapId;
        };
        struct NodeGreater {
            bool operator()(const Node& a, const Node& b) const {
                if (a.cost != b.cost) return a.cost > b.cost;
                if (a.hops != b.hops) return a.hops > b.hops;
                return a.mapId > b.mapId;
            }
        };
        std::unordered_map<std::string, int> bestCost;
        std::unordered_map<std::string, int> bestHops;
        std::unordered_map<std::string, std::string> prevMap;
        std::unordered_map<std::string, MapEdge> prevEdge;
        std::priority_queue<Node, std::vector<Node>, NodeGreater> pq;
        bestCost[ctx.level.id] = 0;
        bestHops[ctx.level.id] = 0;
        pq.push(Node{0, 0, ctx.level.id});
        while (!pq.empty()) {
            const Node cur = pq.top();
            pq.pop();
            const auto bcIt = bestCost.find(cur.mapId);
            if (bcIt != bestCost.end() && cur.cost > bcIt->second) continue;
            const auto bhIt = bestHops.find(cur.mapId);
            if (bhIt != bestHops.end() && cur.cost == bcIt->second &&
                cur.hops > bhIt->second) {
                continue;
            }
            const auto ait = adj.find(cur.mapId);
            if (ait == adj.end()) continue;
            for (const MapEdge& e : ait->second) {
                if (!mapById.count(e.toMap)) continue;
                const int w = e.locked ? 100 : 1;
                const int nc = cur.cost + w;
                const int nh = cur.hops + 1;
                const auto oit = bestCost.find(e.toMap);
                const bool better =
                    (oit == bestCost.end()) || (nc < oit->second) ||
                    (nc == oit->second && nh < bestHops[e.toMap]);
                if (!better) continue;
                bestCost[e.toMap] = nc;
                bestHops[e.toMap] = nh;
                prevMap[e.toMap] = cur.mapId;
                prevEdge[e.toMap] = e;
                pq.push(Node{nc, nh, e.toMap});
            }
        }
        for (const LevelInfo* lv : regionLevels) {
            MapPath p;
            if (lv->id == ctx.level.id) {
                p.reachable = true;
                p.hops = 0;
                pathsByMap[lv->id] = std::move(p);
                continue;
            }
            const auto cit = bestCost.find(lv->id);
            if (cit == bestCost.end()) {
                pathsByMap[lv->id] = p;
                continue;
            }
            p.reachable = true;
            std::vector<MapEdge> chain;
            std::string cur = lv->id;
            int guard = 0;
            while (cur != ctx.level.id && guard++ < 128) {
                const auto eit = prevEdge.find(cur);
                const auto pit = prevMap.find(cur);
                if (eit == prevEdge.end() || pit == prevMap.end()) break;
                chain.push_back(eit->second);
                cur = pit->second;
            }
            std::reverse(chain.begin(), chain.end());
            p.hops = static_cast<int>(chain.size());
            for (const MapEdge& e : chain) {
                p.gatewayZones.push_back(e.fromZone);
                p.gatewayMaps.push_back(e.toMap);
                if (e.locked && !e.lockedByQuest.empty()) {
                    if (std::find(p.lockedGatewayQuests.begin(), p.lockedGatewayQuests.end(),
                                  e.lockedByQuest) == p.lockedGatewayQuests.end()) {
                        p.lockedGatewayQuests.push_back(e.lockedByQuest);
                    }
                }
            }
            pathsByMap[lv->id] = std::move(p);
        }
    }

    // ---- Per-map forecasts + trailer store / facility discovery ----
    std::unordered_map<std::string, size_t> mapIndexById;
    auto addMapForecast = [&](const std::string& mapId, const LevelInfo* lv) -> size_t {
        const auto existing = mapIndexById.find(mapId);
        if (existing != mapIndexById.end()) return existing->second;
        HorizonMapForecast mf;
        mf.mapId = mapId;
        mf.mapName = MapDisplayName(ctx, mapId);
        mf.isCurrent = (mapId == ctx.level.id);
        if (const auto pit = pathsByMap.find(mapId); pit != pathsByMap.end()) {
            mf.reachable = pit->second.reachable;
            mf.hops = pit->second.hops;
            mf.gatewayZonePath = pit->second.gatewayZones;
            mf.gatewayMapPath = pit->second.gatewayMaps;
            mf.lockedGatewayQuestIds = pit->second.lockedGatewayQuests;
        } else if (mf.isCurrent) {
            mf.reachable = true;
        }
        if (lv != nullptr) {
            float bestStoreScore = 1e30f;
            for (const Zone& z : lv->zones) {
                if (HasType(z, "garage") || (z.typeMask & kZoneBitGarage) != 0) mf.hasGarage = true;
                if (HasType(z, "fuel") || HasType(z, "refuel") ||
                    (z.typeMask & (kZoneBitFuel | kZoneBitRefuel)) != 0) {
                    mf.hasFuel = true;
                }
                if (!IsTrailerStoreZone(z)) continue;
                const std::string lock =
                    trailerUnlockByZone.count(z.name) ? trailerUnlockByZone[z.name] : std::string{};
                float score = 0.0f;
                if (!lock.empty()) score += 100000.0f;
                if (!IsTrailerStorePreferred(z)) score += 5000.0f;
                if (mf.isCurrent && ctx.gs.valid) {
                    score += Dist2D(z.x - ctx.gs.position.x, z.z - ctx.gs.position.z);
                } else {
                    score += static_cast<float>(mf.hops) * 100.0f;
                }
                if (score < bestStoreScore) {
                    bestStoreScore = score;
                    mf.hasTrailerStore = true;
                    mf.trailerStoreZoneId = z.name;
                    mf.trailerStoreName = ctx.strings.ZoneName(z);
                    mf.trailerStoreX = z.x;
                    mf.trailerStoreZ = z.z;
                    mf.trailerStoreLockedByQuestId = lock;
                }
            }
        }
        const size_t idx = plan.maps.size();
        plan.maps.push_back(std::move(mf));
        mapIndexById.emplace(mapId, idx);
        return idx;
    };
    for (const LevelInfo* lv : regionLevels) addMapForecast(lv->id, lv);

    // ---- Cargo availability pre-scan ----
    std::unordered_map<std::string, MapSourceIndex> sourcesByMap;
    auto absorbSources = [&](const std::string& mapId, const EffectiveLevelSources& els) {
        MapSourceIndex& dst = sourcesByMap[mapId];
        for (const auto& [cid, vec] : els.all) {
            for (const LocalSource& src : vec) {
                if (!src.zone) continue;
                if (src.stock == 0) continue;
                if (src.isCraft) {
                    dst.craftByCargo[cid].insert(mapId);
                    if (!dst.bestCraft.count(cid)) dst.bestCraft.emplace(cid, src);
                } else {
                    dst.nonCraftByCargo[cid].insert(mapId);
                }
            }
        }
    };
    absorbSources(ctx.level.id, ctx.sources);
    if (ctx.siblingSources != nullptr) {
        for (const auto& [mapId, els] : *ctx.siblingSources) {
            if (mapId != ctx.level.id) absorbSources(mapId, els);
        }
    }
    if (ctx.save.worldCargoPositionsValid) {
        for (const auto& [cid, pts] : ctx.save.worldCargoPositions) {
            if (!pts.empty()) sourcesByMap[ctx.level.id].nonCraftByCargo[cid].insert(ctx.level.id);
        }
    }
    auto absorbVehicles = [&](const std::vector<WorldVehicleEntry>* vehs,
                              const std::string& defaultMap) {
        if (vehs == nullptr) return;
        for (const WorldVehicleEntry& v : *vehs) {
            // Only free pre-loaded trailers count as a reusable map source; mission-bound
            // trailers and non-trailer vehicles are not guaranteed stock.
            if (!IsFreePreloadedTrailer(v) || v.cargo.empty()) continue;
            std::string mapId = v.levelId.empty() ? defaultMap : v.levelId;
            if (mapId.empty() || !mapById.count(mapId)) continue;
            for (const std::string& cid : v.cargo) {
                if (!cid.empty()) sourcesByMap[mapId].nonCraftByCargo[cid].insert(mapId);
            }
        }
    };
    absorbVehicles(ctx.worldVehicles, ctx.level.id);
    absorbVehicles(ctx.regionVehicles, ctx.level.id);
    for (const std::string& qid : sortedQuestIds) {
        const QuestLoc& loc = allQuests.at(qid);
        const Quest& q = *loc.quest;
        if (ctx.save.HasFinishedQuest(q.id)) continue;
        if (q.kind == "contest" && FindActiveObjective(ctx, q.id) == nullptr &&
            !ctx.save.IsTrackedQuest(q.id)) {
            continue;
        }
        for (const QuestStage& st : q.stages) {
            for (const StageDelivery& sp : st.spawns) {
                std::string mapId = sp.map.empty() ? loc.homeMap : sp.map;
                if (mapId.empty()) mapId = ctx.level.id;
                if (!sp.cargo.empty()) {
                    sourcesByMap[mapId].spawnByCargo[sp.cargo].insert(mapId);
                }
            }
        }
    }

    // ---- Per-quest forecast ----
    std::vector<HorizonQuestForecast> quests;
    quests.reserve(allQuests.size());

    auto resolveDeliveryMap = [&](const std::string& m, const std::string& fallback) {
        if (!m.empty()) return m;
        return fallback;
    };

    auto needUnderlyingSource = [&](const std::string& mapId, const std::string& cargoId) {
        MapSourceIndex empty;
        const auto sit = sourcesByMap.find(mapId);
        const MapSourceIndex& src = sit == sourcesByMap.end() ? empty : sit->second;
        const bool nonCraftHere = src.nonCraftByCargo.count(cargoId) != 0;
        const bool spawnHere = src.spawnByCargo.count(cargoId) != 0;
        const bool craftHere = src.craftByCargo.count(cargoId) != 0;
        bool nonCraftRegion = false;
        bool anyCraftRegion = false;
        for (const auto& [mid, idx] : sourcesByMap) {
            (void)mid;
            if (idx.nonCraftByCargo.count(cargoId) || idx.spawnByCargo.count(cargoId)) {
                nonCraftRegion = true;
            }
            if (idx.craftByCargo.count(cargoId)) anyCraftRegion = true;
        }
        return std::tuple<bool, bool, bool, bool, bool>{nonCraftHere, spawnHere, craftHere,
                                                        nonCraftRegion, anyCraftRegion};
    };

    auto populateNeedSources = [&](HorizonCargoNeed& need) {
        const auto [nonCraftHere, spawnHere, craftHere, nonCraftRegion, anyCraftRegion] =
            needUnderlyingSource(need.mapId, need.cargoId);
        need.sourceAvailableHere = nonCraftHere || spawnHere || craftHere;
        need.sourceAvailableRegion = nonCraftRegion || anyCraftRegion;
        if (const auto mit = mapIndexById.find(need.mapId); mit != mapIndexById.end()) {
            need.mapHops = plan.maps[mit->second].hops;
        }
        const bool needsCraft = craftHere && !nonCraftHere && !spawnHere;
        if (needsCraft) {
            const auto sit = sourcesByMap.find(need.mapId);
            if (sit != sourcesByMap.end()) {
                if (const auto cit = sit->second.bestCraft.find(need.cargoId);
                    cit != sit->second.bestCraft.end() && cit->second.zone) {
                    need.needsCraft = true;
                    need.craftZoneId = cit->second.zone->name;
                    need.craftInputs = cit->second.craftInputs;
                    need.craftOutCount = std::max(1, cit->second.craftOutCount);
                }
            }
        }
        if (!need.sourceAvailableRegion) {
            if (const auto uit = cargoUnlockByCargo.find(need.cargoId);
                uit != cargoUnlockByCargo.end()) {
                need.sourceLocked = true;
                need.sourceUnlockQuestId = uit->second.questId;
                need.sourceUnlockTitle = uit->second.questTitle;
            }
        }
    };

    for (const std::string& qid : sortedQuestIds) {
        const QuestLoc& loc = allQuests.at(qid);
        const Quest& q = *loc.quest;
        if (q.kind == "contest") {
            const bool active = FindActiveObjective(ctx, q.id) != nullptr;
            if (!active && !ctx.save.IsTrackedQuest(q.id)) continue;
        }
        if (ctx.save.HasFinishedQuest(q.id)) continue;
        const ObjectiveState* activeObj = FindActiveObjective(ctx, q.id);
        const bool tracked = ctx.save.IsTrackedQuest(q.id);
        const bool active = activeObj != nullptr;
        const bool blocked = !active && QuestBlocked(q, ctx.save);
        const std::string qTitle = ctx.strings.QuestName(q.id, q.name);

        HorizonQuestForecast qf;
        qf.questId = q.id;
        qf.title = qTitle;
        qf.kind = q.kind;
        qf.infraTag = q.infraTag;
        qf.employer = q.employer;
        qf.region = q.region;
        qf.tracked = tracked;
        qf.active = active;
        qf.locked = blocked;
        qf.stageCount = static_cast<int>(q.stages.size());
        qf.needsAccept = !active;
        qf.lifecycle = tracked ? MissionLifecycle::Tracked
                               : (active ? MissionLifecycle::PickedUp
                                         : (blocked ? MissionLifecycle::Locked
                                                    : (q.kind == "contract"
                                                           ? MissionLifecycle::ContractReady
                                                           : MissionLifecycle::AvailableAtGiver)));
        for (const std::string& b : q.blockers) {
            if (!ctx.save.HasFinishedQuest(b)) qf.missingBlockers.push_back(b);
        }
        if (const auto us = unlockSummaryByQuest.find(q.id); us != unlockSummaryByQuest.end()) {
            qf.unlockedCargoIds = us->second.cargoIds;
            qf.unlockMaps = us->second.maps;
            qf.unlocksGateway = us->second.gateway;
            qf.unlocksTrailer = us->second.trailer;
            qf.unlocksGarage = us->second.garage;
        }

        // Resolve task giver zone (contracts can be accepted from the map menu).
        if (qf.needsAccept && q.kind == "task" && !q.giver.empty()) {
            qf.needsGiver = true;
            qf.giverZoneId = q.giver;
            const auto [gm, gz] = findZoneAnyMap(q.giver, loc.homeMap);
            qf.giverZoneName =
                gz != nullptr ? ctx.strings.ZoneName(*gz)
                              : ZoneDisplayNameFor(ctx, findLevel(gm), q.giver);
        }

        // Determine current stage.
        const int stageCount = static_cast<int>(q.stages.size());
        int currentStage = 0;
        bool trackedStageFromLive = false;
        if (stageCount > 0) {
            if (activeObj != nullptr) {
                const int matched = MatchStage(q, activeObj->zones, activeObj);
                currentStage = matched >= 0 ? matched : 0;
                const int saved = activeObj->stageIndex;
                if (saved >= 0 && saved < stageCount) {
                    currentStage = saved;
                }
            } else if (tracked) {
                const int matched = MatchStage(q, ctx.save.trackedZones, nullptr);
                if (matched >= 0) {
                    currentStage = matched;
                    trackedStageFromLive = true;
                }
            }
            currentStage = std::clamp(currentStage, 0, stageCount - 1);
        } else {
            currentStage = -1;
        }
        qf.stageIndex = currentStage;
        qf.remainingStages = stageCount > 0 ? (stageCount - std::max(0, currentStage)) : 0;

        auto recordQuestMap = [&](const std::string& mapId) {
            if (mapId.empty()) return;
            if (std::find(qf.mapIds.begin(), qf.mapIds.end(), mapId) == qf.mapIds.end()) {
                qf.mapIds.push_back(mapId);
            }
        };
        recordQuestMap(loc.homeMap);
        if (activeObj != nullptr && !activeObj->map.empty()) recordQuestMap(activeObj->map);

        auto makeNeed = [&](const std::string& mapId, const std::string& zoneId,
                            const std::string& cargoId, int cur, int aim, int phaseStage,
                            HorizonNeedPhase phase, int actionId) {
            if (cargoId.empty() || aim <= cur) return;
            if (!mapById.count(mapId)) addMapForecast(mapId, nullptr);
            recordQuestMap(mapId);
            const LevelInfo* lv = findLevel(mapId);
            const int slots = ctx.strings.CargoSlots(cargoId);
            HorizonCargoNeed need;
            need.questId = q.id;
            need.questTitle = qTitle;
            need.questKind = q.kind;
            need.mapId = mapId;
            need.mapName = MapDisplayName(ctx, mapId);
            need.zoneId = zoneId;
            need.zoneName = ZoneDisplayNameFor(ctx, lv, zoneId);
            need.cargoId = cargoId;
            need.cargoName = ctx.strings.CargoName(cargoId);
            need.stageIndex = phaseStage;
            need.stageCount = stageCount;
            need.phase = phase;
            need.completedUnits = std::max(0, cur);
            need.totalUnits = aim;
            need.remainingUnits = aim - cur;
            need.slotsPerUnit = slots;
            need.isLog = (slots < 0);
            need.remainingSlots = need.isLog ? 0 : need.remainingUnits * std::max(1, slots);
            need.tracked = tracked;
            need.activeQuest = active;
            need.currentStage = (phaseStage == currentStage);
            need.needsAccept = qf.needsAccept;
            need.needsGiver = qf.needsGiver;
            need.actionId = actionId;
            populateNeedSources(need);
            qf.remainingCargoUnits += need.remainingUnits;
            qf.remainingSlots += need.remainingSlots;
            if (need.isLog) qf.remainingLogUnits += need.remainingUnits;
            qf.cargoNeeds.push_back(std::move(need));
        };

        auto addWork = [&](HorizonWorkKind kind, const std::string& mapId,
                           const std::string& zoneId, const std::string& targetId, int stageIdx,
                           HorizonNeedPhase phase, const std::string& note,
                           bool completed = false) {
            if (completed) return;
            const std::string effMap =
                mapId.empty() ? (activeObj ? activeObj->map : loc.homeMap) : mapId;
            const std::string finalMap = effMap.empty() ? loc.homeMap : effMap;
            if (!mapById.count(finalMap)) addMapForecast(finalMap, nullptr);
            recordQuestMap(finalMap);
            const LevelInfo* lv = findLevel(finalMap);
            const Zone* z =
                (lv != nullptr && !zoneId.empty()) ? lv->FindZone(zoneId) : nullptr;
            HorizonWorkItem w;
            w.kind = kind;
            w.questId = q.id;
            w.questTitle = qTitle;
            w.mapId = finalMap;
            w.mapName = MapDisplayName(ctx, finalMap);
            w.zoneId = zoneId;
            w.zoneName = z != nullptr ? ctx.strings.ZoneName(*z)
                                      : ZoneDisplayNameFor(ctx, lv, zoneId);
            w.targetId = targetId;
            w.stageIndex = std::max(0, stageIdx);
            w.phase = phase;
            w.tracked = tracked;
            w.activeQuest = active;
            w.currentStage = (stageIdx == currentStage);
            w.locked = (phase == HorizonNeedPhase::Locked);
            w.x = z != nullptr ? z->x : 0.0f;
            w.z = z != nullptr ? z->z : 0.0f;
            w.note = note;
            qf.workItems.push_back(std::move(w));
            ++qf.remainingWorkCount;
        };

        // Accept step for unaccepted quests.
        if (qf.needsAccept) {
            const HorizonNeedPhase ap = blocked ? HorizonNeedPhase::Locked : HorizonNeedPhase::Now;
            std::string amap = loc.homeMap;
            if (qf.needsGiver) {
                const auto [gm, gz] = findZoneAnyMap(qf.giverZoneId, loc.homeMap);
                (void)gz;
                if (!gm.empty()) amap = gm;
            }
            addWork(HorizonWorkKind::Accept, amap, qf.needsGiver ? qf.giverZoneId : std::string{},
                    std::string{}, currentStage, ap,
                    std::string("Accept ") + (q.kind.empty() ? "quest" : q.kind));
        }

        // Active current stage needs (ground-truth ObjectiveState flags).
        if (activeObj != nullptr && currentStage >= 0 && currentStage < stageCount) {
            const QuestStage& curSt = q.stages[static_cast<size_t>(currentStage)];
            if (!activeObj->cargos.empty()) {
                std::unordered_map<std::string, size_t> activeNeedIndex;
                for (const CargoNeed& cn : activeObj->cargos) {
                    const int rem = std::max(0, cn.aim - cn.cur);
                    if (rem <= 0 || cn.cargo.empty()) continue;
                    std::string mapId =
                        resolveDeliveryMap(cn.map, activeObj->map.empty() ? loc.homeMap
                                                                        : activeObj->map);
                    if (mapId.empty()) mapId = ctx.level.id;
                    std::string key = mapId + "|" + cn.cargo + "|";
                    if (cn.actionId > 0) {
                        key += "a" + std::to_string(cn.actionId);
                    } else {
                        key += "z" + cn.zone;
                    }
                    const auto existing = activeNeedIndex.find(key);
                    if (existing != activeNeedIndex.end()) {
                        HorizonCargoNeed& prev = qf.cargoNeeds[existing->second];
                        if (mapId == ctx.level.id && ctx.gs.valid) {
                            const LevelInfo* lv = findLevel(mapId);
                            const Zone* zn = lv ? lv->FindZone(cn.zone) : nullptr;
                            const LevelInfo* plv = findLevel(prev.mapId);
                            const Zone* pz = plv ? plv->FindZone(prev.zoneId) : nullptr;
                            if (zn && pz &&
                                Dist2D(zn->x - ctx.gs.position.x, zn->z - ctx.gs.position.z) <
                                    Dist2D(pz->x - ctx.gs.position.x, pz->z - ctx.gs.position.z)) {
                                prev.zoneId = cn.zone;
                                prev.zoneName = ZoneDisplayNameFor(ctx, lv, cn.zone);
                            }
                        }
                        continue;
                    }
                    const size_t before = qf.cargoNeeds.size();
                    makeNeed(mapId, cn.zone, cn.cargo, cn.cur, cn.aim, currentStage,
                             HorizonNeedPhase::Now, cn.actionId);
                    if (qf.cargoNeeds.size() > before) {
                        activeNeedIndex.emplace(std::move(key), before);
                    }
                }
            } else {
                // No live ObjectiveState cargo (e.g. a quest that was tracked without
                // an accepted objective entry, or whose objective list arrived empty):
                // fall back to the current stage's static deliveries so the current
                // stage's goods are still planned. (Future stages below start at
                // currentStage + 1, so the two loops never double-count.)
                for (const StageDelivery& sd : curSt.deliveries) {
                    const std::string mapId =
                        resolveDeliveryMap(sd.map, activeObj->map.empty() ? loc.homeMap
                                                                        : activeObj->map);
                    if (sd.count <= 0) continue;
                    makeNeed(mapId, sd.zone, sd.cargo, 0, sd.count, currentStage,
                             HorizonNeedPhase::Now, 0);
                }
            }
            // Non-cargo work from live objective state.
            for (const TruckNeed& tn : activeObj->trucks) {
                if (tn.delivered) continue;
                const std::string mapId =
                    resolveDeliveryMap(tn.map, activeObj->map.empty() ? loc.homeMap
                                                                     : activeObj->map);
                addWork(HorizonWorkKind::TruckDelivery, mapId, tn.zone, tn.truckId, currentStage,
                        HorizonNeedPhase::Now, FormatTruckDelivery(tn.truckId), tn.delivered);
            }
            for (const VisitNeed& vn : activeObj->visits) {
                if (vn.visited) continue;
                const std::string mapId =
                    resolveDeliveryMap(vn.map, activeObj->map.empty() ? loc.homeMap
                                                                     : activeObj->map);
                addWork(HorizonWorkKind::Visit, mapId, vn.zone, std::string{}, currentStage,
                        HorizonNeedPhase::Now, "Visit zone", vn.visited);
            }
            for (const RepairNeed& rn : activeObj->repairs) {
                if (rn.repaired && rn.refueled) continue;
                std::string mapId;
                std::string zoneId;
                for (const StageTruck& rp : curSt.repairs) {
                    if (rp.truckId != rn.truckId) continue;
                    mapId = rp.map.empty() ? (activeObj->map.empty() ? loc.homeMap
                                                                     : activeObj->map)
                                           : rp.map;
                    zoneId = rp.zone;
                    break;
                }
                const WorldVehicleEntry* veh = FindRegionVehicle(ctx, rn.truckId);
                if (mapId.empty() && veh != nullptr) mapId = veh->levelId;
                if (mapId.empty()) mapId = activeObj->map.empty() ? loc.homeMap : activeObj->map;
                const std::string note = !rn.repaired && !rn.refueled
                                             ? "Repair & refuel vehicle"
                                             : (!rn.repaired ? "Repair vehicle" : "Refuel vehicle");
                addWork(HorizonWorkKind::Repair, mapId, zoneId, rn.truckId, currentStage,
                        HorizonNeedPhase::Now, note);
            }
            // Spawn sources for active current stage.
            for (const StageDelivery& sp : curSt.spawns) {
                if (sp.cargo.empty()) continue;
                const std::string mapId =
                    resolveDeliveryMap(sp.map, activeObj->map.empty() ? loc.homeMap
                                                                     : activeObj->map);
                HorizonSpawnSource ss;
                ss.questId = q.id;
                ss.questTitle = qTitle;
                ss.mapId = mapId;
                ss.zoneId = sp.zone;
                ss.cargoId = sp.cargo;
                ss.count = std::max(1, sp.count);
                ss.stageIndex = currentStage;
                ss.phase = HorizonNeedPhase::Now;
                ss.activeNow = true;
                plan.spawnSources.push_back(std::move(ss));
            }
        } else if (tracked && activeObj == nullptr && currentStage >= 0 &&
                   currentStage < stageCount) {
            // Tracked quest whose live stage matched by zones while the ObjectiveState list
            // is absent: plan the matched stage's static work now, starting later stages
            // after it so completed stages are never replayed as fresh demand.
            const QuestStage& curSt = q.stages[static_cast<size_t>(currentStage)];
            for (const StageDelivery& sd : curSt.deliveries) {
                if (sd.count <= 0) continue;
                const std::string mapId = resolveDeliveryMap(sd.map, loc.homeMap);
                makeNeed(mapId, sd.zone, sd.cargo, 0, sd.count, currentStage,
                         HorizonNeedPhase::Now, 0);
            }
            for (const StageTruck& tr : curSt.trucks) {
                const std::string mapId = resolveDeliveryMap(tr.map, loc.homeMap);
                addWork(HorizonWorkKind::TruckDelivery, mapId, tr.zone, tr.truckId, currentStage,
                        HorizonNeedPhase::Now, FormatTruckDelivery(tr.truckId));
            }
            for (const StageTruck& rp : curSt.repairs) {
                const std::string mapId = resolveDeliveryMap(rp.map, loc.homeMap);
                addWork(HorizonWorkKind::Repair, mapId, rp.zone, rp.truckId, currentStage,
                        HorizonNeedPhase::Now, "Repair & refuel vehicle");
            }
            for (const StageZoneRef& vr : curSt.visits) {
                const std::string mapId = resolveDeliveryMap(vr.map, loc.homeMap);
                addWork(HorizonWorkKind::Visit, mapId, vr.zone, std::string{}, currentStage,
                        HorizonNeedPhase::Now, "Visit zone");
            }
            for (const StageZoneRef& ar : curSt.actions) {
                const std::string mapId = resolveDeliveryMap(ar.map, loc.homeMap);
                addWork(HorizonWorkKind::Action, mapId, ar.zone, std::string{}, currentStage,
                        HorizonNeedPhase::Now, "Action at zone");
            }
            for (const StageDelivery& sp : curSt.spawns) {
                if (sp.cargo.empty()) continue;
                const std::string mapId = resolveDeliveryMap(sp.map, loc.homeMap);
                HorizonSpawnSource ss;
                ss.questId = q.id;
                ss.questTitle = qTitle;
                ss.mapId = mapId;
                ss.zoneId = sp.zone;
                ss.cargoId = sp.cargo;
                ss.count = std::max(1, sp.count);
                ss.stageIndex = currentStage;
                ss.phase = HorizonNeedPhase::Now;
                ss.activeNow = true;
                plan.spawnSources.push_back(std::move(ss));
            }
        }

        // Future / inactive stages from quest data.
        const int stageStart =
            ((activeObj != nullptr || trackedStageFromLive) && stageCount > 0)
                ? (currentStage + 1)
                : 0;
        for (int si = stageStart; si < stageCount; ++si) {
            const QuestStage& st = q.stages[static_cast<size_t>(si)];
            const HorizonNeedPhase phase =
                PhaseForStage(blocked, active, tracked, currentStage, si);
            bool stageHadWork = false;
            for (const StageDelivery& sd : st.deliveries) {
                if (sd.count <= 0) continue;
                const std::string mapId =
                    resolveDeliveryMap(sd.map, activeObj != nullptr && !activeObj->map.empty()
                                                     ? activeObj->map
                                                     : loc.homeMap);
                const size_t before = qf.cargoNeeds.size();
                makeNeed(mapId, sd.zone, sd.cargo, 0, sd.count, si, phase, 0);
                if (qf.cargoNeeds.size() > before) stageHadWork = true;
            }
            for (const StageDelivery& sp : st.spawns) {
                if (sp.cargo.empty()) continue;
                stageHadWork = true;
                const std::string mapId =
                    resolveDeliveryMap(sp.map, activeObj != nullptr && !activeObj->map.empty()
                                                     ? activeObj->map
                                                     : loc.homeMap);
                HorizonSpawnSource ss;
                ss.questId = q.id;
                ss.questTitle = qTitle;
                ss.mapId = mapId;
                ss.zoneId = sp.zone;
                ss.cargoId = sp.cargo;
                ss.count = std::max(1, sp.count);
                ss.stageIndex = si;
                ss.phase = phase;
                ss.activeNow = false;
                plan.spawnSources.push_back(std::move(ss));
            }
            for (const StageTruck& tr : st.trucks) {
                const std::string mapId =
                    resolveDeliveryMap(tr.map, activeObj != nullptr && !activeObj->map.empty()
                                                     ? activeObj->map
                                                     : loc.homeMap);
                addWork(HorizonWorkKind::TruckDelivery, mapId, tr.zone, tr.truckId, si, phase,
                        FormatTruckDelivery(tr.truckId));
                stageHadWork = true;
            }
            for (const StageTruck& rp : st.repairs) {
                const std::string mapId =
                    resolveDeliveryMap(rp.map, activeObj != nullptr && !activeObj->map.empty()
                                                     ? activeObj->map
                                                     : loc.homeMap);
                addWork(HorizonWorkKind::Repair, mapId, rp.zone, rp.truckId, si, phase,
                        "Repair & refuel vehicle");
                stageHadWork = true;
            }
            for (const StageZoneRef& vr : st.visits) {
                const std::string mapId =
                    resolveDeliveryMap(vr.map, activeObj != nullptr && !activeObj->map.empty()
                                                     ? activeObj->map
                                                     : loc.homeMap);
                addWork(HorizonWorkKind::Visit, mapId, vr.zone, std::string{}, si, phase,
                        "Visit zone");
                stageHadWork = true;
            }
            for (const StageZoneRef& ar : st.actions) {
                const std::string mapId =
                    resolveDeliveryMap(ar.map, activeObj != nullptr && !activeObj->map.empty()
                                                     ? activeObj->map
                                                     : loc.homeMap);
                addWork(HorizonWorkKind::Action, mapId, ar.zone, std::string{}, si, phase,
                        "Action at zone");
                stageHadWork = true;
            }
            if (!stageHadWork && !st.zones.empty() && st.deliveries.empty() &&
                st.trucks.empty() && st.visits.empty() && st.actions.empty() &&
                st.repairs.empty()) {
                for (const std::string& zid : st.zones) {
                    const std::string mapId = loc.homeMap;
                    addWork(HorizonWorkKind::Visit, mapId, zid, std::string{}, si, phase,
                            "Visit objective zone");
                }
            }
        }

        if (qf.mapIds.empty()) recordQuestMap(loc.homeMap);
        quests.push_back(std::move(qf));
    }

    // ---- Dependency depth + unlock prerequisite chain ----
    std::unordered_map<std::string, size_t> questIndexById;
    questIndexById.reserve(quests.size());
    for (size_t i = 0; i < quests.size(); ++i) questIndexById.emplace(quests[i].questId, i);

    std::unordered_set<std::string> visiting;
    std::function<int(const std::string&)> resolveDepth = [&](const std::string& qid) -> int {
        const auto idxIt = questIndexById.find(qid);
        if (idxIt == questIndexById.end()) return 0;
        HorizonQuestForecast& qf = quests[idxIt->second];
        if (qf.dependencyDepth > 0) return qf.dependencyDepth;
        if (!visiting.insert(qid).second) return 1;
        int depth = 0;
        for (const std::string& b : qf.missingBlockers) {
            depth = std::max(depth, resolveDepth(b) + 1);
        }
        visiting.erase(qid);
        qf.dependencyDepth = qf.missingBlockers.empty() ? 0 : depth;
        return qf.dependencyDepth;
    };
    for (HorizonQuestForecast& qf : quests) {
        qf.dependencyDepth = resolveDepth(qf.questId);
        for (HorizonCargoNeed& n : qf.cargoNeeds) n.prerequisiteDepth = qf.dependencyDepth;
        for (HorizonWorkItem& w : qf.workItems) w.prerequisiteDepth = qf.dependencyDepth;
    }

    // Priority unlock chain: blockers / source unlocks / locked gateways needed for the
    // tracked mission (or high-priority now work when nothing is tracked).
    std::unordered_map<std::string, HorizonUnlockStep> unlockStepsById;
    std::vector<std::string> unlockOrder;  // prerequisites before dependents (post-order DFS)
    std::unordered_set<std::string> visitingUnlock;
    std::function<void(const std::string&, const std::string&, const std::string&, bool, int,
                       int, const std::string&)>
        addUnlockChain = [&](const std::string& qid, const std::string& reason,
                             const std::string& forQuestId, bool trackedNeed, int depth,
                             int guard, const std::string& cargoId) {
            if (qid.empty() || guard > 24) return;
            const auto it = questIndexById.find(qid);
            if (it == questIndexById.end()) return;
            if (!visitingUnlock.insert(qid).second) return;
            const HorizonQuestForecast& qf = quests[it->second];
            auto [sit, inserted] = unlockStepsById.try_emplace(qid);
            HorizonUnlockStep& step = sit->second;
            if (inserted) {
                step.questId = qid;
                step.questTitle = qf.title;
                step.reason = reason;
                step.forQuestId = forQuestId;
                step.depth = depth;
                step.trackedNeed = trackedNeed;
                step.cargoId = cargoId;
                step.openNow = !qf.locked && !qf.tracked;
            } else {
                if (trackedNeed && !step.trackedNeed) step.trackedNeed = true;
                if (step.reason.empty() && !reason.empty()) step.reason = reason;
                if (step.forQuestId.empty() && !forQuestId.empty()) step.forQuestId = forQuestId;
                if (step.cargoId.empty() && !cargoId.empty()) step.cargoId = cargoId;
            }
            for (const std::string& b : qf.missingBlockers) {
                addUnlockChain(b, "Prerequisite for " + qf.title, qf.questId, trackedNeed,
                               depth + 1, guard + 1, {});
            }
            visitingUnlock.erase(qid);
            if (inserted) unlockOrder.push_back(qid);
        };

    std::vector<const HorizonCargoNeed*> priorityNeeds;
    for (const HorizonQuestForecast& qf : quests) {
        for (const HorizonCargoNeed& n : qf.cargoNeeds) {
            const bool trackedNeed = n.tracked;
            const bool nowWork = (n.phase == HorizonNeedPhase::Now);
            if (!trackedNeed && !nowWork) continue;
            priorityNeeds.push_back(&n);
        }
    }

    std::unordered_set<std::string> lockedGatewayChainSeen;
    for (const HorizonCargoNeed* n : priorityNeeds) {
        if (n == nullptr) continue;
        if (n->sourceLocked && !n->sourceUnlockQuestId.empty()) {
            const auto uit = cargoUnlockByCargo.find(n->cargoId);
            const std::string cargoTitle = n->cargoName.empty() ? n->cargoId : n->cargoName;
            if (uit != cargoUnlockByCargo.end()) {
                addUnlockChain(uit->second.questId,
                               "Unlock " + cargoTitle + " for " + n->questTitle, n->questId,
                               n->tracked, 0, 0, n->cargoId);
            }
        }
        // Locked gateway paths apply to every priority need (tracked or Now), even when the
        // cargo source itself is local and unlocked.
        if (const auto mit = mapIndexById.find(n->mapId); mit != mapIndexById.end()) {
            for (const std::string& lq : plan.maps[mit->second].lockedGatewayQuestIds) {
                if (!lockedGatewayChainSeen.insert(lq).second) continue;
                addUnlockChain(lq, "Unlock gateway to " + n->mapName, n->questId, n->tracked, 0,
                               0, {});
            }
        }
    }

    std::vector<HorizonUnlockStep> orderedUnlockSteps;
    orderedUnlockSteps.reserve(unlockOrder.size());
    for (const std::string& qid : unlockOrder) {
        if (const auto it = unlockStepsById.find(qid); it != unlockStepsById.end()) {
            orderedUnlockSteps.push_back(it->second);
        }
    }
    plan.unlockSteps = orderedUnlockSteps;
    for (const HorizonUnlockStep& step : plan.unlockSteps) {
        if (std::find(plan.priorityUnlockQuestIds.begin(), plan.priorityUnlockQuestIds.end(),
                      step.questId) == plan.priorityUnlockQuestIds.end()) {
            plan.priorityUnlockQuestIds.push_back(step.questId);
        }
        const auto it = questIndexById.find(step.questId);
        if (it != questIndexById.end()) {
            quests[it->second].blocksTracked = true;
            if (step.trackedNeed) quests[it->second].unlocksTrackedCargo = true;
        }
    }

    // ---- Priority scores + deterministic quest ordering ----
    for (HorizonQuestForecast& qf : quests) {
        int score = 0;
        if (qf.tracked) score += 1000000;
        else if (qf.active) score += 200000;
        if (qf.blocksTracked) score += 300000;
        if (qf.unlocksTrackedCargo) score += 150000;
        if (unlockStepsById.count(qf.questId)) score += 120000;
        if (!qf.locked) score += 20000;
        if (qf.lifecycle == MissionLifecycle::ContractReady) score += 5000;
        if (qf.lifecycle == MissionLifecycle::AvailableAtGiver) score += 2500;
        if (qf.unlocksGateway) score += 8000;
        if (qf.unlocksTrailer) score += 6000;
        if (qf.unlocksGarage) score += 6000;
        if (qf.infraTag == "UNLOCKS GARAGE") score += 5000;
        else if (qf.infraTag == "UNLOCKS GATEWAY" || qf.infraTag == "UNLOCKS FUEL") score += 3500;
        else if (!qf.infraTag.empty()) score += 2000;
        score += std::min(4000, qf.remainingCargoUnits * 120);
        score -= qf.dependencyDepth * 500;
        qf.priorityScore = score;
    }
    std::sort(quests.begin(), quests.end(),
              [](const HorizonQuestForecast& a, const HorizonQuestForecast& b) {
                  if (a.priorityScore != b.priorityScore) return a.priorityScore > b.priorityScore;
                  if (a.dependencyDepth != b.dependencyDepth) {
                      return a.dependencyDepth < b.dependencyDepth;
                  }
                  return a.questId < b.questId;
              });

    // ---- Map totals, cargo totals, spawn dedup & summaries ----
    std::unordered_map<std::string, size_t> cargoTotalByIdx;
    std::vector<HorizonCargoTotal> cargoTotals;
    std::unordered_map<std::string, std::set<std::string>> cargoJobSets;

    auto ensureCargoTotal = [&](const std::string& cid, const std::string& name, int slots) {
        auto it = cargoTotalByIdx.find(cid);
        if (it != cargoTotalByIdx.end()) return it->second;
        HorizonCargoTotal t;
        t.cargoId = cid;
        t.cargoName = name;
        t.slotsPerUnit = slots;
        t.isLog = (slots < 0);
        const size_t idx = cargoTotals.size();
        cargoTotals.push_back(std::move(t));
        cargoTotalByIdx.emplace(cid, idx);
        return idx;
    };

    for (const HorizonQuestForecast& qf : quests) {
        for (const HorizonCargoNeed& n : qf.cargoNeeds) {
            const size_t mi = mapIndexById.count(n.mapId) ? mapIndexById[n.mapId]
                                                          : addMapForecast(n.mapId, nullptr);
            HorizonMapForecast& mf = plan.maps[mi];
            const bool here = (n.mapId == ctx.level.id);
            if (n.phase == HorizonNeedPhase::Now) {
                mf.cargoUnitsNow += n.remainingUnits;
                mf.cargoSlotsNow += n.remainingSlots;
                if (n.isLog) mf.logUnitsNow += n.remainingUnits;
            } else if (n.phase == HorizonNeedPhase::FutureStage ||
                       n.phase == HorizonNeedPhase::NextStage) {
                mf.cargoUnitsFuture += n.remainingUnits;
                mf.cargoSlotsFuture += n.remainingSlots;
                if (n.isLog) mf.logUnitsFuture += n.remainingUnits;
            } else {
                mf.cargoUnitsLocked += n.remainingUnits;
            }
            const size_t ci = ensureCargoTotal(n.cargoId, n.cargoName, n.slotsPerUnit);
            HorizonCargoTotal& ct = cargoTotals[ci];
            if (n.tracked) ct.trackedUnits += n.remainingUnits;
            cargoJobSets[n.cargoId].insert(n.questId);
            if (n.phase == HorizonNeedPhase::Now) {
                if (here) ct.nowHere += n.remainingUnits;
                else ct.nowRegion += n.remainingUnits;
                plan.totalNowUnits += n.remainingUnits;
            } else if (n.phase == HorizonNeedPhase::Locked) {
                if (here) ct.lockedHere += n.remainingUnits;
                else ct.lockedRegion += n.remainingUnits;
                plan.totalLockedUnits += n.remainingUnits;
            } else {
                if (here) ct.futureHere += n.remainingUnits;
                else ct.futureRegion += n.remainingUnits;
                plan.totalFutureUnits += n.remainingUnits;
            }
            ct.totalUnits += n.remainingUnits;
            if (!n.isLog) ct.totalSlots += n.remainingSlots;
            plan.totalRemainingCargoUnits += n.remainingUnits;
            plan.totalRemainingSlots += n.remainingSlots;
            if (n.isLog) plan.totalRemainingLogUnits += n.remainingUnits;
        }
    }
    for (const auto& [cid, jobs] : cargoJobSets) {
        const auto it = cargoTotalByIdx.find(cid);
        if (it != cargoTotalByIdx.end()) cargoTotals[it->second].jobCount = static_cast<int>(jobs.size());
    }
    std::sort(cargoTotals.begin(), cargoTotals.end(),
              [](const HorizonCargoTotal& a, const HorizonCargoTotal& b) {
                  const int aHere = a.nowHere + a.futureHere + a.lockedHere;
                  const int bHere = b.nowHere + b.futureHere + b.lockedHere;
                  if (aHere != bHere) return aHere > bHere;
                  if (a.trackedUnits != b.trackedUnits) return a.trackedUnits > b.trackedUnits;
                  if (a.totalUnits != b.totalUnits) return a.totalUnits > b.totalUnits;
                  return a.cargoName < b.cargoName;
              });
    plan.cargoTotals = std::move(cargoTotals);

    // Clean duplicate spawn sources (same quest/stage/cargo/zone) and sort active-first.
    std::vector<HorizonSpawnSource> dedupSpawns;
    std::set<std::tuple<std::string, int, std::string, std::string, std::string>> seenSpawns;
    for (const HorizonSpawnSource& s : plan.spawnSources) {
        const auto key = std::make_tuple(s.questId, s.stageIndex, s.mapId, s.zoneId, s.cargoId);
        if (!seenSpawns.insert(key).second) continue;
        dedupSpawns.push_back(s);
    }
    std::sort(dedupSpawns.begin(), dedupSpawns.end(),
              [](const HorizonSpawnSource& a, const HorizonSpawnSource& b) {
                  if (a.activeNow != b.activeNow) return a.activeNow;
                  if (PhaseRank(a.phase) != PhaseRank(b.phase)) {
                      return PhaseRank(a.phase) < PhaseRank(b.phase);
                  }
                  if (a.stageIndex != b.stageIndex) return a.stageIndex < b.stageIndex;
                  return a.cargoId < b.cargoId;
              });
    plan.spawnSources = std::move(dedupSpawns);

    // Map quest counts: open = non-locked unfinished quest touching map; locked = blocked.
    for (const HorizonQuestForecast& qf : quests) {
        for (const std::string& mapId : qf.mapIds) {
            const auto it = mapIndexById.find(mapId);
            if (it == mapIndexById.end()) continue;
            HorizonMapForecast& mf = plan.maps[it->second];
            if (qf.locked) {
                ++mf.lockedQuests;
            } else {
                ++mf.openQuests;
            }
            if (qf.remainingStages > 1) ++mf.futureQuests;
        }
    }

    plan.quests = std::move(quests);

    // ---- Mode-specific trips, actions, trailer advice ----
    PlanCampaignFromForecast(ctx, plan);

    // Final deterministic map order: current map first, reachable maps by hops then demand.
    std::sort(plan.maps.begin(), plan.maps.end(),
              [](const HorizonMapForecast& a, const HorizonMapForecast& b) {
                  if (a.isCurrent != b.isCurrent) return a.isCurrent;
                  if (a.reachable != b.reachable) return a.reachable;
                  if (a.hops != b.hops) return a.hops < b.hops;
                  return a.mapId < b.mapId;
              });

    std::string summary = "Horizon: ";
    summary += std::to_string(plan.quests.size()) + " quests, ";
    summary += std::to_string(plan.totalRemainingCargoUnits) + " cargo units";
    if (plan.totalRemainingLogUnits > 0) {
        summary += " (" + std::to_string(plan.totalRemainingLogUnits) + " log loads)";
    }
    summary += ", " + std::to_string(plan.totalRemainingSlots) + " flatbed slots";
    if (!plan.unlockSteps.empty()) {
        summary += ", " + std::to_string(plan.unlockSteps.size()) + " unlock steps";
    }
    if (!plan.trips.empty()) {
        summary += ", " + std::to_string(plan.trips.size()) + " haul trips";
    }
    if (plan.needsTrailer) summary += ", trailer needed";
    plan.summary = std::move(summary);

    ctx.out.campaign = std::move(plan);
}

namespace {

struct PlanGroup {
    HorizonCargoNeed need;
    int questOrder = 0;
    int needIndex = 0;
    int remaining = 0;
    int carriedCovered = 0;
    bool isCraftInput = false;
    std::string craftTargetZoneId;
    std::string craftTargetZoneName;
    std::string dropoffMapId;
    std::string dropoffZoneId;
    std::string dropoffZoneName;
};

struct HubInfo {
    std::string mapId;
    std::string zoneId;
    std::string zoneName;
    bool isHubZone = false;
    const Zone* zone = nullptr;
    float x = 0.0f;
    float z = 0.0f;
    int mapHops = 0;
    std::unordered_map<std::string, int> stock;           // -1 = unlimited
    std::unordered_map<std::string, int> remainingStock;  // -1 = unlimited
};

struct TripUsage {
    int groupIndex = -1;
    int take = 0;
};

struct CandTrip {
    HorizonTrip trip;
    std::vector<TripUsage> usage;
    int hubIndex = -1;
    double score = 0.0;
};

struct TrailerResource {
    bool valid = false;
    std::string mapId;
    std::string zoneId;
    std::string name;
    float x = 0.0f;
    float z = 0.0f;
    float dist = 0.0f;
    bool locked = false;
    std::string lockQuestId;
};

struct ActionSource {
    bool valid = false;
    std::string mapId;
    std::string zoneId;
    std::string zoneName;
    float x = 0.0f;
    float z = 0.0f;
};

void PlanCampaignFromForecast(LogisticsBuildContext& ctx, CampaignHorizonPlan& plan) {
    std::vector<const LevelInfo*> regionLevels;
    std::unordered_map<std::string, const LevelInfo*> mapById;
    auto addLevel = [&](const LevelInfo& lv) {
        if (lv.id.empty() || mapById.count(lv.id)) return;
        mapById.emplace(lv.id, &lv);
        regionLevels.push_back(&lv);
    };
    addLevel(ctx.level);
    for (const LevelInfo& sib : ctx.siblings) addLevel(sib);

    std::unordered_map<std::string, const HorizonMapForecast*> mapFcById;
    for (const HorizonMapForecast& mf : plan.maps) mapFcById[mf.mapId] = &mf;
    std::unordered_map<std::string, size_t> questIdxById;
    for (size_t i = 0; i < plan.quests.size(); ++i) questIdxById[plan.quests[i].questId] = i;

    auto findLevel = [&](const std::string& mapId) -> const LevelInfo* {
        const auto it = mapById.find(mapId);
        return it == mapById.end() ? nullptr : it->second;
    };
    auto findZoneAny = [&](const std::string& zoneId, const std::string& preferMap)
        -> std::pair<std::string, const Zone*> {
        if (zoneId.empty()) return {{}, nullptr};
        if (const LevelInfo* lv = findLevel(preferMap)) {
            if (const Zone* z = lv->FindZone(zoneId)) return {lv->id, z};
        }
        for (const LevelInfo* lv : regionLevels) {
            if (const Zone* z = lv->FindZone(zoneId)) return {lv->id, z};
        }
        return {{}, nullptr};
    };
    auto zoneCoords = [&](const std::string& mapId, const std::string& zoneId, float& xOut,
                          float& zOut, std::string* nameOut = nullptr) -> bool {
        const LevelInfo* lv = findLevel(mapId);
        const Zone* zone = lv ? lv->FindZone(zoneId) : nullptr;
        if (zone == nullptr) {
            if (nameOut) *nameOut = ZoneDisplayNameFor(ctx, lv, zoneId);
            return false;
        }
        xOut = zone->x;
        zOut = zone->z;
        if (nameOut) *nameOut = ctx.strings.ZoneName(*zone);
        return true;
    };
    auto mapReachable = [&](const std::string& mapId) -> bool {
        if (mapId == plan.currentMapId) return true;
        const auto it = mapFcById.find(mapId);
        return it != mapFcById.end() && it->second->reachable;
    };
    auto mapHopsOf = [&](const std::string& mapId) -> int {
        const auto it = mapFcById.find(mapId);
        return it != mapFcById.end() ? it->second->hops : 0;
    };
    auto mapDisplay = [&](const std::string& mapId) -> std::string {
        const auto it = mapFcById.find(mapId);
        return it != mapFcById.end() ? it->second->mapName : MapDisplayName(ctx, mapId);
    };
    auto scopeAllowsPhase = [&](HorizonNeedPhase phase) -> bool {
        if (plan.mode != RouteMode::Hauling) return true;
        switch (plan.haulScope) {
            case 1: return phase == HorizonNeedPhase::Now;
            case 0: return phase != HorizonNeedPhase::Locked;
            default: return true;
        }
    };

    // ---- Non-craft source hubs across the region ----
    std::vector<HubInfo> hubs;
    std::unordered_map<std::string, size_t> hubIndexByMapZone;
    auto sourcesForMap = [&](const std::string& mapId) -> const EffectiveLevelSources* {
        if (mapId == ctx.level.id) return &ctx.sources;
        if (ctx.siblingSources != nullptr) {
            const auto it = ctx.siblingSources->find(mapId);
            if (it != ctx.siblingSources->end()) return &it->second;
        }
        return nullptr;
    };
    for (const LevelInfo* lv : regionLevels) {
        const EffectiveLevelSources* els = sourcesForMap(lv->id);
        if (els == nullptr) continue;
        for (const auto& [cid, vec] : els->all) {
            for (const LocalSource& src : vec) {
                if (src.isCraft || src.zone == nullptr || src.stock == 0) continue;
            const std::string key = lv->id + "|" + src.zone->name;
                auto it = hubIndexByMapZone.find(key);
                size_t hi = 0;
                if (it == hubIndexByMapZone.end()) {
                    HubInfo h;
                    h.mapId = lv->id;
                    h.zoneId = src.zone->name;
                    h.zoneName = ctx.strings.ZoneName(*src.zone);
                    h.zone = src.zone;
                    h.x = src.zone->x;
                    h.z = src.zone->z;
                    h.mapHops = mapHopsOf(lv->id);
                    hi = hubs.size();
                    hubs.push_back(std::move(h));
                    hubIndexByMapZone.emplace(key, hi);
                } else {
                    hi = it->second;
                }
                HubInfo& h = hubs[hi];
                auto sit = h.stock.find(cid);
                if (sit == h.stock.end()) {
                    h.stock.emplace(cid, src.stock);
                } else if (sit->second >= 0 && (src.stock < 0 || src.stock > sit->second)) {
                    sit->second = src.stock;
                }
            }
        }
    }
    // Deterministic hub order: current map first, then hops, then zone id.
    std::sort(hubs.begin(), hubs.end(), [&](const HubInfo& a, const HubInfo& b) {
        const bool aCur = (a.mapId == plan.currentMapId);
        const bool bCur = (b.mapId == plan.currentMapId);
        if (aCur != bCur) return aCur;
        if (a.mapHops != b.mapHops) return a.mapHops < b.mapHops;
        if (a.mapId != b.mapId) return a.mapId < b.mapId;
        return a.zoneId < b.zoneId;
    });
    for (HubInfo& h : hubs) h.remainingStock = h.stock;

    // ---- Flatten forecast needs into planning groups ----
    std::vector<PlanGroup> groups;
    for (size_t qi = 0; qi < plan.quests.size(); ++qi) {
        const HorizonQuestForecast& qf = plan.quests[qi];
        for (size_t ni = 0; ni < qf.cargoNeeds.size(); ++ni) {
            const HorizonCargoNeed& need = qf.cargoNeeds[ni];
            PlanGroup g;
            g.need = need;
            g.questOrder = static_cast<int>(qi);
            g.needIndex = static_cast<int>(ni);
            g.remaining = need.remainingUnits;
            g.dropoffMapId = need.mapId;
            g.dropoffZoneId = need.zoneId;
            g.dropoffZoneName = need.zoneName;
            groups.push_back(std::move(g));
        }
    }
    auto hubStocksCargoOnMap = [&](const std::string& mapId, const std::string& cargoId) {
        for (const HubInfo& h : hubs) {
            if (h.mapId != mapId) continue;
            const auto sit = h.stock.find(cargoId);
            if (sit != h.stock.end() && sit->second != 0) return true;
        }
        return false;
    };
    {
        const size_t baseCount = groups.size();
        for (size_t gi = 0; gi < baseCount; ++gi) {
            const PlanGroup& src = groups[gi];
            const HorizonCargoNeed& need = src.need;
            if (!need.needsCraft || need.craftInputs.empty()) continue;
            if (hubStocksCargoOnMap(need.mapId, need.cargoId)) continue;
            const int outCnt = std::max(1, need.craftOutCount);
            const int batches = (src.remaining + outCnt - 1) / outCnt;
            if (batches <= 0) continue;
            const std::string craftZoneName =
                ZoneDisplayNameFor(ctx, findLevel(need.mapId), need.craftZoneId);
            for (const ZoneCargo& inp : need.craftInputs) {
                if (inp.cargo.empty()) continue;
                const int cnt = std::max(1, inp.count) * batches;
                if (cnt <= 0) continue;
                PlanGroup ig;
                ig.need = need;
                ig.need.cargoId = inp.cargo;
                ig.need.cargoName = ctx.strings.CargoName(inp.cargo);
                ig.need.remainingUnits = cnt;
                ig.need.totalUnits = cnt;
                ig.need.completedUnits = 0;
                ig.need.slotsPerUnit = ctx.strings.CargoSlots(inp.cargo);
                ig.need.isLog = ig.need.slotsPerUnit < 0;
                ig.need.remainingSlots =
                    ig.need.isLog ? 0 : cnt * std::max(1, ig.need.slotsPerUnit);
                ig.need.needsCraft = false;
                ig.need.sourceLocked = false;
                ig.need.zoneId = need.craftZoneId;
                ig.need.zoneName = craftZoneName;
                ig.questOrder = src.questOrder;
                ig.needIndex = src.needIndex;
                ig.remaining = cnt;
                ig.isCraftInput = true;
                ig.craftTargetZoneId = need.craftZoneId;
                ig.craftTargetZoneName = craftZoneName;
                ig.dropoffMapId = need.mapId;
                ig.dropoffZoneId = need.craftZoneId;
                ig.dropoffZoneName = craftZoneName;
                groups.push_back(std::move(ig));
            }
        }
    }
    auto groupLess = [&](const PlanGroup& a, const PlanGroup& b) {
        if (a.need.tracked != b.need.tracked) return a.need.tracked;
        const int pa = PhaseRank(a.need.phase);
        const int pb = PhaseRank(b.need.phase);
        if (pa != pb) return pa < pb;
        const bool aHere = (a.need.mapId == plan.currentMapId);
        const bool bHere = (b.need.mapId == plan.currentMapId);
        if (aHere != bHere) return aHere;
        if (a.isCraftInput != b.isCraftInput) return a.isCraftInput;
        if (a.questOrder != b.questOrder) return a.questOrder < b.questOrder;
        if (a.need.stageIndex != b.need.stageIndex) {
            return a.need.stageIndex < b.need.stageIndex;
        }
        if (a.dropoffZoneId != b.dropoffZoneId) return a.dropoffZoneId < b.dropoffZoneId;
        if (a.need.cargoId != b.need.cargoId) return a.need.cargoId < b.need.cargoId;
        return a.needIndex < b.needIndex;
    };
    std::sort(groups.begin(), groups.end(), groupLess);

    // Net carried cargo against groups in priority order.
    std::unordered_map<std::string, int> carriedLeft;
    for (const auto& [cid, cc] : ctx.effectiveCarried) {
        if (cc.total() > 0) carriedLeft[cid] = cc.total();
    }
    for (PlanGroup& g : groups) {
        if (g.remaining <= 0) continue;
        auto cit = carriedLeft.find(g.need.cargoId);
        if (cit == carriedLeft.end() || cit->second <= 0) continue;
        const int take = std::min(g.remaining, cit->second);
        g.remaining -= take;
        g.carriedCovered += take;
        cit->second -= take;
    }
    groups.erase(std::remove_if(groups.begin(), groups.end(),
                                [](const PlanGroup& g) { return g.remaining <= 0; }),
                 groups.end());
    std::vector<std::unordered_map<int, std::pair<int, int>>> netByQuest(plan.quests.size());
    for (const PlanGroup& g : groups) {
        if (g.isCraftInput) continue;
        if (g.questOrder < 0 || static_cast<size_t>(g.questOrder) >= netByQuest.size()) continue;
        netByQuest[static_cast<size_t>(g.questOrder)][g.needIndex] = {g.remaining, g.carriedCovered};
    }
    std::vector<int> groupRemainingAfterCarry(groups.size(), 0);
    for (size_t gi = 0; gi < groups.size(); ++gi) {
        groupRemainingAfterCarry[gi] = groups[gi].remaining;
    }

    // ---- Multi-trip Bulk Hauling planner ----
    bool needCargoTrailer = false;
    bool needLogTrailer = false;
    const std::string overrideHub = ctx.bulkHubOverrideZoneId;
    const bool overrideExists =
        !overrideHub.empty() &&
        std::any_of(hubs.begin(), hubs.end(), [&](const HubInfo& h) {
            return h.mapId == plan.currentMapId && h.zoneId == overrideHub;
        });
    if (plan.mode == RouteMode::Hauling) {
        const bool unlimitedCap = (ctx.bundleBudget <= 0);
        const int baseCap = unlimitedCap ? 1000000 : ctx.bundleBudget;
        const int logCapUnits = ctx.save.trailerAttached ? 2 : 1;
        if (!ctx.save.trailerAttached && plan.totalRemainingLogUnits > logCapUnits) {
            needLogTrailer = true;
        }

        auto addOrMergeItem = [](std::vector<HorizonTripItem>& items,
                                 const HorizonTripItem& item) {
            for (HorizonTripItem& cur : items) {
                if (cur.cargoId == item.cargoId && cur.questId == item.questId &&
                    cur.stageIndex == item.stageIndex &&
                    cur.dropoffMapId == item.dropoffMapId &&
                    cur.dropoffZoneId == item.dropoffZoneId &&
                    cur.isCraftInput == item.isCraftInput &&
                    cur.craftTargetZoneId == item.craftTargetZoneId) {
                    cur.count += item.count;
                    cur.slots += item.slots;
                    return;
                }
            }
            items.push_back(item);
        };

        auto buildCand = [&](int hubIdx, const std::string& targetMapId, bool logsMode,
                             CandTrip& out) -> bool {
            const HubInfo& hub = hubs[static_cast<size_t>(hubIdx)];
            const bool sameMap = (hub.mapId == targetMapId);
            const bool crossFromCurrent =
                (!sameMap && hub.mapId == plan.currentMapId && mapReachable(targetMapId));
            if (!sameMap && !crossFromCurrent) return false;
            const HorizonMapForecast* targetFc = nullptr;
            if (const auto fit = mapFcById.find(targetMapId); fit != mapFcById.end()) {
                targetFc = fit->second;
            }
            if (crossFromCurrent &&
                (targetFc == nullptr || targetFc->gatewayZonePath.empty() ||
                 targetFc->gatewayMapPath.empty())) {
                return false;
            }

            std::vector<int> eligible;
            eligible.reserve(groups.size());
            for (size_t gi = 0; gi < groups.size(); ++gi) {
                const PlanGroup& g = groups[gi];
                if (g.remaining <= 0) continue;
                if (g.need.mapId != targetMapId) continue;
                if (!scopeAllowsPhase(g.need.phase)) continue;
                if (g.need.isLog != logsMode) continue;
                if (overrideExists &&
                    !(hub.mapId == plan.currentMapId && hub.zoneId == overrideHub)) {
                    continue;
                }
                const auto sit = hub.remainingStock.find(g.need.cargoId);
                if (sit == hub.remainingStock.end() || sit->second == 0) continue;
                eligible.push_back(static_cast<int>(gi));
            }
            if (eligible.empty()) return false;

            const int seedIdx = eligible.front();
            const PlanGroup& seed = groups[static_cast<size_t>(seedIdx)];
            float seedX = 0.0f, seedZ = 0.0f;
            bool haveSeed = zoneCoords(targetMapId, seed.dropoffZoneId, seedX, seedZ);
            auto dropDistToSeed = [&](const PlanGroup& g) {
                float px = 0.0f, pz = 0.0f;
                if (!haveSeed || !zoneCoords(targetMapId, g.dropoffZoneId, px, pz)) {
                    return std::numeric_limits<float>::max();
                }
                return Dist2D(px - seedX, pz - seedZ);
            };
            std::sort(eligible.begin(), eligible.end(), [&](int ia, int ib) {
                const PlanGroup& a = groups[static_cast<size_t>(ia)];
                const PlanGroup& b = groups[static_cast<size_t>(ib)];
                const int pa = PhaseRank(a.need.phase);
                const int pb = PhaseRank(b.need.phase);
                if (pa != pb) return pa < pb;
                if (a.need.tracked != b.need.tracked) return a.need.tracked;
                const bool aSameDrop = (a.dropoffZoneId == seed.dropoffZoneId);
                const bool bSameDrop = (b.dropoffZoneId == seed.dropoffZoneId);
                if (aSameDrop != bSameDrop) return aSameDrop;
                const bool aSameQuest = (a.questOrder == seed.questOrder);
                const bool bSameQuest = (b.questOrder == seed.questOrder);
                if (aSameQuest != bSameQuest) return aSameQuest;
                if (a.need.stageIndex != b.need.stageIndex) {
                    return a.need.stageIndex < b.need.stageIndex;
                }
                const float da = dropDistToSeed(a);
                const float db = dropDistToSeed(b);
                if (std::fabs(da - db) > 5.0f) return da < db;
                if (a.questOrder != b.questOrder) return a.questOrder < b.questOrder;
                return a.need.cargoId < b.need.cargoId;
            });

            HorizonTrip trip;
            trip.pickupMapId = hub.mapId;
            trip.pickupMapName = mapDisplay(hub.mapId);
            trip.hubZoneId = hub.zoneId;
            trip.hubZoneName = hub.zoneName;
            trip.pickupX = hub.x;
            trip.pickupZ = hub.z;
            trip.targetMapId = targetMapId;
            trip.hasLogs = logsMode;
            trip.capacitySlots = logsMode ? logCapUnits : (unlimitedCap ? 0 : baseCap);
            trip.needsTrailer = logsMode && needLogTrailer;

            std::unordered_map<std::string, int> candStock = hub.remainingStock;
            int capRemaining = logsMode ? logCapUnits : baseCap;
            bool oversizedTrailer = false;
            std::vector<TripUsage> usage;

            for (int gi : eligible) {
                if (capRemaining <= 0) break;
                PlanGroup& g = groups[static_cast<size_t>(gi)];
                if (g.remaining <= 0) continue;
                if (!scopeAllowsPhase(g.need.phase)) continue;
                const int unitSlots = logsMode ? 1 : std::max(1, g.need.slotsPerUnit);
                int fit = capRemaining / std::max(1, unitSlots);
                if (!logsMode && !unlimitedCap && unitSlots > baseCap) {
                    if (!trip.load.empty()) continue;
                    if (!oversizedTrailer) {
                        oversizedTrailer = true;
                        trip.needsTrailer = true;
                        trip.overCapacity = true;
                        trip.capacitySlots = unitSlots;
                        capRemaining = unitSlots;
                        fit = 1;
                    } else {
                        continue;
                    }
                }
                if (fit <= 0) continue;
                const auto sit = candStock.find(g.need.cargoId);
                if (sit == candStock.end() || sit->second == 0) continue;
                const int stockAvail =
                    (sit->second < 0) ? std::numeric_limits<int>::max() : sit->second;
                int take = std::min(g.remaining, std::min(stockAvail, fit));
                if (oversizedTrailer) take = std::min(take, 1);
                if (take <= 0) continue;

                HorizonTripItem item;
                item.cargoId = g.need.cargoId;
                item.cargoName = g.need.cargoName;
                item.count = take;
                item.slotsPerUnit = g.need.slotsPerUnit;
                item.slots = logsMode ? 0 : (take * std::max(1, g.need.slotsPerUnit));
                item.isLog = logsMode;
                item.phase = g.need.phase;
                item.preStage = (g.need.phase == HorizonNeedPhase::NextStage ||
                                 g.need.phase == HorizonNeedPhase::FutureStage);
                item.locked = (g.need.phase == HorizonNeedPhase::Locked);
                item.tracked = g.need.tracked;
                item.needsAccept = g.need.needsAccept;
                item.needsGiver = g.need.needsGiver;
                item.isCraftInput = g.isCraftInput;
                item.craftTargetZoneId = g.craftTargetZoneId;
                item.questId = g.need.questId;
                item.questTitle = g.need.questTitle;
                item.dropoffMapId = g.dropoffMapId;
                item.dropoffZoneId = g.dropoffZoneId;
                item.dropoffZoneName = g.dropoffZoneName;
                item.stageIndex = g.need.stageIndex;
                if (g.isCraftInput) item.note = "Craft input for " + g.need.cargoName;
                addOrMergeItem(trip.load, item);

                capRemaining -= take * unitSlots;
                trip.loadUnits += take;
                trip.loadSlots += item.slots;
                if (item.preStage) trip.preStageUnits += take;
                if (item.locked) trip.lockedUnits += take;
                if (sit->second > 0) {
                    sit->second = std::max(0, sit->second - take);
                }
                usage.push_back(TripUsage{gi, take});
            }
            if (trip.load.empty()) return false;

            // ---- Stops: accept -> pickup -> gateway(s) -> dropoffs ----
            std::vector<HorizonTripStop> prePickupStops;
            std::vector<HorizonTripStop> postGatewayStops;
            std::set<std::string> acceptSeen;
            for (const HorizonTripItem& it : trip.load) {
                if (!it.needsAccept || !it.needsGiver || it.questId.empty()) continue;
                if (!acceptSeen.insert(it.questId).second) continue;
                const auto qit = questIdxById.find(it.questId);
                if (qit == questIdxById.end()) continue;
                const HorizonQuestForecast& qf = plan.quests[qit->second];
                if (qf.giverZoneId.empty()) continue;
                const auto [gm, gz] =
                    findZoneAny(qf.giverZoneId, qf.mapIds.empty() ? hub.mapId : qf.mapIds.front());
                if (gz == nullptr) continue;
                HorizonTripStop acc;
                acc.kind = RouteStopKind::Accept;
                acc.mapId = gm;
                acc.zoneId = qf.giverZoneId;
                acc.zoneName = ctx.strings.ZoneName(*gz);
                acc.x = gz->x;
                acc.z = gz->z;
                acc.reason = "Accept " + qf.title;
                if (gm == hub.mapId) {
                    prePickupStops.push_back(std::move(acc));
                } else if (gm == targetMapId) {
                    postGatewayStops.push_back(std::move(acc));
                }
            }

            HorizonTripStop pickup;
            pickup.kind = RouteStopKind::Pickup;
            pickup.mapId = hub.mapId;
            pickup.zoneId = hub.zoneId;
            pickup.zoneName = hub.zoneName;
            pickup.x = hub.x;
            pickup.z = hub.z;
            pickup.items = trip.load;
            pickup.reason = "Load at " + hub.zoneName;

            std::vector<HorizonTripStop> gatewayStops;
            if (!sameMap && targetFc != nullptr) {
                const size_t hopCount =
                    std::min(targetFc->gatewayZonePath.size(), targetFc->gatewayMapPath.size());
                for (size_t hi = 0; hi < hopCount; ++hi) {
                    const std::string fromMap =
                        (hi == 0) ? hub.mapId : targetFc->gatewayMapPath[hi - 1];
                    HorizonTripStop gw;
                    gw.kind = RouteStopKind::Visit;
                    gw.isGateway = true;
                    gw.mapId = fromMap;
                    gw.zoneId = targetFc->gatewayZonePath[hi];
                    gw.zoneName =
                        ZoneDisplayNameFor(ctx, findLevel(fromMap), targetFc->gatewayZonePath[hi]);
                    zoneCoords(fromMap, targetFc->gatewayZonePath[hi], gw.x, gw.z);
                    gw.reason = "Gateway -> " + MapDisplayName(ctx, targetFc->gatewayMapPath[hi]);
                    trip.gatewayPath.push_back(targetFc->gatewayZonePath[hi]);
                    gatewayStops.push_back(std::move(gw));
                }
            }

            std::vector<HorizonTripStop> dropStops;
            std::unordered_map<std::string, size_t> dropIndexByZone;
            for (const HorizonTripItem& it : trip.load) {
                const std::string key = it.dropoffMapId + "|" + it.dropoffZoneId;
                auto dit = dropIndexByZone.find(key);
                if (dit == dropIndexByZone.end()) {
                    HorizonTripStop st;
                    st.kind = RouteStopKind::Dropoff;
                    st.mapId = it.dropoffMapId;
                    st.zoneId = it.dropoffZoneId;
                    st.zoneName = it.dropoffZoneName;
                    st.isCraft = it.isCraftInput || !it.craftTargetZoneId.empty();
                    zoneCoords(it.dropoffMapId, it.dropoffZoneId, st.x, st.z, &st.zoneName);
                    st.reason = st.isCraft ? ("Craft input @ " + st.zoneName)
                                           : ("Deliver @ " + st.zoneName);
                    dit = dropIndexByZone.emplace(key, dropStops.size()).first;
                    dropStops.push_back(std::move(st));
                }
                dropStops[dit->second].items.push_back(it);
            }
            for (HorizonTripStop& st : dropStops) {
                std::sort(st.items.begin(), st.items.end(),
                          [](const HorizonTripItem& a, const HorizonTripItem& b) {
                              if (a.questId != b.questId) return a.questId < b.questId;
                              if (a.stageIndex != b.stageIndex) {
                                  return a.stageIndex < b.stageIndex;
                              }
                              return a.cargoId < b.cargoId;
                          });
            }
            std::vector<bool> used(dropStops.size(), false);
            std::vector<HorizonTripStop> orderedDrops;
            float curX = hub.x, curZ = hub.z;
            bool curPosValid = sameMap;
            auto stopMinPhase = [](const HorizonTripStop& st) {
                int best = 99;
                for (const HorizonTripItem& it : st.items) {
                    best = std::min(best, PhaseRank(it.phase));
                }
                return best;
            };
            auto stopBlockedByStage = [&](size_t idx) {
                for (const HorizonTripItem& a : dropStops[idx].items) {
                    for (size_t j = 0; j < dropStops.size(); ++j) {
                        if (j == idx || used[j]) continue;
                        for (const HorizonTripItem& b : dropStops[j].items) {
                            if (a.questId == b.questId && b.stageIndex < a.stageIndex) {
                                return true;
                            }
                        }
                    }
                }
                return false;
            };
            for (size_t placed = 0; placed < dropStops.size(); ++placed) {
                int bestIdx = -1;
                int bestPhase = 99;
                float bestDist = std::numeric_limits<float>::max();
                for (size_t i = 0; i < dropStops.size(); ++i) {
                    if (used[i]) continue;
                    if (stopBlockedByStage(i)) continue;
                    const int ph = stopMinPhase(dropStops[i]);
                    float d = 0.0f;
                    if (curPosValid) d = Dist2D(dropStops[i].x - curX, dropStops[i].z - curZ);
                    if (bestIdx < 0 || ph < bestPhase ||
                        (ph == bestPhase && d < bestDist - 0.01f) ||
                        (ph == bestPhase && std::fabs(d - bestDist) <= 0.01f &&
                         dropStops[i].zoneId < dropStops[static_cast<size_t>(bestIdx)].zoneId)) {
                        bestIdx = static_cast<int>(i);
                        bestPhase = ph;
                        bestDist = d;
                    }
                }
                if (bestIdx < 0) {
                    for (size_t i = 0; i < dropStops.size(); ++i) {
                        if (!used[i]) {
                            bestIdx = static_cast<int>(i);
                            break;
                        }
                    }
                }
                if (bestIdx < 0) break;
                used[static_cast<size_t>(bestIdx)] = true;
                curX = dropStops[static_cast<size_t>(bestIdx)].x;
                curZ = dropStops[static_cast<size_t>(bestIdx)].z;
                curPosValid = true;
                orderedDrops.push_back(std::move(dropStops[static_cast<size_t>(bestIdx)]));
            }

            for (HorizonTripStop& s : prePickupStops) trip.stops.push_back(std::move(s));
            if (!pickup.items.empty()) trip.stops.push_back(std::move(pickup));
            for (HorizonTripStop& s : gatewayStops) trip.stops.push_back(std::move(s));
            for (HorizonTripStop& s : postGatewayStops) trip.stops.push_back(std::move(s));
            for (HorizonTripStop& s : orderedDrops) trip.stops.push_back(std::move(s));

            float est = 0.0f;
            if (plan.trips.empty() && hub.mapId == plan.currentMapId && ctx.gs.valid) {
                est += Dist2D(hub.x - ctx.gs.position.x, hub.z - ctx.gs.position.z);
            }
            bool haveLast = false;
            float lastX = 0.0f, lastZ = 0.0f;
            std::string lastMap;
            for (const HorizonTripStop& st : trip.stops) {
                if (st.isGateway) {
                    est += 350.0f;
                    haveLast = false;
                    continue;
                }
                if (!haveLast || st.mapId != lastMap) {
                    lastX = st.x;
                    lastZ = st.z;
                    lastMap = st.mapId;
                    haveLast = true;
                    continue;
                }
                est += Dist2D(st.x - lastX, st.z - lastZ);
                lastX = st.x;
                lastZ = st.z;
            }
            if (!sameMap) est += 400.0f * static_cast<float>(std::max(1, mapHopsOf(targetMapId)));
            trip.estimatedMeters = est;

            int nowUnits = 0, trackedUnits = 0, futureUnits = 0, lockedUnits = 0, nowSlots = 0;
            for (const HorizonTripItem& it : trip.load) {
                const int slotEq = it.isLog ? it.count : std::max(1, it.slots);
                if (it.phase == HorizonNeedPhase::Now) {
                    nowUnits += it.count;
                    nowSlots += slotEq;
                } else if (it.phase == HorizonNeedPhase::Locked) {
                    lockedUnits += it.count;
                } else {
                    futureUnits += it.count;
                }
                if (it.tracked) trackedUnits += it.count;
            }
            double score = 0.0;
            score += static_cast<double>(nowSlots) * 2000000.0;
            score += static_cast<double>(nowUnits) * 400000.0;
            score += static_cast<double>(trackedUnits) * 300000.0;
            score += static_cast<double>(futureUnits) * 5000.0;
            score += static_cast<double>(lockedUnits) * 1000.0;
            // Prefer packing coordinated drop-offs into a single trip: each extra dropoff stop
            // adds overhead (road time + unload), so reward a single destination over two.
            int dropoffStops = 0;
            for (const HorizonTripStop& st : trip.stops) {
                if (st.kind == RouteStopKind::Dropoff && !st.isCraft) ++dropoffStops;
            }
            score += static_cast<double>(dropoffStops == 1 ? 1 : 0) * 1500000.0;
            score += static_cast<double>(trip.loadSlots) * 120.0;
            score += static_cast<double>(trip.loadUnits) * 15.0;
            if (!sameMap) {
                score -= (180000.0 + 60000.0 * static_cast<double>(std::max(1, mapHopsOf(targetMapId))));
            }
            if (hub.mapId != plan.currentMapId) {
                score -= (140000.0 + 50000.0 * static_cast<double>(hub.mapHops));
            } else if (ctx.gs.valid) {
                score -= std::min(
                    90000.0,
                    static_cast<double>(
                        Dist2D(hub.x - ctx.gs.position.x, hub.z - ctx.gs.position.z)) *
                        90.0);
            }
            if (oversizedTrailer) needCargoTrailer = true;
            if (logsMode && !ctx.save.trailerAttached) needLogTrailer = true;

            // Human-readable summary.
            std::string sum = "Load ";
            for (size_t i = 0; i < trip.load.size(); ++i) {
                if (i > 0) sum += " + ";
                sum += std::to_string(trip.load[i].count) + "x " + trip.load[i].cargoName;
            }
            sum += " @ " + hub.zoneName;
            sum += " -> ";
            bool firstStop = true;
            for (const HorizonTripStop& st : trip.stops) {
                if (st.kind != RouteStopKind::Dropoff) continue;
                if (!firstStop) sum += ", ";
                firstStop = false;
                sum += st.zoneName;
            }
            trip.summary = std::move(sum);

            out.trip = std::move(trip);
            out.usage = std::move(usage);
            out.hubIndex = hubIdx;
            out.score = score;
            return true;
        };

        for (int iter = 0; iter < 96; ++iter) {
            CandTrip best;
            bool haveBest = false;
            for (size_t hi = 0; hi < hubs.size(); ++hi) {
                const HubInfo& hub = hubs[hi];
                if (overrideExists &&
                    !(hub.mapId == plan.currentMapId && hub.zoneId == overrideHub)) {
                    continue;
                }
                bool anyStock = false;
                for (const auto& [cid, st] : hub.remainingStock) {
                    (void)cid;
                    if (st != 0) {
                        anyStock = true;
                        break;
                    }
                }
                if (!anyStock) continue;
                for (const HorizonMapForecast& mf : plan.maps) {
                    if (mf.mapId != hub.mapId) {
                        if (hub.mapId != plan.currentMapId) continue;
                        if (!mf.reachable || mf.gatewayZonePath.empty()) continue;
                    }
                    for (int modeIdx = 0; modeIdx < 2; ++modeIdx) {
                        const bool logsMode = (modeIdx == 1);
                        CandTrip cand;
                        if (!buildCand(static_cast<int>(hi), mf.mapId, logsMode, cand)) continue;
                        bool better = !haveBest;
                        if (!better) {
                            if (cand.score > best.score + 0.5) {
                                better = true;
                            } else if (std::fabs(cand.score - best.score) <= 0.5) {
                                if (cand.trip.loadUnits > best.trip.loadUnits) better = true;
                                else if (cand.trip.loadUnits == best.trip.loadUnits &&
                                         cand.trip.estimatedMeters < best.trip.estimatedMeters) {
                                    better = true;
                                }
                            }
                        }
                        if (better) {
                            best = std::move(cand);
                            haveBest = true;
                        }
                    }
                }
            }
            if (!haveBest) break;
            for (const TripUsage& u : best.usage) {
                if (u.groupIndex < 0 || static_cast<size_t>(u.groupIndex) >= groups.size()) continue;
                PlanGroup& g = groups[static_cast<size_t>(u.groupIndex)];
                g.remaining = std::max(0, g.remaining - u.take);
            }
            if (best.hubIndex >= 0 && static_cast<size_t>(best.hubIndex) < hubs.size()) {
                HubInfo& h = hubs[static_cast<size_t>(best.hubIndex)];
                for (const HorizonTripItem& it : best.trip.load) {
                    auto sit = h.remainingStock.find(it.cargoId);
                    if (sit != h.remainingStock.end() && sit->second > 0) {
                        sit->second = std::max(0, sit->second - it.count);
                    }
                }
            }
            best.trip.index = static_cast<int>(plan.trips.size()) + 1;
            plan.trips.push_back(std::move(best.trip));
        }
    }

    // ---- Trailer advice ----
    plan.needsTrailer = needCargoTrailer || needLogTrailer;
    if (plan.needsTrailer) {
        TrailerResource chosen;
        auto considerResource = [&](const TrailerResource& cand) {
            if (!cand.valid) return;
            if (!chosen.valid) {
                chosen = cand;
                return;
            }
            const bool cLocked = cand.locked;
            const bool bLocked = chosen.locked;
            if (cLocked != bLocked) {
                if (!cLocked) chosen = cand;
                return;
            }
            const int cHops = mapHopsOf(cand.mapId);
            const int bHops = mapHopsOf(chosen.mapId);
            if (cand.mapId == plan.currentMapId && chosen.mapId != plan.currentMapId) {
                chosen = cand;
                return;
            }
            if (chosen.mapId == plan.currentMapId && cand.mapId != plan.currentMapId) return;
            if (cHops != bHops) {
                if (cHops < bHops) chosen = cand;
                return;
            }
            if (cand.dist < chosen.dist) chosen = cand;
        };
        auto scanFreeTrailers = [&](bool wantLogs) {
            auto scanVec = [&](const std::vector<WorldVehicleEntry>* vec) {
                if (vec == nullptr) return;
                for (const WorldVehicleEntry& v : *vec) {
                    if (!IsUsableFreeCargoTrailer(v, wantLogs)) continue;
                    const std::string mapId =
                        v.levelId.empty() ? plan.currentMapId : v.levelId;
                    if (!mapById.count(mapId)) continue;
                    if (!mapReachable(mapId)) continue;
                    TrailerResource t;
                    t.valid = true;
                    t.mapId = mapId;
                    t.zoneId = "__veh_" + v.id;
                    t.name = ShortTrailerLabel(v);
                    if (t.name.empty()) t.name = v.displayName;
                    if (t.name.empty()) t.name = PrettifyName(v.id);
                    t.x = v.x;
                    t.z = v.z;
                    t.dist = (mapId == plan.currentMapId && ctx.gs.valid)
                                 ? Dist2D(v.x - ctx.gs.position.x, v.z - ctx.gs.position.z)
                                 : 0.0f;
                    considerResource(t);
                }
            };
            scanVec(ctx.worldVehicles);
            scanVec(ctx.regionVehicles);
        };
        const bool tryLogs = needLogTrailer && !needCargoTrailer;
        if (tryLogs) {
            scanFreeTrailers(true);
            if (!chosen.valid && needCargoTrailer) scanFreeTrailers(false);
        } else {
            scanFreeTrailers(false);
            if (!chosen.valid && needLogTrailer) scanFreeTrailers(true);
        }
        if (!chosen.valid) {
            for (const HorizonMapForecast& mf : plan.maps) {
                if (!mf.hasTrailerStore) continue;
                if (!mapReachable(mf.mapId)) continue;
                TrailerResource t;
                t.valid = true;
                t.mapId = mf.mapId;
                t.zoneId = mf.trailerStoreZoneId;
                t.name = mf.trailerStoreName;
                t.x = mf.trailerStoreX;
                t.z = mf.trailerStoreZ;
                t.locked = !mf.trailerStoreLockedByQuestId.empty();
                t.lockQuestId = mf.trailerStoreLockedByQuestId;
                t.dist = (mf.mapId == plan.currentMapId && ctx.gs.valid)
                             ? Dist2D(mf.trailerStoreX - ctx.gs.position.x,
                                      mf.trailerStoreZ - ctx.gs.position.z)
                             : 0.0f;
                considerResource(t);
            }
        }
        if (chosen.valid) {
            plan.trailerMapId = chosen.mapId;
            plan.trailerZoneId = chosen.zoneId;
            plan.trailerName = chosen.name;
            plan.trailerX = chosen.x;
            plan.trailerZ = chosen.z;
            plan.trailerDist = chosen.dist;
            plan.trailerReason =
                (needLogTrailer && !needCargoTrailer) ? "Log carrier/trailer needed"
                                                       : "Rig capacity insufficient; trailer needed";
            if (chosen.locked && !chosen.lockQuestId.empty()) {
                plan.trailerReason += " (store locked by " + chosen.lockQuestId + ")";
            }
            for (HorizonTrip& t : plan.trips) {
                if (!t.needsTrailer && !(t.hasLogs && needLogTrailer)) continue;
                t.trailerName = plan.trailerName;
                t.hasTrailerPos = true;
                t.trailerX = plan.trailerX;
                t.trailerZ = plan.trailerZ;
                t.trailerDist = plan.trailerDist;
            }
        } else {
            plan.trailerReason =
                (needLogTrailer && !needCargoTrailer)
                    ? "Log carrier/trailer needed (no reachable trailer store/free trailer)"
                    : "Rig capacity insufficient; trailer needed (none found on reachable maps)";
        }
    }

    // ---- Ranked current-map bulk hub options ----
    {
        const int optCap = (ctx.bundleBudget > 0) ? ctx.bundleBudget : 0;
        std::vector<BulkHubOption> opts;
        for (const HubInfo& h : hubs) {
            if (h.mapId != plan.currentMapId) continue;
            std::unordered_map<std::string, int> needAllByCargo;
            std::unordered_map<std::string, int> needNowByCargo;
            for (size_t gi = 0; gi < groups.size(); ++gi) {
                const PlanGroup& g = groups[gi];
                if (g.need.mapId != plan.currentMapId) continue;
                if (!scopeAllowsPhase(g.need.phase)) continue;
                const int initialRemaining = groupRemainingAfterCarry[gi];
                if (initialRemaining <= 0) continue;
                if (h.stock.find(g.need.cargoId) == h.stock.end()) continue;
                needAllByCargo[g.need.cargoId] += initialRemaining;
                if (g.need.phase == HorizonNeedPhase::Now) {
                    needNowByCargo[g.need.cargoId] += initialRemaining;
                }
            }
            if (needAllByCargo.empty()) continue;
            int totalSlots = 0, nowSlots = 0, totalUnits = 0, cargoTypes = 0;
            for (const auto& [cid, cargoNeedAll] : needAllByCargo) {
                const auto sit = h.stock.find(cid);
                if (sit == h.stock.end() || sit->second == 0) continue;
                const int stock = sit->second;
                const int takeAll = stock < 0 ? cargoNeedAll : std::min(stock, cargoNeedAll);
                const auto nit = needNowByCargo.find(cid);
                const int nowNeed = nit == needNowByCargo.end() ? 0 : nit->second;
                const int takeNow = stock < 0 ? nowNeed : std::min(stock, nowNeed);
                if (takeAll <= 0) continue;
                ++cargoTypes;
                totalUnits += takeAll;
                const int per = ctx.strings.CargoSlots(cid);
                if (per > 0) {
                    totalSlots += takeAll * per;
                    nowSlots += takeNow * per;
                }
            }
            if (totalUnits <= 0) continue;
            BulkHubOption o;
            o.zoneId = h.zoneId;
            o.zoneName = h.zoneName;
            o.roadMeters = (ctx.gs.valid) ? Dist2D(h.x - ctx.gs.position.x, h.z - ctx.gs.position.z)
                                          : 0.0f;
            o.totalDemandSlots = totalSlots;
            o.openSlots = nowSlots;
            o.futureSlots = std::max(0, totalSlots - nowSlots);
            o.fillableSlots = (optCap > 0) ? std::min(optCap, totalSlots) : totalSlots;
            o.cargoTypes = cargoTypes;
            o.isOverride = (!overrideHub.empty() && h.zoneId == overrideHub);
            o.isActive = false;
            opts.push_back(std::move(o));
        }
        const std::string activeHub =
            !plan.trips.empty()
                ? plan.trips.front().hubZoneId
                : (overrideExists ? overrideHub : std::string{});
        for (BulkHubOption& o : opts) {
            if (!activeHub.empty() && o.zoneId == activeHub) o.isActive = true;
        }
        std::sort(opts.begin(), opts.end(), [](const BulkHubOption& a, const BulkHubOption& b) {
            if (a.isActive != b.isActive) return a.isActive;
            if (a.isOverride != b.isOverride) return a.isOverride;
            if (a.fillableSlots != b.fillableSlots) return a.fillableSlots > b.fillableSlots;
            if (a.totalDemandSlots != b.totalDemandSlots) {
                return a.totalDemandSlots > b.totalDemandSlots;
            }
            if (a.openSlots != b.openSlots) return a.openSlots > b.openSlots;
            if (a.cargoTypes != b.cargoTypes) return a.cargoTypes > b.cargoTypes;
            if (std::fabs(a.roadMeters - b.roadMeters) > 1.0f) {
                return a.roadMeters < b.roadMeters;
            }
            return a.zoneId < b.zoneId;
        });
        plan.hubOptions = std::move(opts);
    }

    // ---- Campaign actions ----
    auto findHubSourceForCargo = [&](const std::string& preferMap, const std::string& cargoId,
                                     float dropX, float dropZ) -> const HubInfo* {
        const HubInfo* best = nullptr;
        double bestScore = 1e30;
        for (const HubInfo& h : hubs) {
            const auto sit = h.stock.find(cargoId);
            if (sit == h.stock.end() || sit->second == 0) continue;
            if (h.mapId != preferMap && !mapReachable(h.mapId)) continue;
            const int hops = mapHopsOf(h.mapId);
            double score = (h.mapId == preferMap) ? 0.0 : (6000.0 + 2500.0 * hops);
            if (h.mapId == preferMap) score += Dist2D(h.x - dropX, h.z - dropZ) * 0.2;
            if (h.mapId != plan.currentMapId) score += 1500.0 * hops;
            if (score < bestScore) {
                bestScore = score;
                best = &h;
            }
        }
        return best;
    };
    auto resolveActionSource = [&](const std::string& mapId, const std::string& cargoId,
                                   float dropX, float dropZ) -> ActionSource {
        ActionSource src;
        if (const HubInfo* h = findHubSourceForCargo(mapId, cargoId, dropX, dropZ)) {
            src.valid = true;
            src.mapId = h->mapId;
            src.zoneId = h->zoneId;
            src.zoneName = h->zoneName;
            src.x = h->x;
            src.z = h->z;
            return src;
        }
        for (const HorizonSpawnSource& sp : plan.spawnSources) {
            if (sp.cargoId != cargoId || sp.mapId != mapId) continue;
            src.valid = true;
            src.mapId = sp.mapId;
            src.zoneId = sp.zoneId;
            src.zoneName = ZoneDisplayNameFor(ctx, findLevel(sp.mapId), sp.zoneId);
            zoneCoords(sp.mapId, sp.zoneId, src.x, src.z);
            return src;
        }
        if (mapId == plan.currentMapId && ctx.save.worldCargoPositionsValid) {
            const auto wit = ctx.save.worldCargoPositions.find(cargoId);
            if (wit != ctx.save.worldCargoPositions.end() && !wit->second.empty()) {
                float bestD = 1e30f;
                const Vec3* bestP = nullptr;
                for (const Vec3& p : wit->second) {
                    const float d = Dist2D(p.x - dropX, p.z - dropZ);
                    if (d < bestD) {
                        bestD = d;
                        bestP = &p;
                    }
                }
                if (bestP != nullptr) {
                    src.valid = true;
                    src.mapId = mapId;
                    src.zoneId = "__world_" + cargoId;
                    src.zoneName = "Loose Cargo";
                    src.x = bestP->x;
                    src.z = bestP->z;
                }
            }
        }
        return src;
    };

    std::string lastActionMap = plan.currentMapId;
    auto pushAction = [&](HorizonAction a) {
        if (plan.actions.size() >= 900) return;
        if (a.mapName.empty()) a.mapName = mapDisplay(a.mapId);
        if (!a.zoneId.empty() && a.zoneName.empty()) {
            a.zoneName = ZoneDisplayNameFor(ctx, findLevel(a.mapId), a.zoneId);
        }
        a.order = static_cast<int>(plan.actions.size());
        plan.actions.push_back(std::move(a));
    };
    auto addActionGateway = [&](const std::string& targetMap) {
        if (targetMap.empty() || targetMap == lastActionMap) return;
        if (targetMap != plan.currentMapId && lastActionMap == plan.currentMapId) {
            const auto fit = mapFcById.find(targetMap);
            if (fit != mapFcById.end()) {
                const HorizonMapForecast& tf = *fit->second;
                const size_t n = std::min(tf.gatewayZonePath.size(), tf.gatewayMapPath.size());
                for (size_t hi = 0; hi < n; ++hi) {
                    const std::string fromMap =
                        (hi == 0) ? lastActionMap : tf.gatewayMapPath[hi - 1];
                    HorizonAction ga;
                    ga.kind = HorizonActionKind::Gateway;
                    ga.mapId = fromMap;
                    ga.zoneId = tf.gatewayZonePath[hi];
                    ga.zoneName =
                        ZoneDisplayNameFor(ctx, findLevel(fromMap), tf.gatewayZonePath[hi]);
                    ga.note = "Gateway -> " + mapDisplay(tf.gatewayMapPath[hi]);
                    zoneCoords(fromMap, tf.gatewayZonePath[hi], ga.x, ga.z);
                    pushAction(std::move(ga));
                }
                lastActionMap = targetMap;
                return;
            }
        }
        HorizonAction ga;
        ga.kind = HorizonActionKind::Gateway;
        ga.mapId = lastActionMap;
        ga.note = "Gateway -> " + mapDisplay(targetMap);
        pushAction(std::move(ga));
        lastActionMap = targetMap;
    };

    auto appendCargoNeedActions = [&](const HorizonQuestForecast& qf, int questOrder,
                                      int needIndex, bool unlockStep) {
        const HorizonCargoNeed& need = qf.cargoNeeds[static_cast<size_t>(needIndex)];
        int pickupCount = need.remainingUnits;
        int carriedCount = 0;
        if (questOrder >= 0 && static_cast<size_t>(questOrder) < netByQuest.size()) {
            const auto nit = netByQuest[static_cast<size_t>(questOrder)].find(needIndex);
            if (nit != netByQuest[static_cast<size_t>(questOrder)].end()) {
                pickupCount = nit->second.first;
                carriedCount = nit->second.second;
            }
        }
        (void)carriedCount;
        float dropX = 0.0f, dropZ = 0.0f;
        zoneCoords(need.mapId, need.zoneId, dropX, dropZ);
        const int deliverCount = std::max(0, need.remainingUnits);
        const int deliverSlots = need.isLog ? 0 : deliverCount * std::max(1, need.slotsPerUnit);

        auto emitDeliver = [&](const std::string& note) {
            addActionGateway(need.mapId);
            HorizonAction da;
            da.kind = HorizonActionKind::Deliver;
            da.questId = qf.questId;
            da.questTitle = qf.title;
            da.mapId = need.mapId;
            da.zoneId = need.zoneId;
            da.zoneName = need.zoneName;
            da.cargoId = need.cargoId;
            da.cargoName = need.cargoName;
            da.count = deliverCount;
            da.slots = deliverSlots;
            da.stageIndex = need.stageIndex;
            da.phase = need.phase;
            da.tracked = need.tracked;
            da.futureStage = (need.phase != HorizonNeedPhase::Now);
            da.blocked = (need.phase == HorizonNeedPhase::Locked);
            da.isUnlockStep = unlockStep;
            da.x = dropX;
            da.z = dropZ;
            da.note = note;
            pushAction(std::move(da));
        };

        if (pickupCount <= 0) {
            if (deliverCount > 0) emitDeliver("Onboard");
            return;
        }
        if (need.needsCraft && !need.craftInputs.empty()) {
            const int outCnt = std::max(1, need.craftOutCount);
            const int batches = (pickupCount + outCnt - 1) / outCnt;
            for (const ZoneCargo& inp : need.craftInputs) {
                if (inp.cargo.empty()) continue;
                const int cnt = std::max(1, inp.count) * batches;
                if (cnt <= 0) continue;
                const ActionSource isrc = resolveActionSource(need.mapId, inp.cargo, dropX, dropZ);
                if (isrc.valid) {
                    addActionGateway(isrc.mapId);
                    HorizonAction pa;
                    pa.kind = HorizonActionKind::Pickup;
                    pa.questId = qf.questId;
                    pa.questTitle = qf.title;
                    pa.mapId = isrc.mapId;
                    pa.zoneId = isrc.zoneId;
                    pa.zoneName = isrc.zoneName;
                    pa.cargoId = inp.cargo;
                    pa.cargoName = ctx.strings.CargoName(inp.cargo);
                    pa.count = cnt;
                    const int per = ctx.strings.CargoSlots(inp.cargo);
                    pa.slots = per > 0 ? cnt * per : 0;
                    pa.stageIndex = need.stageIndex;
                    pa.phase = need.phase;
                    pa.tracked = need.tracked;
                    pa.futureStage = (need.phase != HorizonNeedPhase::Now);
                    pa.blocked = (need.phase == HorizonNeedPhase::Locked);
                    pa.isUnlockStep = unlockStep;
                    pa.x = isrc.x;
                    pa.z = isrc.z;
                    pa.note = "Craft input for " + need.cargoName;
                    pushAction(std::move(pa));
                }
            }
            addActionGateway(need.mapId);
            HorizonAction ca;
            ca.kind = HorizonActionKind::Craft;
            ca.questId = qf.questId;
            ca.questTitle = qf.title;
            ca.mapId = need.mapId;
            ca.zoneId = need.craftZoneId;
            ca.zoneName = ZoneDisplayNameFor(ctx, findLevel(need.mapId), need.craftZoneId);
            ca.cargoId = need.cargoId;
            ca.cargoName = need.cargoName;
            ca.count = pickupCount;
            ca.slots = deliverSlots;
            ca.stageIndex = need.stageIndex;
            ca.phase = need.phase;
            ca.tracked = need.tracked;
            ca.futureStage = (need.phase != HorizonNeedPhase::Now);
            ca.blocked = (need.phase == HorizonNeedPhase::Locked);
            ca.isUnlockStep = unlockStep;
            zoneCoords(need.mapId, need.craftZoneId, ca.x, ca.z);
            ca.note = "Craft " + need.cargoName + " from inputs";
            pushAction(std::move(ca));
            emitDeliver("After craft");
            return;
        }

        const ActionSource src = resolveActionSource(need.mapId, need.cargoId, dropX, dropZ);
        if (src.valid) {
            addActionGateway(src.mapId);
            HorizonAction pa;
            pa.kind = HorizonActionKind::Pickup;
            pa.questId = qf.questId;
            pa.questTitle = qf.title;
            pa.mapId = src.mapId;
            pa.zoneId = src.zoneId;
            pa.zoneName = src.zoneName;
            pa.cargoId = need.cargoId;
            pa.cargoName = need.cargoName;
            pa.count = pickupCount;
            pa.slots = need.isLog ? 0 : pickupCount * std::max(1, need.slotsPerUnit);
            pa.stageIndex = need.stageIndex;
            pa.phase = need.phase;
            pa.tracked = need.tracked;
            pa.futureStage = (need.phase != HorizonNeedPhase::Now);
            pa.blocked = (need.phase == HorizonNeedPhase::Locked);
            pa.isUnlockStep = unlockStep;
            pa.x = src.x;
            pa.z = src.z;
            pa.note = need.needsCraft ? "Craft source" : "Load for delivery";
            pushAction(std::move(pa));
            emitDeliver("Deliver");
            return;
        }
        if (need.sourceLocked) {
            HorizonAction ua;
            ua.kind = HorizonActionKind::UnlockSource;
            ua.questId = qf.questId;
            ua.questTitle = qf.title;
            ua.mapId = need.mapId;
            ua.zoneId = need.zoneId;
            ua.cargoId = need.cargoId;
            ua.cargoName = need.cargoName;
            ua.count = pickupCount;
            ua.stageIndex = need.stageIndex;
            ua.phase = need.phase;
            ua.tracked = need.tracked;
            ua.futureStage = true;
            ua.blocked = (need.phase == HorizonNeedPhase::Locked);
            ua.isUnlockStep = true;
            ua.note = need.sourceUnlockTitle.empty()
                          ? ("Unlock source for " + need.cargoName)
                          : ("Unlock " + need.cargoName + " via " + need.sourceUnlockTitle);
            pushAction(std::move(ua));
        }
        emitDeliver(need.sourceLocked ? "After unlock" : "Deliver (source unavailable)");
    };

    auto appendQuestActions = [&](const HorizonQuestForecast& qf, int questOrder,
                                  bool unlockStep) {
        std::set<int> stages;
        for (const HorizonWorkItem& w : qf.workItems) stages.insert(w.stageIndex);
        for (const HorizonCargoNeed& n : qf.cargoNeeds) stages.insert(n.stageIndex);
        if (stages.empty()) stages.insert(std::max(0, qf.stageIndex));
        for (int si : stages) {
            // Accept and other non-cargo work for this stage (Accept first).
            std::vector<const HorizonWorkItem*> works;
            for (const HorizonWorkItem& w : qf.workItems) {
                if (w.stageIndex != si) continue;
                works.push_back(&w);
            }
            std::sort(works.begin(), works.end(), [](const HorizonWorkItem* a,
                                                      const HorizonWorkItem* b) {
                auto rank = [](HorizonWorkKind k) {
                    switch (k) {
                        case HorizonWorkKind::Accept: return 0;
                        case HorizonWorkKind::TruckDelivery: return 1;
                        case HorizonWorkKind::Repair: return 2;
                        case HorizonWorkKind::Visit: return 3;
                        case HorizonWorkKind::Action: return 4;
                        case HorizonWorkKind::Craft: return 6;
                        case HorizonWorkKind::Gateway: return 7;
                        case HorizonWorkKind::TrailerAcquire: return 8;
                    }
                    return 9;
                };
                const int ra = rank(a->kind);
                const int rb = rank(b->kind);
                if (ra != rb) return ra < rb;
                return a->zoneId < b->zoneId;
            });
            for (const HorizonWorkItem* wp : works) {
                HorizonWorkItem w = *wp;
                if (w.kind == HorizonWorkKind::Craft) continue;  // appended after cargo
                HorizonAction a;
                a.questId = qf.questId;
                a.questTitle = qf.title;
                a.mapId = w.mapId;
                a.zoneId = w.zoneId;
                a.zoneName = w.zoneName;
                a.stageIndex = w.stageIndex;
                a.phase = w.phase;
                a.tracked = w.tracked;
                a.futureStage = (w.phase != HorizonNeedPhase::Now);
                a.blocked = (w.phase == HorizonNeedPhase::Locked);
                a.isUnlockStep = unlockStep;
                a.x = w.x;
                a.z = w.z;
                a.note = w.note;
                if (!w.targetId.empty()) {
                    if (!a.note.empty()) a.note += " ";
                    a.note += "(" + w.targetId + ")";
                }
                switch (w.kind) {
                    case HorizonWorkKind::Accept:
                        a.kind = HorizonActionKind::Accept;
                        break;
                    case HorizonWorkKind::TruckDelivery:
                        a.kind = HorizonActionKind::TowVehicle;
                        break;
                    case HorizonWorkKind::Repair:
                        a.kind = HorizonActionKind::Repair;
                        break;
                    case HorizonWorkKind::Gateway:
                        a.kind = HorizonActionKind::Gateway;
                        break;
                    case HorizonWorkKind::TrailerAcquire:
                        a.kind = HorizonActionKind::TrailerAcquire;
                        break;
                    default:
                        a.kind = HorizonActionKind::Visit;
                        break;
                }
                if (w.mapId != lastActionMap) addActionGateway(w.mapId);
                pushAction(std::move(a));
            }
            // Cargo for this stage.
            std::vector<int> needIdx;
            for (size_t ni = 0; ni < qf.cargoNeeds.size(); ++ni) {
                if (qf.cargoNeeds[ni].stageIndex == si) needIdx.push_back(static_cast<int>(ni));
            }
            std::sort(needIdx.begin(), needIdx.end(), [&](int ia, int ib) {
                const HorizonCargoNeed& a = qf.cargoNeeds[static_cast<size_t>(ia)];
                const HorizonCargoNeed& b = qf.cargoNeeds[static_cast<size_t>(ib)];
                const int pa = PhaseRank(a.phase);
                const int pb = PhaseRank(b.phase);
                if (pa != pb) return pa < pb;
                if (a.tracked != b.tracked) return a.tracked;
                if (a.zoneId != b.zoneId) return a.zoneId < b.zoneId;
                return a.cargoId < b.cargoId;
            });
            for (int ni : needIdx) appendCargoNeedActions(qf, questOrder, ni, unlockStep);
            // Craft work kind after cargo inputs/craft.
            for (const HorizonWorkItem& w : qf.workItems) {
                if (w.stageIndex != si || w.kind != HorizonWorkKind::Craft) continue;
                HorizonAction a;
                a.kind = HorizonActionKind::Craft;
                a.questId = qf.questId;
                a.questTitle = qf.title;
                a.mapId = w.mapId;
                a.zoneId = w.zoneId;
                a.zoneName = w.zoneName;
                a.count = 0;
                a.stageIndex = w.stageIndex;
                a.phase = w.phase;
                a.tracked = w.tracked;
                a.futureStage = (w.phase != HorizonNeedPhase::Now);
                a.blocked = (w.phase == HorizonNeedPhase::Locked);
                a.isUnlockStep = unlockStep;
                a.note = w.note;
                if (w.mapId != lastActionMap) addActionGateway(w.mapId);
                pushAction(std::move(a));
            }
        }
    };

    std::set<std::string> appendedQuests;
    if (plan.mode == RouteMode::Mission) {
        for (const HorizonUnlockStep& step : plan.unlockSteps) {
            const auto qit = questIdxById.find(step.questId);
            if (qit == questIdxById.end()) continue;
            if (!appendedQuests.insert(step.questId).second) continue;
            HorizonAction marker;
            marker.kind = HorizonActionKind::UnlockSource;
            marker.questId = step.questId;
            marker.questTitle = step.questTitle;
            marker.mapId = plan.currentMapId;
            marker.phase = step.openNow ? HorizonNeedPhase::Now : HorizonNeedPhase::Locked;
            marker.blocked = !step.openNow;
            marker.isUnlockStep = true;
            marker.note = "Unlock chain: " + step.reason;
            pushAction(std::move(marker));
            appendQuestActions(plan.quests[qit->second], static_cast<int>(qit->second), true);
            if (plan.actions.size() >= 900) break;
        }
        if (plan.needsTrailer) {
            HorizonAction ta;
            ta.kind = HorizonActionKind::TrailerAcquire;
            ta.mapId = plan.trailerMapId.empty() ? plan.currentMapId : plan.trailerMapId;
            ta.zoneId = plan.trailerZoneId;
            ta.zoneName = plan.trailerName;
            ta.x = plan.trailerX;
            ta.z = plan.trailerZ;
            ta.note = plan.trailerReason;
            pushAction(std::move(ta));
        }
        for (size_t qi = 0; qi < plan.quests.size(); ++qi) {
            if (plan.actions.size() >= 900) break;
            const HorizonQuestForecast& qf = plan.quests[qi];
            if (!appendedQuests.insert(qf.questId).second) continue;
            appendQuestActions(qf, static_cast<int>(qi), false);
        }
    } else {
        // Haul mode: unlock prerequisites first, then each planned trip in execution order.
        for (const HorizonUnlockStep& step : plan.unlockSteps) {
            const auto qit = questIdxById.find(step.questId);
            if (qit == questIdxById.end()) continue;
            if (!appendedQuests.insert(step.questId).second) continue;
            HorizonAction marker;
            marker.kind = HorizonActionKind::UnlockSource;
            marker.questId = step.questId;
            marker.questTitle = step.questTitle;
            marker.mapId = plan.currentMapId;
            marker.phase = step.openNow ? HorizonNeedPhase::Now : HorizonNeedPhase::Locked;
            marker.blocked = !step.openNow;
            marker.isUnlockStep = true;
            marker.note = "Unlock chain: " + step.reason;
            pushAction(std::move(marker));
            appendQuestActions(plan.quests[qit->second], static_cast<int>(qit->second), true);
            if (plan.actions.size() >= 900) break;
        }
        if (plan.needsTrailer) {
            HorizonAction ta;
            ta.kind = HorizonActionKind::TrailerAcquire;
            ta.mapId = plan.trailerMapId.empty() ? plan.currentMapId : plan.trailerMapId;
            ta.zoneId = plan.trailerZoneId;
            ta.zoneName = plan.trailerName;
            ta.x = plan.trailerX;
            ta.z = plan.trailerZ;
            ta.note = plan.trailerReason;
            pushAction(std::move(ta));
        }
        for (const HorizonTrip& trip : plan.trips) {
            if (plan.actions.size() >= 900) break;
            // Pickup at hub.
            HorizonAction pa;
            pa.kind = HorizonActionKind::Pickup;
            pa.mapId = trip.pickupMapId;
            pa.zoneId = trip.hubZoneId;
            pa.zoneName = trip.hubZoneName;
            pa.count = trip.loadUnits;
            pa.slots = trip.loadSlots;
            pa.x = trip.pickupX;
            pa.z = trip.pickupZ;
            std::string loadNote = "Trip " + std::to_string(trip.index) + ": ";
            for (size_t i = 0; i < trip.load.size(); ++i) {
                if (i > 0) loadNote += ", ";
                loadNote += std::to_string(trip.load[i].count) + "x " +
                            trip.load[i].cargoName;
            }
            pa.note = loadNote;
            if (trip.load.size() == 1) {
                pa.cargoId = trip.load.front().cargoId;
                pa.cargoName = trip.load.front().cargoName;
                pa.questId = trip.load.front().questId;
                pa.questTitle = trip.load.front().questTitle;
            } else {
                pa.cargoName = "Mixed load";
            }
            bool anyTracked = false, allPre = true, allLocked = true;
            for (const HorizonTripItem& it : trip.load) {
                anyTracked = anyTracked || it.tracked;
                allPre = allPre && (it.preStage || it.locked);
                allLocked = allLocked && it.locked;
            }
            pa.tracked = anyTracked;
            pa.futureStage = allPre;
            pa.blocked = allLocked;
            addActionGateway(trip.pickupMapId);
            pushAction(std::move(pa));

            // Trip stops (accept/pickup already; handle gateway/dropoff/craft).
            for (const HorizonTripStop& st : trip.stops) {
                if (st.kind == RouteStopKind::Accept) {
                    HorizonAction aa;
                    aa.kind = HorizonActionKind::Accept;
                    aa.mapId = st.mapId;
                    aa.zoneId = st.zoneId;
                    aa.zoneName = st.zoneName;
                    aa.x = st.x;
                    aa.z = st.z;
                    aa.note = st.reason;
                    addActionGateway(st.mapId);
                    pushAction(std::move(aa));
                } else if (st.isGateway) {
                    HorizonAction ga;
                    ga.kind = HorizonActionKind::Gateway;
                    ga.mapId = st.mapId;
                    ga.zoneId = st.zoneId;
                    ga.zoneName = st.zoneName;
                    ga.x = st.x;
                    ga.z = st.z;
                    ga.note = st.reason;
                    lastActionMap = st.mapId;
                    pushAction(std::move(ga));
                } else if (st.kind == RouteStopKind::Dropoff) {
                    HorizonAction da;
                    da.kind = HorizonActionKind::Deliver;
                    da.mapId = st.mapId;
                    da.zoneId = st.zoneId;
                    da.zoneName = st.zoneName;
                    da.x = st.x;
                    da.z = st.z;
                    int totalCnt = 0, totalSlots = 0;
                    bool first = true, anyTracked2 = false, allPre2 = true, allLocked2 = true;
                    std::string itemNote;
                    for (const HorizonTripItem& it : st.items) {
                        totalCnt += it.count;
                        totalSlots += it.slots;
                        if (!first) itemNote += ", ";
                        first = false;
                        itemNote += std::to_string(it.count) + "x " + it.cargoName;
                        anyTracked2 = anyTracked2 || it.tracked;
                        allPre2 = allPre2 && (it.preStage || it.locked);
                        allLocked2 = allLocked2 && it.locked;
                        if (da.cargoId.empty() && st.items.size() == 1) {
                            da.cargoId = it.cargoId;
                            da.cargoName = it.cargoName;
                            da.questId = it.questId;
                            da.questTitle = it.questTitle;
                        }
                    }
                    da.count = totalCnt;
                    da.slots = totalSlots;
                    da.tracked = anyTracked2;
                    da.futureStage = allPre2;
                    da.blocked = allLocked2;
                    da.note = st.reason + " (" + itemNote + ")";
                    if (st.isCraft) da.kind = HorizonActionKind::Deliver;
                    pushAction(std::move(da));
                    if (st.isCraft) {
                        HorizonAction ca;
                        ca.kind = HorizonActionKind::Craft;
                        ca.mapId = st.mapId;
                        ca.zoneId = st.zoneId;
                        ca.zoneName = st.zoneName;
                        ca.x = st.x;
                        ca.z = st.z;
                        ca.note = "Craft using delivered inputs";
                        pushAction(std::move(ca));
                    }
                }
            }
            lastActionMap = trip.targetMapId.empty() ? lastActionMap : trip.targetMapId;
        }
        // Crafted cargo output / delivery for quests not covered by unlock step chains.
        for (size_t qi = 0; qi < plan.quests.size(); ++qi) {
            if (plan.actions.size() >= 900) break;
            const HorizonQuestForecast& qf = plan.quests[qi];
            if (appendedQuests.count(qf.questId)) continue;
            for (const HorizonCargoNeed& need : qf.cargoNeeds) {
                if (!need.needsCraft) continue;
                HorizonAction ca;
                ca.kind = HorizonActionKind::Craft;
                ca.questId = qf.questId;
                ca.questTitle = qf.title;
                ca.mapId = need.mapId;
                ca.zoneId = need.craftZoneId;
                ca.zoneName = ZoneDisplayNameFor(ctx, findLevel(need.mapId), need.craftZoneId);
                ca.cargoId = need.cargoId;
                ca.cargoName = need.cargoName;
                ca.count = need.remainingUnits;
                ca.stageIndex = need.stageIndex;
                ca.phase = need.phase;
                ca.tracked = need.tracked;
                ca.futureStage = (need.phase != HorizonNeedPhase::Now);
                ca.blocked = (need.phase == HorizonNeedPhase::Locked);
                zoneCoords(need.mapId, need.craftZoneId, ca.x, ca.z);
                ca.note = "Craft output after inputs delivered";
                pushAction(std::move(ca));
                HorizonAction da;
                da.kind = HorizonActionKind::Deliver;
                da.questId = qf.questId;
                da.questTitle = qf.title;
                da.mapId = need.mapId;
                da.zoneId = need.zoneId;
                da.zoneName = need.zoneName;
                da.cargoId = need.cargoId;
                da.cargoName = need.cargoName;
                da.count = need.remainingUnits;
                da.slots = need.remainingSlots;
                da.stageIndex = need.stageIndex;
                da.phase = need.phase;
                da.tracked = need.tracked;
                da.futureStage = (need.phase != HorizonNeedPhase::Now);
                da.blocked = (need.phase == HorizonNeedPhase::Locked);
                zoneCoords(need.mapId, need.zoneId, da.x, da.z);
                da.note = "Crafted output";
                pushAction(std::move(da));
            }
        }
    }
}
} // namespace

bool ApplyCampaignHaulPlanToOutput(LogisticsBuildContext& ctx) {
    if (ctx.routeMode != RouteMode::Hauling) return false;
    const CampaignHorizonPlan& camp = ctx.out.campaign;
    if (!camp.valid || camp.mode != RouteMode::Hauling) return false;
    if (ctx.out.onboardHold) return false;
    const HorizonTrip* trip = nullptr;
    // Anchor the haul plan on the chosen bulk hub (legacy builder honors a valid
    // override; campaign trips are already filtered to it when present).
    const std::string chosenHub = ctx.bulkHubZoneId;
    for (const HorizonTrip& t : camp.trips) {
        if (t.pickupMapId != ctx.level.id || t.targetMapId != ctx.level.id || t.load.empty()) continue;
        if (!chosenHub.empty() && t.hubZoneId != chosenHub) continue;
        if (trip == nullptr) trip = &t;
        bool pinned = false;
        for (const HorizonTripItem& it : t.load) {
            if (it.tracked || it.needsAccept) { pinned = true; break; }
        }
        if (pinned) { trip = &t; break; }
    }
    if (trip == nullptr && !chosenHub.empty()) {
        // No trip at the chosen hub: fall back to a tracked/active trip elsewhere
        // so tracked work still gets a haul plan.
        for (const HorizonTrip& t : camp.trips) {
            if (t.pickupMapId != ctx.level.id || t.targetMapId != ctx.level.id || t.load.empty()) continue;
            bool pinned = false;
            for (const HorizonTripItem& it : t.load) {
                if (it.tracked || it.needsAccept) { pinned = true; break; }
            }
            if (pinned) { trip = &t; break; }
        }
    }
    if (trip == nullptr) {
        for (const HorizonTrip& t : camp.trips) {
            if (t.pickupMapId != ctx.level.id || t.targetMapId != ctx.level.id || t.load.empty()) continue;
            trip = &t;
            break;
        }
    }
    if (trip == nullptr) return false;

    LoadPlan lp;
    lp.valid = true;
    lp.zoneId = trip->hubZoneId;
    lp.zoneName = trip->hubZoneName;
    lp.zoneX = trip->pickupX;
    lp.zoneZ = trip->pickupZ;
    lp.dist = 0.0f;
    if (ctx.gs.valid) {
        lp.dist = Dist2D(trip->pickupX - ctx.gs.position.x, trip->pickupZ - ctx.gs.position.z);
    }
    lp.slotBudget = ctx.slotBudget;
    lp.overpack = ctx.allowOverpack;
    lp.units = trip->loadUnits;
    lp.slots = trip->loadSlots;
    lp.requiredSlots = trip->overCapacity ? std::max(trip->loadSlots, trip->capacitySlots + 1)
                                          : trip->loadSlots;
    lp.overCapacity = trip->overCapacity;
    lp.hasLogs = trip->hasLogs;
    lp.needsLogTrailer = trip->hasLogs && (trip->needsTrailer || camp.needsTrailer);
    lp.trailerName = camp.trailerName;
    lp.hasTrailerPos = !camp.trailerName.empty();
    lp.trailerX = camp.trailerX;
    lp.trailerZ = camp.trailerZ;
    lp.trailerDist = camp.trailerDist;

    for (const HorizonTripItem& it : trip->load) {
        LoadPlanItem* item = nullptr;
        for (LoadPlanItem& li : lp.items) {
            if (li.cargoId == it.cargoId) {
                item = &li;
                break;
            }
        }
        if (item == nullptr) {
            LoadPlanItem ni;
            ni.cargoId = it.cargoId;
            ni.cargoName = it.cargoName;
            ni.stock = -1;
            ni.slotsPerUnit = it.isLog ? 0 : std::max(1, it.slotsPerUnit);
            lp.items.push_back(std::move(ni));
            item = &lp.items.back();
        }
        item->take += it.count;
        item->forLater = item->forLater || it.preStage || it.locked;

        LoadPlanAllocation* alloc = nullptr;
        for (LoadPlanAllocation& cur : item->allocations) {
            if (cur.questId == it.questId && cur.dropoffZoneId == it.dropoffZoneId &&
                cur.dropoffZoneName == it.dropoffZoneName &&
                cur.isPreStage == it.preStage && cur.isLocked == it.locked) {
                alloc = &cur;
                break;
            }
        }
        if (alloc == nullptr) {
            LoadPlanAllocation a;
            a.questId = it.questId;
            a.questTitle = it.questTitle;
            a.dropoffZoneId = it.dropoffZoneId;
            a.dropoffZoneName = it.dropoffZoneName;
            a.stageLabel = it.locked ? "Locked"
                                     : (it.phase == HorizonNeedPhase::Now
                                            ? (it.tracked ? "Tracked" : "Open")
                                            : ("Stg " + std::to_string(it.stageIndex + 1)));
            a.tripKey = it.questId + "\n" + it.cargoId;
            a.isTracked = it.tracked;
            a.isPreStage = it.preStage;
            a.isLocked = it.locked;
            a.selected = false;
            item->allocations.push_back(std::move(a));
            alloc = &item->allocations.back();
        }
        alloc->count += it.count;
        alloc->slots += it.slots;
        if (alloc->roadMeters <= 0.0f) {
            float dx = 0.0f, dz = 0.0f;
            const LevelInfo* lv = nullptr;
            for (const auto& l : ctx.siblings) {
                if (l.id == it.dropoffMapId) {
                    lv = &l;
                    break;
                }
            }
            const LevelInfo* useLv = (it.dropoffMapId == ctx.level.id) ? &ctx.level : lv;
            const Zone* z = useLv ? useLv->FindZone(it.dropoffZoneId) : nullptr;
            if (z != nullptr) {
                dx = z->x - trip->pickupX;
                dz = z->z - trip->pickupZ;
                alloc->roadMeters = Dist2D(dx, dz);
            }
        }
    }

    ctx.out.loadPlan = std::move(lp);
    // Merge the horizon's real multi-trip alternatives with the legacy hub
    // options (deduplicated by zone) so the H-key selector can switch to a hub
    // the horizon found, not only the ones the single-trip heuristic saw.
    std::vector<BulkHubOption> merged = camp.hubOptions;
    for (const BulkHubOption& o : ctx.out.bulkHubOptions) {
        bool dup = false;
        for (const BulkHubOption& m : merged) {
            if (m.zoneId == o.zoneId) { dup = true; break; }
        }
        if (dup) continue;
        merged.push_back(o);
    }
    for (BulkHubOption& m : merged) m.isActive = (m.zoneId == trip->hubZoneId);
    std::sort(merged.begin(), merged.end(), [](const BulkHubOption& a, const BulkHubOption& b) {
        if (a.isActive != b.isActive) return a.isActive;
        if (a.isOverride != b.isOverride) return a.isOverride;
        if (a.fillableSlots != b.fillableSlots) return a.fillableSlots > b.fillableSlots;
        if (a.totalDemandSlots != b.totalDemandSlots) return a.totalDemandSlots > b.totalDemandSlots;
        if (a.openSlots != b.openSlots) return a.openSlots > b.openSlots;
        if (a.cargoTypes != b.cargoTypes) return a.cargoTypes > b.cargoTypes;
        if (std::fabs(a.roadMeters - b.roadMeters) > 1.0f) return a.roadMeters < b.roadMeters;
        return a.zoneId < b.zoneId;
    });
    ctx.out.bulkHubOptions = std::move(merged);
    ctx.bulkHubZoneId = trip->hubZoneId;
    ctx.bulkHubZoneName = trip->hubZoneName;
    return true;
}

void ApplyCampaignRouteToOutput(LogisticsBuildContext& ctx) {
    // When cargo is already on the bed, ApplySmartOnboardMode owns the route;
    // do not add bulk-hub pickups behind it.
    if (ctx.out.onboardHold) return;
    if (ctx.bulkHubZoneId.empty()) {
        // No bulk hub chosen: the tracked plan is already anchored on the
        // route, so keep it rather than wiping it with the horizon anchor.
        return;
    }
    const CampaignHorizonPlan& camp = ctx.out.campaign;
    if (!camp.valid || camp.trips.empty()) return;
    // Materialize the chosen hub's primary same-map trip (hub pickup + its drops).
    // Cross-map trips carry sibling-map coordinates and stay out of the current-map
    // route; they remain selectable via the hub/trip forecast.
    const HorizonTrip* trip = nullptr;
    for (const HorizonTrip& t : camp.trips) {
        if (t.hubZoneId == ctx.bulkHubZoneId && t.pickupMapId == ctx.level.id &&
            t.targetMapId == ctx.level.id && !t.load.empty()) {
            trip = &t;
            break;
        }
    }
    if (trip == nullptr) {
        for (const HorizonTrip& t : camp.trips) {
            if (t.hubZoneId == ctx.bulkHubZoneId && t.pickupMapId == ctx.level.id &&
                t.targetMapId == ctx.level.id && !t.stops.empty()) {
                trip = &t;
                break;
            }
        }
    }
    if (trip == nullptr) {
        // No horizon trip for the chosen hub: if the tracked plan already
        // owns the route, keep it; otherwise try any same-map horizon trip
        // so planned deliveries are still materialized.
        if (!ctx.out.route.stops.empty()) return;
        for (const HorizonTrip& t : camp.trips) {
            if (t.pickupMapId == ctx.level.id &&
                t.targetMapId == ctx.level.id && !t.stops.empty()) {
                trip = &t;
                break;
            }
        }
        if (trip == nullptr) return;
    }
    // Preserve whatever route the tracked plan already anchored and append the
    // chosen hub trip's stops (pickup + dropoffs), deduped by (kind, zone), so
    // tracked off-hub work and the bulk filler both stay on the route.
    std::vector<RouteStop>& stops = ctx.out.route.stops;
    auto hasStop = [&](RouteStopKind kind, const std::string& zoneId) {
        for (const RouteStop& rs : stops) {
            if (rs.kind == kind && rs.zoneId == zoneId) return true;
        }
        return false;
    };
    auto toStopItems = [](const std::vector<HorizonTripItem>& src) {
        std::vector<RouteStopItem> out;
        out.reserve(src.size());
        for (const HorizonTripItem& hi : src) {
            RouteStopItem it;
            it.cargoId = hi.cargoId;
            it.cargoName = hi.cargoName;
            it.count = hi.count;
            it.slots = hi.isLog ? 0 : std::max(1, hi.slotsPerUnit) * hi.count;
            it.hasLogs = hi.isLog;
            it.questId = hi.questId;
            it.questTitle = hi.questTitle;
            it.isTracked = hi.tracked;
            it.note = hi.stageIndex >= 0 ? ("stage " + std::to_string(hi.stageIndex)) : std::string();
            it.stageIndex = hi.stageIndex;
            out.push_back(std::move(it));
        }
        return out;
    };
    auto appendStop = [&](RouteStopKind kind, const std::string& zoneId, const std::string& zoneName,
                          float x, float z, const std::vector<RouteStopItem>& items,
                          int deltaSlots, bool isCraft, bool isGateway,
                          const std::string& reason) {
        if (hasStop(kind, zoneId)) return;
        RouteStop rs;
        rs.stepNumber = static_cast<int>(stops.size()) + 1;
        rs.kind = kind;
        rs.zoneId = zoneId;
        rs.zoneName = zoneName;
        rs.x = x;
        rs.z = z;
        rs.distFromPrev = stops.empty() ? 0.0f
            : Dist2D(x - stops.back().x, z - stops.back().z);
        if (ctx.gs.valid) {
            rs.distFromPlayer = Dist2D(x - ctx.gs.position.x, z - ctx.gs.position.z);
            rs.relAngleFromPlayer = RelativeBearingRad(
                ctx.gs, ctx.cfg, x - ctx.gs.position.x, z - ctx.gs.position.z);
        }
        rs.isCraft = isCraft;
        rs.isGateway = isGateway;
        rs.isWorldCargo = false;
        rs.deltaSlots = deltaSlots;
        rs.items = items;
        rs.reason = reason;
        std::string detail;
        for (size_t k = 0; k < rs.items.size(); ++k) {
            if (k) detail += " + ";
            detail += rs.items[k].cargoName + " x" + std::to_string(rs.items[k].count);
            if (rs.items[k].hasLogs) detail += " [log]";
            else detail += " [" + std::to_string(rs.items[k].slots) + "s]";
        }
        if (!detail.empty()) rs.detail = detail;
        if (kind == RouteStopKind::Pickup) {
            rs.headline = "PICK UP @ " + zoneName;
        } else if (kind == RouteStopKind::Accept) {
            rs.headline = "ACCEPT @ " + zoneName;
        } else if (kind == RouteStopKind::Visit) {
            rs.headline = std::string(isGateway ? "GATEWAY @ " : "VISIT @ ") + zoneName;
        } else if (isCraft) {
            rs.headline = "CRAFT @ " + zoneName;
        } else {
            rs.headline = "DROP @ " + zoneName;
        }
        stops.push_back(std::move(rs));
    };
    // Materialize the trip's pickup before its drops (only when the trip does not
    // already carry an explicit hub pickup stop).
    const bool tripCarriesHubStop = std::any_of(
        trip->stops.begin(), trip->stops.end(),
        [&](const HorizonTripStop& hs) {
            return hs.kind == RouteStopKind::Pickup && hs.zoneId == trip->hubZoneId;
        });
    if (!trip->hubZoneId.empty() && !tripCarriesHubStop) {
        appendStop(RouteStopKind::Pickup, trip->hubZoneId, trip->hubZoneName,
                   trip->pickupX, trip->pickupZ, toStopItems(trip->load),
                   trip->loadSlots, false, false, "Load bulk haul");
    }
    auto slotsOf = [](const std::vector<RouteStopItem>& items) {
        int total = 0;
        for (const RouteStopItem& it : items) total += std::max(0, it.slots);
        return total;
    };
    for (const HorizonTripStop& hs : trip->stops) {
        const std::vector<RouteStopItem> items = toStopItems(hs.items);
        const int stopSlots = hs.kind == RouteStopKind::Pickup ? slotsOf(items) : -slotsOf(items);
        appendStop(hs.kind, hs.zoneId, hs.zoneName, hs.x, hs.z, items, stopSlots, hs.isCraft,
                   hs.isGateway, hs.reason);
    }
    float px = ctx.gs.valid ? ctx.gs.position.x : trip->pickupX;
    float pz = ctx.gs.valid ? ctx.gs.position.z : trip->pickupZ;
    for (size_t k = 0; k < stops.size(); ++k) {
        stops[k].stepNumber = static_cast<int>(k) + 1;
        stops[k].distFromPrev = Dist2D(stops[k].x - px, stops[k].z - pz);
        px = stops[k].x;
        pz = stops[k].z;
    }
    ctx.out.route.active = !ctx.out.route.stops.empty();
}
} // namespace logistics_detail