// SPDX-License-Identifier: MIT
// Spatial quest & cargo logistics orchestrator, per-frame spatial refresh, minimal frame-1
// builder, and coalescing AsyncLogisticsQueue worker.
#include "logistics/internal.h"
#include "copilot_advisors.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using namespace logistics_detail;

// Normalizes a SnowRunner phased-building tag, quest ID, or zone ID into an uppercase stem
// by stripping only structural type suffixes (_TSK, _OBJ, _CNT, _ZONE, _MODEL, _PHASE, etc.).
// Never strips numeric or A/B/C/D identifiers so multi-bridge maps (e.g. FIX_BRIDGE_01..05 or
// RU_04_04_TSK_BRIDGE_A vs _B) never collide.
std::string NormalizePhasedStem(std::string_view raw) {
    std::string s = UpperAscii(raw);
    for (char& ch : s) {
        if (ch == '-' || ch == ' ') ch = '_';
    }
    while (!s.empty() && s.front() == '_') s.erase(s.begin());
    while (!s.empty() && s.back() == '_') s.pop_back();

    static constexpr std::string_view kSuffixes[] = {
        "_DELIVERY", "_BUILDING", "_BUILDINGS", "_STATES", "_STATE", "_PHASES", "_PHASE",
        "_MODELS",   "_MODEL",    "_ZONE",      "_BUILD",  "_TSK",   "_OBJ",    "_CNT",
    };
    bool stripped = true;
    while (stripped && s.size() > 4) {
        stripped = false;
        for (const std::string_view suf : kSuffixes) {
            if (s.size() > suf.size() + 3 && s.ends_with(suf)) {
                s.resize(s.size() - suf.size());
                while (!s.empty() && s.back() == '_') s.pop_back();
                stripped = true;
                break;
            }
        }
    }
    return s;
}

inline void HashCombine(uint64_t& h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
}

inline void HashString(uint64_t& h, const std::string& s) {
    uint64_t sh = 14695981039346656037ULL;
    for (unsigned char c : s) {
        sh ^= c;
        sh *= 1099511628211ULL;
    }
    HashCombine(h, sh);
}

}  // namespace

float RelativeBearingRad(const GameState& gs, const Config& cfg, float dx, float dz) {
    return HeadingFrame::From(gs, cfg).BearingRad(dx, dz);
}

std::vector<StagedCargoRecord> ReconcileStagedCargo(
    const SaveState& save, const LevelInfo& level, const StringTable& strings,
    const std::vector<LevelInfo>& siblings) {
    std::map<std::string, StagedCargoRecord> byKey;
    auto resolveLevel = [&](const std::string& mapId) -> const LevelInfo* {
        if (mapId.empty() || mapId == level.id) return &level;
        for (const LevelInfo& sib : siblings) {
            if (sib.id == mapId) return &sib;
        }
        return nullptr;
    };
    for (const StagedCargoEvidence& ev : save.stagedCargoEvidence) {
        if (ev.cargoId.empty()) continue;
        const std::string mapId = ev.mapId.empty() ? level.id : ev.mapId;
        const LevelInfo* lv = resolveLevel(mapId);
        const Zone* zone = lv ? lv->FindZone(ev.locationId) : nullptr;
        bool locationResolved = (zone != nullptr);
        if (!locationResolved && lv != nullptr && (ev.x != 0.0f || ev.z != 0.0f)) {
            float bestDist = 120.0f;
            const Zone* bestZone = nullptr;
            for (const Zone& z : lv->zones) {
                const float d = std::hypot(z.x - ev.x, z.z - ev.z);
                if (d <= bestDist) {
                    bestDist = d;
                    bestZone = &z;
                }
            }
            if (bestZone != nullptr) {
                zone = bestZone;
                locationResolved = true;
            }
        }
        StagedCargoRecord rec;
        rec.mapId = mapId;
        rec.locationId = zone ? zone->name : ev.locationId;
        rec.locationName = zone ? strings.ZoneName(*zone) : PrettifyName(ev.locationId);
        rec.cargoId = ev.cargoId;
        rec.cargoName = strings.CargoName(ev.cargoId);
        rec.quantity = std::max(0, ev.quantity);
        rec.x = zone ? zone->x : ev.x;
        rec.z = zone ? zone->z : ev.z;
        rec.reachable = locationResolved && ev.reachable;
        rec.unloadReloadFeasible = ev.unloadReloadFeasible;
        rec.recoverable = ev.recoverable;
        rec.userConfirmed = ev.userConfirmed;
        rec.uncertain = !ev.userConfirmed;
        // Confirmed evidence survives unrelated save revision changes; explicit clear, a
        // vanished level/location, or a contradiction invalidates it. Unconfirmed world
        // observations still age out with the save snapshot.
        rec.stale = ev.cleared || lv == nullptr || rec.locationId.empty() ||
                    (!locationResolved && ev.x == 0.0f && ev.z == 0.0f) ||
                    (!ev.userConfirmed && ev.evidenceRevision != 0 && save.revision != 0 &&
                     ev.evidenceRevision < save.revision);
        rec.evidenceRevision = ev.evidenceRevision;
        rec.lotId = ev.lotId.empty()
                        ? (mapId + "|" + rec.locationId + "|" + rec.cargoId)
                        : ev.lotId;
        const std::string key =
            mapId + "|" + rec.locationId + "|" + rec.cargoId + "|" + rec.lotId;
        auto it = byKey.find(key);
        if (it == byKey.end()) {
            byKey.emplace(key, std::move(rec));
            continue;
        }
        StagedCargoRecord& ex = it->second;
        if (rec.userConfirmed && !ex.userConfirmed) {
            ex = std::move(rec);
            ex.reserved = 0;
        } else if (!rec.userConfirmed && ex.userConfirmed) {
            if (rec.stale && rec.evidenceRevision >= ex.evidenceRevision) {
                // Explicit cleared/re-observed disappearance invalidates the confirmation.
                ex.stale = true;
                ex.uncertain = true;
                ex.quantity = 0;
            } else if (rec.evidenceRevision > ex.evidenceRevision &&
                       (rec.reachable != ex.reachable ||
                        rec.unloadReloadFeasible != ex.unloadReloadFeasible ||
                        rec.recoverable != ex.recoverable ||
                        rec.quantity != ex.quantity)) {
                ex.uncertain = true;
            }
        } else if (rec.userConfirmed == ex.userConfirmed) {
            if (rec.evidenceRevision > ex.evidenceRevision) {
                ex = std::move(rec);
                ex.reserved = 0;
            } else if (rec.evidenceRevision == ex.evidenceRevision) {
                const bool sameFacts = rec.quantity == ex.quantity &&
                                       rec.reachable == ex.reachable &&
                                       rec.unloadReloadFeasible == ex.unloadReloadFeasible &&
                                       rec.recoverable == ex.recoverable &&
                                       rec.stale == ex.stale;
                if (!sameFacts) {
                    // Never OR feasibility flags across conflicting same-revision records.
                    ex.quantity = std::min(ex.quantity, rec.quantity);
                    ex.reachable = ex.reachable && rec.reachable;
                    ex.unloadReloadFeasible =
                        ex.unloadReloadFeasible && rec.unloadReloadFeasible;
                    ex.recoverable = ex.recoverable && rec.recoverable;
                    ex.uncertain = true;
                    ex.stale = ex.stale || rec.stale;
                }
            }
        }
    }
    // Observed loose world cargo near a known zone is surfaced as an uncertain staged match
    // for confirmation. It never becomes usable stock automatically (a loose pallet is not
    // assumed recoverable and has no established unload/reload method).
    if (save.worldCargoPositionsValid) {
        for (const auto& [cid, pts] : save.worldCargoPositions) {
            if (cid.empty() || pts.empty()) continue;
            std::map<std::string, int> countsByZone;
            for (const Vec3& p : pts) {
                const Zone* bestZone = nullptr;
                float bestDist = 120.0f;
                for (const Zone& z : level.zones) {
                    const float d = std::hypot(z.x - p.x, z.z - p.z);
                    if (d <= bestDist) {
                        bestDist = d;
                        bestZone = &z;
                    }
                }
                if (bestZone != nullptr) ++countsByZone[bestZone->name];
            }
            const int trunksPerLoad = std::max(1, logistics_detail::LogTrunksPerLoadFor(cid));
            for (const auto& [zoneName, rawCount] : countsByZone) {
                const int units = rawCount / trunksPerLoad;
                if (units <= 0) continue;
                const std::string key = level.id + "|" + zoneName + "|" + cid;
                if (byKey.find(key) != byKey.end()) continue;  // explicit evidence wins
                const Zone* z = level.FindZone(zoneName);
                StagedCargoRecord rec;
                rec.mapId = level.id;
                rec.locationId = zoneName;
                rec.locationName = strings.ZoneName(*z);
                rec.cargoId = cid;
                rec.cargoName = strings.CargoName(cid);
                rec.quantity = units;
                rec.x = z->x;
                rec.z = z->z;
                rec.reachable = true;
                rec.unloadReloadFeasible = false;
                rec.recoverable = false;
                rec.userConfirmed = false;
                rec.uncertain = true;
                rec.stale = false;
                rec.evidenceRevision = save.revision;
                byKey.emplace(key, std::move(rec));
            }
        }
    }
    std::vector<StagedCargoRecord> out;
    out.reserve(byKey.size());
    for (auto& [_, rec] : byKey) out.push_back(std::move(rec));
    return out;
}

