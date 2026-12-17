// SPDX-License-Identifier: MIT
#include "progression.h"

#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

using json = nlohmann::json;

namespace {

float Dist2D(float dx, float dz) { return std::sqrt(dx * dx + dz * dz); }

std::string LowerAscii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        out[i] = static_cast<char>((c >= 'A' && c <= 'Z') ? (c + 32) : c);
    }
    return out;
}

uint64_t HashCombine64(uint64_t h, uint64_t v) noexcept {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h;
}

uint64_t HashString64(uint64_t h, std::string_view s) noexcept {
    uint64_t sh = 1469598103934665603ULL;
    for (unsigned char c : s) {
        sh ^= c;
        sh *= 1099511628211ULL;
    }
    return HashCombine64(h, sh);
}

uint64_t ComputeProgressionStateFingerprint(const SaveState& save) noexcept {
    uint64_t h = 1469598103934665603ULL;
    h = HashCombine64(h, save.revision);
    h = HashString64(h, save.tracked);
    h = HashCombine64(h, save.finished.size());
    h = HashCombine64(h, save.active.size());
    h = HashCombine64(h, save.discovered.size());
    h = HashCombine64(h, save.liveObjectivePositions.size());
    for (const auto& [k, pos] : save.liveObjectivePositions) {
        h = HashString64(h, k);
        h = HashCombine64(h, static_cast<uint64_t>(std::lround(pos.x * 0.25f)));
        h = HashCombine64(h, static_cast<uint64_t>(std::lround(pos.z * 0.25f)));
    }
    h = HashCombine64(h, save.liveObjectiveTruckLevels.size());
    for (const auto& [k, lvl] : save.liveObjectiveTruckLevels) {
        h = HashString64(h, k);
        h = HashString64(h, lvl);
    }
    return h;
}

bool QuestRelevantToLevel(const Quest& q, const LevelInfo& level) {
    if (q.kind != "contract") return true;
    // Regional contracts belong to `level.quests` for every map in the region; include
    // a contract on this map's board if any stage delivery/truck/visit/action/zone or
    // unlock touches this map!
    for (const QuestUnlock& u : q.unlocks) {
        if (u.map == level.id) return true;
    }
    for (const QuestStage& st : q.stages) {
        for (const StageDelivery& d : st.deliveries) {
            if (d.map.empty() || d.map == level.id) return true;
        }
        for (const StageTruck& t : st.trucks) {
            if (t.map.empty() || t.map == level.id) return true;
        }
        for (const StageTruck& r : st.repairs) {
            if (r.map.empty() || r.map == level.id) return true;
        }
        for (const StageZoneRef& v : st.visits) {
            if (v.map.empty() || v.map == level.id) return true;
        }
        for (const StageZoneRef& a : st.actions) {
            if (a.map.empty() || a.map == level.id) return true;
        }
        for (const std::string& zn : st.zones) {
            if (level.FindZone(zn) != nullptr) return true;
        }
    }
    return false;
}

int LifecycleSortOrder(MissionLifecycle lc) {
    switch (lc) {
        case MissionLifecycle::Tracked: return 0;
        case MissionLifecycle::PickedUp: return 1;
        case MissionLifecycle::ContractReady: return 2;
        case MissionLifecycle::AvailableAtGiver: return 3;
        case MissionLifecycle::Locked: return 4;
        case MissionLifecycle::Completed: return 5;
    }
    return 6;
}

}  // namespace

const char* LifecycleBadgeText(MissionLifecycle lc, bool discoveredOnMap) {
    switch (lc) {
        case MissionLifecycle::Tracked: return "TRACKED";
        case MissionLifecycle::PickedUp: return "PICKED UP";
        case MissionLifecycle::ContractReady: return "READY (MENU)";
        case MissionLifecycle::AvailableAtGiver:
            return discoveredOnMap ? "AT GIVER" : "UNDISCOVERED";
        case MissionLifecycle::Locked: return "LOCKED";
        case MissionLifecycle::Completed: return "DONE";
    }
    return "OPEN";
}

