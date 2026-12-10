// SPDX-License-Identifier: MIT
#include "progression.h"

#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <set>
#include <unordered_map>

using json = nlohmann::json;

namespace {

float Dist2D(float dx, float dz) { return std::sqrt(dx * dx + dz * dz); }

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
        size_t siblingCount = 0;
        const std::vector<WorldVehicleEntry>* vehiclesPtr = nullptr;
        size_t vehiclesSize = 0;
        MapProgressionSummary baseSummary;
        std::vector<CachedMissionAnchors> anchors;
        bool valid = false;
    };
    thread_local ProgressionMemo s_memo;

    const bool canReuse = s_memo.valid && save.revision != 0 && s_memo.levelId == level.id &&
                          s_memo.saveRevision == save.revision &&
                          s_memo.siblingCount == siblings.size() &&
                          s_memo.vehiclesPtr == rawVehicles &&
                          s_memo.vehiclesSize == (rawVehicles ? rawVehicles->size() : 0);

    if (!canReuse) {
        MapProgressionSummary base;
        std::vector<CachedMissionAnchors> anchors;

        // Index all quests across this map + sibling maps so cross-map blockers & unlocks resolve cleanly
        struct QuestLoc {
            const Quest* quest = nullptr;
            std::string homeLevelId;
        };
        std::unordered_map<std::string, QuestLoc> allQuests;
        for (const Quest& q : level.quests) {
            if (q.id.empty()) continue;
            if (q.kind != "contract" || QuestRelevantToLevel(q, level)) {
                allQuests[q.id] = QuestLoc{&q, level.id};
            }
        }
        for (const LevelInfo& sib : siblings) {
            for (const Quest& q : sib.quests) {
                if (q.id.empty() || allQuests.count(q.id)) continue;
                if (q.kind != "contract" || QuestRelevantToLevel(q, sib)) {
                    allQuests[q.id] = QuestLoc{&q, sib.id};
                }
            }
        }

        // Build reverse dependency adjacency: prereqId -> deterministically sorted list of dependent questIds
        std::unordered_map<std::string, std::vector<std::string>> dependents;
        for (const auto& [qid, qloc] : allQuests) {
            if (save.finished.count(qid)) continue;
            for (const std::string& blk : qloc.quest->blockers) {
                if (!blk.empty()) dependents[blk].push_back(qid);
            }
        }
        for (auto& [_, depList] : dependents) {
            std::sort(depList.begin(), depList.end());
            depList.erase(std::unique(depList.begin(), depList.end()), depList.end());
        }

        auto countTransitiveUnlocks = [&](const std::string& rootId) -> int {
            std::set<std::string> visited;
            std::vector<std::string> stack = {rootId};
            while (!stack.empty()) {
                std::string cur = std::move(stack.back());
                stack.pop_back();
                auto it = dependents.find(cur);
                if (it == dependents.end()) continue;
                for (const std::string& nxt : it->second) {
                    if (visited.insert(nxt).second && visited.size() < 64) {
                        stack.push_back(nxt);
                    }
                }
            }
            return static_cast<int>(visited.size());
        };

        std::unordered_map<std::string, const ObjectiveState*> activeById;
        for (const ObjectiveState& o : save.active) {
            if (!o.finished) activeById[o.id] = &o;
        }

        std::set<std::string> seenIds;
        for (const Quest& q : level.quests) {
            if (q.id.empty() || !seenIds.insert(q.id).second) continue;
            if (!QuestRelevantToLevel(q, level)) continue;

            const bool isFinished = save.finished.count(q.id) != 0;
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
            e.discoveredOnMap = (q.kind == "contract") || (save.discovered.count(q.id) != 0);

            if (!q.giver.empty()) {
                e.giverZoneId = q.giver;
                if (const Zone* gz = level.FindZone(q.giver)) {
                    e.giverZoneName = strings.ZoneName(*gz);
                    ma.points.emplace_back(gz->x, gz->z);
                } else {
                    e.giverZoneName = strings.ZoneIdName(q.giver);
                }
            }

            // Evaluate prerequisite blockers
            e.blockersTotal = static_cast<int>(q.blockers.size());
            for (const std::string& bid : q.blockers) {
                const bool bDone = save.finished.count(bid) != 0;
                if (bDone) {
                    ++e.blockersDone;
                } else {
                    BlockerInfo bi;
                    bi.questId = bid;
                    const auto bit = allQuests.find(bid);
                    bi.title = strings.QuestName(
                        bid, bit != allQuests.end() ? bit->second.quest->name : std::string{});
                    if (bit != allQuests.end() && bit->second.homeLevelId != level.id) {
                        bi.mapName = strings.LevelName(bit->second.homeLevelId);
                    }
                    bi.finished = false;
                    e.missingBlockers.push_back(std::move(bi));
                }
            }

            // Determine unambiguous MissionLifecycle
            const auto actIt = activeById.find(q.id);
            const bool isPickedUp = (actIt != activeById.end());
            if (q.id == save.tracked) {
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

            auto findVehicleById = [&](const std::string& truckId) -> const WorldVehicleEntry* {
                if (!rawVehicles || truckId.empty()) return nullptr;
                auto lowerAscii = [](std::string s) {
                    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    return s;
                };
                const std::string want = lowerAscii(truckId);
                for (const WorldVehicleEntry& v : *rawVehicles) {
                    if (v.id == truckId || (!v.task.empty() && lowerAscii(v.task) == want)) return &v;
                }
                return nullptr;
            };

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
            if (const auto dit = dependents.find(q.id); dit != dependents.end()) {
                e.directUnlocksQuests = static_cast<int>(dit->second.size());
                e.transitiveUnlocksQuests = countTransitiveUnlocks(q.id);
                for (size_t i = 0; i < dit->second.size() && i < 4; ++i) {
                    const std::string& depId = dit->second[i];
                    const auto qit = allQuests.find(depId);
                    e.unlockedQuestTitles.push_back(strings.QuestName(
                        depId, qit != allQuests.end() ? qit->second.quest->name : std::string{}));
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

        if (rawVehicles) {
            base.vehicles = *rawVehicles;
            for (WorldVehicleEntry& v : base.vehicles) {
                if (v.displayName.empty()) v.displayName = PrettifyName(v.id);
            }
        }

        s_memo.levelId = level.id;
        s_memo.saveRevision = save.revision;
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
            float best = 1e30f;
            for (const auto& [ax, az] : s_memo.anchors[i].points) {
                best = std::min(best, Dist2D(ax - px, az - pz));
            }
            out.missions[i].nearestDistMeters = best;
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