bool UpsertStagedCargoEvidence(std::vector<StagedCargoEvidence>& evidence,
                               StagedCargoEvidence incoming) {
    if (incoming.cargoId.empty()) return false;
    incoming.quantity = std::max(0, incoming.quantity);
    if (incoming.quantity <= 0) incoming.cleared = true;
    if (incoming.lotId.empty()) {
        incoming.lotId =
            incoming.mapId + "|" + incoming.locationId + "|" + incoming.cargoId;
    }
    for (StagedCargoEvidence& ex : evidence) {
        if (ex.lotId.empty()) {
            ex.lotId = ex.mapId + "|" + ex.locationId + "|" + ex.cargoId;
        }
        if (ex.lotId != incoming.lotId) continue;
        if (ex.mapId == incoming.mapId && ex.locationId == incoming.locationId &&
            ex.cargoId == incoming.cargoId) {
            ex = incoming;
            return true;
        }
        if (!ex.cleared) {
            ex.cleared = true;
            ex.evidenceRevision =
                std::max(ex.evidenceRevision, incoming.evidenceRevision);
        }
    }
    evidence.push_back(std::move(incoming));
    return true;
}

bool RecordStagedCargoRetrieval(std::vector<StagedCargoEvidence>& evidence,
                                std::unordered_map<std::string, CarriedCargo>& carriedCargos,
                                const std::string& mapId, const std::string& locationId,
                                const std::string& cargoId, int quantity, uint64_t revision) {
    if (quantity <= 0 || cargoId.empty()) return false;
    int remaining = quantity;
    for (StagedCargoEvidence& ev : evidence) {
        if (remaining <= 0) break;
        if (ev.mapId != mapId || ev.locationId != locationId || ev.cargoId != cargoId) continue;
        if (ev.cleared || ev.quantity <= 0) continue;
        const int take = std::min(ev.quantity, remaining);
        ev.quantity -= take;
        remaining -= take;
        ev.evidenceRevision = revision;
        if (ev.quantity <= 0) ev.cleared = true;
    }
    const int taken = quantity - remaining;
    if (taken <= 0) return false;
    CarriedCargo& cc = carriedCargos[cargoId];
    if (cc.cargoId.empty()) cc.cargoId = cargoId;
    cc.packedCount += taken;
    return true;
}

bool ReserveStagedCargo(std::vector<StagedCargoRecord>& records, const std::string& mapId,
                        const std::string& locationId, const std::string& cargoId,
                        int quantity) {
    if (quantity <= 0) return false;
    int available = 0;
    for (const StagedCargoRecord& rec : records) {
        if (rec.mapId != mapId || rec.locationId != locationId || rec.cargoId != cargoId) continue;
        if (!rec.Usable()) continue;
        available += rec.Available();
    }
    if (available < quantity) return false;
    int remaining = quantity;
    for (StagedCargoRecord& rec : records) {
        if (remaining <= 0) break;
        if (rec.mapId != mapId || rec.locationId != locationId || rec.cargoId != cargoId) continue;
        if (!rec.Usable()) continue;
        const int take = std::min(remaining, rec.Available());
        if (take <= 0) continue;
        rec.reserved += take;
        remaining -= take;
    }
    return remaining <= 0;
}