MapProgressionSummary BuildMapProgression(const LevelInfo& level, const GameState& gs,
                                          const SaveState& save, const StringTable& strings,
                                          const std::vector<LevelInfo>& siblings,
                                          const std::vector<WorldVehicleEntry>* rawVehicles) {
    struct CachedMissionAnchors {
        std::vector<std::pair<float, float>> points;
    };
    struct ProgressionMemo {
        std::string levelId;
        uint64_t saveRevision = 0;
        uint64_t stateFingerprint = 0;
        size_t siblingCount = 0;
        const std::vector<WorldVehicleEntry>* vehiclesPtr = nullptr;
        size_t vehiclesSize = 0;
        MapProgressionSummary baseSummary;
        std::vector<CachedMissionAnchors> anchors;
        bool valid = false;
    };
    thread_local ProgressionMemo s_memo;

    const uint64_t stateFp = ComputeProgressionStateFingerprint(save);
    const bool canReuse = s_memo.valid && save.revision != 0 && s_memo.levelId == level.id &&
                          s_memo.saveRevision == save.revision &&
                          s_memo.stateFingerprint == stateFp &&
                          s_memo.siblingCount == siblings.size() &&
                          s_memo.vehiclesPtr == rawVehicles &&
                          s_memo.vehiclesSize == (rawVehicles ? rawVehicles->size() : 0);

    if (!canReuse) {
        MapProgressionSummary base;
        std::vector<CachedMissionAnchors> anchors;

        // Build case-insensitive quest lookup sets once so SnowRunner save/SSL casing
        // differences (e.g. lower_snake_case vs UPPER_SNAKE_CASE) never misclassify missions.
        std::unordered_set<std::string> finishedLower;
        finishedLower.reserve(save.finished.size() * 2 + 8);
        for (const std::string& fid : save.finished) {
            if (!fid.empty()) finishedLower.insert(LowerAscii(fid));
        }
        std::unordered_set<std::string> discoveredLower;
        discoveredLower.reserve(save.discovered.size() * 2 + 8);
        for (const std::string& did : save.discovered) {
            if (!did.empty()) discoveredLower.insert(LowerAscii(did));
        }
        std::unordered_map<std::string, const ObjectiveState*> activeByLower;
        activeByLower.reserve(save.active.size() * 2 + 8);
        for (const ObjectiveState& o : save.active) {
            if (!o.finished && !o.id.empty()) activeByLower[LowerAscii(o.id)] = &o;
        }
        const std::string trackedLower = LowerAscii(save.tracked);

        // Collect lowercased vehicle/truck tags belonging to finished vs still-open quests
        // so completed rescue trucks and delivered mission trailers drop off the Vehicle Board.
        std::unordered_set<std::string> finishedTruckTagsLower;
        std::unordered_set<std::string> openTruckTagsLower;
        auto scanQuestTruckTags = [&](const std::vector<Quest>& qs) {
            for (const Quest& q : qs) {
                if (q.id.empty()) continue;
                const bool qDone = finishedLower.count(LowerAscii(q.id)) != 0;
                auto& dst = qDone ? finishedTruckTagsLower : openTruckTagsLower;
                for (const QuestStage& st : q.stages) {
                    for (const StageTruck& tr : st.trucks) {
                        if (!tr.truckId.empty()) dst.insert(LowerAscii(tr.truckId));
                    }
                    for (const StageTruck& rp : st.repairs) {
                        if (!rp.truckId.empty()) dst.insert(LowerAscii(rp.truckId));
                    }
                }
            }
        };
        scanQuestTruckTags(level.quests);
        for (const LevelInfo& sib : siblings) {
            if (sib.id != level.id) scanQuestTruckTags(sib.quests);
        }

        // Case-insensitive live coordinate & level maps for towed mission vehicles/trailers.
        std::unordered_map<std::string, Vec3> livePosLower;
        livePosLower.reserve(save.liveObjectivePositions.size() * 2 + 8);
        for (const auto& [k, pos] : save.liveObjectivePositions) {
            if (!k.empty()) livePosLower.try_emplace(LowerAscii(k), pos);
        }
        std::unordered_map<std::string, std::string> liveLevelLower;
        liveLevelLower.reserve(save.liveObjectiveTruckLevels.size() * 2 + 8);
        for (const auto& [k, lvlId] : save.liveObjectiveTruckLevels) {
            if (!k.empty() && !lvlId.empty()) liveLevelLower.try_emplace(LowerAscii(k), lvlId);
        }

        // Resolve live towed vehicle/trailer coordinates once and index O(1) by id & task.
        std::unordered_map<std::string, const WorldVehicleEntry*> vehicleByLowerKey;
        if (rawVehicles && !rawVehicles->empty()) {
            base.vehicles.reserve(rawVehicles->size());
            for (const WorldVehicleEntry& rv : *rawVehicles) {
                if (!rv.task.empty()) {
                    const std::string taskLow = LowerAscii(rv.task);
                    const bool taskDone =
                        finishedLower.count(taskLow) != 0 ||
                        (finishedTruckTagsLower.count(taskLow) != 0 &&
                         openTruckTagsLower.count(taskLow) == 0);
                    if (taskDone) continue;
                }
                WorldVehicleEntry v = rv;
                if (v.displayName.empty()) v.displayName = PrettifyName(v.id);
                // Apply the authoritative live ObjectiveTruckResolver map BEFORE checking
                // whether a current-map marker coordinate may override the static position.
                auto applyLiveLevel = [&](const std::string& key) {
                    if (key.empty()) return;
                    if (const auto lit = liveLevelLower.find(LowerAscii(key));
                        lit != liveLevelLower.end() && !lit->second.empty()) {
                        v.levelId = lit->second;
                    }
                };
                applyLiveLevel(v.task);
                if (v.task.empty() || v.levelId.empty()) applyLiveLevel(v.id);
                auto applyLivePos = [&](const std::string& key) {
                    if (key.empty()) return false;
                    if (!v.levelId.empty() && v.levelId != level.id) return false;
                    if (const auto it = livePosLower.find(LowerAscii(key));
                        it != livePosLower.end()) {
                        v.x = it->second.x;
                        v.z = it->second.z;
                        v.levelId = level.id;
                        return true;
                    }
                    return false;
                };
                if (!applyLivePos(v.task)) applyLivePos(v.id);
                if (!v.levelId.empty() && v.levelId != level.id) continue;
                base.vehicles.push_back(std::move(v));
            }
            vehicleByLowerKey.reserve(base.vehicles.size() * 4 + 8);
            for (const WorldVehicleEntry& v : base.vehicles) {
                if (!v.id.empty()) vehicleByLowerKey.try_emplace(LowerAscii(v.id), &v);
                if (!v.task.empty()) vehicleByLowerKey.try_emplace(LowerAscii(v.task), &v);
            }
        }
        auto findVehicleById = [&](const std::string& truckId) -> const WorldVehicleEntry* {
            if (vehicleByLowerKey.empty() || truckId.empty()) return nullptr;
            const auto it = vehicleByLowerKey.find(LowerAscii(truckId));
            return it != vehicleByLowerKey.end() ? it->second : nullptr;
        };

        // Index all quests across this map + sibling maps so cross-map blockers & unlocks resolve cleanly
        struct QuestLoc {
            const Quest* quest = nullptr;
            std::string homeLevelId;
        };
        std::unordered_map<std::string, QuestLoc> allQuests;
        allQuests.reserve(level.quests.size() * 2 + 32);
        for (const Quest& q : level.quests) {
            if (q.id.empty()) continue;
            if (q.kind != "contract" || QuestRelevantToLevel(q, level)) {
                allQuests[LowerAscii(q.id)] = QuestLoc{&q, level.id};
            }
        }
        for (const LevelInfo& sib : siblings) {
            for (const Quest& q : sib.quests) {
                if (q.id.empty()) continue;
                const std::string qLow = LowerAscii(q.id);
                if (allQuests.count(qLow)) continue;
                if (q.kind != "contract" || QuestRelevantToLevel(q, sib)) {
                    allQuests[qLow] = QuestLoc{&q, sib.id};
                }
            }
        }

        // Build reverse dependency adjacency: prereqLower -> deterministically sorted dependent lower IDs
        std::unordered_map<std::string, std::vector<std::string>> dependents;
        for (const auto& [qLow, qloc] : allQuests) {
            if (finishedLower.count(qLow)) continue;
            for (const std::string& blk : qloc.quest->blockers) {
                if (!blk.empty()) dependents[LowerAscii(blk)].push_back(qLow);
            }
        }
        for (auto& [_, depList] : dependents) {
            std::sort(depList.begin(), depList.end());
            depList.erase(std::unique(depList.begin(), depList.end()), depList.end());
        }

        auto countTransitiveUnlocks = [&](const std::string& rootLow) -> int {
            std::unordered_set<std::string> visited;
            std::vector<std::string> stack = {rootLow};
            while (!stack.empty()) {
                std::string cur = std::move(stack.back());
                stack.pop_back();
                const auto it = dependents.find(cur);
                if (it == dependents.end()) continue;
                for (const std::string& nxt : it->second) {
                    if (visited.insert(nxt).second && visited.size() < 64) {
                        stack.push_back(nxt);
                    }
                }
            }
            return static_cast<int>(visited.size());
        };

        std::unordered_set<std::string> seenIds;
        seenIds.reserve(level.quests.size() * 2 + 8);
        for (const Quest& q : level.quests) {
            if (q.id.empty()) continue;
            const std::string qLow = LowerAscii(q.id);
            if (!seenIds.insert(qLow).second) continue;
            if (!QuestRelevantToLevel(q, level)) continue;

            const bool isFinished = finishedLower.count(qLow) != 0;
            if (isFinished) {
                ++base.completedCount;
                continue;
            }

            MissionBoardEntry e;
            CachedMissionAnchors ma;
            e.questId = q.id;
            e.title = strings.QuestName(q.id, q.name);
            e.kind = q.kind;
            e.employer = q.employer;
            e.infraTag = q.infraTag;
            e.rewardMoney = q.money;
            e.rewardExp = q.exp;
            e.discoveredOnMap = (q.kind == "contract") || (discoveredLower.count(qLow) != 0);

            if (!q.giver.empty()) {
                e.giverZoneId = q.giver;
                if (const Zone* gz = level.FindZone(q.giver)) {
                    e.giverZoneName = strings.ZoneName(*gz);
                    ma.points.emplace_back(gz->x, gz->z);
                } else {
                    e.giverZoneName = strings.ZoneIdName(q.giver);
                }
            }

            // Evaluate prerequisite blockers (case-insensitive)
            e.blockersTotal = static_cast<int>(q.blockers.size());
            for (const std::string& bid : q.blockers) {
                const std::string bLow = LowerAscii(bid);
                const bool bDone = finishedLower.count(bLow) != 0;
                if (bDone) {
                    ++e.blockersDone;
                } else {
                    BlockerInfo bi;
                    bi.questId = bid;
                    const auto bit = allQuests.find(bLow);
                    bi.title = strings.QuestName(
                        bid, bit != allQuests.end() ? bit->second.quest->name : std::string{});
                    if (bit != allQuests.end() && bit->second.homeLevelId != level.id) {
                        bi.mapName = strings.LevelName(bit->second.homeLevelId);
                    }
                    bi.finished = false;
                    e.missingBlockers.push_back(std::move(bi));
                }
            }

            // Determine unambiguous MissionLifecycle (case-insensitive)
            const auto actIt = activeByLower.find(qLow);
            const bool isPickedUp = (actIt != activeByLower.end());
            if (!trackedLower.empty() && qLow == trackedLower) {
                e.lifecycle = MissionLifecycle::Tracked;
                ++base.trackedOrPickedUpCount;
            } else if (isPickedUp) {
                e.lifecycle = MissionLifecycle::PickedUp;
                ++base.trackedOrPickedUpCount;
            } else if (!e.missingBlockers.empty()) {
                e.lifecycle = MissionLifecycle::Locked;
                ++base.lockedCount;
            } else if (q.kind == "contract") {
                e.lifecycle = MissionLifecycle::ContractReady;
                ++base.readyContractsCount;
            } else {
                e.lifecycle = MissionLifecycle::AvailableAtGiver;
                ++base.availableTasksCount;
            }

            // Compute cargo / stage needs & collect spatial anchor points
            if (isPickedUp) {
                const ObjectiveState& st = *actIt->second;
                std::set<int> seenAct;
                for (const CargoNeed& cn : st.cargos) {
                    if (cn.actionId > 0 && !seenAct.insert(cn.actionId).second) continue;
                    e.unitsDelivered += cn.cur;
                    e.unitsRequired += cn.aim;
                    const int rem = std::max(0, cn.aim - cn.cur);
                    const int sl = strings.CargoSlots(cn.cargo);
                    if (rem > 0) {
                        if (sl < 0) e.hasLogs = true;
                        else e.totalRemainingSlots += rem * sl;
                    }
                }
                e.progressSummary = st.progress;
                for (const std::string& zn : st.zones) {
                    if (const Zone* z = level.FindZone(zn)) {
                        ma.points.emplace_back(z->x, z->z);
                    }
                }
                for (const TruckNeed& tn : st.trucks) {
                    if (tn.delivered) continue;
                    if (const WorldVehicleEntry* v = findVehicleById(tn.truckId)) {
                        ma.points.emplace_back(v->x, v->z);
                    }
                }
                for (const RepairNeed& rn : st.repairs) {
                    if (rn.repaired && rn.refueled) continue;
                    if (const WorldVehicleEntry* v = findVehicleById(rn.truckId)) {
                        ma.points.emplace_back(v->x, v->z);
                    }
                }
            } else if (!q.stages.empty()) {
                // Pick the first stage that touches this map so multi-map contracts whose
                // Stage 1 is on another map still show meaningful needs & anchors here.
                size_t pickStageIdx = 0;
                bool foundLocalStage = false;
                for (size_t si = 0; si < q.stages.size(); ++si) {
                    const QuestStage& cand = q.stages[si];
                    bool localHit = false;
                    for (const StageDelivery& sd : cand.deliveries) {
                        if (sd.map.empty() || sd.map == level.id) { localHit = true; break; }
                    }
                    if (!localHit) {
                        for (const StageTruck& tr : cand.trucks) {
                            if (tr.map.empty() || tr.map == level.id) { localHit = true; break; }
                        }
                    }
                    if (!localHit) {
                        for (const StageZoneRef& vr : cand.visits) {
                            if (vr.map.empty() || vr.map == level.id) { localHit = true; break; }
                        }
                    }
                    if (!localHit) {
                        for (const StageZoneRef& ar : cand.actions) {
                            if (ar.map.empty() || ar.map == level.id) { localHit = true; break; }
                        }
                    }
                    if (!localHit) {
                        for (const StageTruck& rp : cand.repairs) {
                            if (rp.map.empty() || rp.map == level.id) { localHit = true; break; }
                        }
                    }
                    if (localHit) {
                        pickStageIdx = si;
                        foundLocalStage = true;
                        break;
                    }
                }
                if (foundLocalStage) {
                    const QuestStage& st = q.stages[pickStageIdx];
                    std::string summary;
                    std::string firstLocalTruckId;
                    std::string firstLocalRepairId;
                    int localVisitCount = 0;
                    std::string firstLocalActionZone;
                    for (const StageDelivery& sd : st.deliveries) {
                        if (!sd.map.empty() && sd.map != level.id) continue;
                        e.unitsRequired += sd.count;
                        const int sl = strings.CargoSlots(sd.cargo);
                        if (sl < 0) e.hasLogs = true;
                        else e.totalRemainingSlots += sd.count * sl;
                        if (!summary.empty()) summary += ", ";
                        summary += strings.CargoName(sd.cargo) + " x" + std::to_string(sd.count);
                        if (const Zone* z = level.FindZone(sd.zone)) {
                            ma.points.emplace_back(z->x, z->z);
                        }
                    }
                    for (const StageTruck& tr : st.trucks) {
                        if (!tr.map.empty() && tr.map != level.id) continue;
                        if (firstLocalTruckId.empty()) firstLocalTruckId = tr.truckId;
                        if (const WorldVehicleEntry* v = findVehicleById(tr.truckId)) {
                            ma.points.emplace_back(v->x, v->z);
                        }
                        if (const Zone* z = level.FindZone(tr.zone)) {
                            ma.points.emplace_back(z->x, z->z);
                        }
                    }
                    for (const StageTruck& rp : st.repairs) {
                        if (!rp.map.empty() && rp.map != level.id) continue;
                        if (firstLocalRepairId.empty()) firstLocalRepairId = rp.truckId;
                        if (const WorldVehicleEntry* v = findVehicleById(rp.truckId)) {
                            ma.points.emplace_back(v->x, v->z);
                        }
                    }
                    for (const StageZoneRef& vr : st.visits) {
                        if (!vr.map.empty() && vr.map != level.id) continue;
                        ++localVisitCount;
                        if (const Zone* z = level.FindZone(vr.zone)) {
                            ma.points.emplace_back(z->x, z->z);
                        }
                    }
                    for (const StageZoneRef& ar : st.actions) {
                        if (!ar.map.empty() && ar.map != level.id) continue;
                        if (firstLocalActionZone.empty()) firstLocalActionZone = ar.zone;
                        if (const Zone* z = level.FindZone(ar.zone)) {
                            ma.points.emplace_back(z->x, z->z);
                        }
                    }
                    if (summary.empty() && !firstLocalTruckId.empty()) {
                        const WorldVehicleEntry* v = findVehicleById(firstLocalTruckId);
                        const std::string vn =
                            (v && !v->displayName.empty())
                                ? v->displayName
                                : PrettifyName(firstLocalTruckId);
                        summary = (pickStageIdx > 0 && q.stages[0].deliveries.empty() &&
                                   q.stages[0].trucks.empty() && q.stages[0].visits.empty() &&
                                   q.stages[0].actions.empty())
                                      ? ("Repair/Refuel & Tow " + vn)
                                      : ("Rescue/Tow " + vn);
                    } else if (summary.empty() && !firstLocalRepairId.empty()) {
                        const WorldVehicleEntry* v = findVehicleById(firstLocalRepairId);
                        const std::string vn =
                            (v && !v->displayName.empty())
                                ? v->displayName
                                : PrettifyName(firstLocalRepairId);
                        summary = "Repair/Refuel " + vn;
                    } else if (summary.empty() && localVisitCount > 0) {
                        summary = "Visit " + std::to_string(localVisitCount) +
                                  (localVisitCount == 1 ? " zone" : " zones");
                    } else if (summary.empty() && !firstLocalActionZone.empty()) {
                        const Zone* az = level.FindZone(firstLocalActionZone);
                        summary = "Action at " + (az ? strings.ZoneName(*az)
                                                     : strings.ZoneIdName(firstLocalActionZone));
                    }
                    if (!summary.empty() && pickStageIdx > 0 &&
                        summary.rfind("Repair/Refuel", 0) != 0) {
                        summary = "Stage " + std::to_string(pickStageIdx + 1) + ": " + summary;
                    }
                    e.progressSummary = std::move(summary);
                }
            }

            // Reverse unlock value: quests & map facilities unlocked by completing `q`
            if (const auto dit = dependents.find(qLow); dit != dependents.end()) {
                e.directUnlocksQuests = static_cast<int>(dit->second.size());
                e.transitiveUnlocksQuests = countTransitiveUnlocks(qLow);
                for (size_t i = 0; i < dit->second.size() && i < 4; ++i) {
                    const std::string& depLow = dit->second[i];
                    const auto qit = allQuests.find(depLow);
                    const std::string& canonicalId =
                        qit != allQuests.end() ? qit->second.quest->id : depLow;
                    e.unlockedQuestTitles.push_back(strings.QuestName(
                        canonicalId, qit != allQuests.end() ? qit->second.quest->name : std::string{}));
                }
            }
            for (const QuestUnlock& u : q.unlocks) {
                if (!u.kind.empty()) {
                    std::string label =
                        u.zone.empty() ? PrettifyName(u.kind) : strings.ZoneIdName(u.zone);
                    label += " (" + u.kind + ")";
                    e.unlockedFacilityLabels.push_back(std::move(label));
                }
            }

            base.missions.push_back(std::move(e));
            anchors.push_back(std::move(ma));
        }

        s_memo.levelId = level.id;
        s_memo.saveRevision = save.revision;
        s_memo.stateFingerprint = stateFp;
        s_memo.siblingCount = siblings.size();
        s_memo.vehiclesPtr = rawVehicles;
        s_memo.vehiclesSize = rawVehicles ? rawVehicles->size() : 0;
        s_memo.baseSummary = std::move(base);
        s_memo.anchors = std::move(anchors);
        s_memo.valid = (save.revision != 0);
    }

    MapProgressionSummary out = s_memo.baseSummary;
    if (gs.valid) {
        const float px = gs.position.x;
        const float pz = gs.position.z;
        for (size_t i = 0; i < out.missions.size(); ++i) {
            float bestSq = 1e30f;
            float bestX = 0.0f;
            float bestZ = 0.0f;
            bool found = false;
            for (const auto& [ax, az] : s_memo.anchors[i].points) {
                const float dx = ax - px;
                const float dz = az - pz;
                const float dSq = dx * dx + dz * dz;
                if (dSq < bestSq) {
                    bestSq = dSq;
                    bestX = ax;
                    bestZ = az;
                    found = true;
                }
            }
            if (found) {
                out.missions[i].nearestDistMeters = std::sqrt(bestSq);
                out.missions[i].hasAnchor = true;
                out.missions[i].anchorX = bestX;
                out.missions[i].anchorZ = bestZ;
            } else {
                out.missions[i].nearestDistMeters = 1e30f;
                out.missions[i].hasAnchor = false;
            }
        }
        for (WorldVehicleEntry& v : out.vehicles) {
            v.distMeters = Dist2D(v.x - px, v.z - pz);
        }
    }

    std::sort(out.missions.begin(), out.missions.end(),
              [](const MissionBoardEntry& a, const MissionBoardEntry& b) {
                  const int oa = LifecycleSortOrder(a.lifecycle);
                  const int ob = LifecycleSortOrder(b.lifecycle);
                  if (oa != ob) return oa < ob;
                  // Prioritize bottleneck quests that unlock more downstream missions/facilities!
                  const int ua = a.transitiveUnlocksQuests +
                                 static_cast<int>(a.unlockedFacilityLabels.size()) * 2;
                  const int ub = b.transitiveUnlocksQuests +
                                 static_cast<int>(b.unlockedFacilityLabels.size()) * 2;
                  if (ua != ub) return ua > ub;
                  if (a.nearestDistMeters != b.nearestDistMeters) {
                      return a.nearestDistMeters < b.nearestDistMeters;
                  }
                  return a.questId < b.questId;
              });

    if (!out.vehicles.empty()) {
        std::sort(out.vehicles.begin(), out.vehicles.end(),
                  [](const WorldVehicleEntry& a, const WorldVehicleEntry& b) {
                      if (a.distMeters != b.distMeters) return a.distMeters < b.distMeters;
                      return a.id < b.id;
                  });
    }

    return out;
}

