// SPDX-License-Identifier: MIT
// Stage 3.5: Region-wide campaign horizon forecast, map/gateway graph, dependency & unlock
// chain resolution, cargo/non-cargo future demand projection, and mode-specific multi-trip
// / campaign itinerary planning.
#include "internal.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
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
    auto nowMs = []() {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    const double tForecastStart = nowMs();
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
                if (cid.empty() || finished) return;
                {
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

        // Resolve task giver map for map attribution; accept steps themselves are owned by
        // the legacy tracked/route planner.
        if (qf.needsAccept && qf.needsGiver) {
            const auto [gm, gz] = findZoneAnyMap(qf.giverZoneId, loc.homeMap);
            (void)gz;
            if (!gm.empty()) recordQuestMap(gm);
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
                // No live ObjectiveState cargo: fall back to the current stage's static
                // deliveries so the current stage's goods are still planned.
                for (const StageDelivery& sd : curSt.deliveries) {
                    const std::string mapId =
                        resolveDeliveryMap(sd.map, activeObj->map.empty() ? loc.homeMap
                                                                        : activeObj->map);
                    if (sd.count <= 0) continue;
                    makeNeed(mapId, sd.zone, sd.cargo, 0, sd.count, currentStage,
                             HorizonNeedPhase::Now, 0);
                }
            }
            const std::string activeMap =
                activeObj->map.empty() ? loc.homeMap : activeObj->map;
            for (const TruckNeed& tn : activeObj->trucks) {
                recordQuestMap(resolveDeliveryMap(tn.map, activeMap));
            }
            for (const VisitNeed& vn : activeObj->visits) {
                recordQuestMap(resolveDeliveryMap(vn.map, activeMap));
            }
            for (const RepairNeed& rn : activeObj->repairs) {
                for (const StageTruck& rp : curSt.repairs) {
                    if (rp.truckId != rn.truckId) continue;
                    recordQuestMap(resolveDeliveryMap(rp.map, activeMap));
                    break;
                }
            }
        } else if (tracked && activeObj == nullptr && currentStage >= 0 &&
                   currentStage < stageCount) {
            // Tracked quest whose live stage matched by zones while the ObjectiveState list
            // is absent: plan the matched stage's static deliveries now, starting later
            // stages after it so completed stages are never replayed as fresh demand.
            const QuestStage& curSt = q.stages[static_cast<size_t>(currentStage)];
            for (const StageDelivery& sd : curSt.deliveries) {
                if (sd.count <= 0) continue;
                makeNeed(resolveDeliveryMap(sd.map, loc.homeMap), sd.zone, sd.cargo, 0,
                         sd.count, currentStage, HorizonNeedPhase::Now, 0);
            }
            for (const StageZoneRef& vr : curSt.visits) {
                recordQuestMap(resolveDeliveryMap(vr.map, loc.homeMap));
            }
        }

        // Future / inactive stages from quest data (cargo deliveries only; non-cargo work
        // is solved by the legacy tracked/route optimizer on the current map).
        const int stageStart =
            ((activeObj != nullptr || tracked) && stageCount > 0)
                ? (currentStage + 1)
                : 0;
        for (int si = stageStart; si < stageCount; ++si) {
            const QuestStage& st = q.stages[static_cast<size_t>(si)];
            const HorizonNeedPhase phase =
                PhaseForStage(blocked, active, tracked, currentStage, si);
            const std::string fallbackMap =
                activeObj != nullptr && !activeObj->map.empty() ? activeObj->map : loc.homeMap;
            for (const StageDelivery& sd : st.deliveries) {
                if (sd.count <= 0) continue;
                makeNeed(resolveDeliveryMap(sd.map, fallbackMap), sd.zone, sd.cargo, 0,
                         sd.count, si, phase, 0);
            }
            for (const StageDelivery& sp : st.spawns) {
                recordQuestMap(resolveDeliveryMap(sp.map, fallbackMap));
            }
            for (const StageTruck& tr : st.trucks) {
                recordQuestMap(resolveDeliveryMap(tr.map, fallbackMap));
            }
            for (const StageTruck& rp : st.repairs) {
                recordQuestMap(resolveDeliveryMap(rp.map, fallbackMap));
            }
            for (const StageZoneRef& vr : st.visits) {
                recordQuestMap(resolveDeliveryMap(vr.map, fallbackMap));
            }
            for (const StageZoneRef& ar : st.actions) {
                recordQuestMap(resolveDeliveryMap(ar.map, fallbackMap));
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

    // ---- Map totals & summaries ----
    for (const HorizonQuestForecast& qf : quests) {
        for (const HorizonCargoNeed& n : qf.cargoNeeds) {
            const size_t mi = mapIndexById.count(n.mapId) ? mapIndexById[n.mapId]
                                                          : addMapForecast(n.mapId, nullptr);
            HorizonMapForecast& mf = plan.maps[mi];
            if (n.phase == HorizonNeedPhase::Now) {
                mf.cargoUnitsNow += n.remainingUnits;
                mf.cargoSlotsNow += n.remainingSlots;
                if (n.isLog) mf.logUnitsNow += n.remainingUnits;
                plan.totalNowUnits += n.remainingUnits;
            } else if (n.phase == HorizonNeedPhase::FutureStage ||
                       n.phase == HorizonNeedPhase::NextStage) {
                mf.cargoUnitsFuture += n.remainingUnits;
                mf.cargoSlotsFuture += n.remainingSlots;
                if (n.isLog) mf.logUnitsFuture += n.remainingUnits;
                plan.totalFutureUnits += n.remainingUnits;
            } else {
                mf.cargoUnitsLocked += n.remainingUnits;
                plan.totalLockedUnits += n.remainingUnits;
            }
            plan.totalRemainingCargoUnits += n.remainingUnits;
            plan.totalRemainingSlots += n.remainingSlots;
            if (n.isLog) plan.totalRemainingLogUnits += n.remainingUnits;
        }
    }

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
    ctx.out.timings.campaignForecastMs = nowMs() - tForecastStart;

    // ---- Mode-specific trips & trailer advice ----
    const double tPlanStart = nowMs();
    PlanCampaignFromForecast(ctx, plan);
    ctx.out.timings.campaignPlanMs = nowMs() - tPlanStart;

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
    bool selected = false;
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
    std::unordered_map<std::string, int> stock;  // -1 = unlimited
    std::unordered_map<std::string, int> normalStock;
    std::unordered_map<std::string, int> stagedStock;  // confirmed staged lots at this spot
    std::unordered_set<std::string> stagedOnly;
};

struct TripUsage {
    int groupIndex = -1;
    int take = 0;
    int hubIndex = -1;
};

struct CandTrip {
    HorizonTrip trip;
    std::vector<TripUsage> usage;
    int hubIndex = -1;
    int secondHubIndex = -1;
    double score = 0.0;
    int lookaheadTrips = 0;
    float simulatedMeters = 0.0f;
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
    auto resolveDeliveryMap = [](const std::string& m, const std::string& fallback) {
        return m.empty() ? fallback : m;
    };
    auto travelLegCost = [&](const std::string& mapId, float x0, float z0, float x1,
                             float z1, bool bypassBudget) -> TravelCost {
        if (ctx.travelCost != nullptr) {
            return ctx.travelCost->Leg(mapId, x0, z0, x1, z1, true, bypassBudget);
        }
        TravelCost tc;
        tc.meters = Dist2D(x1 - x0, z1 - z0);
        tc.basis = RouteCostBasis::Estimate;
        return tc;
    };
    auto computeTripTravelCost = [&](const HorizonTrip& trip, bool haveStart,
                                     const std::string& startMap, float startX, float startZ,
                                     bool& roadUsedOut, bool bypassBudget) -> float {
        float total = 0.0f;
        bool havePrev = haveStart;
        std::string prevMap = startMap;
        float prevX = startX;
        float prevZ = startZ;
        bool sawLeg = false;
        bool allRoad = true;
        for (const HorizonTripStop& st : trip.stops) {
            if (havePrev) {
                sawLeg = true;
                if (st.mapId == prevMap) {
                    const TravelCost tc =
                        travelLegCost(prevMap, prevX, prevZ, st.x, st.z, bypassBudget);
                    total += tc.meters;
                    if (tc.basis != RouteCostBasis::Road || !tc.feasible) {
                        if (Dist2D(st.x - prevX, st.z - prevZ) >= 8.0f) allRoad = false;
                    }
                } else {
                    // Never subtract coordinates across maps; the transfer is an explicit estimate.
                    total += TravelCostService::kCrossMapTransferMeters;
                    allRoad = false;
                }
            }
            prevMap = st.mapId;
            prevX = st.x;
            prevZ = st.z;
            havePrev = true;
        }
        roadUsedOut = sawLeg && allRoad;
        return total;
    };
    auto updateTripTravelEstimate = [&](HorizonTrip& trip, bool haveStart,
                                        const std::string& startMap, float startX,
                                        float startZ, bool bypassBudget) {
        bool roadUsed = false;
        trip.estimatedMeters = computeTripTravelCost(
            trip, haveStart, startMap, startX, startZ, roadUsed, bypassBudget);
        trip.estimatedMetersIsEstimate = !roadUsed;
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
                if (src.isStaged) {
                    h.stagedStock[cid] += std::max(0, src.stock);
                    continue;
                }
                auto sit = h.normalStock.find(cid);
                if (sit == h.normalStock.end()) {
                    h.normalStock.emplace(cid, src.stock);
                } else if (sit->second >= 0 && (src.stock < 0 || src.stock > sit->second)) {
                    sit->second = src.stock;
                }
            }
        }
    }
    for (HubInfo& h : hubs) {
        for (const auto& [cid, stock] : h.normalStock) h.stock[cid] = stock;
        for (const auto& [cid, stock] : h.stagedStock) {
            if (h.normalStock.count(cid) != 0) continue;
            h.stock[cid] = stock;
            h.stagedOnly.insert(cid);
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
    std::vector<std::unordered_map<std::string, int>> remainingStocks(hubs.size());
    for (size_t i = 0; i < hubs.size(); ++i) remainingStocks[i] = hubs[i].stock;

    // ---- Flatten forecast needs into planning groups ----
    std::vector<PlanGroup> groups;
    for (size_t qi = 0; qi < plan.quests.size(); ++qi) {
        const HorizonQuestForecast& qf = plan.quests[qi];
        for (size_t ni = 0; ni < qf.cargoNeeds.size(); ++ni) {
            const HorizonCargoNeed& need = qf.cargoNeeds[ni];
            if (IsPlannerKeyExcluded(ctx.planner, need.questId, need.cargoId)) continue;
            PlanGroup g;
            g.need = need;
            g.questOrder = static_cast<int>(qi);
            g.needIndex = static_cast<int>(ni);
            g.remaining = need.remainingUnits;
            g.selected = IsPlannerKeySelected(ctx.planner, need.questId, need.cargoId);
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
                ig.selected = src.selected;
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
        if (a.selected != b.selected) return a.selected;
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
                    cur.isStagedSource == item.isStagedSource &&
                    cur.craftTargetZoneId == item.craftTargetZoneId) {
                    cur.count += item.count;
                    cur.slots += item.slots;
                    return;
                }
            }
            items.push_back(item);
        };

        struct TravelPos {
            bool valid = false;
            std::string mapId;
            float x = 0.0f;
            float z = 0.0f;
        };
        auto tripEndPosition = [](const HorizonTrip& trip, const TravelPos& fallback) -> TravelPos {
            if (!trip.stops.empty()) {
                const HorizonTripStop& last = trip.stops.back();
                return TravelPos{true, last.mapId, last.x, last.z};
            }
            if (trip.pickupMapId.empty()) return fallback;
            return TravelPos{true, trip.targetMapId, trip.pickupX, trip.pickupZ};
        };
        auto travelDistance = [&](const HorizonTrip& trip, const TravelPos& start,
                                  bool& roadUsedOut) -> float {
            return computeTripTravelCost(trip, start.valid, start.mapId, start.x, start.z,
                                         roadUsedOut, false);
        };
        auto collectEligible = [&](int hubIdx, const std::string& targetMapId, bool logsMode,
                                   const std::vector<int>& remaining,
                                   const std::vector<std::unordered_map<std::string, int>>& stocks) {
            std::vector<int> eligible;
            if (hubIdx < 0 || static_cast<size_t>(hubIdx) >= hubs.size()) return eligible;
            const HubInfo& hub = hubs[static_cast<size_t>(hubIdx)];
            const auto& stock = stocks[static_cast<size_t>(hubIdx)];
            const bool sameMap = (hub.mapId == targetMapId);
            const bool crossFromCurrent =
                (!sameMap && hub.mapId == plan.currentMapId && mapReachable(targetMapId));
            if (!sameMap && !crossFromCurrent) return eligible;
            if (crossFromCurrent) {
                const auto fit = mapFcById.find(targetMapId);
                if (fit == mapFcById.end() || fit->second->gatewayZonePath.empty() ||
                    fit->second->gatewayMapPath.empty()) {
                    return eligible;
                }
            }
            eligible.reserve(groups.size());
            for (size_t gi = 0; gi < groups.size(); ++gi) {
                const PlanGroup& g = groups[gi];
                if (gi >= remaining.size() || remaining[gi] <= 0) continue;
                if (g.need.mapId != targetMapId) continue;
                if (!scopeAllowsPhase(g.need.phase)) continue;
                if (g.need.isLog != logsMode) continue;
                if (overrideExists &&
                    !(hub.mapId == plan.currentMapId && hub.zoneId == overrideHub)) {
                    continue;
                }
                const auto sit = stock.find(g.need.cargoId);
                if (sit == stock.end() || sit->second == 0) continue;
                eligible.push_back(static_cast<int>(gi));
            }
            return eligible;
        };
        auto makeBaseOrder = [&](const std::string& targetMapId, std::vector<int> eligible) {
            if (eligible.empty()) return eligible;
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
            return eligible;
        };
        constexpr size_t kMaxOrdersPerTarget = 4;
        auto generateOrders = [&](const std::vector<int>& base) {
            std::vector<std::vector<int>> orders;
            std::set<std::vector<int>> seen;
            auto add = [&](std::vector<int> ord) {
                if (ord.empty() || orders.size() >= kMaxOrdersPerTarget) return;
                if (seen.insert(ord).second) orders.push_back(std::move(ord));
            };
            add(base);
            if (base.size() > 1) {
                std::vector<int> slotDesc = base;
                std::stable_sort(slotDesc.begin(), slotDesc.end(), [&](int a, int b) {
                    return std::max(1, groups[static_cast<size_t>(a)].need.slotsPerUnit) >
                           std::max(1, groups[static_cast<size_t>(b)].need.slotsPerUnit);
                });
                add(slotDesc);
                const size_t maxSeeds = std::min<size_t>(base.size() - 1, 2);
                for (size_t pos = 1; pos <= maxSeeds && orders.size() < kMaxOrdersPerTarget;
                     ++pos) {
                    std::vector<int> ord;
                    ord.reserve(base.size());
                    ord.push_back(base[pos]);
                    for (size_t k = 0; k < base.size(); ++k) {
                        if (k != pos) ord.push_back(base[k]);
                    }
                    add(std::move(ord));
                }
            }
            return orders;
        };

        auto buildCand = [&](int hubIdx, const std::string& targetMapId, bool logsMode,
                             const std::vector<int>& order,
                             const std::vector<int>& remaining,
                             const std::vector<std::unordered_map<std::string, int>>& stocks,
                             const TravelPos& startPos, CandTrip& out,
                             const std::vector<int>* fixedTakes = nullptr,
                             bool allowSecondPickup = true) -> bool {
            if (order.empty()) return false;
            if (hubIdx < 0 || static_cast<size_t>(hubIdx) >= hubs.size()) return false;
            const HubInfo& hub = hubs[static_cast<size_t>(hubIdx)];
            const auto& stock = stocks[static_cast<size_t>(hubIdx)];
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

            std::unordered_map<std::string, int> candStock = stock;
            int capRemaining = logsMode ? logCapUnits : baseCap;
            bool oversizedTrailer = false;
            int stagedUnits = 0;
            std::vector<TripUsage> usage;
            std::vector<HorizonTripItem> primaryStopItems;

            for (int gi : order) {
                if (capRemaining <= 0) break;
                if (gi < 0 || static_cast<size_t>(gi) >= groups.size()) continue;
                if (static_cast<size_t>(gi) >= remaining.size() || remaining[static_cast<size_t>(gi)] <= 0) {
                    continue;
                }
                const PlanGroup& g = groups[static_cast<size_t>(gi)];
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
                int take = 0;
                if (fixedTakes != nullptr) {
                    if (static_cast<size_t>(gi) >= fixedTakes->size() ||
                        (*fixedTakes)[static_cast<size_t>(gi)] <= 0) {
                        continue;
                    }
                    take = std::min((*fixedTakes)[static_cast<size_t>(gi)],
                                    std::min(remaining[static_cast<size_t>(gi)], stockAvail));
                    take = std::min(take, fit);
                    if (oversizedTrailer) take = std::min(take, 1);
                } else {
                    take = std::min(remaining[static_cast<size_t>(gi)],
                                    std::min(stockAvail, fit));
                    if (oversizedTrailer) take = std::min(take, 1);
                }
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
                item.isStagedSource = hub.stagedOnly.count(g.need.cargoId) != 0;
                if (item.isStagedSource) stagedUnits += take;
                item.craftTargetZoneId = g.craftTargetZoneId;
                item.questId = g.need.questId;
                item.questTitle = g.need.questTitle;
                item.dropoffMapId = g.dropoffMapId;
                item.dropoffZoneId = g.dropoffZoneId;
                item.dropoffZoneName = g.dropoffZoneName;
                item.stageIndex = g.need.stageIndex;
                if (g.isCraftInput) item.note = "Craft input for " + g.need.cargoName;
                addOrMergeItem(trip.load, item);
                addOrMergeItem(primaryStopItems, item);

                capRemaining -= take * unitSlots;
                trip.loadUnits += take;
                trip.loadSlots += item.slots;
                if (item.preStage) trip.preStageUnits += take;
                if (item.locked) trip.lockedUnits += take;
                if (sit->second > 0) {
                    sit->second = std::max(0, sit->second - take);
                }
                usage.push_back(TripUsage{gi, take, hubIdx});
            }
            if (trip.load.empty()) return false;

            // Optional en-route second pickup: keep the one-hub trip above as the default,
            // and only add a second same-map hub when it fills otherwise-wasted capacity
            // with compatible cargo (same log/non-log mode, available stock, per-leg cap).
            std::vector<HorizonTripItem> secondaryStopItems;
            int secondHubIdx = -1;
            const bool primaryHasTracked = std::any_of(
                primaryStopItems.begin(), primaryStopItems.end(),
                [](const HorizonTripItem& it) { return it.tracked; });
            if (allowSecondPickup && capRemaining > 0 && !oversizedTrailer && !overrideExists &&
                !primaryHasTracked) {
                std::vector<int> remainingAfterPrimary = remaining;
                for (const TripUsage& u : usage) {
                    if (u.groupIndex < 0 ||
                        static_cast<size_t>(u.groupIndex) >= remainingAfterPrimary.size()) {
                        continue;
                    }
                    remainingAfterPrimary[static_cast<size_t>(u.groupIndex)] =
                        std::max(0, remainingAfterPrimary[static_cast<size_t>(u.groupIndex)] -
                                        u.take);
                }
                struct SecondOption {
                    int hubIdx = -1;
                    std::vector<HorizonTripItem> items;
                    std::vector<TripUsage> usage;
                    int addedCap = 0;
                    int addedUnits = 0;
                    int addedSlots = 0;
                    float legDistance = 0.0f;
                };
                SecondOption bestSecond;
                int hubsTried = 0;
                for (size_t hj = 0; hj < hubs.size() && hubsTried < 4; ++hj) {
                    if (static_cast<int>(hj) == hubIdx) continue;
                    const HubInfo& sh = hubs[hj];
                    if (sh.mapId != hub.mapId || sh.zoneId == hub.zoneId) continue;
                    std::vector<int> elig2 = collectEligible(
                        static_cast<int>(hj), targetMapId, logsMode, remainingAfterPrimary, stocks);
                    if (elig2.empty()) continue;
                    ++hubsTried;
                    const std::vector<int> base2 = makeBaseOrder(targetMapId, std::move(elig2));
                    const std::vector<std::vector<int>> orders2 = generateOrders(base2);
                    for (const std::vector<int>& order2 : orders2) {
                        std::vector<int> rem2 = remainingAfterPrimary;
                        std::unordered_map<std::string, int> candStock2 = stocks[hj];
                        int capLeft2 = capRemaining;
                        std::vector<HorizonTripItem> items2;
                        std::vector<TripUsage> usage2;
                        int addedCap2 = 0, addedUnits2 = 0, addedSlots2 = 0;
                        for (int gi2 : order2) {
                            if (capLeft2 <= 0) break;
                            if (gi2 < 0 || static_cast<size_t>(gi2) >= groups.size()) continue;
                            if (static_cast<size_t>(gi2) >= rem2.size() ||
                                rem2[static_cast<size_t>(gi2)] <= 0) {
                                continue;
                            }
                            const PlanGroup& g2 = groups[static_cast<size_t>(gi2)];
                            if (!scopeAllowsPhase(g2.need.phase)) continue;
                            if (g2.need.tracked) continue;  // keep tracked off-hub work separate
                            const int unitSlots2 = logsMode ? 1 : std::max(1, g2.need.slotsPerUnit);
                            if (!logsMode && !unlimitedCap && unitSlots2 > baseCap) continue;
                            int fit2 = capLeft2 / std::max(1, unitSlots2);
                            if (fit2 <= 0) continue;
                            const auto sit2 = candStock2.find(g2.need.cargoId);
                            if (sit2 == candStock2.end() || sit2->second == 0) continue;
                            const int stockAvail2 =
                                (sit2->second < 0) ? std::numeric_limits<int>::max()
                                                   : sit2->second;
                            int take2 = std::min(rem2[static_cast<size_t>(gi2)],
                                                 std::min(stockAvail2, fit2));
                            if (take2 <= 0) continue;
                            HorizonTripItem item2;
                            item2.cargoId = g2.need.cargoId;
                            item2.cargoName = g2.need.cargoName;
                            item2.count = take2;
                            item2.slotsPerUnit = g2.need.slotsPerUnit;
                            item2.slots = logsMode ? 0 : (take2 * std::max(1, g2.need.slotsPerUnit));
                            item2.isLog = logsMode;
                            item2.phase = g2.need.phase;
                            item2.preStage = (g2.need.phase == HorizonNeedPhase::NextStage ||
                                              g2.need.phase == HorizonNeedPhase::FutureStage);
                            item2.locked = (g2.need.phase == HorizonNeedPhase::Locked);
                            item2.tracked = g2.need.tracked;
                            item2.needsAccept = g2.need.needsAccept;
                            item2.needsGiver = g2.need.needsGiver;
                            item2.isCraftInput = g2.isCraftInput;
                            item2.isStagedSource = sh.stagedOnly.count(g2.need.cargoId) != 0;
                            item2.craftTargetZoneId = g2.craftTargetZoneId;
                            item2.questId = g2.need.questId;
                            item2.questTitle = g2.need.questTitle;
                            item2.dropoffMapId = g2.dropoffMapId;
                            item2.dropoffZoneId = g2.dropoffZoneId;
                            item2.dropoffZoneName = g2.dropoffZoneName;
                            item2.stageIndex = g2.need.stageIndex;
                            if (g2.isCraftInput) item2.note = "Craft input for " + g2.need.cargoName;
                            addOrMergeItem(items2, item2);
                            const int capUsed2 = logsMode ? take2 : item2.slots;
                            capLeft2 -= capUsed2;
                            addedCap2 += capUsed2;
                            addedUnits2 += take2;
                            addedSlots2 += item2.slots;
                            if (sit2->second > 0) {
                                sit2->second = std::max(0, sit2->second - take2);
                            }
                            rem2[static_cast<size_t>(gi2)] =
                                std::max(0, rem2[static_cast<size_t>(gi2)] - take2);
                            usage2.push_back(TripUsage{gi2, take2, static_cast<int>(hj)});
                        }
                        if (items2.empty()) continue;
                        // Score the actual route detour of the second pickup, not just
                        // hub-to-hub distance: hub -> second pickup -> its dropoff vs direct.
                        float legDist = Dist2D(sh.x - hub.x, sh.z - hub.z);
                        float dropX = sh.x, dropZ = sh.z;
                        bool haveDrop = false;
                        for (const HorizonTripItem& it2 : items2) {
                            if (zoneCoords(targetMapId, it2.dropoffZoneId, dropX, dropZ)) {
                                haveDrop = true;
                                break;
                            }
                        }
                        if (haveDrop) {
                            const float direct = Dist2D(dropX - hub.x, dropZ - hub.z);
                            const float viaSecond =
                                Dist2D(sh.x - hub.x, sh.z - hub.z) +
                                Dist2D(dropX - sh.x, dropZ - sh.z);
                            legDist = std::max(0.0f, viaSecond - direct);
                        }
                        bool better2 = bestSecond.hubIdx < 0;
                        if (!better2) {
                            if (addedCap2 != bestSecond.addedCap) {
                                better2 = addedCap2 > bestSecond.addedCap;
                            } else if (std::fabs(legDist - bestSecond.legDistance) > 1.0f) {
                                better2 = legDist < bestSecond.legDistance;
                            } else if (addedUnits2 != bestSecond.addedUnits) {
                                better2 = addedUnits2 > bestSecond.addedUnits;
                            }
                        }
                        if (better2) {
                            bestSecond.hubIdx = static_cast<int>(hj);
                            bestSecond.items = std::move(items2);
                            bestSecond.usage = std::move(usage2);
                            bestSecond.addedCap = addedCap2;
                            bestSecond.addedUnits = addedUnits2;
                            bestSecond.addedSlots = addedSlots2;
                            bestSecond.legDistance = legDist;
                        }
                    }
                }
                if (bestSecond.hubIdx >= 0 && bestSecond.addedCap > 0) {
                    secondHubIdx = bestSecond.hubIdx;
                    for (const HorizonTripItem& it : bestSecond.items) {
                        addOrMergeItem(trip.load, it);
                        addOrMergeItem(secondaryStopItems, it);
                        if (it.preStage) trip.preStageUnits += it.count;
                        if (it.locked) trip.lockedUnits += it.count;
                    }
                    trip.loadUnits += bestSecond.addedUnits;
                    trip.loadSlots += bestSecond.addedSlots;
                    capRemaining -= bestSecond.addedCap;
                    for (const TripUsage& u : bestSecond.usage) usage.push_back(u);
                    const HubInfo& sh = hubs[static_cast<size_t>(secondHubIdx)];
                    trip.hasSecondPickup = true;
                    trip.secondHubZoneId = sh.zoneId;
                    trip.secondHubZoneName = sh.zoneName;
                    trip.secondPickupX = sh.x;
                    trip.secondPickupZ = sh.z;
                }
            }
            // Validate capacity after every pickup leg; never overpack by combining hubs.
            if (logsMode) {
                if (!unlimitedCap && trip.loadUnits > logCapUnits) return false;
            } else if (!oversizedTrailer && !unlimitedCap && trip.loadSlots > baseCap) {
                return false;
            }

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
            pickup.items = primaryStopItems;
            pickup.reason = "Load at " + hub.zoneName;
            HorizonTripStop secondPickup;
            if (secondHubIdx >= 0 && !secondaryStopItems.empty()) {
                const HubInfo& sh = hubs[static_cast<size_t>(secondHubIdx)];
                secondPickup.kind = RouteStopKind::Pickup;
                secondPickup.mapId = sh.mapId;
                secondPickup.zoneId = sh.zoneId;
                secondPickup.zoneName = sh.zoneName;
                secondPickup.x = sh.x;
                secondPickup.z = sh.z;
                secondPickup.items = secondaryStopItems;
                secondPickup.reason = "Load en route at " + sh.zoneName;
            }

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
            const HubInfo& lastPickupHub =
                secondHubIdx >= 0 ? hubs[static_cast<size_t>(secondHubIdx)] : hub;
            float curX = lastPickupHub.x, curZ = lastPickupHub.z;
            bool curPosValid = (lastPickupHub.mapId == targetMapId);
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
            if (!secondPickup.items.empty()) trip.stops.push_back(std::move(secondPickup));
            for (HorizonTripStop& s : gatewayStops) trip.stops.push_back(std::move(s));
            for (HorizonTripStop& s : postGatewayStops) trip.stops.push_back(std::move(s));
            for (HorizonTripStop& s : orderedDrops) trip.stops.push_back(std::move(s));

            bool roadUsed = false;
            trip.estimatedMeters = travelDistance(trip, startPos, roadUsed);
            trip.estimatedMetersIsEstimate = !roadUsed;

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
            // Confirmed staged cargo should be retrieved instead of fetching a fresh warehouse load.
            score += static_cast<double>(stagedUnits) * 700000.0;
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
            if (secondHubIdx >= 0) {
                sum += " + " + hubs[static_cast<size_t>(secondHubIdx)].zoneName;
            }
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
            out.secondHubIndex = secondHubIdx;
            out.score = score;
            return true;
        };

        std::vector<int> remainingByGroup(groups.size(), 0);
        for (size_t gi = 0; gi < groups.size(); ++gi) {
            remainingByGroup[gi] = std::max(0, groups[gi].remaining);
        }
        auto currentStartPos = [&]() -> TravelPos {
            if (!plan.trips.empty()) {
                return tripEndPosition(plan.trips.back(), TravelPos{});
            }
            if (ctx.gs.valid) {
                return TravelPos{true, plan.currentMapId, ctx.gs.position.x, ctx.gs.position.z};
            }
            return TravelPos{};
        };
        auto applyUsage = [&](const CandTrip& cand, std::vector<int>& remaining,
                              std::vector<std::unordered_map<std::string, int>>& stocks) {
            for (const TripUsage& u : cand.usage) {
                if (u.groupIndex < 0 || static_cast<size_t>(u.groupIndex) >= remaining.size()) {
                    continue;
                }
                const size_t gi = static_cast<size_t>(u.groupIndex);
                int& rem = remaining[gi];
                rem = std::max(0, rem - u.take);
                if (u.hubIndex >= 0 && static_cast<size_t>(u.hubIndex) < stocks.size() &&
                    gi < groups.size()) {
                    auto& stock = stocks[static_cast<size_t>(u.hubIndex)];
                    const std::string& cid = groups[gi].need.cargoId;
                    auto sit = stock.find(cid);
                    if (sit != stock.end() && sit->second > 0) {
                        sit->second = std::max(0, sit->second - u.take);
                    }
                }
            }
        };
        auto simulateLookahead = [&](const CandTrip& current, int hubIdx,
                                     const std::string& targetMapId, bool logsMode,
                                     const TravelPos& startPos, int& extraTripsOut,
                                     float& extraMetersOut) {
            extraTripsOut = 0;
            extraMetersOut = 0.0f;
            std::vector<int> simRemaining = remainingByGroup;
            std::vector<std::unordered_map<std::string, int>> simStocks = remainingStocks;
            applyUsage(current, simRemaining, simStocks);
            TravelPos pos = tripEndPosition(current.trip, startPos);
            // Bound lookahead to the next two runs; state is debited once per simulated run.
            for (int run = 0; run < 2; ++run) {
                std::vector<int> eligible = collectEligible(
                    hubIdx, targetMapId, logsMode, simRemaining, simStocks);
                if (eligible.empty()) break;
                const std::vector<int> order =
                    makeBaseOrder(targetMapId, std::move(eligible));
                CandTrip sim;
                if (!buildCand(hubIdx, targetMapId, logsMode, order, simRemaining, simStocks, pos,
                               sim)) {
                    break;
                }
                ++extraTripsOut;
                extraMetersOut += sim.trip.estimatedMeters;
                applyUsage(sim, simRemaining, simStocks);
                pos = tripEndPosition(sim.trip, pos);
            }
        };
        auto usageKey = [](const CandTrip& cand) {
            std::vector<std::tuple<int, int, int>> key;
            key.reserve(cand.usage.size());
            for (const TripUsage& u : cand.usage) {
                key.emplace_back(u.groupIndex, u.take, u.hubIndex);
            }
            std::sort(key.begin(), key.end());
            return key;
        };
        constexpr double kLookaheadRunPenalty = 1500000.0;
        constexpr double kLookaheadMeterPenalty = 100.0;
        // Bound lookahead work deterministically; later groups fall back to base scores.
        int lookaheadCandidateBudget = 24;

        // ---- Feasible load-pattern packing search ----
        // For single-hub/same-map Haul demand, enumerate feasible mixed load patterns per
        // trip and run an exact BFS over remaining demand/stock with a deterministic state
        // budget. The existing greedy/lookahead solver remains the fallback and comparator
        // for multi-hub, cross-map, oversized or budget-exhausted cases.
        struct PatternPlanResult {
            bool valid = false;
            std::vector<HorizonTrip> trips;
            double meters = 0.0;
            int stops = 0;
            int nodes = 0;
            int stagedUnits = 0;
            bool budgetHit = false;
            int lowerBound = 0;
            bool proven = false;
            double searchMs = 0.0;
        };
        PatternPlanResult patternBest;
        {
            const auto patternStart = std::chrono::steady_clock::now();
            bool eligible = !groups.empty();
            std::string patternTargetMap;
            bool patternLogsMode = false;
            if (eligible) {
                patternTargetMap = groups.front().need.mapId;
                patternLogsMode = groups.front().need.isLog;
                if (patternTargetMap != plan.currentMapId) eligible = false;
                if (groups.size() > 8) eligible = false;
                for (const PlanGroup& g : groups) {
                    if (!eligible) break;
                    if (g.need.mapId != patternTargetMap || g.need.isLog != patternLogsMode ||
                        !scopeAllowsPhase(g.need.phase) || g.remaining <= 0) {
                        eligible = false;
                        break;
                    }
                    if (!patternLogsMode && !unlimitedCap) {
                        const int unitSlots = std::max(1, g.need.slotsPerUnit);
                        if (unitSlots > baseCap) eligible = false;
                    }
                }
            }
            if (eligible) {
                const int capSlots =
                    patternLogsMode ? logCapUnits : (unlimitedCap ? 1000000 : baseCap);
                int lowerBound = 1;
                int totalSlots = 0;
                for (const PlanGroup& g : groups) {
                    const int unitSlots =
                        patternLogsMode ? 1 : std::max(1, g.need.slotsPerUnit);
                    totalSlots += g.remaining * unitSlots;
                    int maxPerTrip = capSlots > 0 ? capSlots / unitSlots : g.remaining;
                    if (maxPerTrip <= 0) maxPerTrip = 1;
                    lowerBound = std::max(
                        lowerBound, (g.remaining + maxPerTrip - 1) / maxPerTrip);
                }
                if (capSlots > 0) {
                    lowerBound =
                        std::max(lowerBound, (totalSlots + capSlots - 1) / capSlots);
                }
                patternBest.lowerBound = lowerBound;
                constexpr size_t kMaxPatterns = 256;
                constexpr int kStateBudget = 4096;
                int exactMinTrips = std::numeric_limits<int>::max();
                for (size_t hi = 0; hi < hubs.size(); ++hi) {
                    const HubInfo& hub = hubs[hi];
                    if (overrideExists &&
                        !(hub.mapId == plan.currentMapId && hub.zoneId == overrideHub)) {
                        continue;
                    }
                    if (hub.mapId != patternTargetMap) continue;
                    std::map<std::string, int> needByCargo;
                    for (const PlanGroup& g : groups) {
                        needByCargo[g.need.cargoId] += g.remaining;
                    }
                    bool covers = true;
                    for (const auto& [cid, need] : needByCargo) {
                        const auto sit = hub.stock.find(cid);
                        if (sit == hub.stock.end() || sit->second == 0 ||
                            (sit->second > 0 && sit->second < need)) {
                            covers = false;
                            break;
                        }
                    }
                    if (!covers) continue;

                    std::vector<std::string> cargoIds;
                    std::vector<int> initialStock;
                    std::map<std::string, int> cargoIndex;
                    for (const PlanGroup& g : groups) {
                        if (cargoIndex.count(g.need.cargoId) != 0) continue;
                        const int ci = static_cast<int>(cargoIds.size());
                        cargoIndex.emplace(g.need.cargoId, ci);
                        cargoIds.push_back(g.need.cargoId);
                        initialStock.push_back(hub.stock.at(g.need.cargoId));
                    }
                    std::vector<std::vector<int>> patterns;
                    std::vector<int> curTakes(groups.size(), 0);
                    std::vector<int> curStockUse(cargoIds.size(), 0);
                    bool patternCapHit = false;
                    std::function<void(size_t, int)> enumerate = [&](size_t pos, int slotsLeft) {
                        if (patternCapHit) return;
                        if (patterns.size() >= kMaxPatterns) {
                            patternCapHit = true;
                            return;
                        }
                        if (pos == groups.size()) {
                            bool any = false;
                            for (int t : curTakes) {
                                if (t > 0) {
                                    any = true;
                                    break;
                                }
                            }
                            if (any) patterns.push_back(curTakes);
                            return;
                        }
                        const PlanGroup& g = groups[pos];
                        const int unitSlots =
                            patternLogsMode ? 1 : std::max(1, g.need.slotsPerUnit);
                        int maxTake = slotsLeft / unitSlots;
                        maxTake = std::min(maxTake, g.remaining);
                        const int ci = cargoIndex[g.need.cargoId];
                        if (initialStock[ci] >= 0) {
                            maxTake = std::min(maxTake, initialStock[ci] - curStockUse[ci]);
                        }
                        maxTake = std::max(0, maxTake);
                        for (int take = maxTake; take >= 0; --take) {
                            curTakes[pos] = take;
                            if (take > 0) curStockUse[ci] += take;
                            enumerate(pos + 1, slotsLeft - take * unitSlots);
                            if (take > 0) curStockUse[ci] -= take;
                            if (patternCapHit) break;
                        }
                        curTakes[pos] = 0;
                    };
                    enumerate(0, capSlots);
                    if (patternCapHit) patternBest.budgetHit = true;
                    if (patterns.empty()) continue;
                    auto patternSlots = [&](const std::vector<int>& takes) {
                        int total = 0;
                        for (size_t gi = 0; gi < takes.size(); ++gi) {
                            if (takes[gi] <= 0) continue;
                            const int unitSlots =
                                patternLogsMode ? 1
                                                : std::max(1, groups[gi].need.slotsPerUnit);
                            total += takes[gi] * unitSlots;
                        }
                        return total;
                    };
                    auto patternUnits = [](const std::vector<int>& takes) {
                        int total = 0;
                        for (int t : takes) total += t;
                        return total;
                    };
                    std::sort(patterns.begin(), patterns.end(), [&](const auto& a, const auto& b) {
                        const int sa = patternSlots(a), sb = patternSlots(b);
                        if (sa != sb) return sa > sb;
                        const int ua = patternUnits(a), ub = patternUnits(b);
                        if (ua != ub) return ua > ub;
                        return a < b;
                    });
                    std::vector<std::vector<int>> cargoUse;
                    cargoUse.reserve(patterns.size());
                    for (const auto& takes : patterns) {
                        std::vector<int> use(cargoIds.size(), 0);
                        for (size_t gi = 0; gi < takes.size(); ++gi) {
                            if (takes[gi] <= 0) continue;
                            const int ci = cargoIndex[groups[gi].need.cargoId];
                            use[ci] += takes[gi];
                        }
                        cargoUse.push_back(std::move(use));
                    }
                    struct PatternNode {
                        std::vector<int> rem;
                        std::vector<int> stock;
                        int parent = -1;
                        int pattern = -1;
                    };
                    auto stateKey = [](const std::vector<int>& rem,
                                       const std::vector<int>& stock) {
                        std::string key;
                        key.reserve((rem.size() + stock.size()) * 8 + 2);
                        for (int v : rem) {
                            key += std::to_string(v);
                            key.push_back(',');
                        }
                        key.push_back('|');
                        for (int v : stock) {
                            key += std::to_string(v);
                            key.push_back(',');
                        }
                        return key;
                    };
                    PatternNode start;
                    for (const PlanGroup& g : groups) start.rem.push_back(g.remaining);
                    start.stock = initialStock;
                    std::vector<PatternNode> nodes;
                    nodes.push_back(std::move(start));
                    std::unordered_map<std::string, int> seen;
                    seen.emplace(stateKey(nodes[0].rem, nodes[0].stock), 0);
                    std::vector<int> frontier{0};
                    int goal = -1;
                    int expanded = 0;
                    bool budgetHit = false;
                    while (!frontier.empty() && goal < 0 && !budgetHit) {
                        std::vector<int> next;
                        for (int ni : frontier) {
                            if (expanded++ >= kStateBudget) {
                                budgetHit = true;
                                break;
                            }
                            const std::vector<int> baseRem = nodes[ni].rem;
                            const std::vector<int> baseStock = nodes[ni].stock;
                            for (size_t pi = 0; pi < patterns.size(); ++pi) {
                                std::vector<int> rem = baseRem;
                                const auto& takes = patterns[pi];
                                bool ok = true;
                                for (size_t gi = 0; gi < takes.size(); ++gi) {
                                    if (takes[gi] <= 0) continue;
                                    if (takes[gi] > rem[gi]) {
                                        ok = false;
                                        break;
                                    }
                                    rem[gi] -= takes[gi];
                                }
                                if (!ok) continue;
                                std::vector<int> stock = baseStock;
                                for (size_t ci = 0; ci < cargoUse[pi].size(); ++ci) {
                                    const int use = cargoUse[pi][ci];
                                    if (use <= 0 || stock[ci] < 0) continue;
                                    if (use > stock[ci]) {
                                        ok = false;
                                        break;
                                    }
                                    stock[ci] -= use;
                                }
                                if (!ok) continue;
                                const std::string key = stateKey(rem, stock);
                                if (seen.find(key) != seen.end()) continue;
                                bool done = true;
                                for (int r : rem) {
                                    if (r > 0) {
                                        done = false;
                                        break;
                                    }
                                }
                                const int idx = static_cast<int>(nodes.size());
                                PatternNode nn;
                                nn.rem = std::move(rem);
                                nn.stock = std::move(stock);
                                nn.parent = ni;
                                nn.pattern = static_cast<int>(pi);
                                nodes.push_back(std::move(nn));
                                seen.emplace(key, idx);
                                if (done) {
                                    goal = idx;
                                    break;
                                }
                                next.push_back(idx);
                            }
                            if (goal >= 0 || budgetHit) break;
                        }
                        frontier = std::move(next);
                    }
                    patternBest.nodes += expanded;
                    if (budgetHit) patternBest.budgetHit = true;
                    if (goal < 0) continue;

                    std::vector<int> sequence;
                    for (int at = goal; at >= 0 && nodes[at].pattern >= 0;
                         at = nodes[at].parent) {
                        sequence.push_back(nodes[at].pattern);
                    }
                    std::reverse(sequence.begin(), sequence.end());

                    std::vector<int> orderAll(groups.size(), 0);
                    for (size_t gi = 0; gi < groups.size(); ++gi) {
                        orderAll[gi] = static_cast<int>(gi);
                    }
                    std::vector<int> simRemaining = remainingByGroup;
                    auto simStocks = remainingStocks;
                    TravelPos pos = currentStartPos();
                    std::vector<HorizonTrip> trips;
                    double totalMeters = 0.0;
                    int totalStops = 0;
                    int totalStagedUnits = 0;
                    bool buildOk = true;
                    for (int pi : sequence) {
                        CandTrip cand;
                        if (!buildCand(static_cast<int>(hi), patternTargetMap,
                                       patternLogsMode, orderAll, simRemaining, simStocks, pos,
                                       cand, &patterns[static_cast<size_t>(pi)], false)) {
                            buildOk = false;
                            break;
                        }
                        if (cand.usage.empty()) {
                            buildOk = false;
                            break;
                        }
                        applyUsage(cand, simRemaining, simStocks);
                        cand.trip.tentative = !trips.empty();
                        if (cand.trip.tentative) {
                            for (HorizonTripStop& st : cand.trip.stops) st.tentative = true;
                        }
                        cand.trip.index = static_cast<int>(trips.size()) + 1;
                        totalMeters += cand.trip.estimatedMeters;
                        totalStops += static_cast<int>(cand.trip.stops.size());
                        for (const HorizonTripItem& it : cand.trip.load) {
                            if (it.isStagedSource) totalStagedUnits += it.count;
                        }
                        pos = tripEndPosition(cand.trip, pos);
                        trips.push_back(std::move(cand.trip));
                    }
                    if (!buildOk) continue;
                    for (int r : simRemaining) {
                        if (r > 0) buildOk = false;
                    }
                    if (!buildOk || trips.empty()) continue;
                    // A complete pattern enumeration plus a non-truncated BFS level sweep
                    // proves the minimum trip count even when the simple lower bound is loose.
                    if (!patternCapHit && !budgetHit) {
                        exactMinTrips =
                            std::min(exactMinTrips, static_cast<int>(trips.size()));
                    }
                    const size_t tripCount = trips.size();
                    bool better = !patternBest.valid || tripCount < patternBest.trips.size();
                    if (!better && patternBest.valid && tripCount == patternBest.trips.size()) {
                        if (totalStagedUnits != patternBest.stagedUnits) {
                            better = totalStagedUnits > patternBest.stagedUnits;
                        } else if (totalMeters < patternBest.meters - 0.5) {
                            better = true;
                        } else if (std::fabs(totalMeters - patternBest.meters) <= 0.5 &&
                                   totalStops < patternBest.stops) {
                            better = true;
                        }
                    }
                    if (better) {
                        patternBest.valid = true;
                        patternBest.trips = std::move(trips);
                        patternBest.meters = totalMeters;
                        patternBest.stops = totalStops;
                        patternBest.stagedUnits = totalStagedUnits;
                    }
                }
                if (patternBest.valid) {
                    patternBest.proven =
                        static_cast<int>(patternBest.trips.size()) <= patternBest.lowerBound ||
                        (exactMinTrips != std::numeric_limits<int>::max() &&
                         static_cast<int>(patternBest.trips.size()) <= exactMinTrips);
                }
            }
            patternBest.searchMs =
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - patternStart)
                    .count();
        }

        constexpr int kMaxHaulTrips = 4096;
        const bool skipGreedy = patternBest.valid && patternBest.proven;
        for (int iter = 0; !skipGreedy; ++iter) {
            if (iter >= kMaxHaulTrips) {
                plan.truncated = true;
                break;
            }
            CandTrip best;
            bool haveBest = false;
            const TravelPos startPos = currentStartPos();
            for (size_t hi = 0; hi < hubs.size(); ++hi) {
                const HubInfo& hub = hubs[hi];
                if (overrideExists &&
                    !(hub.mapId == plan.currentMapId && hub.zoneId == overrideHub)) {
                    continue;
                }
                bool anyStock = false;
                for (const auto& [cid, st] : remainingStocks[hi]) {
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
                        std::vector<int> eligible = collectEligible(
                            static_cast<int>(hi), mf.mapId, logsMode, remainingByGroup,
                            remainingStocks);
                        if (eligible.empty()) continue;
                        const std::vector<int> baseOrder =
                            makeBaseOrder(mf.mapId, std::move(eligible));
                        const std::vector<std::vector<int>> orders = generateOrders(baseOrder);

                        std::vector<CandTrip> combos;
                        std::set<std::vector<std::tuple<int, int, int>>> seenUsage;
                        for (const std::vector<int>& order : orders) {
                            CandTrip cand;
                            if (!buildCand(static_cast<int>(hi), mf.mapId, logsMode, order,
                                           remainingByGroup, remainingStocks, startPos,
                                           cand)) {
                                continue;
                            }
                            if (!seenUsage.insert(usageKey(cand)).second) continue;
                            combos.push_back(std::move(cand));
                        }
                        if (combos.empty()) continue;
                        const bool useLookahead =
                            combos.size() > 1 &&
                            lookaheadCandidateBudget >= static_cast<int>(combos.size());
                        if (useLookahead) {
                            lookaheadCandidateBudget -= static_cast<int>(combos.size());
                        }

                        CandTrip groupBest;
                        bool haveGroup = false;
                        double groupBestComboScore = 0.0;
                        for (CandTrip& cand : combos) {
                            int lookaheadTrips = 0;
                            float lookaheadMeters = 0.0f;
                            if (useLookahead) {
                                simulateLookahead(cand, static_cast<int>(hi), mf.mapId, logsMode,
                                                  startPos, lookaheadTrips, lookaheadMeters);
                            }
                            cand.lookaheadTrips = lookaheadTrips;
                            cand.simulatedMeters = cand.trip.estimatedMeters + lookaheadMeters;
                            const double comboScore =
                                cand.score -
                                static_cast<double>(lookaheadTrips) * kLookaheadRunPenalty -
                                static_cast<double>(lookaheadMeters) * kLookaheadMeterPenalty;
                            bool betterCombo = !haveGroup;
                            if (!betterCombo) {
                                if (comboScore > groupBestComboScore + 0.5) {
                                    betterCombo = true;
                                } else if (std::fabs(comboScore - groupBestComboScore) <= 0.5) {
                                    if (cand.trip.loadUnits > groupBest.trip.loadUnits) {
                                        betterCombo = true;
                                    } else if (cand.trip.loadUnits == groupBest.trip.loadUnits &&
                                               cand.simulatedMeters <
                                                   groupBest.simulatedMeters) {
                                        betterCombo = true;
                                    }
                                }
                            }
                            if (betterCombo) {
                                groupBest = std::move(cand);
                                groupBestComboScore = comboScore;
                                haveGroup = true;
                            }
                        }
                        if (!haveGroup) continue;
                        bool better = !haveBest;
                        if (!better) {
                            if (groupBest.score > best.score + 0.5) {
                                better = true;
                            } else if (std::fabs(groupBest.score - best.score) <= 0.5) {
                                if (groupBest.trip.loadUnits > best.trip.loadUnits) {
                                    better = true;
                                } else if (groupBest.trip.loadUnits == best.trip.loadUnits &&
                                           groupBest.trip.estimatedMeters <
                                               best.trip.estimatedMeters) {
                                    better = true;
                                }
                            }
                        }
                        if (better) {
                            best = std::move(groupBest);
                            haveBest = true;
                        }
                    }
                }
            }
            if (!haveBest) break;
            if (best.hubIndex < 0 || static_cast<size_t>(best.hubIndex) >= hubs.size()) break;
            applyUsage(best, remainingByGroup, remainingStocks);
            best.trip.tentative = !plan.trips.empty();
            if (best.trip.tentative) {
                for (HorizonTripStop& st : best.trip.stops) st.tentative = true;
            }
            best.trip.index = static_cast<int>(plan.trips.size()) + 1;
            plan.trips.push_back(std::move(best.trip));
        }
        double greedyMeters = 0.0;
        int greedyStops = 0;
        for (const HorizonTrip& t : plan.trips) {
            greedyMeters += t.estimatedMeters;
            greedyStops += static_cast<int>(t.stops.size());
        }
        bool usePattern = patternBest.valid &&
                          (plan.trips.empty() ||
                           patternBest.trips.size() < plan.trips.size());
        if (!usePattern && patternBest.valid &&
            patternBest.trips.size() == plan.trips.size()) {
            if (patternBest.meters < greedyMeters - 0.5) {
                usePattern = true;
            } else if (std::fabs(patternBest.meters - greedyMeters) <= 0.5 &&
                       patternBest.stops < greedyStops) {
                usePattern = true;
            }
        }
        if (usePattern) {
            plan.trips = std::move(patternBest.trips);
            std::fill(remainingByGroup.begin(), remainingByGroup.end(), 0);
        }
        plan.searchNodesExpanded = patternBest.nodes;
        plan.searchNodeBudget = patternBest.lowerBound > 0 ? 4096 : 0;
        plan.searchBudgetHit = patternBest.budgetHit;
        plan.objectiveLowerBoundTrips = patternBest.lowerBound;
        plan.provenOptimal =
            patternBest.proven ||
            (patternBest.lowerBound > 0 &&
             static_cast<int>(plan.trips.size()) <= patternBest.lowerBound);
        plan.searchMs = patternBest.searchMs;
        if (patternBest.budgetHit) plan.truncated = true;
        int unservedAfterHaul = 0;
        for (size_t gi = 0; gi < groups.size(); ++gi) {
            const int rem = gi < remainingByGroup.size() ? std::max(0, remainingByGroup[gi]) : 0;
            if (rem <= 0) continue;
            unservedAfterHaul += rem;
            CampaignShortfall sf;
            sf.questId = groups[gi].need.questId;
            sf.cargoId = groups[gi].need.cargoId;
            sf.mapId = groups[gi].need.mapId;
            sf.zoneId = groups[gi].need.zoneId;
            sf.missingUnits = rem;
            sf.reason = plan.truncated ? "Search budget exhausted"
                                       : "Insufficient stock or unreachable source";
            plan.shortfalls.push_back(std::move(sf));
        }
        plan.unservedCargoUnits = unservedAfterHaul;
        if (unservedAfterHaul > 0 || plan.truncated) plan.coverageComplete = false;
        // Reserve confirmed staged lots used by the selected Haul trips exactly once.
        for (const HorizonTrip& t : plan.trips) {
            for (const HorizonTripStop& stop : t.stops) {
                if (stop.kind != RouteStopKind::Pickup) continue;
                for (const HorizonTripItem& it : stop.items) {
                    if (!it.isStagedSource) continue;
                    const std::string mapId =
                        stop.mapId.empty() ? plan.currentMapId : stop.mapId;
                    if (!ReserveStagedTripPickup(ctx, mapId, stop.zoneId, it.cargoId, it.count)) {
                        plan.coverageComplete = false;
                        CampaignShortfall sf;
                        sf.questId = it.questId;
                        sf.cargoId = it.cargoId;
                        sf.mapId = mapId;
                        sf.zoneId = stop.zoneId;
                        sf.missingUnits = it.count;
                        sf.reason = "Failed to reserve confirmed staged cargo";
                        plan.shortfalls.push_back(std::move(sf));
                    }
                }
            }
        }
    }

    // ---- Mission itinerary: exact stage state machine. A stage completes only when every
    // delivery and visit/action requirement is satisfied by actual projected stops. Partial
    // deliveries accumulate across trips; shortfalls block dependent unlock planning. ----
    if (plan.mode == RouteMode::Mission) {
        std::unordered_map<std::string, std::pair<const Quest*, std::string>> questData;
        for (const LevelInfo* lv : regionLevels) {
            for (const Quest& q : lv->quests) {
                if (!q.id.empty() && questData.find(q.id) == questData.end()) {
                    questData.emplace(q.id, std::make_pair(&q, lv->id));
                }
            }
        }
        struct MissionSource {
            bool found = false;
            bool isCraft = false;
            bool isStaged = false;
            std::string stagedLocationId;
            std::string mapId;
            std::string zoneId;
            std::string zoneName;
            const Zone* zone = nullptr;
            int stock = -1;
            std::vector<ZoneCargo> craftInputs;
            int craftOutCount = 1;
        };
        struct MissionNeedState {
            std::string mapId;
            std::string zoneId;
            std::string zoneName;
            std::string cargoId;
            int remaining = 0;
            int slotsPerUnit = 1;
            bool isLog = false;
        };
        struct MissionVisitState {
            std::string mapId;
            std::string zoneId;
            bool done = false;
        };
        struct MissionStageState {
            std::vector<MissionNeedState> needs;
            std::vector<MissionVisitState> visits;
            bool excludedNeed = false;
        };
        std::set<std::string> simulatedFinished;
        std::unordered_map<std::string, int> missionStockLeft;
        std::unordered_map<std::string, int> missionCarriedLeft;
        for (const auto& [cid, cc] : ctx.effectiveCarried) {
            if (cc.total() > 0) missionCarriedLeft[cid] = cc.total();
        }
        int onboardSlots = 0;
        for (const auto& [cid, cc] : ctx.effectiveCarried) {
            const int slots = ctx.strings.CargoSlots(cid);
            if (slots > 0) onboardSlots += cc.total() * slots;
        }
        const int capacitySlots = ctx.slotBudget > 0 ? ctx.slotBudget : 1000000;
        constexpr int kMaxMissionTrips = 4096;
        auto missionStockKey = [](const std::string& mapId, const std::string& zoneId,
                                  const std::string& cargoId) {
            return mapId + "|" + zoneId + "|" + cargoId;
        };
        auto missionSourceFor = [&](const std::string& preferMap,
                                    const std::string& cargoId) -> MissionSource {
            MissionSource best;
            std::set<std::string> seenMaps;
            auto considerMap = [&](const std::string& mapId) {
                if (mapId.empty() || !seenMaps.insert(mapId).second) return;
                const EffectiveLevelSources* els = sourcesForMap(mapId);
                if (els == nullptr) return;
                const auto ait = els->all.find(cargoId);
                if (ait == els->all.end()) return;
                // Confirmed staged cargo at a real location is retrieved first; it reduces
                // the fresh warehouse pickup instead of being ignored by the mission ledger.
                for (const LocalSource& src : ait->second) {
                    if (!src.isStaged || !src.zone || src.stock == 0) continue;
                    best.found = true;
                    best.isCraft = false;
                    best.isStaged = true;
                    best.stagedLocationId =
                        src.stagedLocationId.empty() ? src.zone->name : src.stagedLocationId;
                    best.mapId = mapId;
                    best.zoneId = src.zone->name;
                    best.zoneName = src.zoneDisplayName.empty()
                                        ? ctx.strings.ZoneName(*src.zone)
                                        : src.zoneDisplayName;
                    best.zone = src.zone;
                    best.stock = src.stock;
                    best.craftInputs.clear();
                    best.craftOutCount = 1;
                    return;
                }
                for (const LocalSource& src : ait->second) {
                    if (!src.zone || src.stock == 0 || src.isStaged) continue;
                    if (!best.found || (best.isCraft && !src.isCraft)) {
                        best.found = true;
                        best.isCraft = src.isCraft;
                        best.isStaged = false;
                        best.stagedLocationId.clear();
                        best.mapId = mapId;
                        best.zoneId = src.zone->name;
                        best.zoneName = src.zoneDisplayName.empty()
                                            ? ctx.strings.ZoneName(*src.zone)
                                            : src.zoneDisplayName;
                        best.zone = src.zone;
                        best.stock = src.stock;
                        best.craftInputs = src.craftInputs;
                        best.craftOutCount = std::max(1, src.craftOutCount);
                    }
                    if (!src.isCraft) return;
                }
            };
            considerMap(preferMap);
            considerMap(plan.currentMapId);
            for (const LevelInfo* lv : regionLevels) considerMap(lv->id);
            // Newly accessible sources unlocked by prerequisite quests that are actually
            // complete in this simulation.
            for (const std::string& fid : simulatedFinished) {
                const auto qit = questData.find(fid);
                if (qit == questData.end()) continue;
                const Quest& fq = *qit->second.first;
                const std::string home = qit->second.second;
                for (const QuestUnlock& u : fq.unlocks) {
                    const std::string umap = u.map.empty() ? home : u.map;
                    const std::string zid = u.zone;
                    if (zid.empty()) continue;
                    const LevelInfo* ulv = findLevel(umap);
                    const Zone* uz = ulv ? ulv->FindZone(zid) : nullptr;
                    for (const ZoneCargo& ld : u.loads) {
                        if (ld.cargo != cargoId || ld.count == 0) continue;
                        if (!best.found || best.isCraft) {
                            best.found = true;
                            best.isCraft = false;
                            best.isStaged = false;
                            best.stagedLocationId.clear();
                            best.mapId = umap;
                            best.zoneId = zid;
                            best.zoneName = ZoneDisplayNameFor(ctx, ulv, zid);
                            best.zone = uz;
                            best.stock = ld.count;
                            best.craftInputs.clear();
                            best.craftOutCount = 1;
                        }
                    }
                    for (const CraftRecipe& cr : u.crafts) {
                        if (cr.output != cargoId || best.found) continue;
                        best.found = true;
                        best.isCraft = true;
                        best.isStaged = false;
                        best.stagedLocationId.clear();
                        best.mapId = umap;
                        best.zoneId = zid;
                        best.zoneName = ZoneDisplayNameFor(ctx, ulv, zid);
                        best.zone = uz;
                        best.stock = -1;
                        best.craftInputs = cr.inputs;
                        best.craftOutCount = std::max(1, cr.outCount);
                    }
                }
            }
            return best;
        };
        auto missionAvailable = [&](const MissionSource& src, const std::string& cargoId,
                                    int wanted) -> int {
            if (wanted <= 0) return 0;
            if (src.stock < 0) return wanted;
            const std::string key = missionStockKey(src.mapId, src.zoneId, cargoId);
            auto it = missionStockLeft.find(key);
            const int left = (it == missionStockLeft.end()) ? src.stock : it->second;
            return std::min(wanted, std::max(0, left));
        };
        auto missionDebit = [&](const MissionSource& src, const std::string& cargoId, int used) {
            if (used <= 0 || src.stock < 0) return;
            const std::string key = missionStockKey(src.mapId, src.zoneId, cargoId);
            auto it = missionStockLeft.find(key);
            if (it == missionStockLeft.end()) {
                missionStockLeft.emplace(key, std::max(0, src.stock - used));
            } else {
                it->second = std::max(0, it->second - used);
            }
        };
        auto appendStopWithGateways = [&](HorizonTrip& trip, std::string& curMap,
                                          HorizonTripStop st, bool tentative) {
            if (!curMap.empty() && st.mapId != curMap) {
                const auto fit = mapFcById.find(st.mapId);
                if (fit != mapFcById.end() && fit->second != nullptr) {
                    const HorizonMapForecast& fc = *fit->second;
                    const size_t hops =
                        std::min(fc.gatewayZonePath.size(), fc.gatewayMapPath.size());
                    for (size_t hi = 0; hi < hops; ++hi) {
                        const std::string fromMap =
                            (hi == 0) ? curMap : fc.gatewayMapPath[hi - 1];
                        HorizonTripStop gw;
                        gw.kind = RouteStopKind::Visit;
                        gw.isGateway = true;
                        gw.mapId = fromMap;
                        gw.zoneId = fc.gatewayZonePath[hi];
                        gw.zoneName = ZoneDisplayNameFor(ctx, findLevel(fromMap),
                                                         fc.gatewayZonePath[hi]);
                        zoneCoords(fromMap, fc.gatewayZonePath[hi], gw.x, gw.z);
                        gw.reason = "Gateway -> " +
                                    MapDisplayName(ctx, fc.gatewayMapPath[hi]);
                        gw.tentative = tentative;
                        trip.gatewayPath.push_back(fc.gatewayZonePath[hi]);
                        trip.stops.push_back(std::move(gw));
                        curMap = fc.gatewayMapPath[hi];
                    }
                }
                curMap = st.mapId;
            }
            st.tentative = st.tentative || tentative;
            trip.stops.push_back(std::move(st));
        };
        auto makeMissionItem = [&](const std::string& cargoId, int count, const Quest& q,
                                   int stageIndex, const std::string& dropMap,
                                   const std::string& dropZone,
                                   const std::string& dropZoneName, bool tracked) {
            HorizonTripItem it;
            it.cargoId = cargoId;
            it.cargoName = ctx.strings.CargoName(cargoId);
            it.count = count;
            const int slots = ctx.strings.CargoSlots(cargoId);
            it.slotsPerUnit = slots;
            it.isLog = (slots < 0);
            it.slots = it.isLog ? 0 : count * std::max(1, slots);
            it.phase = HorizonNeedPhase::Now;
            it.preStage = false;
            it.locked = false;
            it.tracked = tracked;
            it.questId = q.id;
            it.questTitle = ctx.strings.QuestName(q.id, q.name);
            it.dropoffMapId = dropMap;
            it.dropoffZoneId = dropZone;
            it.dropoffZoneName = dropZoneName;
            it.stageIndex = stageIndex;
            return it;
        };
        std::function<int(HorizonTrip&, const std::string&, int, const Quest&, int, bool, int,
                          const std::string&, std::string&)>
            addPickupChain;
        addPickupChain = [&](HorizonTrip& trip, const std::string& cargoId, int count,
                             const Quest& q, int stageIndex, bool tentative, int depth,
                             const std::string& preferMap, std::string& curMap) -> int {
            if (count <= 0 || depth > 2) return 0;
            MissionSource src = missionSourceFor(preferMap, cargoId);
            if (!src.found || src.zone == nullptr) return 0;
            const std::string cargoName = ctx.strings.CargoName(cargoId);
            if (src.isCraft) {
                const int outCnt = std::max(1, src.craftOutCount);
                const int batches = std::max(1, (count + outCnt - 1) / outCnt);
                const size_t stopsBefore = trip.stops.size();
                const size_t gatewayBefore = trip.gatewayPath.size();
                const std::string curMapBefore = curMap;
                const auto stockBefore = missionStockLeft;
                auto rollbackCraftInputs = [&]() {
                    trip.stops.resize(stopsBefore);
                    trip.gatewayPath.resize(gatewayBefore);
                    curMap = curMapBefore;
                    missionStockLeft = stockBefore;
                };
                bool inputsComplete = true;
                for (const ZoneCargo& inp : src.craftInputs) {
                    if (inp.cargo.empty()) continue;
                    const int needIn = std::max(1, inp.count) * batches;
                    const int gotIn = addPickupChain(trip, inp.cargo, needIn, q, stageIndex,
                                                     tentative, depth + 1, src.mapId, curMap);
                    if (gotIn < needIn) inputsComplete = false;
                }
                if (!inputsComplete) {
                    rollbackCraftInputs();
                    return 0;
                }
                const int made = missionAvailable(src, cargoId, count);
                if (made <= 0) {
                    rollbackCraftInputs();
                    return 0;
                }
                missionDebit(src, cargoId, made);
                HorizonTripStop craft;
                craft.kind = RouteStopKind::Pickup;
                craft.mapId = src.mapId;
                craft.zoneId = src.zoneId;
                craft.zoneName = src.zoneName;
                craft.x = src.zone->x;
                craft.z = src.zone->z;
                craft.isCraft = true;
                craft.reason = "Craft " + cargoName + " @ " + src.zoneName;
                craft.items.push_back(
                    makeMissionItem(cargoId, made, q, stageIndex, src.mapId, src.zoneId,
                                    src.zoneName, false));
                craft.items.back().note = "Craft output";
                appendStopWithGateways(trip, curMap, std::move(craft), tentative);
                return made;
            }
            const int take = missionAvailable(src, cargoId, count);
            if (take <= 0) return 0;
            missionDebit(src, cargoId, take);
            HorizonTripStop pk;
            pk.kind = RouteStopKind::Pickup;
            pk.mapId = src.mapId;
            pk.zoneId = src.zoneId;
            pk.zoneName = src.zoneName;
            pk.x = src.zone->x;
            pk.z = src.zone->z;
            pk.reason = src.isStaged ? ("Retrieve & pack " + cargoName + " @ " + src.zoneName)
                                     : ("Pick up " + cargoName + " @ " + src.zoneName);
            pk.items.push_back(makeMissionItem(cargoId, take, q, stageIndex, src.mapId,
                                               src.zoneId, src.zoneName, false));
            if (src.isStaged) {
                pk.items.back().isStagedSource = true;
                pk.items.back().note = "Retrieve & pack";
            }
            appendStopWithGateways(trip, curMap, std::move(pk), tentative);
            return take;
        };

        // Pure stage-state transition: only actual Dropoff/Visit stops in the projected trip
        // advance progress; gateways never count as visits/actions.
        auto applyMissionTripToStage = [](MissionStageState& state, const HorizonTrip& trip,
                                          int stageIndex, const Quest& q) -> int {
            int progress = 0;
            for (const HorizonTripStop& s : trip.stops) {
                if (s.kind == RouteStopKind::Dropoff) {
                    for (const HorizonTripItem& it : s.items) {
                        if (it.questId != q.id || it.stageIndex != stageIndex) continue;
                        int left = it.count;
                        for (MissionNeedState& need : state.needs) {
                            if (left <= 0) break;
                            if (need.remaining <= 0 || need.cargoId != it.cargoId) continue;
                            if (!need.mapId.empty() && s.mapId != need.mapId) continue;
                            if (!need.zoneId.empty() && s.zoneId != need.zoneId) continue;
                            const int take = std::min(need.remaining, left);
                            need.remaining -= take;
                            left -= take;
                            progress += take;
                        }
                    }
                } else if (s.kind == RouteStopKind::Visit && !s.isGateway) {
                    for (MissionVisitState& v : state.visits) {
                        if (v.done || v.zoneId != s.zoneId) continue;
                        if (!v.mapId.empty() && s.mapId != v.mapId) continue;
                        v.done = true;
                        ++progress;
                        break;
                    }
                }
            }
            return progress;
        };
        auto missionStageComplete = [](const MissionStageState& state) {
            if (state.excludedNeed) return false;
            for (const MissionNeedState& need : state.needs) {
                if (need.remaining > 0) return false;
            }
            for (const MissionVisitState& visit : state.visits) {
                if (!visit.done) return false;
            }
            return true;
        };
        auto recordMissionShortfall = [&](const std::string& questId,
                                          const MissionNeedState& need, int missing,
                                          const std::string& reason) {
            if (missing <= 0) return;
            CampaignShortfall sf;
            sf.questId = questId;
            sf.cargoId = need.cargoId;
            sf.mapId = need.mapId;
            sf.zoneId = need.zoneId;
            sf.missingUnits = missing;
            sf.reason = reason;
            plan.shortfalls.push_back(std::move(sf));
        };

        std::vector<std::string> itineraryQuests;
        std::set<std::string> queuedQuests;
        auto queueQuest = [&](const std::string& qid) {
            if (qid.empty() || ctx.save.HasFinishedQuest(qid)) return;
            if (questData.find(qid) == questData.end()) return;
            if (queuedQuests.insert(qid).second) itineraryQuests.push_back(qid);
        };
        for (const HorizonUnlockStep& step : plan.unlockSteps) queueQuest(step.questId);
        std::string targetQuestId = ctx.save.tracked;
        if (targetQuestId.empty() || questData.find(targetQuestId) == questData.end()) {
            for (const HorizonQuestForecast& qf : plan.quests) {
                if (qf.locked || ctx.save.HasFinishedQuest(qf.questId)) continue;
                if (qf.cargoNeeds.empty() && qf.remainingStages <= 0) continue;
                targetQuestId = qf.questId;
                break;
            }
        }
        queueQuest(targetQuestId);
        // Explicitly pinned quests join the itinerary after the tracked target when feasible.
        if (ctx.planner != nullptr) {
            for (const std::string& key : ctx.planner->selectedKeys) {
                const size_t nl = key.find('\n');
                queueQuest(nl == std::string::npos ? key : key.substr(0, nl));
            }
        }

        std::string itineraryMap = plan.currentMapId;
        for (const std::string& qid : itineraryQuests) {
            if (ctx.save.HasFinishedQuest(qid)) continue;
            const auto qitData = questData.find(qid);
            if (qitData == questData.end()) continue;
            const Quest& q = *qitData->second.first;
            const std::string homeMap = qitData->second.second;
            const std::string qTitle = ctx.strings.QuestName(q.id, q.name);
            const bool tracked = ctx.save.IsTrackedQuest(q.id);
            std::string missingBlocker;
            for (const std::string& b : q.blockers) {
                if (ctx.save.HasFinishedQuest(b) || simulatedFinished.count(b) != 0) continue;
                missingBlocker = b;
                break;
            }
            if (!missingBlocker.empty()) {
                CampaignShortfall sf;
                sf.questId = q.id;
                sf.reason = "Blocked by prerequisite " + missingBlocker;
                plan.shortfalls.push_back(std::move(sf));
                continue;
            }
            if (q.stages.empty()) continue;
            const ObjectiveState* activeObj = nullptr;
            for (const ObjectiveState& o : ctx.save.active) {
                if (!o.finished && (o.id == q.id ||
                                    SaveState::EqualsIgnoreCaseAscii(o.id, q.id))) {
                    activeObj = &o;
                    break;
                }
            }
            int curStage = 0;
            if (activeObj != nullptr) {
                const int matched = MatchStage(q, activeObj->zones, activeObj);
                curStage = matched >= 0 ? matched : 0;
                if (activeObj->stageIndex >= 0) curStage = activeObj->stageIndex;
            } else if (tracked) {
                const int matched = MatchStage(q, ctx.save.trackedZones, nullptr);
                if (matched >= 0) curStage = matched;
            }
            curStage = std::clamp(curStage, 0, std::max(0, static_cast<int>(q.stages.size()) - 1));
            const size_t startStage = activeObj != nullptr ? static_cast<size_t>(curStage) : 0;
            auto buildStageState = [&](size_t si, bool isActiveStage) {
                MissionStageState state;
                const QuestStage& st = q.stages[si];
                const std::string fallbackMap =
                    (activeObj != nullptr && !activeObj->map.empty()) ? activeObj->map : homeMap;
                auto addNeed = [&](const std::string& cargoId, int remaining,
                                   const std::string& mapId, const std::string& zoneId) {
                    if (cargoId.empty() || remaining <= 0) return;
                    if (IsPlannerKeyExcluded(ctx.planner, q.id, cargoId)) {
                        state.excludedNeed = true;
                        return;
                    }
                    std::string zm = mapId.empty() ? fallbackMap : mapId;
                    std::string zone = zoneId;
                    const LevelInfo* dlv = findLevel(zm);
                    const Zone* dz = dlv ? dlv->FindZone(zone) : nullptr;
                    if (dz == nullptr) {
                        const auto [fm, fz] = findZoneAny(zone, zm);
                        if (fz == nullptr) return;
                        zm = fm;
                        dz = fz;
                        zone = fz->name;
                    }
                    MissionNeedState need;
                    need.mapId = zm;
                    need.zoneId = zone;
                    need.zoneName = ctx.strings.ZoneName(*dz);
                    need.cargoId = cargoId;
                    need.remaining = remaining;
                    const int slots = ctx.strings.CargoSlots(cargoId);
                    need.isLog = slots < 0;
                    need.slotsPerUnit = need.isLog ? 0 : std::max(1, slots);
                    state.needs.push_back(std::move(need));
                };
                const bool hasActiveCargo =
                    activeObj != nullptr && isActiveStage && !activeObj->cargos.empty();
                if (hasActiveCargo) {
                    for (const CargoNeed& cn : activeObj->cargos) {
                        const int remaining = std::max(0, cn.aim - cn.cur);
                        if (remaining <= 0 || cn.cargo.empty()) continue;
                        std::string zone = cn.zone;
                        if (zone.empty()) {
                            for (const StageDelivery& sd : st.deliveries) {
                                if (sd.cargo == cn.cargo) {
                                    zone = sd.zone;
                                    break;
                                }
                            }
                        }
                        const std::string mapId = resolveDeliveryMap(cn.map, fallbackMap);
                        addNeed(cn.cargo, remaining, mapId, zone);
                    }
                } else {
                    for (const StageDelivery& sd : st.deliveries) {
                        if (sd.count <= 0 || sd.cargo.empty()) continue;
                        const std::string mapId = resolveDeliveryMap(sd.map, fallbackMap);
                        int remaining = sd.count;
                        if (activeObj != nullptr && isActiveStage && !activeObj->cargos.empty()) {
                            for (const CargoNeed& cn : activeObj->cargos) {
                                if (cn.cargo != sd.cargo) continue;
                                if (!cn.zone.empty() && cn.zone != sd.zone) continue;
                                const std::string cnMap = resolveDeliveryMap(cn.map, fallbackMap);
                                if (!cnMap.empty() && !mapId.empty() && cnMap != mapId) continue;
                                remaining = std::max(0, cn.aim - cn.cur);
                                break;
                            }
                        }
                        addNeed(sd.cargo, remaining, mapId, sd.zone);
                    }
                }
                auto addVisitRef = [&](const StageZoneRef& ref) {
                    std::string vm = ref.map.empty() ? homeMap : ref.map;
                    std::string zoneId = ref.zone;
                    const LevelInfo* vlv = findLevel(vm);
                    const Zone* vz = vlv ? vlv->FindZone(zoneId) : nullptr;
                    if (vz == nullptr) {
                        const auto [fm, fz] = findZoneAny(zoneId, vm);
                        if (fz == nullptr) return;
                        vm = fm;
                        vz = fz;
                        zoneId = fz->name;
                    }
                    bool done = false;
                    if (activeObj != nullptr && isActiveStage) {
                        for (const VisitNeed& vn : activeObj->visits) {
                            if (vn.zone != zoneId) continue;
                            if (!vn.map.empty()) {
                                const std::string vnMap = resolveDeliveryMap(vn.map, fallbackMap);
                                if (!vnMap.empty() && vnMap != vm) continue;
                            }
                            done = vn.visited;
                            break;
                        }
                    }
                    MissionVisitState visit;
                    visit.mapId = vm;
                    visit.zoneId = zoneId;
                    visit.done = done;
                    state.visits.push_back(std::move(visit));
                };
                for (const StageZoneRef& vr : st.visits) addVisitRef(vr);
                for (const StageZoneRef& ar : st.actions) addVisitRef(ar);
                if (st.deliveries.empty() && st.visits.empty() && st.actions.empty()) {
                    for (const std::string& zid : st.zones) {
                        StageZoneRef ref;
                        ref.map = homeMap;
                        ref.zone = zid;
                        addVisitRef(ref);
                    }
                }
                return state;
            };

            bool questAccepted = activeObj != nullptr;
            bool questComplete = true;
            const size_t tripsBeforeQuest = plan.trips.size();
            for (size_t si = startStage; si < q.stages.size(); ++si) {
                MissionStageState stageState = buildStageState(si, activeObj != nullptr &&
                                                                       si == startStage);
                if (missionStageComplete(stageState)) continue;
                bool stageDone = false;
                int stageTrips = 0;
                while (!stageDone) {
                    if (plan.truncated || plan.trips.size() >= kMaxMissionTrips ||
                        stageTrips >= 512) {
                        plan.truncated = true;
                        break;
                    }
                    const bool tentative = !plan.trips.empty();
                    HorizonTrip mt;
                    mt.tentative = tentative;
                    mt.pickupMapId = plan.currentMapId;
                    mt.pickupMapName = mapDisplay(plan.currentMapId);
                    mt.pickupX = ctx.gs.valid ? ctx.gs.position.x : 0.0f;
                    mt.pickupZ = ctx.gs.valid ? ctx.gs.position.z : 0.0f;
                    mt.capacitySlots = ctx.slotBudget;
                    mt.targetMapId = plan.currentMapId;
                    if (!questAccepted && q.giver.empty()) questAccepted = true;
                    if (!questAccepted) {
                        const auto [gm, gz] = findZoneAny(q.giver, homeMap);
                        if (gz != nullptr) {
                            HorizonTripStop acc;
                            acc.kind = RouteStopKind::Accept;
                            acc.mapId = gm;
                            acc.zoneId = q.giver;
                            acc.zoneName = ctx.strings.ZoneName(*gz);
                            acc.x = gz->x;
                            acc.z = gz->z;
                            acc.reason = "Accept " + qTitle;
                            HorizonTripItem accItem;
                            accItem.questId = q.id;
                            accItem.questTitle = qTitle;
                            accItem.note = "Accept task";
                            accItem.tracked = tracked;
                            acc.items.push_back(std::move(accItem));
                            appendStopWithGateways(mt, itineraryMap, std::move(acc), tentative);
                        }
                    }
                    struct MissionDropGroup {
                        std::string mapId;
                        std::string zoneId;
                        std::string zoneName;
                        float x = 0.0f;
                        float z = 0.0f;
                        std::vector<HorizonTripItem> items;
                    };
                    std::vector<MissionDropGroup> dropGroups;
                    auto addDropItem = [&](const MissionNeedState& need,
                                           HorizonTripItem item) {
                        MissionDropGroup* grp = nullptr;
                        for (MissionDropGroup& g : dropGroups) {
                            if (g.mapId == need.mapId && g.zoneId == need.zoneId) {
                                grp = &g;
                                break;
                            }
                        }
                        if (grp == nullptr) {
                            MissionDropGroup g;
                            g.mapId = need.mapId;
                            g.zoneId = need.zoneId;
                            g.zoneName = need.zoneName;
                            zoneCoords(need.mapId, need.zoneId, g.x, g.z, &g.zoneName);
                            dropGroups.push_back(std::move(g));
                            grp = &dropGroups.back();
                        }
                        grp->items.push_back(std::move(item));
                    };
                    auto carriedBefore = missionCarriedLeft;
                    const int onboardBefore = onboardSlots;
                    const std::string mapBefore = itineraryMap;
                    for (MissionNeedState& need : stageState.needs) {
                        if (need.remaining <= 0) continue;
                        int carriedTake = 0;
                        auto cit = missionCarriedLeft.find(need.cargoId);
                        if (cit != missionCarriedLeft.end() && cit->second > 0) {
                            carriedTake = std::min(need.remaining, cit->second);
                        }
                        const int remainingAfterCarried = need.remaining - carriedTake;
                        const int slotsPer = need.isLog ? 0 : std::max(1, need.slotsPerUnit);
                        const int capSlots = capacitySlots - onboardSlots;
                        const int capUnits =
                            slotsPer > 0 ? std::max(0, capSlots / slotsPer)
                                         : remainingAfterCarried;
                        const int wantedPickup = std::min(remainingAfterCarried, capUnits);
                        int picked = 0;
                        if (wantedPickup > 0) {
                            picked = addPickupChain(mt, need.cargoId, wantedPickup, q,
                                                    static_cast<int>(si), tentative, 0,
                                                    need.mapId, itineraryMap);
                        }
                        if (carriedTake <= 0 && picked <= 0) continue;
                        if (carriedTake > 0) cit->second -= carriedTake;
                        if (picked > 0) onboardSlots += picked * slotsPer;
                        const int totalDeliver = carriedTake + picked;
                        HorizonTripItem item = makeMissionItem(
                            need.cargoId, totalDeliver, q, static_cast<int>(si), need.mapId,
                            need.zoneId, need.zoneName, tracked);
                        mt.load.push_back(item);
                        mt.loadUnits += totalDeliver;
                        mt.loadSlots += item.slots;
                        addDropItem(need, std::move(item));
                    }
                    for (MissionDropGroup& dg : dropGroups) {
                        HorizonTripStop drop;
                        drop.kind = RouteStopKind::Dropoff;
                        drop.mapId = dg.mapId;
                        drop.zoneId = dg.zoneId;
                        drop.zoneName = dg.zoneName;
                        drop.x = dg.x;
                        drop.z = dg.z;
                        if (!dg.items.empty()) {
                            drop.reason = "Deliver " + dg.items.front().cargoName + " @ " +
                                          dg.zoneName;
                            for (const HorizonTripItem& it : dg.items) {
                                const int slots = it.isLog ? 0 : std::max(0, it.slots);
                                onboardSlots = std::max(0, onboardSlots - slots);
                            }
                        }
                        drop.items = std::move(dg.items);
                        appendStopWithGateways(mt, itineraryMap, std::move(drop), tentative);
                    }
                    for (const MissionVisitState& vs : stageState.visits) {
                        if (vs.done) continue;
                        const LevelInfo* vmap = findLevel(vs.mapId);
                        const Zone* vz = vmap ? vmap->FindZone(vs.zoneId) : nullptr;
                        std::string zm = vs.mapId;
                        if (vz == nullptr) {
                            const auto [fm, fz] = findZoneAny(vs.zoneId, vs.mapId);
                            if (fz == nullptr) continue;
                            zm = fm;
                            vz = fz;
                        }
                        HorizonTripStop vstop;
                        vstop.kind = RouteStopKind::Visit;
                        vstop.mapId = zm;
                        vstop.zoneId = vz->name;
                        vstop.zoneName = ctx.strings.ZoneName(*vz);
                        vstop.x = vz->x;
                        vstop.z = vz->z;
                        vstop.reason = "Visit " + vstop.zoneName;
                        appendStopWithGateways(mt, itineraryMap, std::move(vstop), tentative);
                    }
                    const int progressed =
                        applyMissionTripToStage(stageState, mt, static_cast<int>(si), q);
                    if (progressed <= 0) {
                        missionCarriedLeft = std::move(carriedBefore);
                        onboardSlots = onboardBefore;
                        itineraryMap = mapBefore;
                        break;
                    }
                    questAccepted = true;
                    mt.targetMapId = mt.stops.back().mapId;
                    mt.summary = "Mission: " + qTitle + " - Stage " +
                                 std::to_string(si + 1);
                    updateTripTravelEstimate(
                        mt, ctx.gs.valid, plan.currentMapId,
                        ctx.gs.valid ? ctx.gs.position.x : 0.0f,
                        ctx.gs.valid ? ctx.gs.position.z : 0.0f, false);
                    mt.index = static_cast<int>(plan.trips.size()) + 1;
                    plan.trips.push_back(std::move(mt));
                    ++stageTrips;
                    if (missionStageComplete(stageState)) stageDone = true;
                }
                if (!stageDone) {
                    questComplete = false;
                    for (const MissionNeedState& need : stageState.needs) {
                        if (need.remaining <= 0) continue;
                        recordMissionShortfall(
                            q.id, need, need.remaining,
                            plan.truncated ? "Mission search budget exhausted"
                                           : "Missing stock, source or capacity for stage");
                    }
                    if (stageState.excludedNeed) {
                        CampaignShortfall sf;
                        sf.questId = q.id;
                        sf.reason = "Excluded by user";
                        plan.shortfalls.push_back(std::move(sf));
                    } else if (stageState.needs.empty()) {
                        CampaignShortfall sf;
                        sf.questId = q.id;
                        sf.reason = "Stage visit/action requirements unsatisfied";
                        plan.shortfalls.push_back(std::move(sf));
                    }
                    break;
                }
            }
            // Global ordered replay validator: simulate the emitted trips through the same
            // delivery/visit/stage transition and reject any plan that advanced a stage
            // before every requirement was satisfied or mixed a later stage early.
            if (plan.trips.size() > tripsBeforeQuest) {
                size_t verifyStage = startStage;
                MissionStageState verifyState =
                    buildStageState(verifyStage, activeObj != nullptr &&
                                                    verifyStage == startStage);
                bool verified = true;
                for (size_t ti = tripsBeforeQuest; ti < plan.trips.size() && verified; ++ti) {
                    const HorizonTrip& trip = plan.trips[ti];
                    for (const HorizonTripStop& s : trip.stops) {
                        if (s.kind != RouteStopKind::Dropoff) continue;
                        for (const HorizonTripItem& it : s.items) {
                            if (it.questId != q.id) continue;
                            if (verifyStage >= q.stages.size() ||
                                it.stageIndex != static_cast<int>(verifyStage)) {
                                verified = false;
                            }
                        }
                    }
                    if (!verified) break;
                    applyMissionTripToStage(verifyState, trip,
                                            static_cast<int>(verifyStage), q);
                    if (missionStageComplete(verifyState)) {
                        if (verifyStage + 1 < q.stages.size()) {
                            ++verifyStage;
                            verifyState = buildStageState(verifyStage, false);
                        } else {
                            verifyStage = q.stages.size();
                        }
                    }
                }
                if (questComplete && verifyStage < q.stages.size()) verified = false;
                if (!verified) {
                    plan.coverageComplete = false;
                    CampaignShortfall sf;
                    sf.questId = q.id;
                    sf.reason = "Mission trip sequence failed transition validation";
                    plan.shortfalls.push_back(std::move(sf));
                }
            }
            if (questComplete) simulatedFinished.insert(q.id);
        }
        // Reserve confirmed staged pickups selected by the mission itinerary exactly once
        // (the tracked solver may already have consumed part of the same lot).
        for (const HorizonTrip& t : plan.trips) {
            for (const HorizonTripStop& stop : t.stops) {
                if (stop.kind != RouteStopKind::Pickup) continue;
                for (const HorizonTripItem& it : stop.items) {
                    if (!it.isStagedSource) continue;
                    const std::string mapId =
                        stop.mapId.empty() ? plan.currentMapId : stop.mapId;
                    if (!ReserveStagedTripPickup(ctx, mapId, stop.zoneId, it.cargoId, it.count)) {
                        plan.coverageComplete = false;
                        CampaignShortfall sf;
                        sf.questId = it.questId;
                        sf.cargoId = it.cargoId;
                        sf.mapId = mapId;
                        sf.zoneId = stop.zoneId;
                        sf.missingUnits = it.count;
                        sf.reason = "Failed to reserve confirmed staged cargo";
                        plan.shortfalls.push_back(std::move(sf));
                    }
                }
            }
        }
        int missingTotal = 0;
        for (const CampaignShortfall& sf : plan.shortfalls) {
            missingTotal += std::max(0, sf.missingUnits);
        }
        plan.unservedCargoUnits = std::max(plan.unservedCargoUnits, missingTotal);
        if (!plan.shortfalls.empty() || plan.truncated) plan.coverageComplete = false;
    }

    // Final connected itinerary costing: selected trips use the unified travel-cost service
    // from the real start position and previous trip end. Route projection separately forces
    // exact road costs for the visible route even if the search budget was exhausted.
    {
        bool havePrev = ctx.gs.valid;
        std::string prevMap = plan.currentMapId;
        float px = ctx.gs.valid ? ctx.gs.position.x : 0.0f;
        float pz = ctx.gs.valid ? ctx.gs.position.z : 0.0f;
        for (HorizonTrip& t : plan.trips) {
            updateTripTravelEstimate(t, havePrev, prevMap, px, pz, false);
            if (!t.stops.empty()) {
                const HorizonTripStop& last = t.stops.back();
                prevMap = last.mapId;
                px = last.x;
                pz = last.z;
                havePrev = true;
            } else if (!t.pickupMapId.empty()) {
                prevMap = t.targetMapId;
                px = t.pickupX;
                pz = t.pickupZ;
                havePrev = true;
            }
        }
    }
    plan.estimatedMetersIsEstimate = true;
    for (const HorizonTrip& t : plan.trips) {
        if (!t.estimatedMetersIsEstimate) {
            plan.estimatedMetersIsEstimate = false;
            break;
        }
    }
    plan.roadBudgetExhausted =
        ctx.travelCost != nullptr && ctx.travelCost->BudgetExhausted();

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
    if (trip != nullptr && ctx.bulkHubOverrideZoneId.empty()) {
        bool selectedStaged = false;
        for (const HorizonTripItem& it : trip->load) {
            if (it.isStagedSource) {
                selectedStaged = true;
                break;
            }
        }
        if (!selectedStaged) {
            for (const HorizonTrip& t : camp.trips) {
                if (t.pickupMapId != ctx.level.id || t.targetMapId != ctx.level.id ||
                    t.load.empty()) {
                    continue;
                }
                bool staged = false;
                for (const HorizonTripItem& it : t.load) {
                    if (it.isStagedSource) {
                        staged = true;
                        break;
                    }
                }
                if (staged) {
                    trip = &t;
                    break;
                }
            }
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
        const bool unlockedAtArrival =
            (it.preStage || it.locked) &&
            StageTargetActiveAtArrival(&ctx.level, ctx.save, it.questId, it.stageIndex,
                                       it.dropoffZoneId, it.cargoId);
        const bool effPreStage = it.preStage && !unlockedAtArrival;
        const bool effLocked = it.locked && !unlockedAtArrival;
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
        item->forLater = item->forLater || effPreStage || effLocked;

        LoadPlanAllocation* alloc = nullptr;
        for (LoadPlanAllocation& cur : item->allocations) {
            if (cur.questId == it.questId && cur.dropoffZoneId == it.dropoffZoneId &&
                cur.dropoffZoneName == it.dropoffZoneName &&
                cur.isPreStage == effPreStage && cur.isLocked == effLocked &&
                cur.action == ((effPreStage || effLocked)
                                   ? RouteItemAction::StageNearby
                                   : RouteItemAction::Deliver)) {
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
            a.isTracked = it.tracked;
            a.isPreStage = effPreStage;
            a.isLocked = effLocked;
            a.action = (effPreStage || effLocked) ? RouteItemAction::StageNearby
                                                  : RouteItemAction::Deliver;
            if (a.action == RouteItemAction::StageNearby) {
                a.stageLabel = std::string("Stage nearby · ") +
                               (effLocked ? "Locked"
                                          : ("Stg " + std::to_string(it.stageIndex + 1)));
            } else {
                a.stageLabel = std::string("Deliver · ") +
                               (it.phase == HorizonNeedPhase::Now
                                    ? (it.tracked ? "Tracked" : "Open")
                                    : ("Stg " + std::to_string(it.stageIndex + 1)));
            }
            a.tripKey = it.questId + "\n" + it.cargoId;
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
    ctx.campaignRouteAuthoritative = true;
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

void MaterializeCampaignTripStops(LogisticsBuildContext& ctx, const HorizonTrip& trip);

void ApplyCampaignRouteToOutput(LogisticsBuildContext& ctx) {
    if (ctx.routeMode != RouteMode::Hauling) return;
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
    MaterializeCampaignTripStops(ctx, *trip);
}

void MaterializeCampaignTripStops(LogisticsBuildContext& ctx, const HorizonTrip& trip) {
    // Preserve whatever route the tracked plan already anchored and append the
    // chosen trip's stops (pickup + dropoffs), deduped by (kind, zone), so
    // tracked off-hub work and the bulk filler both stay on the route.
    std::vector<RouteStop>& stops = ctx.out.route.stops;
    auto hasStop = [&](RouteStopKind kind, const std::string& zoneId) {
        for (const RouteStop& rs : stops) {
            if (rs.kind == kind && rs.zoneId == zoneId) return true;
        }
        return false;
    };
    auto toStopItems = [&](const std::vector<HorizonTripItem>& src, bool pickupStop) {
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
            it.stageIndex = hi.stageIndex;
            const bool retrieve = pickupStop && hi.isStagedSource;
            const bool unlockedAtArrival =
                !retrieve && (hi.preStage || hi.locked) &&
                StageTargetActiveAtArrival(&ctx.level, ctx.save, hi.questId, hi.stageIndex,
                                           hi.dropoffZoneId, hi.cargoId);
            it.isPreStage = !retrieve && hi.preStage && !unlockedAtArrival;
            it.isLocked = !retrieve && hi.locked && !unlockedAtArrival;
            it.action = retrieve ? RouteItemAction::RetrieveAndPack
                                 : ((it.isPreStage || it.isLocked) ? RouteItemAction::StageNearby
                                                                   : RouteItemAction::Deliver);
            it.note = retrieve ? "Retrieve & pack"
                               : ((hi.isCraftInput && !hi.note.empty())
                                      ? hi.note
                                      : RouteItemActionLabel(it.action));
            out.push_back(std::move(it));
        }
        return out;
    };
    auto appendStop = [&](RouteStopKind kind, const std::string& zoneId, const std::string& zoneName,
                          float x, float z, const std::vector<RouteStopItem>& items,
                          int deltaSlots, bool isCraft, bool isGateway,
                          const std::string& reason, bool tentative = false) {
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
        rs.tentative = tentative;
        rs.deltaSlots = deltaSlots;
        rs.items = items;
        rs.reason = reason;
        bool allStageNearby = !rs.items.empty();
        bool allRetrieve = !rs.items.empty();
        bool anyDeliver = false;
        std::string detail;
        for (size_t k = 0; k < rs.items.size(); ++k) {
            if (k) detail += " + ";
            detail += rs.items[k].cargoName + " x" + std::to_string(rs.items[k].count);
            if (rs.items[k].hasLogs) detail += " [log]";
            else detail += " [" + std::to_string(rs.items[k].slots) + "s]";
            if (rs.items[k].action != RouteItemAction::Deliver) {
                detail += " · ";
                detail += RouteItemActionLabel(rs.items[k].action);
            }
            allStageNearby = allStageNearby && rs.items[k].action == RouteItemAction::StageNearby;
            allRetrieve = allRetrieve && rs.items[k].action == RouteItemAction::RetrieveAndPack;
            anyDeliver = anyDeliver || rs.items[k].action == RouteItemAction::Deliver;
        }
        (void)anyDeliver;
        if (!detail.empty()) rs.detail = detail;
        if (kind == RouteStopKind::Pickup) {
            rs.headline = isCraft ? ("CRAFT @ " + zoneName)
                                  : (std::string(allRetrieve ? "RETRIEVE & PACK @ "
                                                             : "PICK UP @ ") +
                                     zoneName);
        } else if (kind == RouteStopKind::Accept) {
            rs.headline = "ACCEPT @ " + zoneName;
        } else if (kind == RouteStopKind::Visit) {
            rs.headline = std::string(isGateway ? "GATEWAY @ " : "VISIT @ ") + zoneName;
        } else if (isCraft) {
            rs.headline = "CRAFT @ " + zoneName;
        } else if (allStageNearby) {
            rs.headline = "STAGE NEARBY @ " + zoneName;
        } else {
            rs.headline = "DROP @ " + zoneName;
        }
        stops.push_back(std::move(rs));
    };
    // Materialize the trip's pickup before its drops (only when the trip does not
    // already carry an explicit hub pickup stop).
    const bool tripCarriesHubStop = std::any_of(
        trip.stops.begin(), trip.stops.end(),
        [&](const HorizonTripStop& hs) {
            return hs.kind == RouteStopKind::Pickup && hs.zoneId == trip.hubZoneId;
        });
    if (!trip.hubZoneId.empty() && !tripCarriesHubStop) {
        appendStop(RouteStopKind::Pickup, trip.hubZoneId, trip.hubZoneName,
                   trip.pickupX, trip.pickupZ, toStopItems(trip.load, true),
                   trip.loadSlots, false, false, "Load bulk haul", trip.tentative);
    }
    auto slotsOf = [](const std::vector<RouteStopItem>& items) {
        int total = 0;
        for (const RouteStopItem& it : items) total += std::max(0, it.slots);
        return total;
    };
    for (const HorizonTripStop& hs : trip.stops) {
        if (!hs.mapId.empty() && hs.mapId != ctx.level.id) continue;
        const std::vector<RouteStopItem> items =
            toStopItems(hs.items, hs.kind == RouteStopKind::Pickup);
        const int stopSlots = hs.kind == RouteStopKind::Pickup ? slotsOf(items) : -slotsOf(items);
        appendStop(hs.kind, hs.zoneId, hs.zoneName, hs.x, hs.z, items, stopSlots, hs.isCraft,
                   hs.isGateway, hs.reason, hs.tentative);
    }
    float px = ctx.gs.valid ? ctx.gs.position.x : trip.pickupX;
    float pz = ctx.gs.valid ? ctx.gs.position.z : trip.pickupZ;
    for (size_t k = 0; k < stops.size(); ++k) {
        stops[k].stepNumber = static_cast<int>(k) + 1;
        stops[k].distFromPrev = Dist2D(stops[k].x - px, stops[k].z - pz);
        px = stops[k].x;
        pz = stops[k].z;
    }
    ctx.out.route.active = !ctx.out.route.stops.empty();
}

void ApplyCampaignMissionPlanToOutput(LogisticsBuildContext& ctx) {
    if (ctx.routeMode != RouteMode::Mission) return;
    if (ctx.out.onboardHold || !ctx.out.route.stops.empty()) return;
    const CampaignHorizonPlan& camp = ctx.out.campaign;
    if (!camp.valid || camp.mode != RouteMode::Mission || camp.trips.empty()) return;
    const HorizonTrip* trip = nullptr;
    for (const HorizonTrip& t : camp.trips) {
        if (t.stops.empty()) continue;
        bool onCurrentMap = false;
        for (const HorizonTripStop& hs : t.stops) {
            if (hs.mapId.empty() || hs.mapId == ctx.level.id) {
                onCurrentMap = true;
                break;
            }
        }
        if (onCurrentMap) {
            trip = &t;
            break;
        }
    }
    if (trip == nullptr) return;

    LoadPlan lp;
    lp.valid = true;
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
    for (const HorizonTripStop& hs : trip->stops) {
        if (!hs.mapId.empty() && hs.mapId != ctx.level.id) continue;
        if (hs.kind != RouteStopKind::Pickup) continue;
        lp.zoneId = hs.zoneId;
        lp.zoneName = hs.zoneName;
        lp.zoneX = hs.x;
        lp.zoneZ = hs.z;
        if (ctx.gs.valid) {
            lp.dist = Dist2D(hs.x - ctx.gs.position.x, hs.z - ctx.gs.position.z);
        }
        break;
    }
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
        LoadPlanAllocation* alloc = nullptr;
        for (LoadPlanAllocation& cur : item->allocations) {
            if (cur.questId == it.questId && cur.dropoffZoneId == it.dropoffZoneId &&
                cur.dropoffZoneName == it.dropoffZoneName) {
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
            a.isTracked = it.tracked;
            a.isPreStage = it.preStage;
            a.isLocked = it.locked;
            a.action = (it.preStage || it.locked) ? RouteItemAction::StageNearby
                                                  : RouteItemAction::Deliver;
            a.stageLabel = std::string("Deliver · Stg ") + std::to_string(it.stageIndex + 1);
            a.tripKey = it.questId + "\n" + it.cargoId;
            item->allocations.push_back(std::move(a));
            alloc = &item->allocations.back();
        }
        alloc->count += it.count;
        alloc->slots += it.slots;
        if (alloc->roadMeters <= 0.0f) {
            float dx = 0.0f, dz = 0.0f;
            const LevelInfo* useLv = (it.dropoffMapId == ctx.level.id) ? &ctx.level : nullptr;
            for (const auto& lv : ctx.siblings) {
                if (lv.id == it.dropoffMapId) {
                    useLv = &lv;
                    break;
                }
            }
            const Zone* z = useLv ? useLv->FindZone(it.dropoffZoneId) : nullptr;
            if (z != nullptr) {
                dx = z->x - lp.zoneX;
                dz = z->z - lp.zoneZ;
                alloc->roadMeters = Dist2D(dx, dz);
            }
        }
    }
    ctx.out.loadPlan = std::move(lp);
    MaterializeCampaignTripStops(ctx, *trip);
    ctx.campaignRouteAuthoritative = true;
}
} // namespace logistics_detail