void ReleaseStagedReservations(std::vector<StagedCargoRecord>& records) {
    for (StagedCargoRecord& rec : records) rec.reserved = 0;
}

bool StageTargetActiveAtArrival(const LevelInfo* level, const SaveState& save,
                                const std::string& questId, int stageIndex,
                                const std::string& stopZoneId, const std::string& cargoId) {
    if (questId.empty() || stageIndex < 0 || level == nullptr) return false;
    if (save.HasFinishedQuest(questId)) return false;
    const Quest* q = level->FindQuest(questId);
    if (q == nullptr || q->stages.empty() ||
        static_cast<size_t>(stageIndex) >= q->stages.size()) {
        return false;
    }
    auto cargoMatches = [&](const std::string& needCargo) {
        return cargoId.empty() || needCargo.empty() || needCargo == cargoId;
    };
    auto zoneMatches = [&](const std::string& needZone) {
        return stopZoneId.empty() || needZone.empty() || needZone == stopZoneId;
    };
    const ObjectiveState* activeObj = nullptr;
    for (const ObjectiveState& obj : save.active) {
        if (obj.finished) continue;
        if (obj.id == questId ||
            SaveState::EqualsIgnoreCaseAscii(obj.id, questId)) {
            activeObj = &obj;
            break;
        }
    }
    const QuestStage& stage = q->stages[static_cast<size_t>(stageIndex)];
    if (activeObj != nullptr) {
        int curStage = -1;
        if (activeObj->stageIndex >= 0) {
            curStage = activeObj->stageIndex;
        } else {
            curStage = MatchStage(*q, activeObj->zones, activeObj);
        }
        if (curStage != stageIndex) return false;
        if (!activeObj->cargos.empty()) {
            for (const CargoNeed& cn : activeObj->cargos) {
                if (cn.cargo.empty() || cn.cur >= cn.aim) continue;
                if (!cargoMatches(cn.cargo)) continue;
                if (!cn.zone.empty() && !stopZoneId.empty() && cn.zone != stopZoneId) continue;
                return true;
            }
            return false;
        }
        for (const StageDelivery& sd : stage.deliveries) {
            if (sd.count <= 0 || !cargoMatches(sd.cargo) || !zoneMatches(sd.zone)) continue;
            return true;
        }
        return false;
    }
    if (logistics_detail::QuestBlocked(*q, save)) return false;
    if (stageIndex != 0) return false;
    if (!cargoId.empty() || !stopZoneId.empty()) {
        for (const StageDelivery& sd : stage.deliveries) {
            if (sd.count <= 0 || !cargoMatches(sd.cargo) || !zoneMatches(sd.zone)) continue;
            return true;
        }
        return false;
    }
    return true;
}

void RecheckRouteStopArrivalFlags(RouteStop& stop, const LevelInfo* level, const SaveState& save) {
    for (RouteStopItem& it : stop.items) {
        if (it.cargoId.empty()) continue;
        if (it.isPreStage || it.isLocked || it.action == RouteItemAction::StageNearby) {
            if (StageTargetActiveAtArrival(level, save, it.questId, it.stageIndex, stop.zoneId,
                                           it.cargoId)) {
                it.isPreStage = false;
                it.isLocked = false;
                it.action = RouteItemAction::Deliver;
            } else {
                it.action = RouteItemAction::StageNearby;
            }
        } else if (it.action != RouteItemAction::RetrieveAndPack) {
            it.action = RouteItemAction::Deliver;
        }
    }
}