bool IsRefuelableWorldVehicle(const WorldVehicleEntry& v) {
    if (v.fuelLitres <= 0.0f) return false;
    if (IsWaterTankVehicle(v)) return false;
    if (v.kind == "fuel_trailer") return true;
    const std::string idLow = LowerAscii(v.id);
    return idLow.find("oiltank") != std::string::npos ||
           idLow.find("maintainer") != std::string::npos;
}

bool IsWaterTankVehicle(const WorldVehicleEntry& v) {
    const std::string idLow = LowerAscii(v.id);
    return idLow.find("watertank") != std::string::npos ||
           idLow.find("water_tank") != std::string::npos ||
           (v.kind == "fuel_trailer" && idLow.find("water") != std::string::npos);
}

bool IsUsableFreeCargoTrailer(const WorldVehicleEntry& v, bool needLogs) {
    if (!v.task.empty()) return false;
    if (v.kind.find("trailer") == std::string::npos) return false;
    if (v.kind == "fuel_trailer" || v.kind == "service_trailer") return false;
    if (IsWaterTankVehicle(v) || IsRefuelableWorldVehicle(v)) return false;

    const std::string low = LowerAscii(v.id + " " + v.displayName);
    if (low.find("oiltank") != std::string::npos || low.find("fuel") != std::string::npos ||
        low.find("water") != std::string::npos || low.find("service") != std::string::npos ||
        low.find("maint") != std::string::npos || low.find("repair") != std::string::npos ||
        low.find("radar") != std::string::npos || low.find("gen") != std::string::npos ||
        low.find("scout") != std::string::npos || low.find("special") != std::string::npos ||
        low.find("harvester") != std::string::npos || low.find("planter") != std::string::npos ||
        low.find("cultivator") != std::string::npos || low.find("farm") != std::string::npos ||
        low.find("m747") != std::string::npos || low.find("plane") != std::string::npos ||
        low.find("construction") != std::string::npos || low.find("drill") != std::string::npos ||
        low.find("coil") != std::string::npos || low.find("seismic") != std::string::npos) {
        return false;
    }
    const bool isLogTrailer = low.find("log") != std::string::npos;
    if (needLogs) return isLogTrailer;
    return !isLogTrailer;
}