uint64_t ComputePartialClearedBlockerMask(const LevelInfo& level, const SaveState& save) {
    if (!level.roadGrid || !level.roadGrid->loaded()) return 0ULL;
    const auto& blockers = level.roadGrid->blockers();
    if (blockers.empty() || (save.active.empty() && save.livePhasedBuildings.empty())) return 0ULL;

    // Collect positively built 3D phased-building tags (bridges, rockslides, pipelines) from
    // SnowRunner's live ModelsPhaseBuildingManager[4] dictionary.
    std::unordered_set<std::string> builtPhasedUpper;
    std::unordered_set<std::string> builtPhasedStems;
    if (!save.livePhasedBuildings.empty()) {
        const std::string levelIdUpper = UpperAscii(level.id);
        for (const auto& [rawTag, rawState] : save.livePhasedBuildings) {
            if (rawTag.empty() || !IsPhasedBuildingStateBuilt(rawState)) continue;
            std::string_view tagView = rawTag;
            // Handle optional level-qualified tags ("level_us_01_01 || TAG", "level_us_01_01/TAG",
            // or "level_us_01_01__TAG") and ignore tags explicitly scoped to another map.
            auto stripLevelPrefix = [&](std::string_view sep) -> bool {
                const size_t pos = tagView.find(sep);
                if (pos == std::string_view::npos) return true;
                const std::string pref = UpperAscii(tagView.substr(0, pos));
                if (pref.starts_with("LEVEL_") && !levelIdUpper.empty() && pref != levelIdUpper) {
                    return false;
                }
                tagView.remove_prefix(pos + sep.size());
                return true;
            };
            if (!stripLevelPrefix(" || ")) continue;
            if (!stripLevelPrefix("__")) continue;
            if (!stripLevelPrefix("/")) continue;
            while (!tagView.empty() && tagView.front() == ' ') tagView.remove_prefix(1);
            while (!tagView.empty() && tagView.back() == ' ') tagView.remove_suffix(1);
            if (tagView.empty()) continue;

            const std::string up = UpperAscii(tagView);
            builtPhasedUpper.insert(up);
            const std::string stem = NormalizePhasedStem(up);
            if (!stem.empty()) builtPhasedStems.insert(stem);
        }
    }

    auto matchesBuiltPhased = [&](const std::string& candidate) -> bool {
        if (candidate.empty() || builtPhasedUpper.empty()) return false;
        const std::string up = UpperAscii(candidate);
        if (builtPhasedUpper.count(up) != 0) return true;
        const std::string stem = NormalizePhasedStem(up);
        return !stem.empty() && builtPhasedStems.count(stem) != 0;
    };

    std::unordered_map<std::string, const ObjectiveState*> activeByLower;
    for (const ObjectiveState& o : save.active) {
        activeByLower.emplace(LowerAscii(o.id), &o);
    }

    uint64_t mask = 0ULL;
    const size_t limit = std::min<size_t>(blockers.size(), 64);
    for (size_t i = 0; i < limit; ++i) {
        const RoadBlocker& rb = blockers[i];

        // Case 0a: Live 3D phased-building tag directly matches this blocker's quest ID or stem.
        if (matchesBuiltPhased(rb.questId)) {
            mask |= (1ULL << i);
            continue;
        }

        const Quest* q = level.FindQuest(rb.questId);

        // Locate the zone on this level closest to this physical blocker that belongs to `q`.
        std::string matchedZone;
        if (q) {
            float bestZoneDist = std::max(rb.radius + 45.0f, 80.0f);
            for (size_t si = 0; si < q->stages.size(); ++si) {
                const QuestStage& st = q->stages[si];
                auto testZone = [&](const std::string& zid) {
                    if (zid.empty()) return;
                    const Zone* z = level.FindZone(zid);
                    if (!z) return;
                    const float d = Dist2D(z->x - rb.x, z->z - rb.z);
                    if (d <= bestZoneDist) {
                        bestZoneDist = d;
                        matchedZone = zid;
                    }
                };
                for (const std::string& zid : st.zones) testZone(zid);
                for (const StageDelivery& sd : st.deliveries) {
                    if (sd.map.empty() || sd.map == level.id) testZone(sd.zone);
                }
            }
        }

        // Case 0b: Live 3D phased-building tag matches this blocker's physical delivery zone
        // (e.g. tag "US_01_01_BROKEN_BRIDGE" for quest "US_01_01_BUILD_A_BRIDGE_OBJ").
        if (matchesBuiltPhased(matchedZone)) {
            mask |= (1ULL << i);
            continue;
        }

        const auto ait = activeByLower.find(LowerAscii(rb.questId));
        if (ait == activeByLower.end()) continue;
        const ObjectiveState& act = *ait->second;
        if (act.finished) {
            mask |= (1ULL << i);
            continue;
        }

        if (!q || matchedZone.empty()) continue;

        int maxStageOfZone = -1;
        for (size_t si = 0; si < q->stages.size(); ++si) {
            const QuestStage& st = q->stages[si];
            bool inStage = false;
            for (const std::string& zid : st.zones) {
                if (zid == matchedZone) {
                    inStage = true;
                    break;
                }
            }
            if (!inStage) {
                for (const StageDelivery& sd : st.deliveries) {
                    if ((sd.map.empty() || sd.map == level.id) && sd.zone == matchedZone) {
                        inStage = true;
                        break;
                    }
                }
            }
            if (inStage) maxStageOfZone = static_cast<int>(si);
        }

        // Case 1: Multi-stage bridge quest where this bridge belonged only to an already-completed stage.
        if (act.stageIndex > 0 && maxStageOfZone >= 0 && maxStageOfZone < act.stageIndex) {
            mask |= (1ULL << i);
            continue;
        }

        // Case 2: Multi-bridge stage where all deliveries at this specific bridge zone are done.
        bool sawZoneDelivery = false;
        bool allZoneDeliveriesDone = true;
        for (const CargoNeed& cn : act.cargos) {
            if (!cn.map.empty() && cn.map != level.id) continue;
            if (cn.zone != matchedZone) continue;
            sawZoneDelivery = true;
            if (cn.cur < cn.aim) {
                allZoneDeliveriesDone = false;
                break;
            }
        }
        if (sawZoneDelivery && allZoneDeliveriesDone) {
            mask |= (1ULL << i);
        }
    }
    return mask;
}

MapLogistics BuildMapLogistics(const LevelInfo& level, const GameState& gs, const SaveState& save,
                               const Config& cfg, const StringTable& strings,
                               const std::vector<LevelInfo>& siblings,
                               const RoutePlannerState* planner,
                               const std::vector<WorldVehicleEntry>* worldVehicles,
                               const std::vector<WorldVehicleEntry>* regionVehicles) {
    MapLogistics out;

    thread_local RoadRouteCache s_routeCache;
    const bool haveRoadGrid = (level.roadGrid && level.roadGrid->loaded());
    if (haveRoadGrid) {
        s_routeCache.SetLevel(level.id);
    }
    const uint64_t extraClearedMask =
        haveRoadGrid ? ComputePartialClearedBlockerMask(level, save) : 0ULL;
    const uint64_t levelClearedMask =
        haveRoadGrid ? level.roadGrid->ComputeClearedMask(&save.finished, extraClearedMask) : 0ULL;
    out.clearedBlockerMask = extraClearedMask;
    if (haveRoadGrid) {
        const BlockerMasks bm = level.roadGrid->MasksFromCleared(levelClearedMask, true);
        out.activeBlockerMask = bm.activeMask;
        out.builtBlockerMask = bm.builtMask;
    }

    LogisticsBuildContext ctx(level, gs, save, cfg, strings, siblings, planner, worldVehicles,
                              regionVehicles, haveRoadGrid ? &s_routeCache : nullptr, haveRoadGrid,
                              extraClearedMask, levelClearedMask, out);
    TravelCostService travelCost(haveRoadGrid ? level.roadGrid.get() : nullptr,
                                 haveRoadGrid ? &s_routeCache : nullptr, levelClearedMask, gs,
                                 level.id);
    ctx.travelCost = &travelCost;

    // 5-stage logistics pipeline:
    //   1. Supply, dynamic unlocks, gateways, vehicles & memoized regional demand
    //   2. Onboard cargo ledger (packed/loose/yard-stock filter)
    //   3. Tracked mission resolution + rig capacity/budget accounting
    //   4. Route corridor, open jobs, proximity alerts, demand manifest & quick wins
    //   5. Precedence-constrained multi-stop route optimization & after-drop preview
    auto nowMs = []() {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    const double tStart = nowMs();
    BuildSupplyAndRegionIndex(ctx);
    const double tSupply = nowMs();
    BuildOnboardLedger(ctx);
    SolveTrackedMission(ctx);
    ComputeRigCapacityAndBudget(ctx);
    const double tTracked = nowMs();
    BuildCampaignHorizon(ctx);
    const double tCampaign = nowMs();
    EvaluateOpportunities(ctx);
    const double tOpportunities = nowMs();
    OptimizeRoutePlan(ctx);
    const double tRoute = nowMs();
    BuildAfterDropPreview(ctx);
    const double tAfterDrop = nowMs();

    out.progression = BuildMapProgression(level, gs, save, strings, siblings, worldVehicles);
    const double tEnd = nowMs();
    out.timings.supplyMs = tSupply - tStart;
    out.timings.onboardTrackedMs = tTracked - tSupply;
    out.timings.campaignMs = tCampaign - tTracked;
    out.timings.opportunitiesMs = tOpportunities - tCampaign;
    out.timings.routeMs = tRoute - tOpportunities;
    out.timings.afterDropMs = tAfterDrop - tRoute;
    out.timings.progressionMs = tEnd - tAfterDrop;
    out.timings.totalMs = tEnd - tStart;
    return out;
}

void RefreshLogisticsSpatial(MapLogistics& logi, const GameState& gs, const Config& cfg) {
    if (!gs.valid) return;
    const float px = gs.position.x;
    const float pz = gs.position.z;
    const HeadingFrame heading = HeadingFrame::From(gs, cfg);

    if (logi.tracked.hasTargetZone) {
        const float dx = logi.tracked.targetX - px;
        const float dz = logi.tracked.targetZ - pz;
        logi.tracked.targetDist = Dist2D(dx, dz);
        logi.tracked.targetRelAngle = heading.BearingRad(dx, dz);
    }
    for (TrackedCargoRow& row : logi.tracked.cargoRows) {
        if (row.hasLocalSource) {
            const float dx = row.sourceX - px;
            const float dz = row.sourceZ - pz;
            row.sourceDist = Dist2D(dx, dz);
            row.sourceRelAngle = heading.BearingRad(dx, dz);
        }
        if (row.hasGateway) {
            const float dx = row.gatewayX - px;
            const float dz = row.gatewayZ - pz;
            row.gatewayDist = Dist2D(dx, dz);
            row.gatewayRelAngle = heading.BearingRad(dx, dz);
        }
    }
    if (logi.hasSameCargoSource) {
        logi.sameCargoSourceDist =
            Dist2D(logi.sameCargoSourceX - px, logi.sameCargoSourceZ - pz);
    }
    for (OpenPin& p : logi.pins) {
        const float dx = p.x - px;
        const float dz = p.z - pz;
        p.dist = Dist2D(dx, dz);
        p.relAngleRad = heading.BearingRad(dx, dz);
    }
    for (OpenPin& p : logi.nearbyItems) {
        const float dx = p.x - px;
        const float dz = p.z - pz;
        p.dist = Dist2D(dx, dz);
        p.relAngleRad = heading.BearingRad(dx, dz);
    }
    if (logi.warehouseAlert.active) {
        const float dx = logi.warehouseAlert.x - px;
        const float dz = logi.warehouseAlert.z - pz;
        logi.warehouseAlert.dist = Dist2D(dx, dz);
        logi.warehouseAlert.relAngle = heading.BearingRad(dx, dz);
        if (logi.warehouseAlert.dist > cfg.warehouseAlertMeters * 1.15f) {
            logi.warehouseAlert.active = false;
        } else {
            for (WarehouseMatchJob& m : logi.warehouseAlert.matches) {
                const float mdx = m.dropoffX - px;
                const float mdz = m.dropoffZ - pz;
                m.dropoffDist = Dist2D(mdx, mdz);
                m.dropoffRelAngle = heading.BearingRad(mdx, mdz);
            }
        }
    }
    if (logi.gatewayAlert.active) {
        const float dx = logi.gatewayAlert.x - px;
        const float dz = logi.gatewayAlert.z - pz;
        logi.gatewayAlert.dist = Dist2D(dx, dz);
        logi.gatewayAlert.relAngle = heading.BearingRad(dx, dz);
        if (logi.gatewayAlert.dist > cfg.gatewayAlertMeters * 1.15f) {
            logi.gatewayAlert.active = false;
        }
    }
    if (logi.loadPlan.valid) {
        logi.loadPlan.dist = Dist2D(logi.loadPlan.zoneX - px, logi.loadPlan.zoneZ - pz);
        if (logi.loadPlan.hasTrailerPos) {
            logi.loadPlan.trailerDist =
                Dist2D(logi.loadPlan.trailerX - px, logi.loadPlan.trailerZ - pz);
        }
    }
    for (CargoDemandRow& cr : logi.cargoDemand) {
        if (cr.hasLocalSource) {
            cr.sourceDist = Dist2D(cr.sourceX - px, cr.sourceZ - pz);
        }
    }
    for (TripSuggestion& ts : logi.quickWins) {
        if (ts.hasPickup) {
            const float pdx = ts.pickupX - px;
            const float pdz = ts.pickupZ - pz;
            ts.pickupDist = Dist2D(pdx, pdz);
            ts.pickupRelAngle = heading.BearingRad(pdx, pdz);
        }
        const float ddx = ts.dropoffX - px;
        const float ddz = ts.dropoffZ - pz;
        ts.dropoffDist = Dist2D(ddx, ddz);
        ts.dropoffRelAngle = heading.BearingRad(ddx, ddz);
    }
    for (RouteStop& st : logi.route.stops) {
        const float dx = st.x - px;
        const float dz = st.z - pz;
        const float straight = Dist2D(dx, dz);
        st.relAngleFromPlayer = heading.BearingRad(dx, dz);
        if (straight <= 65.0f || !st.roadRouted) {
            st.distFromPlayer = straight;
        }
    }
    logi.route.isOffRoute = false;
    logi.route.offRouteMeters = 0.0f;
    logi.route.backToRouteX = 0.0f;
    logi.route.backToRouteZ = 0.0f;
    if (logi.route.active && logi.route.activeStopIndex >= 0 &&
        logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size())) {
        RouteStop& activeSt = logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)];
        if (activeSt.legPoints.size() >= 2) {
            const PolylineProximity prox =
                EvalPolylineProximity(activeSt.legPoints, px, pz, 75.0f);
            if (prox.minDistanceMeters < 1e20f) {
                if (prox.minDistanceMeters > 75.0f) {
                    logi.route.isOffRoute = true;
                    logi.route.offRouteMeters = prox.minDistanceMeters;
                    logi.route.backToRouteX = prox.nearestX;
                    logi.route.backToRouteZ = prox.nearestZ;
                    activeSt.distFromPlayer = prox.minDistanceMeters + prox.remainingMeters;
                } else if (prox.remainingMeters > 1.0f) {
                    activeSt.distFromPlayer = prox.remainingMeters;
                }
            }
        }
    }
    if (logi.hasNearestFuel) {
        const float dx = logi.nearestFuelX - px;
        const float dz = logi.nearestFuelZ - pz;
        logi.nearestFuelDist = Dist2D(dx, dz);
        logi.nearestFuelAngle = heading.BearingRad(dx, dz);
    }
    if (logi.route.active && gs.fuelValid) {
        float remainingMeters = 0.0f;
        if (logi.route.activeStopIndex >= 0 &&
            logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size())) {
            const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
            remainingMeters = std::max(0.0f, logi.route.stops[firstIdx].distFromPlayer);
            for (size_t i = firstIdx + 1; i < logi.route.stops.size(); ++i) {
                const RouteStop& cur = logi.route.stops[i];
                if (cur.completed) continue;
                const RouteStop& prev = logi.route.stops[i - 1];
                const float leg = (cur.distFromPrev > 0.0f)
                                      ? cur.distFromPrev
                                      : Dist2D(cur.x - prev.x, cur.z - prev.z);
                remainingMeters += leg;
            }
        }
        if (remainingMeters > 100.0f) {
            const bool rangeShort =
                gs.fuelRangeKm > 0.0f && gs.fuelRangeKm * 1000.0f < remainingMeters * 1.15f;
            const bool tankCritical = gs.fuelMax > 1.0f && (gs.fuelCur / gs.fuelMax) < 0.20f &&
                                      remainingMeters > 350.0f;
            logi.route.lowFuelForRoute = rangeShort || tankCritical;
        } else {
            logi.route.lowFuelForRoute = false;
        }
    }
    if (logi.hasNearbyUpgrade) {
        const float dx = logi.nearbyUpgradeX - px;
        const float dz = logi.nearbyUpgradeZ - pz;
        logi.nearbyUpgradeDist = Dist2D(dx, dz);
        logi.nearbyUpgradeAngle = heading.BearingRad(dx, dz);
    }
    if (logi.hasNearbyWatchpoint) {
        const float dx = logi.nearbyWatchpointX - px;
        const float dz = logi.nearbyWatchpointZ - pz;
        logi.nearbyWatchpointDist = Dist2D(dx, dz);
        logi.nearbyWatchpointAngle = heading.BearingRad(dx, dz);
    }
    if (logi.afterDrop.valid) {
        logi.afterDrop.dropDistMeters =
            Dist2D(logi.afterDrop.dropX - px, logi.afterDrop.dropZ - pz);
        if (logi.afterDrop.hasNextPos) {
            logi.afterDrop.nextRelAngle =
                heading.BearingRad(logi.afterDrop.nextX - px, logi.afterDrop.nextZ - pz);
        }
    }
    for (MissionBoardEntry& m : logi.progression.missions) {
        if (m.hasAnchor) {
            m.nearestDistMeters = Dist2D(m.anchorX - px, m.anchorZ - pz);
        }
    }
    for (WorldVehicleEntry& v : logi.progression.vehicles) {
        v.distMeters = Dist2D(v.x - px, v.z - pz);
    }
}