bool IsFreePreloadedTrailer(const WorldVehicleEntry& v) {
    if (!v.task.empty() || !v.linkedObj.empty()) return false;
    if (v.cargo.empty()) return false;
    return v.kind == "trailer" || v.kind.find("trailer") != std::string::npos;
}

int PreloadedCargoCount(const WorldVehicleEntry& v, const std::string& cargoId) {
    if (cargoId.empty() || v.cargo.empty()) return 0;
    int count = 0;
    for (const std::string& c : v.cargo) {
        if (c == cargoId) ++count;
    }
    return count;
}

std::string ShortTrailerLabel(const WorldVehicleEntry& v) {
    const std::string low = LowerAscii(v.id);
    if (low.find("scout") != std::string::npos) {
        if (low.find("flatbed") != std::string::npos) return "Scout Flatbed";
        if (low.find("sideboard") != std::string::npos) return "Scout Sideboard";
        return "Scout Trailer";
    }
    if (low.find("semitrailer") != std::string::npos) {
        if (low.find("sideboard") != std::string::npos) return "Sideboard Semi";
        if (low.find("flatbed") != std::string::npos) return "Flatbed Semi";
        if (low.find("gooseneck") != std::string::npos) return "Gooseneck Semi";
        if (low.find("stepdeck") != std::string::npos) return "Stepdeck Semi";
        if (low.find("superheavy") != std::string::npos) return "Superheavy Semi";
        return "Semi-Trailer";
    }
    if (low.find("ramp") != std::string::npos) return "Ramp Flatbed";
    if (low.find("sideboard") != std::string::npos) return "Sideboard Trailer";
    if (low.find("flatbed") != std::string::npos) return "Flatbed Trailer";
    if (low.find("log") != std::string::npos) return "Log Trailer";
    if (!v.displayName.empty()) return v.displayName;
    return "Cargo Trailer";
}