MapLogistics BuildMinimalLogistics(const LevelInfo* level, const SaveState& save,
                                   const StringTable& strings, const GameState* gs) {
    MapLogistics logi;
    if (level && level->loaded && level->roadGrid && level->roadGrid->loaded()) {
        const uint64_t partial = ComputePartialClearedBlockerMask(*level, save);
        logi.clearedBlockerMask = partial;
        const BlockerMasks bm =
            level->roadGrid->ComputeBlockerMasks(&save.finished, true, partial);
        logi.activeBlockerMask = bm.activeMask;
        logi.builtBlockerMask = bm.builtMask;
    }
    if (save.valid && !save.tracked.empty()) {
        logi.tracked.hasTracked = true;
        logi.tracked.questId = save.tracked;
        const Quest* tq = (level && level->loaded) ? level->FindQuest(save.tracked) : nullptr;
        logi.tracked.title = strings.QuestName(save.tracked, tq ? tq->name : std::string{});
        logi.tracked.kind = tq ? tq->kind : std::string{};
        logi.tracked.infraTag = tq ? tq->infraTag : std::string{};
        std::string resolvedMap = save.trackedMap;
        if (level && level->loaded && save.trackedMaps.count(level->id)) resolvedMap = level->id;
        logi.tracked.mapId = resolvedMap;
        logi.tracked.mapName = resolvedMap.empty() ? std::string{} : strings.LevelName(resolvedMap);
        logi.tracked.onCurrentMap =
            (level && level->loaded && !resolvedMap.empty() && resolvedMap == level->id);
        logi.tracked.fallbackSummary = save.trackedProgress;
    }
    if (save.cargoTelemetryValid) {
        (void)level;
        (void)gs;
        std::vector<std::pair<std::string, CarriedCargo>> filtered;
        filtered.reserve(save.carriedCargos.size());
        int totalUnits = 0;
        bool droppedAny = false;
        for (const auto& [cid, cc] : save.carriedCargos) {
            if (cc.total() <= 0) continue;
            const CarriedCargo eff = SanitizeOnboardCarriedCargo(cc);
            if (eff.total() <= 0) {
                droppedAny = true;
                continue;
            }
            if (eff.total() != cc.total()) droppedAny = true;
            totalUnits += eff.total();
            filtered.emplace_back(cid, eff);
        }
        if (!filtered.empty()) {
            logi.onboardHold = true;
            logi.onboardUnits =
                (!droppedAny && save.totalCarriedUnits > 0) ? save.totalCarriedUnits : totalUnits;
            int listed = 0;
            const int totalTypes = static_cast<int>(filtered.size());
            for (const auto& [cid, cc] : filtered) {
                const int tot = cc.total();
                if (listed > 0) logi.onboardSummary += " + ";
                logi.onboardSummary += std::to_string(tot) + " " + strings.CargoName(cid);
                if (cc.packedCount == 0 && cc.looseCount > 0) {
                    logi.onboardSummary += " (nearby)";
                } else if (cc.looseCount > 0) {
                    logi.onboardSummary += " (" + std::to_string(cc.looseCount) + " loose)";
                }
                if (++listed == 3) {
                    if (totalTypes > 3) {
                        logi.onboardSummary += " +" + std::to_string(totalTypes - 3) + " more";
                    }
                    break;
                }
            }
        }
    }
    PopulateRigCapacitySummary(logi.tracked, save, strings);
    return logi;
}