std::string FormatTrailerCargoSummary(const WorldVehicleEntry& v, const StringTable& strings) {
    if (v.cargo.empty()) return {};
    std::vector<std::string> order;
    std::unordered_map<std::string, int> counts;
    for (const std::string& cid : v.cargo) {
        if (cid.empty()) continue;
        if (counts.find(cid) == counts.end()) order.push_back(cid);
        ++counts[cid];
    }
    std::string out;
    for (size_t i = 0; i < order.size(); ++i) {
        if (i > 0) out += ", ";
        const std::string& cid = order[i];
        const int n = counts[cid];
        if (n > 1) out += std::to_string(n) + "x ";
        out += strings.CargoName(cid);
    }
    return out;
}

bool HasFuelTankDisplay(const WorldVehicleEntry& v) {
    if (v.fuelLitres <= 0.0f) return false;
    if (v.kind == "truck") return true;
    return IsRefuelableWorldVehicle(v);
}

std::string RefuelableVehicleLabel(const WorldVehicleEntry& v) {
    const std::string idLow = LowerAscii(v.id);
    if (idLow.find("scout") != std::string::npos && idLow.find("oiltank") != std::string::npos) {
        return "Scout Fuel Trailer";
    }
    if (idLow.find("heavy_oiltank") != std::string::npos) return "Heavy Fuel Semi";
    if (idLow.find("semitrailer") != std::string::npos &&
        idLow.find("oiltank") != std::string::npos) {
        return "Fuel Semi";
    }
    if (idLow.find("maintainer") != std::string::npos) return "Maint. Trailer";
    if (idLow.find("oiltank") != std::string::npos) return "Fuel Trailer";
    return !v.displayName.empty() ? v.displayName : "Fuel Trailer";
}