AsyncLogisticsQueue::~AsyncLogisticsQueue() { Stop(); }

void AsyncLogisticsQueue::Start() {
    std::lock_guard<std::mutex> lock(mu_);
    if (running_) return;
    stopping_ = false;
    running_ = true;
    worker_ = std::thread(&AsyncLogisticsQueue::WorkerLoop, this);
}

void AsyncLogisticsQueue::Stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!running_) return;
        stopping_ = true;
        hasPending_ = false;
        pending_ = {};
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(mu_);
    running_ = false;
    stopping_ = false;
    busy_ = false;
    idleCv_.notify_all();
}

void AsyncLogisticsQueue::Reset() {
    std::lock_guard<std::mutex> lock(mu_);
    ++resetEpoch_;
    hasPending_ = false;
    pending_ = {};
    hasSubmitted_ = false;
    lastSubmittedHash_ = 0;
    lastSubmittedLevel_.clear();
    latest_.reset();
}

uint64_t AsyncLogisticsQueue::ComputeRequestHash(const AsyncLogisticsRequest& req) {
    uint64_t h = 14695981039346656037ULL;
    if (req.level) {
        HashString(h, req.level->id);
        HashCombine(h, reinterpret_cast<uintptr_t>(req.level.get()));
        HashCombine(h, req.level->zones.size());
        HashCombine(h, req.level->quests.size());
    }
    if (req.siblings) {
        HashCombine(h, req.siblings->size());
        HashCombine(h, reinterpret_cast<uintptr_t>(req.siblings.get()));
    }
    if (req.worldVehicles) {
        HashCombine(h, req.worldVehicles->size());
        HashCombine(h, reinterpret_cast<uintptr_t>(req.worldVehicles));
    }
    if (req.regionVehicles) {
        HashCombine(h, req.regionVehicles->size());
        HashCombine(h, reinterpret_cast<uintptr_t>(req.regionVehicles.get()));
    }
    const bool planLocked = req.hasPlanner && req.planner.locked;
    HashCombine(h, req.gs.valid ? 1ULL : 0ULL);
    if (req.gs.valid && !planLocked) {
        // 18m driving cell avoids thrashing full A* logistics at speed while keeping
        // stopped / low-speed approach precision at 6m.
        const float cellSize = (req.gs.speedKmh > 8.0f) ? 18.0f : 6.0f;
        const int64_t qx = static_cast<int64_t>(std::floor(req.gs.position.x / cellSize));
        const int64_t qz = static_cast<int64_t>(std::floor(req.gs.position.z / cellSize));
        HashCombine(h, static_cast<uint64_t>(qx));
        HashCombine(h, static_cast<uint64_t>(qz));
        const int fuelBucket =
            req.gs.fuelValid ? static_cast<int>(std::floor(req.gs.fuelCur / 5.0f)) : -1;
        HashCombine(h, static_cast<uint64_t>(fuelBucket));
        // Only incorporate coarse 30-deg heading when using the forward-heading corridor fallback.
        if (!req.save || (req.save->tracked.empty() && req.save->waypoints.empty())) {
            const float ang = std::atan2(req.gs.forward.x, -req.gs.forward.z);
            const int sector = static_cast<int>(std::floor(ang / 0.5235987756f));
            HashCombine(h, static_cast<uint64_t>(sector));
        }
    }
    if (req.save) {
        HashCombine(h, req.save->revision);
        HashCombine(h, req.save->valid ? 1ULL : 0ULL);
        HashString(h, req.save->tracked);
        HashString(h, req.save->trackedMap);
        HashCombine(h, req.save->finished.size());
        HashCombine(h, req.save->active.size());
        HashCombine(h, req.save->waypoints.size());
        HashCombine(h, req.save->cargoTelemetryValid ? 1ULL : 0ULL);
        HashCombine(h, static_cast<uint64_t>(req.save->totalCarriedUnits));
        HashCombine(h, static_cast<uint64_t>(req.save->totalLooseUnits));
        HashCombine(h, req.save->cargoCapacityValid ? 1ULL : 0ULL);
        HashCombine(h, static_cast<uint64_t>(req.save->truckCargoCapacity));
        HashCombine(h, static_cast<uint64_t>(req.save->trailerCargoCapacity));
        HashCombine(h, req.save->trailerAttached ? 1ULL : 0ULL);
        HashCombine(h, req.save->hasLiveTrailerPtr ? 1ULL : 0ULL);
        HashString(h, req.save->attachedTrailerName);
        HashCombine(h, static_cast<uint64_t>(req.save->slotIndex));
        HashString(h, req.save->lastLevel);
        HashCombine(h, req.save->discovered.size());
        HashCombine(h, req.save->livePhasedBuildings.size());
        uint64_t pbXor = 0, pbSum = 0;
        for (const auto& [tag, st] : req.save->livePhasedBuildings) {
            uint64_t ph = 14695981039346656037ULL;
            HashString(ph, tag);
            HashString(ph, st);
            pbXor ^= ph;
            pbSum += ph;
        }
        HashCombine(h, pbXor);
        HashCombine(h, pbSum);
        // When save.revision == 0 (e.g., synthetic snapshots in unit tests), mix save address
        // and finished/carried hashes so mutations without bumping revision never falsely dedup.
        if (req.save->revision == 0) {
            HashCombine(h, reinterpret_cast<uintptr_t>(req.save.get()));
            for (const std::string& f : req.save->finished) HashString(h, f);
            HashCombine(h, req.save->worldCargoPositionsValid ? 1ULL : 0ULL);
            for (const auto& [cid, pts] : req.save->worldCargoPositions) {
                HashString(h, cid);
                HashCombine(h, pts.size());
                for (const Vec3& p : pts) {
                    HashCombine(h, static_cast<uint64_t>(std::lround(p.x)));
                    HashCombine(h, static_cast<uint64_t>(std::lround(p.z)));
                }
            }
            for (const auto& [cid, cc] : req.save->carriedCargos) {
                HashString(h, cid);
                HashCombine(h, static_cast<uint64_t>(cc.packedCount) |
                                   (static_cast<uint64_t>(cc.looseCount) << 32));
            }
        }
    }
    HashCombine(h, req.hasPlanner ? 1ULL : 0ULL);
    if (req.hasPlanner) {
        HashCombine(h, req.planner.revision);
        HashCombine(h, req.planner.locked ? 1ULL : 0ULL);
        HashCombine(h, req.planner.autoBundle ? 1ULL : 0ULL);
        HashCombine(h, req.planner.allowOverpack ? 1ULL : 0ULL);
        HashCombine(h, req.planner.slotBudgetManual ? 1ULL : 0ULL);
        HashCombine(h, static_cast<uint64_t>(req.planner.slotBudget));
        HashCombine(h, static_cast<uint64_t>(req.planner.routeMode));
        HashCombine(h, static_cast<uint64_t>(req.planner.haulScope));
        HashString(h, req.planner.bulkHubOverrideZoneId);
        HashCombine(h, req.planner.selectedKeys.size());
        HashCombine(h, req.planner.excludedKeys.size());
        HashCombine(h, req.planner.visitedPickupKeys.size());
        for (const std::string& k : req.planner.selectedKeys) HashString(h, k);
        for (const std::string& k : req.planner.excludedKeys) HashString(h, k);
        for (const std::string& k : req.planner.visitedPickupKeys) HashString(h, k);
    }
    HashCombine(h, req.cfg.showUnacceptedQuests ? 1ULL : 0ULL);
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.nearbyRadiusMeters)));
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.warehouseAlertMeters)));
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.gatewayAlertMeters)));
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.routeCorridorMeters)));
    HashCombine(h, static_cast<uint64_t>(req.cfg.routeSlotBudget));
    HashCombine(h, static_cast<uint64_t>(req.cfg.routeMode));
    HashCombine(h, static_cast<uint64_t>(req.cfg.haulScope));
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.waypointScale * 100.0f)));
    HashCombine(h, req.cfg.smoothHeading ? 1ULL : 0ULL);
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.headingOffsetDeg * 10.0f)));
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.overpackRadiusMeters * 10.0f)));
    return h;
}