bool LoadWorldVehiclesJson(const std::string& jsonText,
                           std::unordered_map<std::string, std::vector<WorldVehicleEntry>>& out) {
    out.clear();
    if (jsonText.empty()) return false;
    json j = json::parse(jsonText, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;

    for (auto it = j.begin(); it != j.end(); ++it) {
        if (!it.value().is_array()) continue;
        std::vector<WorldVehicleEntry> list;
        for (const auto& item : it.value()) {
            if (!item.is_object()) continue;
            WorldVehicleEntry v;
            v.levelId = it.key();
            if (item.contains("id") && item["id"].is_string()) v.id = item["id"].get<std::string>();
            if (item.contains("kind") && item["kind"].is_string()) {
                v.kind = item["kind"].get<std::string>();
            }
            if (item.contains("task") && item["task"].is_string()) {
                v.task = item["task"].get<std::string>();
            }
            if (item.contains("linkedObj") && item["linkedObj"].is_string()) {
                v.linkedObj = item["linkedObj"].get<std::string>();
            }
            if (item.contains("cargo") && item["cargo"].is_array()) {
                for (const auto& c : item["cargo"]) {
                    if (c.is_string()) {
                        std::string cid = c.get<std::string>();
                        if (!cid.empty()) v.cargo.push_back(std::move(cid));
                    }
                }
            }
            if (item.contains("x") && item["x"].is_number()) {
                v.x = static_cast<float>(item["x"].get<double>());
            }
            if (item.contains("z") && item["z"].is_number()) {
                v.z = static_cast<float>(item["z"].get<double>());
            }
            if (item.contains("fuel") && item["fuel"].is_number()) {
                v.fuelLitres = static_cast<float>(item["fuel"].get<double>());
            }
            v.displayName = PrettifyName(v.id);
            if (!v.id.empty()) list.push_back(std::move(v));
        }
        if (!list.empty()) out.emplace(it.key(), std::move(list));
    }
    return true;
}