bool AsyncLogisticsQueue::Submit(AsyncLogisticsRequest req, bool force) {
    if (!req.level || !req.level->loaded || !req.save || !req.strings) return false;
    const uint64_t reqHash = ComputeRequestHash(req);
    const std::string levelId = req.level->id;

    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!running_) {
            stopping_ = false;
            running_ = true;
            worker_ = std::thread(&AsyncLogisticsQueue::WorkerLoop, this);
        }
        if (!force && hasSubmitted_ && reqHash == lastSubmittedHash_ &&
            levelId == lastSubmittedLevel_) {
            ++stats_.skippedClean;
            return false;
        }
        if (hasPending_) {
            ++stats_.coalesced;
        }
        pending_ = std::move(req);
        pendingHash_ = reqHash;
        hasPending_ = true;
        hasSubmitted_ = true;
        lastSubmittedHash_ = reqHash;
        lastSubmittedLevel_ = levelId;
        ++stats_.submitted;
    }
    cv_.notify_one();
    return true;
}

std::shared_ptr<const AsyncLogisticsResult> AsyncLogisticsQueue::GetLatest(
    const std::string& levelId) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!latest_ || latest_->levelId != levelId) return nullptr;
    return latest_;
}

void AsyncLogisticsQueue::WaitIdle() {
    std::unique_lock<std::mutex> lock(mu_);
    idleCv_.wait(lock, [&]() { return !hasPending_ && !busy_; });
}

AsyncLogisticsStats AsyncLogisticsQueue::GetStats() const {
    std::lock_guard<std::mutex> lock(mu_);
    return stats_;
}

void AsyncLogisticsQueue::WorkerLoop() {
    static const std::vector<LevelInfo> kEmptySiblings;
    for (;;) {
        AsyncLogisticsRequest req;
        uint64_t reqHash = 0;
        uint64_t jobEpoch = 0;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [&]() { return stopping_ || hasPending_; });
            if (stopping_) return;
            req = std::move(pending_);
            reqHash = pendingHash_;
            hasPending_ = false;
            busy_ = true;
            jobEpoch = resetEpoch_;
        }

        const auto t0 = std::chrono::steady_clock::now();
        const std::vector<LevelInfo>& sibs = req.siblings ? *req.siblings : kEmptySiblings;
        MapLogistics built = BuildMapLogistics(
            *req.level, req.gs, *req.save, req.cfg, *req.strings, sibs,
            req.hasPlanner ? &req.planner : nullptr, req.worldVehicles,
            req.regionVehicles ? req.regionVehicles.get() : nullptr);
        CoPilotAdvisoryBundle adv =
            EvaluateCoPilotAdvisors(*req.level, req.gs, *req.save, req.cfg, *req.strings, built,
                                    req.worldVehicles, &sibs);
        const auto t1 = std::chrono::steady_clock::now();
        const uint64_t elapsedUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());

        auto res = std::make_shared<AsyncLogisticsResult>();
        res->levelId = req.level->id;
        res->requestHash = reqHash;
        res->computeUs = elapsedUs;
        res->logistics = std::move(built);
        res->advisories = std::make_shared<CoPilotAdvisoryBundle>(std::move(adv));

        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!stopping_ && jobEpoch == resetEpoch_) {
                res->generation = ++generation_;
                latest_ = std::move(res);
                ++stats_.completed;
                stats_.lastComputeUs = elapsedUs;
            }
            busy_ = false;
            if (!hasPending_) {
                idleCv_.notify_all();
            }
        }
    }
}
