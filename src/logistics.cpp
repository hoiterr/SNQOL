// SPDX-License-Identifier: MIT
#include "logistics.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace {

constexpr float kDegToRad = 0.01745329252f;

std::string LowerAscii(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string UpperAscii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        out[i] = static_cast<char>((c >= 'a' && c <= 'z') ? (c - 32) : c);
    }
    return out;
}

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

bool HasType(const Zone& z, const char* type) {
    return std::find(z.types.begin(), z.types.end(), type) != z.types.end();
}

bool HasZoneBit(const Zone& z, uint32_t bit, const char* fallbackName) {
    if (z.typeMask != 0) return (z.typeMask & bit) != 0;
    return HasType(z, fallbackName);
}

float Dist2D(float dx, float dz) { return std::sqrt(dx * dx + dz * dz); }

// Precomputed player heading frame: computes atan2/cos/sin ONCE per frame or tick
// instead of repeating 3 transcendentals for every pin, zone, and route stop.
struct HeadingFrame {
    bool valid = false;
    float c = 1.0f;
    float s = 0.0f;
    float mirrorX = 1.0f;

    static HeadingFrame From(const GameState& gs, const Config& cfg) noexcept {
        HeadingFrame f;
        f.valid = gs.valid;
        if (!gs.valid) return f;
        f.mirrorX = cfg.mirrorMapX ? -1.0f : 1.0f;
        const float ang =
            std::atan2(gs.forward.x, -gs.forward.z) + cfg.headingOffsetDeg * kDegToRad;
        f.c = std::cos(ang);
        f.s = std::sin(ang);
        return f;
    }

    float BearingRad(float dx, float dz) const noexcept {
        if (!valid) return 0.0f;
        const float sx = mirrorX * (c * dx + s * dz);
        const float sy = -s * dx + c * dz;
        if (std::fabs(sx) < 1e-4f && std::fabs(sy) < 1e-4f) return 0.0f;
        return std::atan2(sx, -sy);
    }
};

bool QuestBlocked(const Quest& q, const SaveState& save) {
    for (const std::string& b : q.blockers) {
        if (!save.HasFinishedQuest(b)) return true;
    }
    return false;
}

struct LocalSource {
    const Zone* zone = nullptr;
    std::string zoneDisplayName;
    bool isCraft = false;
    int stock = -1;
    float dist = 1e30f;
    float relAngle = 0.0f;
    std::string craftHint;
    std::vector<ZoneCargo> craftInputs;
    int craftOutCount = 1;
};

struct EffectiveLevelSources {
    std::unordered_map<std::string, LocalSource> best;
    std::unordered_map<std::string, std::vector<LocalSource>> all;
    std::set<std::string> availableCargos;
    std::unordered_map<std::string, std::string> unlockableBy;                // cargoId -> questTitle
    std::unordered_map<std::string, std::string> unlockableQuestIdByCargo;    // cargoId -> questId
    std::unordered_map<std::string, std::string> unlockableZoneByCargo;       // cargoId -> zoneName
    std::unordered_map<std::string, std::string> blockedUnlockableBy;         // cargoId -> questTitle
    std::unordered_map<std::string, std::string> blockedUnlockableZoneByCargo;// cargoId -> zoneName
    std::unordered_map<std::string, std::vector<ZoneCargo>> dynamicZoneLoads;
    std::unordered_map<std::string, std::vector<CraftRecipe>> dynamicZoneCrafts;
};

struct FutureAccum {
    int total = 0;
    std::set<std::string> jobs;
    std::map<std::string, int> byMap;  // sibling mapId -> units needed
    std::string nextZone;   // destination of the earliest later stage needing this cargo
    int nextStage = 0;      // 1-based stage number of that delivery
};

int LookupZoneStock(const SaveState& save, const std::string& levelId, const std::string& zoneName,
                    const std::string& cargoId, int defaultCount) {
    const std::string key = levelId + " || " + zoneName;
    const auto& stockMap = save.CargoStock();
    if (const auto it = stockMap.find(key); it != stockMap.end()) {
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
                                        const StringTable& strings, bool usePlayerOrigin,
                                        RoadRouteCache* routeCache = nullptr,
                                        const std::vector<LevelInfo>* siblings = nullptr,
                                        uint64_t levelClearedMask = 0ULL) {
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
            const LocalSource src{&z, zDisplay, false, stock, d, ang, {}, {}, 1};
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
                                  std::max(1, cr.outCount)};
            auto& vec = res.all[cr.output];
            bool dupZone = false;
            for (const LocalSource& ex : vec) {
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
    int stock = -1;
    std::string unlockQuestTitle;
    bool unlockBlocked = false;
    bool directGateway = false;
    std::string gatewayZoneId;
    std::string gatewayZoneName;
    float gatewayX = 0.0f;
    float gatewayZ = 0.0f;
    float gatewayDist = 0.0f;
    float gatewayAngle = 0.0f;
};

}  // namespace

float RelativeBearingRad(const GameState& gs, const Config& cfg, float dx, float dz) {
    return HeadingFrame::From(gs, cfg).BearingRad(dx, dz);
}

int MatchStage(const Quest& q, const std::vector<std::string>& zones, const ObjectiveState* active) {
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
                    if (vr.zone == vn.zone) { hit = true; break; }
                }
                if (!hit) {
                    for (const StageZoneRef& ar : st.actions) {
                        if (ar.zone == vn.zone) { hit = true; break; }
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

void PopulateRigCapacitySummary(TrackedJobSummary& tracked, const SaveState& save,
                              const StringTable& strings, bool allowOverpack = false) {
    if (save.cargoTelemetryValid) {
        int occ = 0;
        for (const auto& [cid, cc] : save.carriedCargos) {
            const int tot = cc.total();
            if (tot <= 0) continue;
            const int sl = strings.CargoSlots(cid);
            if (sl > 0) occ += tot * sl;
        }
        tracked.occupiedSlots = occ;
    } else {
        tracked.occupiedSlots = 0;
    }
    tracked.cargoUnknown = save.cargoTelemetryRead && !save.cargoTelemetryValid &&
                           save.packedSlotWidth > 0;
    tracked.truckCapacitySlots = save.truckCargoCapacity;
    tracked.trailerCapacitySlots = save.trailerCargoCapacity;
    tracked.capacitySlots =
        save.cargoCapacityValid ? (save.truckCargoCapacity + save.trailerCargoCapacity) : 0;
    const bool pendingTrailerCap =
        save.trailerAttached && save.trailerCargoCapacity <= 0 && !save.cargoTelemetryRead;
    tracked.capacityKnown = tracked.capacitySlots > 0 && !pendingTrailerCap;
    tracked.trailerAttached = save.trailerAttached;
    const int needSlots = tracked.occupiedSlots + tracked.totalRemainingSlots;
    if (tracked.capacityKnown && needSlots > 0) {
        tracked.overpackSlots = std::max(0, needSlots - tracked.capacitySlots);
        tracked.runCount =
            allowOverpack ? 1
                          : (needSlots + tracked.capacitySlots - 1) / tracked.capacitySlots;
    } else {
        tracked.overpackSlots = 0;
        tracked.runCount = 1;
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

    auto blockerTitleOf = [&](const std::string& qid) -> std::string {
        if (qid.empty()) return {};
        const Quest* bq = level.FindQuest(qid);
        return strings.QuestName(qid, bq ? bq->name : std::string{});
    };

    // Keep current-map and region vehicle indices strictly separated so foreign-map vehicles
    // never leak with wrong-map coordinates into current-map Quick Wins / corridors, while
    // tracked cross-map missions still locate mission trailers on sibling maps.
    std::unordered_map<std::string, WorldVehicleEntry> currentVehiclesOwned;
    std::unordered_map<std::string, const WorldVehicleEntry*> currentMapVehicleByTask;
    std::unordered_map<std::string, WorldVehicleEntry> regionVehiclesOwned;
    std::unordered_map<std::string, const WorldVehicleEntry*> regionVehicleByTask;
    auto resolveLivePos = [&](const WorldVehicleEntry& v) -> WorldVehicleEntry {
        WorldVehicleEntry copy = v;
        auto chkPos = [&](const std::string& key) {
            if (key.empty()) return false;
            if (const auto it = save.liveObjectivePositions.find(key);
                it != save.liveObjectivePositions.end()) {
                copy.x = it->second.x;
                copy.z = it->second.z;
                copy.levelId = level.id;
                return true;
            }
            return false;
        };
        if (!chkPos(copy.task)) chkPos(copy.id);
        if (const auto lit = save.liveObjectiveTruckLevels.find(copy.task);
            lit != save.liveObjectiveTruckLevels.end() && !lit->second.empty()) {
            copy.levelId = lit->second;
        }
        return copy;
    };
    if (worldVehicles) {
        for (const WorldVehicleEntry& v : *worldVehicles) {
            if (v.task.empty()) continue;
            WorldVehicleEntry resolved = resolveLivePos(v);
            if (!resolved.levelId.empty() && resolved.levelId != level.id) continue;
            const std::string key = LowerAscii(v.task);
            if (!currentVehiclesOwned.count(key)) {
                auto ins = currentVehiclesOwned.emplace(key, std::move(resolved)).first;
                currentMapVehicleByTask.emplace(key, &ins->second);
            }
        }
    }
    const std::vector<WorldVehicleEntry>* vehicleIndexSource =
        regionVehicles != nullptr ? regionVehicles : worldVehicles;
    if (vehicleIndexSource) {
        for (const WorldVehicleEntry& v : *vehicleIndexSource) {
            if (v.task.empty()) continue;
            const std::string key = LowerAscii(v.task);
            if (!regionVehiclesOwned.count(key)) {
                auto ins = regionVehiclesOwned.emplace(key, resolveLivePos(v)).first;
                regionVehicleByTask.emplace(key, &ins->second);
            }
        }
    }
    auto findWorldVehicle = [&](const std::string& truckId) -> const WorldVehicleEntry* {
        if (truckId.empty()) return nullptr;
        const auto it = currentMapVehicleByTask.find(LowerAscii(truckId));
        return it != currentMapVehicleByTask.end() ? it->second : nullptr;
    };
    auto findRegionVehicle = [&](const std::string& truckId) -> const WorldVehicleEntry* {
        if (truckId.empty()) return nullptr;
        const auto it = regionVehicleByTask.find(LowerAscii(truckId));
        if (it != regionVehicleByTask.end()) return it->second;
        return findWorldVehicle(truckId);
    };
    auto isMissionTrailerHitched = [&](const std::string& truckId,
                                       const WorldVehicleEntry* veh) -> bool {
        if (save.attachedTrailerName.empty()) return false;
        const std::string att = LowerAscii(save.attachedTrailerName);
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
    };
    auto formatVehicleLabel = [&](const std::string& truckId, const WorldVehicleEntry* veh) {
        if (veh && !veh->displayName.empty()) return veh->displayName;
        if (veh && !veh->id.empty()) return PrettifyName(veh->id);
        return PrettifyName(truckId);
    };
    struct GiverTripEval {
        bool needsGiverStop = false;
        float totalMeters = 0.0f;
        float giverExtraMeters = 0.0f;
    };
    auto evalPickupDropoffWithGiver = [&](const Zone* gz, float pkX, float pkZ, float dpX,
                                          float dpZ, float pkDist, float haul,
                                          bool mustAcceptBeforePickup = false) -> GiverTripEval {
        const float baseTrip = pkDist + haul;
        if (!gz) return GiverTripEval{false, baseTrip, 0.0f};
        if (Dist2D(gz->x - pkX, gz->z - pkZ) <= 60.0f ||
            Dist2D(gz->x - dpX, gz->z - dpZ) <= 60.0f) {
            return GiverTripEval{false, baseTrip, 0.0f};
        }
        const float dPtoG = Dist2D(gz->x - gs.position.x, gz->z - gs.position.z);
        const float dGtoPk = Dist2D(pkX - gz->x, pkZ - gz->z);
        const float dGtoDp = Dist2D(dpX - gz->x, dpZ - gz->z);
        const float viaGiverFirst = dPtoG + dGtoPk + haul;
        const float viaGiverMid = pkDist + dGtoPk + dGtoDp;
        const float bestTotal =
            mustAcceptBeforePickup ? viaGiverFirst : std::min(viaGiverFirst, viaGiverMid);
        return GiverTripEval{true, bestTotal, std::max(0.0f, bestTotal - baseTrip)};
    };

    // Track locked facilities (gateways, fuel stations, garages) unlocked by unfinished quests
    // across this map AND sibling maps (e.g. blocked tunnels unlocked from the opposite map),
    // plus downstream quest-unlock counts so high-leverage quests are prioritized.
    struct LockedZoneInfo {
        std::string questId;
        std::string questTitle;
    };
    std::unordered_map<std::string, std::unordered_map<std::string, LockedZoneInfo>> lockedZoneKinds;
    std::unordered_map<std::string, std::set<std::string>> unlockedZoneKinds;
    std::unordered_map<std::string, std::string> unlockedGatewayDest;
    std::unordered_map<std::string, LockedZoneInfo> lockedGatewayByDest;
    std::unordered_map<std::string, int> directUnlocksCount;
    {
        std::set<std::string> seenUnlQuests;
        auto scanQuestUnlocks = [&](const std::vector<Quest>& qs) {
            for (const Quest& q : qs) {
                if (!seenUnlQuests.insert(q.id).second) continue;
                const bool done = save.HasFinishedQuest(q.id);
                if (!done) {
                    for (const std::string& b : q.blockers) {
                        if (!save.HasFinishedQuest(b)) {
                            directUnlocksCount[b]++;
                        }
                    }
                }
                if (q.unlocks.empty()) continue;
                const std::string qTitle = strings.QuestName(q.id, q.name);

                // Paired cross-map gateway unlocks (e.g. blocked tunnels) list both ends'
                // maps/zones inside the same quest's unlocks array even when the static zone's
                // gwTo field is empty in the level JSON.
                std::string localGwZone;
                std::string remoteGwMap;
                for (const QuestUnlock& u : q.unlocks) {
                    if (u.kind != "gateway") continue;
                    const bool isLocal = u.map.empty() || u.map == level.id;
                    if (isLocal && !u.zone.empty() && localGwZone.empty()) {
                        localGwZone = u.zone;
                    } else if (!isLocal && !u.map.empty() && remoteGwMap.empty()) {
                        remoteGwMap = u.map;
                    }
                }
                if (!localGwZone.empty() && !remoteGwMap.empty()) {
                    if (done) {
                        unlockedGatewayDest.try_emplace(localGwZone, remoteGwMap);
                    } else {
                        lockedGatewayByDest.try_emplace(remoteGwMap, LockedZoneInfo{q.id, qTitle});
                    }
                }

                for (const QuestUnlock& u : q.unlocks) {
                    if (!u.map.empty() && u.map != level.id) continue;
                    if (u.zone.empty() || u.kind.empty()) continue;
                    if (done) {
                        unlockedZoneKinds[u.zone].insert(u.kind);
                    } else {
                        lockedZoneKinds[u.zone].try_emplace(u.kind, LockedZoneInfo{q.id, qTitle});
                    }
                }
            }
        };
        scanQuestUnlocks(level.quests);
        for (const LevelInfo& sib : siblings) {
            if (sib.id != level.id) scanQuestUnlocks(sib.quests);
        }
    }
    auto findZoneLock = [&](const std::string& zoneName,
                            const char* kind) -> const LockedZoneInfo* {
        const auto zit = lockedZoneKinds.find(zoneName);
        if (zit == lockedZoneKinds.end()) return nullptr;
        const auto kit = zit->second.find(kind);
        return kit != zit->second.end() ? &kit->second : nullptr;
    };
    auto isZoneLocked = [&](const std::string& zoneName, const char* kind) -> bool {
        return findZoneLock(zoneName, kind) != nullptr;
    };
    auto isZoneUnlocked = [&](const std::string& zoneName, const char* kind) -> bool {
        const auto zit = unlockedZoneKinds.find(zoneName);
        return zit != unlockedZoneKinds.end() && zit->second.count(kind) != 0;
    };
    auto effectiveGatewayDest = [&](const Zone& z) -> const std::string& {
        if (!z.gatewayToMap.empty()) return z.gatewayToMap;
        const auto it = unlockedGatewayDest.find(z.name);
        static const std::string kEmptyStr;
        return it != unlockedGatewayDest.end() ? it->second : kEmptyStr;
    };

    // Nearest UNLOCKED fuel, garage, gateways, and completion stats
    struct GatewayRef {
        const Zone* zone = nullptr;
        float dist = 1e30f;
        float angle = 0.0f;
    };
    std::unordered_map<std::string, GatewayRef> gatewaysByDest;
    const Zone* nearestAnyGateway = nullptr;
    float nearestAnyGwDist = 1e30f;
    float nearestAnyGwAngle = 0.0f;

    const auto& discoveredWp = save.DiscoveredWatchpoints();
    const auto& collectedUpg = save.CollectedUpgrades();
    const std::string levelIdLower = LowerAscii(level.id);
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
    float bestFuelScore = 1e30f;

    for (const Zone& z : level.zones) {
        const float dx = z.x - gs.position.x;
        const float dz = z.z - gs.position.z;
        const float d = Dist2D(dx, dz);
        const bool isFuelZone = HasZoneBit(z, kZoneBitFuel, "fuel") ||
                                HasZoneBit(z, kZoneBitRefuel, "refuel") ||
                                isZoneUnlocked(z.name, "fuel");
        if (isFuelZone && !isZoneLocked(z.name, "fuel") && d < bestFuelScore) {
            bestFuelScore = d;
            out.hasNearestFuel = true;
            out.nearestFuelIsTrailer = false;
            out.nearestFuelX = z.x;
            out.nearestFuelZ = z.z;
            out.nearestFuelDist = d;
            out.nearestFuelAngle = RelativeBearingRad(gs, cfg, dx, dz);
            const std::string zn = strings.ZoneName(z);
            out.nearestFuelLabel = zn.empty() ? "Fuel Station" : zn;
        }
        const bool isGarageZone =
            HasZoneBit(z, kZoneBitGarage, "garage") || isZoneUnlocked(z.name, "garage");
        if (isGarageZone && !isZoneLocked(z.name, "garage") && d < out.nearestGarageDist) {
            out.nearestGarageDist = d;
        }
        const std::string& gwDest = effectiveGatewayDest(z);
        if (!gwDest.empty()) {
            if (const LockedZoneInfo* lock = findZoneLock(z.name, "gateway")) {
                lockedGatewayByDest.try_emplace(gwDest, *lock);
            } else {
                const float ang = RelativeBearingRad(gs, cfg, dx, dz);
                auto it = gatewaysByDest.find(gwDest);
                if (it == gatewaysByDest.end() || d < it->second.dist) {
                    gatewaysByDest[gwDest] = GatewayRef{&z, d, ang};
                }
                if (d < nearestAnyGwDist) {
                    nearestAnyGwDist = d;
                    nearestAnyGwAngle = ang;
                    nearestAnyGateway = &z;
                }
            }
        }
        if (HasZoneBit(z, kZoneBitWatchpoint, "watchpoint")) {
            ++out.watchpointsTotal;
            if (discoveredWpLower.count(LowerAscii(z.name)) != 0) {
                ++out.watchpointsDone;
            } else if (gs.valid && d <= bestNearbyWpDist) {
                bestNearbyWpDist = d;
                out.hasNearbyWatchpoint = true;
                out.nearbyWatchpointLabel = strings.ZoneName(z);
                out.nearbyWatchpointX = z.x;
                out.nearbyWatchpointZ = z.z;
                out.nearbyWatchpointDist = d;
                out.nearbyWatchpointAngle = RelativeBearingRad(gs, cfg, dx, dz);
            }
        }
        if (HasZoneBit(z, kZoneBitUpgrade, "upgrade")) {
            ++out.upgradesTotal;
            const bool collected = collectedUpgLower.count(LowerAscii(z.name)) != 0;
            if (collected) {
                ++out.upgradesDone;
            } else if (gs.valid && d <= bestNearbyUpgDist) {
                bestNearbyUpgDist = d;
                out.hasNearbyUpgrade = true;
                out.nearbyUpgradeLabel = strings.ZoneName(z);
                out.nearbyUpgradeX = z.x;
                out.nearbyUpgradeZ = z.z;
                out.nearbyUpgradeDist = d;
                out.nearbyUpgradeAngle = RelativeBearingRad(gs, cfg, dx, dz);
            }
        }
    }

    std::unordered_set<std::string> finishedDeliveredVehicleTags;
    for (const Quest& q : level.quests) {
        const bool finished = save.HasFinishedQuest(q.id);
        if (q.kind == "task") {
            ++out.tasksTotal;
            if (finished) ++out.tasksDone;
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
    if (worldVehicles != nullptr) {
        for (const WorldVehicleEntry& rawV : *worldVehicles) {
            if (!IsRefuelableWorldVehicle(rawV)) continue;
            if (!rawV.task.empty()) {
                if (save.HasFinishedQuest(rawV.task) ||
                    finishedDeliveredVehicleTags.count(LowerAscii(rawV.task)) != 0) {
                    continue;
                }
            }
            WorldVehicleEntry v = resolveLivePos(rawV);
            if (!v.levelId.empty() && v.levelId != level.id) continue;
            const float dx = v.x - gs.position.x;
            const float dz = v.z - gs.position.z;
            const float d = Dist2D(dx, dz);
            // Prefer stations & free fuel trailers over active mission fuel trailers when nearby.
            const float score = v.task.empty() ? d : (d + 350.0f);
            if (score < bestFuelScore) {
                bestFuelScore = score;
                out.hasNearestFuel = true;
                out.nearestFuelIsTrailer = true;
                out.nearestFuelX = v.x;
                out.nearestFuelZ = v.z;
                out.nearestFuelDist = d;
                out.nearestFuelAngle = RelativeBearingRad(gs, cfg, dx, dz);
                out.nearestFuelLabel = RefuelableVehicleLabel(v);
            }
        }
    }

    // Index active ObjectiveState by quest id (exact + upper + lower for case-insensitive lookup)
    std::unordered_map<std::string, const ObjectiveState*> activeById;
    for (const ObjectiveState& o : save.active) {
        if (!o.finished) {
            activeById[o.id] = &o;
            activeById.try_emplace(UpperAscii(o.id), &o);
            activeById.try_emplace(LowerAscii(o.id), &o);
        }
    }

    // Multi-hop region gateway BFS: returns the first-hop unlocked (or fallback locked)
    // gateway on `level.id` toward `targetMapId`, handling 1-hop unlocked & 2-hop chains.
    struct GatewayHopResult {
        const Zone* gateway = nullptr;
        bool isLocked = false;
        std::string lockQuestTitle;
    };
    auto findNextGatewayToward = [&](const std::string& targetMapId) -> GatewayHopResult {
        GatewayHopResult res;
        if (targetMapId.empty() || targetMapId == level.id) return res;
        if (const auto directIt = gatewaysByDest.find(targetMapId);
            directIt != gatewaysByDest.end() && directIt->second.zone != nullptr) {
            res.gateway = directIt->second.zone;
            return res;
        }
        // Build adjacency map across level + siblings (unlocked edges first, then locked).
        struct Edge {
            std::string toMap;
            const Zone* firstHop = nullptr;
            float dist = 0.0f;
            bool locked = false;
            std::string lockTitle;
        };
        std::unordered_map<std::string, std::vector<Edge>> adj;
        for (const auto& [dest, gref] : gatewaysByDest) {
            if (gref.zone) adj[level.id].push_back(Edge{dest, gref.zone, gref.dist, false, {}});
        }
        for (const Zone& z : level.zones) {
            const std::string& gwDest = effectiveGatewayDest(z);
            if (gwDest.empty()) continue;
            if (const LockedZoneInfo* lock = findZoneLock(z.name, "gateway")) {
                const float d = Dist2D(z.x - gs.position.x, z.z - gs.position.z);
                adj[level.id].push_back(Edge{gwDest, &z, d, true, lock->questTitle});
            }
        }
        for (const LevelInfo& sib : siblings) {
            if (sib.id == level.id) continue;
            for (const Zone& z : sib.zones) {
                std::string dest = z.gatewayToMap;
                if (dest.empty()) {
                    const auto uit = unlockedGatewayDest.find(z.name);
                    if (uit != unlockedGatewayDest.end()) dest = uit->second;
                }
                if (dest.empty()) continue;
                adj[sib.id].push_back(Edge{dest, nullptr, 0.0f, false, {}});
            }
        }
        auto runBfs = [&](bool allowLocked) -> GatewayHopResult {
            std::unordered_map<std::string, GatewayHopResult> firstHopOf;
            std::vector<std::string> q;
            firstHopOf[level.id] = GatewayHopResult{};
            q.push_back(level.id);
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
                    GatewayHopResult step = (cur == level.id)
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
    };

    const EffectiveLevelSources sources =
        IndexLevelSources(level, gs, save, cfg, strings, true,
                          haveRoadGrid ? &s_routeCache : nullptr, &siblings, levelClearedMask);

    // Event-driven memoization for position-independent regional data:
    // siblingSources, futureMapDemand, and regionFutureDemand only change when the save
    // revision or active level changes (never on player movement).
    struct StaticRegionalMemo {
        std::string levelId;
        uint64_t saveRevision = 0;
        size_t siblingCount = 0;
        const LevelInfo* siblingsPtr = nullptr;
        uint64_t siblingsFingerprint = 0;
        std::unordered_map<std::string, EffectiveLevelSources> siblingSources;
        std::unordered_map<std::string, FutureAccum> futureMapDemand;
        std::unordered_map<std::string, FutureAccum> regionFutureDemand;
    };
    uint64_t sibFp = 14695981039346656037ULL;
    auto mixSib = [&](uint64_t v) {
        sibFp ^= v + 0x9e3779b97f4a7c15ULL + (sibFp << 6) + (sibFp >> 2);
    };
    for (const LevelInfo& sib : siblings) {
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
    thread_local StaticRegionalMemo s_regionalMemo;
    const bool regionalCacheHit =
        (save.revision != 0 && s_regionalMemo.saveRevision == save.revision &&
         s_regionalMemo.levelId == level.id &&
         s_regionalMemo.siblingCount == siblings.size() &&
         s_regionalMemo.siblingsPtr == siblings.data() &&
         s_regionalMemo.siblingsFingerprint == sibFp);
    if (!regionalCacheHit) {
        s_regionalMemo.levelId = level.id;
        s_regionalMemo.saveRevision = save.revision;
        s_regionalMemo.siblingCount = siblings.size();
        s_regionalMemo.siblingsPtr = siblings.data();
        s_regionalMemo.siblingsFingerprint = sibFp;
        s_regionalMemo.siblingSources.clear();
        for (const LevelInfo& sib : siblings) {
            s_regionalMemo.siblingSources.emplace(
                sib.id, IndexLevelSources(sib, gs, save, cfg, strings, false, nullptr, &siblings));
        }

        s_regionalMemo.futureMapDemand.clear();
        s_regionalMemo.regionFutureDemand.clear();
        std::set<std::string> seenFutureQ;
        for (const Quest& q : level.quests) {
            if (!seenFutureQ.insert(q.id).second) continue;
            if (save.HasFinishedQuest(q.id)) continue;
            const auto aIt = activeById.find(q.id);
            const bool isAct = (aIt != activeById.end());
            if (!isAct && q.kind == "contest") continue;
            const bool blocked = !isAct && QuestBlocked(q, save);
            size_t startStage = 0;
            if (!blocked) {
                const int curIdx =
                    isAct ? MatchStage(q, aIt->second->zones, aIt->second) : 0;
                startStage = static_cast<size_t>(std::max(0, curIdx) + 1);
            }
            for (size_t si = startStage; si < q.stages.size(); ++si) {
                for (const StageDelivery& sd : q.stages[si].deliveries) {
                    if (!sd.map.empty() && sd.map != level.id) continue;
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
        for (const LevelInfo& sib : siblings) {
            if (sib.id == level.id) continue;
            std::set<std::string> seenSibQ;
            for (const Quest& q : sib.quests) {
                if (!seenSibQ.insert(q.id).second) continue;
                if (save.HasFinishedQuest(q.id)) continue;
                const auto aIt = activeById.find(q.id);
                if (aIt != activeById.end()) {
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
    const auto& siblingSources = s_regionalMemo.siblingSources;
    const auto& futureMapDemand = s_regionalMemo.futureMapDemand;
    const auto& regionFutureDemand = s_regionalMemo.regionFutureDemand;

    auto findRemoteSource = [&](const std::string& cargoId) -> RemoteCandidate {
        RemoteCandidate best;
        auto pickBulkOnSibling = [&](const std::vector<LocalSource>& vec) -> const LocalSource* {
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

        for (const LevelInfo& sib : siblings) {
            if (sib.id == level.id) continue;
            const auto sit = siblingSources.find(sib.id);
            if (sit == siblingSources.end()) continue;
            const auto allIt = sit->second.all.find(cargoId);
            const LocalSource* bulk =
                (allIt != sit->second.all.end() && !allIt->second.empty())
                    ? pickBulkOnSibling(allIt->second)
                    : nullptr;
            if (!bulk) {
                const auto cit = sit->second.best.find(cargoId);
                if (cit == sit->second.best.end()) continue;
                bulk = &cit->second;
            }
            const auto gwIt = gatewaysByDest.find(sib.id);
            const bool direct = gwIt != gatewaysByDest.end();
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
            best.mapName = strings.LevelName(sib.id);
            best.zoneName = bulk->zoneDisplayName;
            best.stock = bulk->stock;
            best.directGateway = direct;
            if (direct) {
                best.gatewayZoneId = gwIt->second.zone->name;
                best.gatewayZoneName = strings.ZoneName(*gwIt->second.zone);
                best.gatewayX = gwIt->second.zone->x;
                best.gatewayZ = gwIt->second.zone->z;
                best.gatewayDist = gwIt->second.dist;
                best.gatewayAngle = gwIt->second.angle;
            } else if (nearestAnyGateway) {
                best.gatewayZoneId = nearestAnyGateway->name;
                best.gatewayZoneName = strings.ZoneName(*nearestAnyGateway);
                best.gatewayX = nearestAnyGateway->x;
                best.gatewayZ = nearestAnyGateway->z;
                best.gatewayDist = nearestAnyGwDist;
                best.gatewayAngle = nearestAnyGwAngle;
            }
        }
        if (!best.mapId.empty()) return best;

        // Second pass: if no sibling currently stocks this cargo, report an unlockable remote source.
        for (int pass = 0; pass < 2 && best.mapId.empty(); ++pass) {
            const bool allowBlocked = (pass == 1);
            for (const LevelInfo& sib : siblings) {
                if (sib.id == level.id) continue;
                const auto sit = siblingSources.find(sib.id);
                if (sit == siblingSources.end()) continue;
                const auto& uMap =
                    allowBlocked ? sit->second.blockedUnlockableBy : sit->second.unlockableBy;
                const auto& zMap = allowBlocked ? sit->second.blockedUnlockableZoneByCargo
                                                : sit->second.unlockableZoneByCargo;
                const auto uit = uMap.find(cargoId);
                if (uit == uMap.end()) continue;
                best.mapId = sib.id;
                best.mapName = strings.LevelName(sib.id);
                const auto zit = zMap.find(cargoId);
                best.zoneName = (zit != zMap.end()) ? zit->second : std::string("Warehouse");
                best.unlockQuestTitle = uit->second;
                best.unlockBlocked = allowBlocked;
                break;
            }
        }
        return best;
    };

    // Multi-warehouse optimal source selector: instead of tunnel-visioning on the single
    // player-nearest warehouse, pick the warehouse minimizing total trip (player -> wh -> drop),
    // with strong preference for co-loading at a warehouse already visited by the tracked job
    // and sufficient stock (conserving limited-stock warehouses when unlimited stock is close).
    auto chooseBestSource = [&](const std::string& cargoId, bool hasDrop, float dropX, float dropZ,
                                int neededCount,
                                const std::set<std::string>& preferredZones,
                                bool useRoadHaul = false) -> const LocalSource* {
        const auto ait = sources.all.find(cargoId);
        if (ait == sources.all.end() || ait->second.empty()) return nullptr;
        const auto& cands = ait->second;
        if (cands.size() == 1) return &cands[0];

        const LocalSource* bestSrc = nullptr;
        float bestCost = 1e30f;
        for (const LocalSource& src : cands) {
            if (!src.zone) continue;
            float haulEst = 0.0f;
            if (hasDrop) {
                const float straight = Dist2D(dropX - src.zone->x, dropZ - src.zone->z);
                if (useRoadHaul && haveRoadGrid && straight > 25.0f) {
                    const RoadPathResult& rp = s_routeCache.GetOrComputeWithClearedMask(
                        *level.roadGrid, src.zone->x, src.zone->z, dropX, dropZ, levelClearedMask,
                        true, true);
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
                    cost += 45.0f;    // gentle tie-breaker to conserve finite-stock warehouses
                }
            }
            if (cost < bestCost) {
                bestCost = cost;
                bestSrc = &src;
            }
        }
        return bestSrc;
    };

    // Cargo physically on/near the truck right now (packed bed slots + loose/overpacked
    // crates within OverpackRadiusMeters). Guard against warehouse yard stock: when the
    // truck is parked stationary next to a loading zone that supplies this cargo and all
    // detected crates are unpacked and sitting off-bed (>6.5m away), ignore them so an
    // empty truck parked at a warehouse does not trigger false onboard-hold mode.
    auto isStationaryYardStock = [&](const std::string& cid, const CarriedCargo& cc) -> bool {
        if (!gs.valid || gs.speedKmh >= 3.0f) return false;
        if (cc.packedCount > 0 || cc.looseCount <= 0) return false;
        if (cc.minDistMeters <= 6.5f) return false;
        const auto sit = sources.all.find(cid);
        if (sit == sources.all.end()) return false;
        for (const LocalSource& src : sit->second) {
            if (src.zone && src.dist <= 35.0f) return true;
        }
        return false;
    };

    std::map<std::string, CarriedCargo> effectiveCarried;
    bool filteredYardStock = false;
    for (const auto& [cid, cc] : save.carriedCargos) {
        if (cc.total() <= 0) continue;
        if (isStationaryYardStock(cid, cc)) {
            filteredYardStock = true;
            continue;
        }
        effectiveCarried.emplace(cid, cc);
    }
    auto getEffCarried = [&](const std::string& cid, int* packedOut = nullptr,
                             int* looseOut = nullptr) -> int {
        const auto it = effectiveCarried.find(cid);
        if (it == effectiveCarried.end()) {
            if (packedOut) *packedOut = 0;
            if (looseOut) *looseOut = 0;
            return 0;
        }
        if (packedOut) *packedOut = it->second.packedCount;
        if (looseOut) *looseOut = it->second.looseCount;
        return it->second.total();
    };

    auto formatOnboardSummary = [&](const std::map<std::string, CarriedCargo>& carried) -> std::string {
        std::string summary;
        int listed = 0;
        int totalTypes = 0;
        for (const auto& [cid, cc] : carried) {
            if (cc.total() > 0) ++totalTypes;
        }
        for (const auto& [cid, cc] : carried) {
            const int tot = cc.total();
            if (tot <= 0) continue;
            if (listed > 0) summary += " + ";
            summary += std::to_string(tot) + " " + strings.CargoName(cid);
            if (cc.packedCount == 0 && cc.looseCount > 0) {
                summary += " (nearby)";
            } else if (cc.looseCount > 0) {
                summary += " (" + std::to_string(cc.looseCount) + " loose)";
            }
            if (++listed == 3) {
                if (totalTypes > 3) {
                    summary += " +" + std::to_string(totalTypes - 3) + " more";
                }
                break;
            }
        }
        return summary;
    };

    std::set<std::string> carriedCargoIds;
    int carriedTotalUnits = 0;
    for (const auto& [cid, cc] : effectiveCarried) {
        if (cc.total() > 0) {
            carriedCargoIds.insert(cid);
            carriedTotalUnits += cc.total();
        }
    }
    out.onboardHold = save.cargoTelemetryValid && !carriedCargoIds.empty();
    out.onboardUnits = (!filteredYardStock && carriedTotalUnits == 0 && save.totalCarriedUnits > 0)
                           ? save.totalCarriedUnits
                           : carriedTotalUnits;
    if (out.onboardHold) {
        out.onboardSummary = formatOnboardSummary(effectiveCarried);
    }

    struct SpawnSpotEntry {
        const Zone* zone = nullptr;
        int count = 1;
    };
    auto collectUnpickedSpawnSpots = [&](const QuestStage& st, const std::string& cargoId,
                                         bool isQuestActive, int carriedTotal, int neededTotal,
                                         int* rawSpotCountOut = nullptr)
        -> std::vector<SpawnSpotEntry> {
        std::vector<SpawnSpotEntry> spots;
        for (const StageDelivery& sp : st.spawns) {
            if (!sp.map.empty() && sp.map != level.id) continue;
            if (sp.cargo != cargoId) continue;
            if (const Zone* sz = level.FindZone(sp.zone)) {
                auto it = std::find_if(spots.begin(), spots.end(),
                                       [&](const SpawnSpotEntry& e) { return e.zone == sz; });
                if (it != spots.end()) it->count += std::max(1, sp.count);
                else spots.push_back(SpawnSpotEntry{sz, std::max(1, sp.count)});
            }
        }
        if (rawSpotCountOut) *rawSpotCountOut = static_cast<int>(spots.size());
        if (spots.empty()) return spots;

        bool liveMatched = false;
        if (isQuestActive && save.worldCargoPositionsValid) {
            std::vector<Vec3> worldPts;
            if (const auto wIt = save.worldCargoPositions.find(cargoId);
                wIt != save.worldCargoPositions.end()) {
                worldPts = wIt->second;
            }
            int looseSkip = 0;
            if (const auto ecIt = effectiveCarried.find(cargoId); ecIt != effectiveCarried.end()) {
                looseSkip = std::max(0, ecIt->second.looseCount);
            }
            if (looseSkip > 0 && !worldPts.empty() && gs.valid) {
                std::sort(worldPts.begin(), worldPts.end(), [&](const Vec3& a, const Vec3& b) {
                    return Dist2D(a.x - gs.position.x, a.z - gs.position.z) <
                           Dist2D(b.x - gs.position.x, b.z - gs.position.z);
                });
                int erased = 0;
                while (erased < looseSkip && !worldPts.empty() &&
                       Dist2D(worldPts.front().x - gs.position.x,
                              worldPts.front().z - gs.position.z) <= 6.5f) {
                    worldPts.erase(worldPts.begin());
                    ++erased;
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
            if (totalUnits > neededTotal && planner && !planner->visitedPickupKeys.empty()) {
                for (auto it = spots.begin(); it != spots.end() && totalUnits > neededTotal;) {
                    const std::string prefix = it->zone->name + "|";
                    bool vis = false;
                    for (const std::string& vk : planner->visitedPickupKeys) {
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
            if (totalUnits > neededTotal && gs.valid) {
                std::vector<std::pair<float, const Zone*>> nearSpots;
                for (const SpawnSpotEntry& sp : spots) {
                    const float d = Dist2D(sp.zone->x - gs.position.x, sp.zone->z - gs.position.z);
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
    };

    // Cluster live unpacked/loose world cargo on the current map (from SnowRunner's
    // Unified world cargo spots: combines live unpacked cargo clusters
    // (levelSpawnedCargoById / MrNetEntityManager) AND free pre-loaded map trailers
    // (from data/roads/trucks.json `cargo` field), with dedup, skip, and consumption guards.
    struct WorldCargoSpot {
        std::string zoneId;
        std::string label;
        float x = 0.0f;
        float z = 0.0f;
        float dist = 0.0f;
        float relAngle = 0.0f;
        int count = 0;
        bool isPreloadedTrailer = false;
        const WorldVehicleEntry* vehicle = nullptr;
    };
    auto logTrunksPerLoadFor = [](const std::string& cid) -> int {
        if (cid == "CargoLogsShort" || cid == "CargoLogsMedium" || cid == "CargoLogsLong") {
            return 3;
        }
        return 1;
    };
    auto hasLocalNonCraftWarehouse = [&](const std::string& cargoId) -> bool {
        const auto sit = sources.all.find(cargoId);
        if (sit == sources.all.end()) return false;
        for (const LocalSource& src : sit->second) {
            if (src.zone && !src.isCraft) return true;
        }
        return false;
    };
    auto isWorldSpotSkipped = [&](const std::string& spotZoneId) -> bool {
        if (!planner || planner->visitedPickupKeys.empty() || spotZoneId.empty()) return false;
        const std::string prefix = spotZoneId + "|";
        for (const std::string& vk : planner->visitedPickupKeys) {
            if (vk == spotZoneId || vk.rfind(prefix, 0) == 0) return true;
        }
        return false;
    };
    std::unordered_map<std::string, int> deliveredOnMapCache;
    auto deliveredOnMap = [&](const std::string& cargoId) -> int {
        if (auto it = deliveredOnMapCache.find(cargoId); it != deliveredOnMapCache.end()) {
            return it->second;
        }
        int total = 0;
        std::set<std::string> seenQ;
        for (const Quest& q : level.quests) {
            if (!seenQ.insert(q.id).second) continue;
            if (save.HasFinishedQuest(q.id)) {
                for (const QuestStage& st : q.stages) {
                    for (const StageDelivery& sd : st.deliveries) {
                        if (sd.cargo != cargoId) continue;
                        if (!sd.map.empty() && sd.map != level.id) continue;
                        total += std::max(0, sd.count);
                    }
                }
            } else if (auto aIt = activeById.find(q.id); aIt != activeById.end()) {
                const ObjectiveState* act = aIt->second;
                const int curStage = MatchStage(q, act->zones, act);
                for (int si = 0; si < curStage && si < static_cast<int>(q.stages.size()); ++si) {
                    for (const StageDelivery& sd : q.stages[static_cast<size_t>(si)].deliveries) {
                        if (sd.cargo != cargoId) continue;
                        if (!sd.map.empty() && sd.map != level.id) continue;
                        total += std::max(0, sd.count);
                    }
                }
                std::set<int> seenAct;
                for (const CargoNeed& cn : act->cargos) {
                    if (cn.cargo != cargoId) continue;
                    if (!cn.map.empty() && cn.map != level.id) continue;
                    if (cn.actionId > 0 && !seenAct.insert(cn.actionId).second) continue;
                    total += std::max(0, cn.cur);
                }
            }
        }
        deliveredOnMapCache.emplace(cargoId, total);
        return total;
    };
    auto collectWorldCargoSpots = [&](const std::string& cargoId) -> std::vector<WorldCargoSpot> {
        std::vector<WorldCargoSpot> spots;
        if (cargoId.empty()) return spots;

        // Part A: Live loose/unpacked world cargo clusters from game memory.
        if (save.worldCargoPositionsValid) {
            const auto wIt = save.worldCargoPositions.find(cargoId);
            if (wIt != save.worldCargoPositions.end() && !wIt->second.empty()) {
                std::vector<Vec3> pts = wIt->second;
                const int trunksPerLoad = logTrunksPerLoadFor(cargoId);

                // Exclude loose crates already counted on/near the player's own truck.
                int looseOnTruck = 0;
                if (const auto ecIt = effectiveCarried.find(cargoId);
                    ecIt != effectiveCarried.end()) {
                    looseOnTruck = std::max(0, ecIt->second.looseCount) * trunksPerLoad;
                }
                if (looseOnTruck > 0 && gs.valid && !pts.empty()) {
                    std::sort(pts.begin(), pts.end(), [&](const Vec3& a, const Vec3& b) {
                        return Dist2D(a.x - gs.position.x, a.z - gs.position.z) <
                               Dist2D(b.x - gs.position.x, b.z - gs.position.z);
                    });
                    const float truckRadius =
                        std::clamp(cfg.overpackRadiusMeters, 8.0f, 80.0f) + 2.0f;
                    int erased = 0;
                    while (erased < looseOnTruck && !pts.empty() &&
                           Dist2D(pts.front().x - gs.position.x, pts.front().z - gs.position.z) <=
                               truckRadius) {
                        pts.erase(pts.begin());
                        ++erased;
                    }
                }

                // Exclude warehouse yard display crates sitting inside an active local supply zone.
                if (!pts.empty()) {
                    if (const auto sit = sources.all.find(cargoId); sit != sources.all.end()) {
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
                    if (isWorldSpotSkipped(zid)) continue;

                    // Check if this loose cargo sits on/beside a parked trailer or truck on this map.
                    std::string label = "Loose Cargo";
                    if (worldVehicles != nullptr) {
                        float bestVehD = 22.0f;
                        const WorldVehicleEntry* nearVeh = nullptr;
                        for (const WorldVehicleEntry& rawV : *worldVehicles) {
                            WorldVehicleEntry v = resolveLivePos(rawV);
                            if (!v.levelId.empty() && v.levelId != level.id) continue;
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
                    spot.dist = gs.valid ? Dist2D(cx - gs.position.x, cz - gs.position.z) : 0.0f;
                    spot.relAngle = gs.valid ? RelativeBearingRad(gs, cfg, cx - gs.position.x,
                                                                  cz - gs.position.z)
                                             : 0.0f;
                    spot.count = units;
                    spot.isPreloadedTrailer = false;
                    spots.push_back(std::move(spot));
                }
            }
        }

        // Part B: Free pre-loaded map trailers with packed cargo (data/roads/trucks.json).
        if (worldVehicles != nullptr) {
            std::vector<WorldCargoSpot> trailerSpots;
            const int carriedNow = getEffCarried(cargoId);
            for (const WorldVehicleEntry& rawV : *worldVehicles) {
                if (!rawV.levelId.empty() && rawV.levelId != level.id) continue;
                if (!IsFreePreloadedTrailer(rawV)) continue;
                const int trailerUnits = PreloadedCargoCount(rawV, cargoId);
                if (trailerUnits <= 0) continue;

                WorldVehicleEntry v = resolveLivePos(rawV);
                const long qx = std::lround(rawV.x / 20.0f);
                const long qz = std::lround(rawV.z / 20.0f);
                // Shared zoneId across all cargo types on this trailer so multi-cargo trailers
                // coalesce into a single pickup stop!
                const std::string zid =
                    "__trailer_cargo_" + std::to_string(qx) + "_" + std::to_string(qz);
                if (isWorldSpotSkipped(zid)) continue;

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
                if (const auto sit = sources.all.find(cargoId); sit != sources.all.end()) {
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
                    gs.valid ? Dist2D(v.x - gs.position.x, v.z - gs.position.z) : 0.0f;
                // Player-at-trailer guard: if sitting right on this trailer already carrying >= its stock.
                if (gs.valid && dist <= 35.0f && carriedNow >= trailerUnits) continue;

                WorldCargoSpot spot;
                spot.zoneId = zid;
                spot.label = ShortTrailerLabel(rawV);
                spot.x = v.x;
                spot.z = v.z;
                spot.dist = dist;
                spot.relAngle =
                    gs.valid ? RelativeBearingRad(gs, cfg, v.x - gs.position.x, v.z - gs.position.z)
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

            // No-warehouse consumption guard: when this map has NO local non-craft warehouse for
            // `cargoId`, deduct units already delivered on this map + currently carried from
            // static pre-loaded trailer stock so emptied trailers fall through to gateway routing.
            if (!trailerSpots.empty() && !hasLocalNonCraftWarehouse(cargoId)) {
                int remainingConsumed = deliveredOnMap(cargoId) + carriedNow;
                if (remainingConsumed > 0) {
                    for (WorldCargoSpot& ts : trailerSpots) {
                        if (remainingConsumed <= 0) break;
                        const int deduct = std::min(ts.count, remainingConsumed);
                        ts.count -= deduct;
                        remainingConsumed -= deduct;
                    }
                    std::erase_if(trailerSpots,
                                  [](const WorldCargoSpot& ts) { return ts.count <= 0; });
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
    };

    // Road-aware total-trip evaluator comparing world cargo spots (live loose cargo + free
    // pre-loaded trailers) against the best local warehouse.
    // Rules:
    // - When NO non-craft local warehouse exists: always prefer world cargo over crafting/gateway.
    // - When a sufficient non-craft local warehouse DOES exist: only pick a world spot if it has
    //   sufficient stock (`spot.count >= neededCount`) AND beats the warehouse total trip by >120m
    //   (after multi-cargo trailer synergy bonuses).
    auto estimateSegDist = [&](float x0, float z0, float x1, float z1, bool useRoad,
                               bool staticEndpoints) -> float {
        const float straight = Dist2D(x1 - x0, z1 - z0);
        if (!useRoad || !haveRoadGrid || straight <= 25.0f) return straight;
        const RoadPathResult& rp = s_routeCache.GetOrComputeWithClearedMask(
            *level.roadGrid, x0, z0, x1, z1, levelClearedMask, true, staticEndpoints);
        return (rp.valid && rp.roadMeters > 0.0f) ? rp.roadMeters : straight;
    };
    auto chooseBestWorldSpot =
        [&](const std::vector<WorldCargoSpot>& spots, const std::string& cargoId, int neededCount,
            bool hasDrop, float dropX, float dropZ, const std::set<std::string>& preferredZones,
            const std::set<std::string>& wantedCargos, bool useRoad,
            const LocalSource* warehouseSrc) -> const WorldCargoSpot* {
        if (spots.empty()) return nullptr;
        const int need = std::max(1, neededCount);
        const bool haveLocalWh =
            (warehouseSrc != nullptr && warehouseSrc->zone != nullptr && !warehouseSrc->isCraft);
        const bool whSufficient =
            haveLocalWh && (warehouseSrc->stock < 0 || warehouseSrc->stock >= need);

        float whCost = 1e30f;
        if (haveLocalWh) {
            const float whPtoSrc = gs.valid ? estimateSegDist(gs.position.x, gs.position.z,
                                                              warehouseSrc->zone->x,
                                                              warehouseSrc->zone->z, useRoad, false)
                                            : warehouseSrc->dist;
            const float whSrcToDrop =
                hasDrop ? estimateSegDist(warehouseSrc->zone->x, warehouseSrc->zone->z, dropX,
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
            const float pToSpot = gs.valid ? estimateSegDist(gs.position.x, gs.position.z, spot.x,
                                                             spot.z, useRoad, false)
                                           : spot.dist;
            const float spotToDrop =
                hasDrop ? estimateSegDist(spot.x, spot.z, dropX, dropZ, useRoad, true) : 0.0f;
            float cost = pToSpot + spotToDrop;

            // Multi-cargo synergy: zero extra stop if already visiting this exact trailer,
            // or strong bonus when one pre-loaded trailer satisfies multiple needed cargoes.
            if (!preferredZones.empty() && preferredZones.count(spot.zoneId)) {
                cost -= 450.0f;
            } else if (spot.isPreloadedTrailer && spot.vehicle != nullptr &&
                       !wantedCargos.empty()) {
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
    };

    std::set<std::string> trackedCargos;
    std::set<std::string> trackedPickupZones;
    std::unordered_map<std::string, std::string> trackedUnlockableQuests;  // questId -> cargoName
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
        if (!save.tracked.empty() && save.trackedMaps.count(level.id)) resolvedMap = level.id;
        if (resolvedMap.empty() && activeTracked) resolvedMap = activeTracked->map;
        if (resolvedMap.empty() && tq) resolvedMap = level.id;
        out.tracked.mapId = resolvedMap;
        out.tracked.mapName = resolvedMap.empty() ? std::string{} : strings.LevelName(resolvedMap);
        out.tracked.onCurrentMap = !resolvedMap.empty() && resolvedMap == level.id;

        if (tq) {
            out.tracked.stageCount = static_cast<int>(tq->stages.size());
            const int match = MatchStage(*tq, save.trackedZones, activeTracked);
            if (match >= 0) out.tracked.stageIndex = match;
            else if (!tq->stages.empty()) out.tracked.stageIndex = 0;

            out.tracked.blockersTotal = static_cast<int>(tq->blockers.size());
            for (const std::string& b : tq->blockers) {
                if (save.HasFinishedQuest(b)) ++out.tracked.blockersDone;
            }
            if (!tq->stages.empty()) {
                out.tracked.stageZoneIds = tq->stages[out.tracked.stageIndex].zones;
            }
        } else {
            out.tracked.stageZoneIds = save.trackedZones;
        }

        // Resolve tracked target zone early so multi-warehouse source selection can optimize
        // player -> warehouse -> dropoff instead of only player -> warehouse.
        const Zone* preTargetZone = nullptr;
        if (out.tracked.onCurrentMap) {
            float preBestDist = 1e30f;
            const auto considerPre = [&](const std::string& zn) {
                const Zone* z = level.FindZone(zn);
                if (!z) return;
                const float d = Dist2D(z->x - gs.position.x, z->z - gs.position.z);
                if (d < preBestDist) {
                    preBestDist = d;
                    preTargetZone = z;
                }
            };
            for (const std::string& zn : save.trackedZones) considerPre(zn);
            if (!preTargetZone) {
                for (const std::string& zn : out.tracked.stageZoneIds) considerPre(zn);
            }
        }

        // Pre-collect all needed cargo IDs for the tracked stage so multi-cargo trailer
        // synergy is order-independent across rows.
        std::set<std::string> trackedStageNeededCargos;
        if (activeTracked && !activeTracked->cargos.empty()) {
            for (const CargoNeed& cn : activeTracked->cargos) {
                if (out.tracked.onCurrentMap && !cn.map.empty() && cn.map != level.id) continue;
                if (cn.cur < cn.aim) trackedStageNeededCargos.insert(cn.cargo);
            }
        } else if (tq && !tq->stages.empty()) {
            for (const StageDelivery& sd : tq->stages[out.tracked.stageIndex].deliveries) {
                if (out.tracked.onCurrentMap && !sd.map.empty() && sd.map != level.id) continue;
                if (sd.count > 0) trackedStageNeededCargos.insert(sd.cargo);
            }
        }

        std::set<std::string> seenCarriedCargos;
        std::unordered_map<std::string, int> remainingPackedForTracked;
        std::unordered_map<std::string, int> remainingLooseForTracked;
        for (const auto& [cid, cc] : effectiveCarried) {
            if (cc.packedCount > 0) remainingPackedForTracked[cid] = cc.packedCount;
            if (cc.looseCount > 0) remainingLooseForTracked[cid] = cc.looseCount;
        }
        auto populateTrackedSource = [&](TrackedCargoRow& row) {
            row.slots = strings.CargoSlots(row.cargoId);
            int totalPacked = 0, totalLoose = 0;
            if (const auto ecIt = effectiveCarried.find(row.cargoId);
                ecIt != effectiveCarried.end()) {
                totalPacked = ecIt->second.packedCount;
                totalLoose = ecIt->second.looseCount;
            }
            if (seenCarriedCargos.insert(row.cargoId).second) {
                out.tracked.totalOnTruckUnits += (totalPacked + totalLoose);
                out.tracked.totalOnTruckLoose += totalLoose;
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
            AccumulateSlotTotals(toLoad, row.slots, out.tracked.totalRemainingSlots,
                                 out.tracked.hasLogs);

            const Zone* dropZ =
                !row.dropoffZoneId.empty() ? level.FindZone(row.dropoffZoneId) : preTargetZone;
            row.dropoffZoneName =
                dropZ != nullptr
                    ? strings.ZoneName(*dropZ)
                    : (row.dropoffZoneId.empty() ? std::string()
                                                 : PrettifyName(row.dropoffZoneId));
            const LocalSource* chosen = chooseBestSource(
                row.cargoId, dropZ != nullptr, dropZ ? dropZ->x : 0.0f,
                dropZ ? dropZ->z : 0.0f, std::max(1, toLoad), trackedPickupZones, true);

            // Check unpicked stage-spawned world cargo (spawnCargoOnStageActive / spawnCargoOnZoneActive)
            // for the active tracked stage so missions like Lost Bags show remaining spawn spots.
            std::vector<const Zone*> spawnZones;
            float bestSpawnDist = 1e30f;
            if (tq != nullptr && !tq->stages.empty()) {
                const size_t stIdx = std::min<size_t>(
                    static_cast<size_t>(std::max(0, out.tracked.stageIndex)),
                    tq->stages.size() - 1);
                const std::vector<SpawnSpotEntry> unpicked = collectUnpickedSpawnSpots(
                    tq->stages[stIdx], row.cargoId, activeTracked != nullptr,
                    usePacked + useLoose, toLoad);
                for (const SpawnSpotEntry& sp : unpicked) {
                    spawnZones.push_back(sp.zone);
                    const float d =
                        Dist2D(sp.zone->x - gs.position.x, sp.zone->z - gs.position.z);
                    if (d < bestSpawnDist) bestSpawnDist = d;
                }
            }

            // Evaluate unified world cargo spots (live loose cargo + free pre-loaded trailers)
            // against local warehouses using road-aware total trip + sufficiency + synergy.
            const std::vector<WorldCargoSpot> worldSpots =
                spawnZones.empty() ? collectWorldCargoSpots(row.cargoId)
                                   : std::vector<WorldCargoSpot>{};
            int worldSpotsTotalUnits = 0;
            for (const WorldCargoSpot& ws : worldSpots) worldSpotsTotalUnits += ws.count;
            const WorldCargoSpot* bestWorld =
                spawnZones.empty()
                    ? chooseBestWorldSpot(worldSpots, row.cargoId, std::max(1, toLoad),
                                          dropZ != nullptr, dropZ ? dropZ->x : 0.0f,
                                          dropZ ? dropZ->z : 0.0f, trackedPickupZones,
                                          trackedStageNeededCargos, true, chosen)
                    : nullptr;

            if (!spawnZones.empty() && (!chosen || !chosen->zone || bestSpawnDist < chosen->dist)) {
                const Zone* firstSpawn = nullptr;
                float firstDist = 1e30f;
                for (const Zone* sz : spawnZones) {
                    const float d = Dist2D(sz->x - gs.position.x, sz->z - gs.position.z);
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
                    row.sourceZoneName = strings.ZoneName(*firstSpawn);
                    if (spawnZones.size() > 1) {
                        row.sourceZoneName +=
                            " (+" + std::to_string(spawnZones.size() - 1) + ")";
                    }
                    row.sourceX = firstSpawn->x;
                    row.sourceZ = firstSpawn->z;
                    row.sourceDist = firstDist;
                    row.sourceRelAngle = RelativeBearingRad(
                        gs, cfg, firstSpawn->x - gs.position.x, firstSpawn->z - gs.position.z);
                    row.sourceStock = -1;
                    if (toLoad > 0) trackedPickupZones.insert(firstSpawn->name);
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
                row.sourceStock = (bestWorld->count >= toLoad) ? bestWorld->count
                                                               : worldSpotsTotalUnits;
                if (toLoad > 0) trackedPickupZones.insert(bestWorld->zoneId);
                if (worldSpotsTotalUnits < toLoad &&
                    (!chosen || !chosen->zone || chosen->isCraft)) {
                    const RemoteCandidate rc = findRemoteSource(row.cargoId);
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
                row.hasLocalSource = true;
                row.sourceIsCraft = chosen->isCraft;
                row.sourceIsWorldCargo = false;
                row.sourceIsPreloadedTrailer = false;
                row.craftRecipeHint = chosen->craftHint;
                row.craftInputs = chosen->craftInputs;
                row.craftOutCount = chosen->craftOutCount;
                row.sourceZoneId = chosen->zone->name;
                row.sourceZoneName = chosen->zoneDisplayName;
                row.sourceX = chosen->zone->x;
                row.sourceZ = chosen->zone->z;
                row.sourceDist = chosen->dist;
                row.sourceRelAngle = chosen->relAngle;
                row.sourceStock = chosen->stock;
                if (toLoad > 0) trackedPickupZones.insert(chosen->zone->name);
            } else {
                if (auto uit = sources.unlockableBy.find(row.cargoId);
                    uit != sources.unlockableBy.end()) {
                    row.unlockQuestTitle = uit->second;
                    if (toLoad > 0) {
                        if (auto qit = sources.unlockableQuestIdByCargo.find(row.cargoId);
                            qit != sources.unlockableQuestIdByCargo.end()) {
                            trackedUnlockableQuests.try_emplace(qit->second, row.cargoName);
                        }
                    }
                }
                const RemoteCandidate rc = findRemoteSource(row.cargoId);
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
                        if (auto lgit = lockedGatewayByDest.find(rc.mapId);
                            lgit != lockedGatewayByDest.end()) {
                            row.unlockQuestTitle = lgit->second.questTitle;
                        }
                    }
                }
            }
        };

        if (activeTracked && !activeTracked->cargos.empty()) {
            // For multi-map contracts active on this map, filter out foreign-map cargo rows
            // so they don't inflate local slot counts or get routed to a local fallback zone.
            bool filterToCurrentMap = false;
            if (out.tracked.onCurrentMap) {
                for (const CargoNeed& cn : activeTracked->cargos) {
                    if (cn.map.empty() || cn.map == level.id) {
                        filterToCurrentMap = true;
                        break;
                    }
                }
            }
            // Resolve nearest valid dropoff zone on this map per actionId so multi-zone
            // actions preserve their exact dropoff target instead of collapsing by cargoId.
            std::unordered_map<int, const Zone*> bestZoneByAction;
            for (const CargoNeed& cn : activeTracked->cargos) {
                if (filterToCurrentMap && !cn.map.empty() && cn.map != level.id) continue;
                if (cn.actionId <= 0) continue;
                if (const Zone* z = level.FindZone(cn.zone)) {
                    auto it = bestZoneByAction.find(cn.actionId);
                    if (it == bestZoneByAction.end() ||
                        Dist2D(z->x - gs.position.x, z->z - gs.position.z) <
                            Dist2D(it->second->x - gs.position.x, it->second->z - gs.position.z)) {
                        bestZoneByAction[cn.actionId] = z;
                    }
                }
            }
            std::set<int> seenAction;
            for (const CargoNeed& cn : activeTracked->cargos) {
                if (filterToCurrentMap && !cn.map.empty() && cn.map != level.id) continue;
                if (cn.actionId > 0 && !seenAction.insert(cn.actionId).second) continue;
                if (cn.cur < cn.aim) trackedCargos.insert(cn.cargo);
                TrackedCargoRow row;
                row.cargoId = cn.cargo;
                row.actionId = cn.actionId;
                row.cargoName = strings.CargoName(cn.cargo);
                if (cn.actionId > 0) {
                    if (auto zit = bestZoneByAction.find(cn.actionId);
                        zit != bestZoneByAction.end() && zit->second) {
                        row.dropoffZoneId = zit->second->name;
                    }
                } else if (const Zone* z = level.FindZone(cn.zone)) {
                    row.dropoffZoneId = z->name;
                }
                row.cur = cn.cur;
                row.aim = cn.aim;
                populateTrackedSource(row);
                out.tracked.cargoRows.push_back(std::move(row));
            }
        } else if (tq && !tq->stages.empty()) {
            const QuestStage& st = tq->stages[out.tracked.stageIndex];
            bool filterToCurrentMap = false;
            if (out.tracked.onCurrentMap) {
                for (const StageDelivery& sd : st.deliveries) {
                    if (sd.map.empty() || sd.map == level.id) {
                        filterToCurrentMap = true;
                        break;
                    }
                }
            }
            for (const StageDelivery& sd : st.deliveries) {
                if (filterToCurrentMap && !sd.map.empty() && sd.map != level.id) continue;
                trackedCargos.insert(sd.cargo);
                TrackedCargoRow row;
                row.cargoId = sd.cargo;
                row.cargoName = strings.CargoName(sd.cargo);
                if (const Zone* z = level.FindZone(sd.zone)) {
                    row.dropoffZoneId = z->name;
                }
                row.cur = 0;
                row.aim = sd.count;
                populateTrackedSource(row);
                out.tracked.cargoRows.push_back(std::move(row));
            }
        }
        // Include non-cargo Trailer / Repair / Visit objectives in the tracked Mission Ledger
        // so mixed stages (e.g., Winter Stores) and pure vehicle tasks remain visible.
        if (activeTracked) {
            for (const TruckNeed& tn : activeTracked->trucks) {
                const WorldVehicleEntry* veh = findRegionVehicle(tn.truckId);
                TrackedCargoRow row;
                row.kind = TrackedRowKind::Trailer;
                row.truckId = tn.truckId;
                row.cargoName = formatVehicleLabel(tn.truckId, veh);
                row.dropoffZoneId = tn.zone;
                const Zone* dz = level.FindZone(tn.zone);
                row.dropoffZoneName =
                    dz ? strings.ZoneName(*dz)
                       : (tn.zone.empty() ? std::string{} : PrettifyName(tn.zone));
                row.cur = tn.delivered ? 1 : 0;
                row.aim = 1;
                row.slots = 0;
                row.completed = tn.delivered;
                if (!tn.delivered && veh) {
                    if (veh->levelId.empty() || veh->levelId == level.id) {
                        row.hasLocalSource = true;
                        row.sourceZoneId = "__veh_" + tn.truckId;
                        row.sourceZoneName = row.cargoName;
                        row.sourceX = veh->x;
                        row.sourceZ = veh->z;
                        row.sourceDist = Dist2D(veh->x - gs.position.x, veh->z - gs.position.z);
                        row.sourceRelAngle = RelativeBearingRad(
                            gs, cfg, veh->x - gs.position.x, veh->z - gs.position.z);
                    } else {
                        row.remoteMapName = strings.LevelName(veh->levelId);
                        const GatewayHopResult gw = findNextGatewayToward(veh->levelId);
                        if (gw.gateway) {
                            row.hasGateway = true;
                            row.gatewayZoneName = strings.ZoneName(*gw.gateway);
                            row.gatewayX = gw.gateway->x;
                            row.gatewayZ = gw.gateway->z;
                            row.gatewayDist =
                                Dist2D(gw.gateway->x - gs.position.x, gw.gateway->z - gs.position.z);
                            row.gatewayRelAngle = RelativeBearingRad(
                                gs, cfg, gw.gateway->x - gs.position.x,
                                gw.gateway->z - gs.position.z);
                        }
                    }
                    if (isMissionTrailerHitched(tn.truckId, veh)) {
                        row.onTruckPacked = 1;
                    }
                }
                out.tracked.cargoRows.push_back(std::move(row));
            }
            for (const RepairNeed& rn : activeTracked->repairs) {
                const WorldVehicleEntry* veh = findRegionVehicle(rn.truckId);
                TrackedCargoRow row;
                row.kind = TrackedRowKind::Repair;
                row.truckId = rn.truckId;
                row.cargoName = ((!rn.repaired && !rn.refueled)
                                     ? "Repair & Refuel "
                                     : (!rn.repaired ? "Repair " : "Refuel ")) +
                                formatVehicleLabel(rn.truckId, veh);
                row.cur = (rn.repaired && rn.refueled) ? 1 : 0;
                row.aim = 1;
                row.slots = 0;
                row.completed = (rn.repaired && rn.refueled);
                out.tracked.cargoRows.push_back(std::move(row));
            }
            for (const VisitNeed& vn : activeTracked->visits) {
                TrackedCargoRow row;
                row.kind = TrackedRowKind::Visit;
                row.cargoName = "Visit " + strings.ZoneIdName(vn.zone);
                row.dropoffZoneId = vn.zone;
                if (const Zone* vz = level.FindZone(vn.zone)) {
                    row.dropoffZoneName = strings.ZoneName(*vz);
                } else {
                    row.dropoffZoneName = PrettifyName(vn.zone);
                }
                row.cur = vn.visited ? 1 : 0;
                row.aim = 1;
                row.slots = 0;
                row.completed = vn.visited;
                out.tracked.cargoRows.push_back(std::move(row));
            }
        } else if (tq && !tq->stages.empty()) {
            const QuestStage& st = tq->stages[out.tracked.stageIndex];
            for (const StageTruck& tr : st.trucks) {
                if (!tr.map.empty() && tr.map != level.id) continue;
                const WorldVehicleEntry* veh = findRegionVehicle(tr.truckId);
                TrackedCargoRow row;
                row.kind = TrackedRowKind::Trailer;
                row.truckId = tr.truckId;
                row.cargoName = formatVehicleLabel(tr.truckId, veh);
                row.dropoffZoneId = tr.zone;
                const Zone* dz = level.FindZone(tr.zone);
                row.dropoffZoneName =
                    dz ? strings.ZoneName(*dz)
                       : (tr.zone.empty() ? std::string{} : PrettifyName(tr.zone));
                row.aim = 1;
                out.tracked.cargoRows.push_back(std::move(row));
            }
            for (const StageTruck& rp : st.repairs) {
                if (!rp.map.empty() && rp.map != level.id) continue;
                const WorldVehicleEntry* veh = findRegionVehicle(rp.truckId);
                TrackedCargoRow row;
                row.kind = TrackedRowKind::Repair;
                row.truckId = rp.truckId;
                row.cargoName = "Repair & Refuel " + formatVehicleLabel(rp.truckId, veh);
                row.aim = 1;
                out.tracked.cargoRows.push_back(std::move(row));
            }
        }
        if (out.tracked.cargoRows.empty() && !save.trackedProgress.empty()) {
            out.tracked.fallbackSummary = save.trackedProgress;
        }

        if (out.tracked.onCurrentMap) {
            if (preTargetZone) {
                const float bestDist =
                    Dist2D(preTargetZone->x - gs.position.x, preTargetZone->z - gs.position.z);
                out.tracked.hasTargetZone = true;
                out.tracked.targetZoneId = preTargetZone->name;
                out.tracked.targetZoneName = strings.ZoneName(*preTargetZone);
                out.tracked.targetX = preTargetZone->x;
                out.tracked.targetZ = preTargetZone->z;
                out.tracked.targetDist = bestDist;
                out.tracked.targetRelAngle = RelativeBearingRad(
                    gs, cfg, preTargetZone->x - gs.position.x, preTargetZone->z - gs.position.z);
                trackedTargetX = preTargetZone->x;
                trackedTargetZ = preTargetZone->z;
                haveTrackedTarget = true;
            } else if (activeTracked && !activeTracked->repairs.empty()) {
                // Tracked repair/refuel stage has no zone in SnowRunner; anchor directly at the
                // broken vehicle's world coordinates from trucks.json.
                for (const RepairNeed& rn : activeTracked->repairs) {
                    if (rn.repaired && rn.refueled) continue;
                    const WorldVehicleEntry* veh = findWorldVehicle(rn.truckId);
                    if (!veh) continue;
                    const float dx = veh->x - gs.position.x;
                    const float dz = veh->z - gs.position.z;
                    const std::string vLabel = formatVehicleLabel(rn.truckId, veh);
                    const char* verb = (!rn.repaired && !rn.refueled)
                                           ? "Repair & Refuel "
                                           : (!rn.repaired ? "Repair " : "Refuel ");
                    out.tracked.hasTargetZone = true;
                    out.tracked.targetZoneId = "__repair_" + rn.truckId;
                    out.tracked.targetZoneName = std::string(verb) + vLabel;
                    out.tracked.targetX = veh->x;
                    out.tracked.targetZ = veh->z;
                    out.tracked.targetDist = Dist2D(dx, dz);
                    out.tracked.targetRelAngle = RelativeBearingRad(gs, cfg, dx, dz);
                    trackedTargetX = veh->x;
                    trackedTargetZ = veh->z;
                    haveTrackedTarget = true;
                    break;
                }
            }
        }
    }
    PopulateRigCapacitySummary(out.tracked, save, strings,
                               planner != nullptr && planner->allowOverpack);

    const bool manualBudget = (planner != nullptr) && planner->slotBudgetManual;
    const int slotBudget =
        (out.tracked.capacityKnown && out.tracked.capacitySlots > 0 && !manualBudget)
            ? out.tracked.capacitySlots
            : (planner != nullptr ? planner->slotBudget : cfg.routeSlotBudget);
    const bool allowOverpack = (planner != nullptr) && planner->allowOverpack;
    const int bundleBudget = (slotBudget > 0 && allowOverpack)
                                 ? (slotBudget + kOverpackSlotAllowance)
                                 : slotBudget;
    const bool capacityAuthoritative = out.tracked.capacityKnown || manualBudget;
    const int freeCarrySlots =
        (bundleBudget > 0) ? std::max(0, bundleBudget - out.tracked.occupiedSlots) : 9999;

    // "Ready to deliver": every remaining unit of a job's current stage is already on the
    // truck, so the next action is a drop-off instead of another pickup.
    {
        auto stageNeeds = [&](const ObjectiveState& o,
                              std::unordered_map<std::string, int>& need) {
            need.clear();
            std::set<int> seenAct;
            for (const CargoNeed& c : o.cargos) {
                if (!c.map.empty() && c.map != level.id) continue;
                if (c.actionId > 0 && !seenAct.insert(c.actionId).second) continue;
                const int rem = std::max(0, c.aim - c.cur);
                if (rem > 0) need[c.cargo] += rem;
            }
            return !need.empty();
        };
        auto isReady = [&](const ObjectiveState& o,
                           std::unordered_map<std::string, int>& need) {
            if (!stageNeeds(o, need)) return false;
            // A stage is only fully ready-to-deliver if it has no remaining local truck
            // recoveries, visits, or repairs blocking stage completion.
            for (const TruckNeed& tn : o.trucks) {
                if (!tn.delivered && (tn.map.empty() || tn.map == level.id)) return false;
            }
            for (const VisitNeed& vn : o.visits) {
                if (!vn.visited && (vn.map.empty() || vn.map == level.id)) return false;
            }
            for (const RepairNeed& rn : o.repairs) {
                if (!rn.repaired || !rn.refueled) return false;
            }
            if (o.hasRepair && o.repairs.empty()) return false;
            for (const auto& [cid, n] : need) {
                if (getEffCarried(cid) < n) return false;
            }
            return true;
        };
        std::unordered_map<std::string, int> need;
        if (!save.tracked.empty()) {
            if (auto it = activeById.find(save.tracked); it != activeById.end()) {
                if (isReady(*it->second, need)) {
                    out.tracked.readyNow = true;
                    const Zone* rz = nullptr;
                    for (const CargoNeed& c : it->second->cargos) {
                        if (!c.map.empty() && c.map != level.id) continue;
                        if (c.aim <= c.cur) continue;
                        rz = level.FindZone(c.zone);
                        if (rz != nullptr) break;
                    }
                    if (rz != nullptr) {
                        out.tracked.readyZoneName = strings.ZoneName(*rz);
                        out.tracked.readyDist =
                            Dist2D(rz->x - gs.position.x, rz->z - gs.position.z);
                    } else if (out.tracked.hasTargetZone) {
                        out.tracked.readyZoneName = out.tracked.targetZoneName;
                        out.tracked.readyDist = out.tracked.targetDist;
                    }
                }
            }
        }
        for (const ObjectiveState& o : save.active) {
            if (o.finished || save.IsTrackedQuest(o.id) || save.HasFinishedQuest(o.id)) continue;
            if (isReady(o, need)) ++out.otherReadyJobs;
        }
    }

    // Build multi-leg active route polyline (waypoints -> 2-leg tracked -> gateway/pickups -> forward heading)
    // and record any broken bridges/roadblocks that force our tracked route to detour.
    struct RouteSeg {
        float x0 = 0.0f;
        float z0 = 0.0f;
        float x1 = 0.0f;
        float z1 = 0.0f;
        float len = 0.0f;
    };
    std::vector<RouteSeg> routeSegs;
    std::vector<Vec2> activeRoadPolyline;
    std::set<std::string> trackedRouteBlockerIds;
    const auto addSeg = [&](float x0, float z0, float x1, float z1) {
        const float len = Dist2D(x1 - x0, z1 - z0);
        if (len <= 25.0f) return;
        routeSegs.push_back(RouteSeg{x0, z0, x1, z1, len});
        if (haveRoadGrid) {
            const bool isStaticLeg = !(std::fabs(x0 - gs.position.x) < 1e-3f &&
                                       std::fabs(z0 - gs.position.z) < 1e-3f);
            const RoadPathResult& rp = s_routeCache.GetOrComputeWithClearedMask(
                *level.roadGrid, x0, z0, x1, z1, levelClearedMask, true, isStaticLeg);
            if (rp.detouredAroundBlocker && !rp.avoidedBlockerQuestId.empty()) {
                trackedRouteBlockerIds.insert(rp.avoidedBlockerQuestId);
            }
            if (rp.valid && rp.points.size() >= 2) {
                for (size_t pi = 0; pi < rp.points.size(); ++pi) {
                    if (!activeRoadPolyline.empty() && pi == 0 &&
                        Dist2D(activeRoadPolyline.back().x - rp.points[0].x,
                               activeRoadPolyline.back().z - rp.points[0].z) < 2.0f) {
                        continue;
                    }
                    activeRoadPolyline.push_back(rp.points[pi]);
                }
            }
        }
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
                if (row.kind != TrackedRowKind::Cargo) continue;
                if (row.cur >= row.aim) continue;
                const Zone* rowDrop = !row.dropoffZoneId.empty()
                                          ? level.FindZone(row.dropoffZoneId)
                                          : nullptr;
                const float dxTarget = rowDrop ? rowDrop->x : trackedTargetX;
                const float dzTarget = rowDrop ? rowDrop->z : trackedTargetZ;
                if (row.hasLocalSource) {
                    const Zone* sz = level.FindZone(row.sourceZoneId);
                    if (!sz) continue;
                    if (Dist2D(sz->x - dxTarget, sz->z - dzTarget) <= 60.0f) continue;
                    if (row.sourceDist < bestPkDist) {
                        bestPkDist = row.sourceDist;
                        bestPk = sz;
                    }
                    if (addedSources < 2) {
                        addSeg(gs.position.x, gs.position.z, sz->x, sz->z);
                        addSeg(sz->x, sz->z, dxTarget, dzTarget);
                        ++addedSources;
                    }
                } else {
                    // Dropped/world-spawn tracked cargo (e.g. Lost Cargo): trace player -> pallet -> dropoff
                    const Quest* tq = level.FindQuest(out.tracked.questId);
                    const std::string giverId = tq ? tq->giver : std::string{};
                    for (const std::string& zn : out.tracked.stageZoneIds) {
                        if (zn == giverId || zn == row.dropoffZoneId || zn == out.tracked.targetZoneId)
                            continue;
                        if (const Zone* pz = level.FindZone(zn)) {
                            addSeg(gs.position.x, gs.position.z, pz->x, pz->z);
                            addSeg(pz->x, pz->z, dxTarget, dzTarget);
                            ++addedSources;
                            break;
                        }
                    }
                }
            }
            bool hasCargoRows = false;
            for (const TrackedCargoRow& tr : out.tracked.cargoRows) {
                if (tr.kind == TrackedRowKind::Cargo) {
                    hasCargoRows = true;
                    break;
                }
            }
            if (!hasCargoRows) {
                // Tracked vehicle/trailer recovery: trace player -> stuck vehicle -> dropoff
                const auto trActIt = activeById.find(save.tracked);
                if (trActIt != activeById.end() && !trActIt->second->trucks.empty()) {
                    for (const TruckNeed& tn : trActIt->second->trucks) {
                        if (tn.delivered) continue;
                        if (!tn.map.empty() && tn.map != level.id) continue;
                        const WorldVehicleEntry* veh = findWorldVehicle(tn.truckId);
                        const Zone* dz = level.FindZone(tn.zone);
                        if (veh && dz) {
                            addSeg(gs.position.x, gs.position.z, veh->x, veh->z);
                            addSeg(veh->x, veh->z, dz->x, dz->z);
                            ++addedSources;
                            break;
                        }
                    }
                } else if (const Quest* tq = level.FindQuest(save.tracked);
                           tq && !tq->stages.empty()) {
                    const size_t stIdx = std::min<size_t>(
                        static_cast<size_t>(std::max(0, out.tracked.stageIndex)),
                        tq->stages.size() - 1);
                    const QuestStage& tst = tq->stages[stIdx];
                    for (const StageTruck& tr : tst.trucks) {
                        if (!tr.map.empty() && tr.map != level.id) continue;
                        const WorldVehicleEntry* veh = findWorldVehicle(tr.truckId);
                        const Zone* dz = level.FindZone(tr.zone);
                        if (veh && dz) {
                            addSeg(gs.position.x, gs.position.z, veh->x, veh->z);
                            addSeg(veh->x, veh->z, dz->x, dz->z);
                            ++addedSources;
                            break;
                        }
                    }
                }
            }
            if ((!bestPk && addedSources == 0) || routeSegs.empty()) {
                addSeg(gs.position.x, gs.position.z, trackedTargetX, trackedTargetZ);
            }
        } else if (out.tracked.hasTracked && !out.tracked.onCurrentMap) {
            for (const TrackedCargoRow& row : out.tracked.cargoRows) {
                if (row.kind != TrackedRowKind::Cargo) continue;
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
        if (activeRoadPolyline.size() >= 2) {
            const PolylineProximity prox =
                EvalPolylineProximity(activeRoadPolyline, zx, zz, cfg.routeCorridorMeters);
            return {prox.withinCorridor,
                    prox.withinCorridor ? (prox.minDistanceMeters * 2.0f) : 0.0f};
        }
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
    std::unordered_map<std::string, int> surplusCarriedForOnboard;
    for (const auto& [cid, cc] : effectiveCarried) {
        if (cc.total() > 0) surplusCarriedForOnboard[cid] = cc.total();
    }
    if (out.tracked.hasTracked && out.tracked.onCurrentMap) {
        for (const TrackedCargoRow& r : out.tracked.cargoRows) {
            if (r.kind != TrackedRowKind::Cargo) continue;
            const int rem = std::max(0, r.aim - r.cur);
            if (rem <= 0) continue;
            auto& d = demandMap[r.cargoId];
            d.cargoName = r.cargoName;
            d.totalNeeded += rem;
            d.trackedNeeded += rem;
            d.jobs.insert(out.tracked.questId);
            if (auto sit = surplusCarriedForOnboard.find(r.cargoId);
                sit != surplusCarriedForOnboard.end()) {
                sit->second = std::max(0, sit->second - rem);
            }
        }
    }

    std::vector<TripSuggestion> tripCandidates;

    std::set<std::string> processedQuests;
    for (const Quest& q : level.quests) {
        if (!processedQuests.insert(q.id).second) continue;
        if (save.HasFinishedQuest(q.id)) continue;

        const bool isTracked = save.IsTrackedQuest(q.id);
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
            else if (save.HasDiscoveredQuest(q.id)) status = QuestStatus::Discovered;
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
        std::vector<QuestTruckLeg> questTruckLegs;
        std::vector<QuestRepairLeg> questRepairLegs;
        std::vector<const Zone*> questVisitZones;
        std::set<std::string> seenVisitZoneNames;
        bool hasUnresolvedCrossMapTruck = false;

        const size_t currentStageIdx = [&]() -> size_t {
            if (q.stages.empty()) return 0;
            if (isActive) {
                const int m = MatchStage(q, activeIt->second->zones, activeIt->second);
                if (m >= 0 && static_cast<size_t>(m) < q.stages.size()) {
                    return static_cast<size_t>(m);
                }
            }
            return 0;
        }();
        const bool hasMoreStages =
            !q.stages.empty() && (currentStageIdx + 1 < q.stages.size());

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
                    const WorldVehicleEntry* veh = findWorldVehicle(tn.truckId);
                    const std::string vLabel = formatVehicleLabel(tn.truckId, veh);
                    if (!za->nonCargo.empty()) za->nonCargo += ", ";
                    za->nonCargo += veh ? ("Tow " + vLabel) : FormatTruckDelivery(tn.truckId);
                    questTruckLegs.push_back(QuestTruckLeg{tn.truckId, vLabel, veh, za->zone});
                    if (!veh) hasUnresolvedCrossMapTruck = true;
                }
            }
            for (const VisitNeed& vn : st.visits) {
                if (vn.visited) continue;
                if (!vn.map.empty() && vn.map != level.id) continue;
                if (ZoneAccum* za = getAccum(vn.zone)) {
                    if (za->nonCargo.empty()) za->nonCargo = "Visit " + strings.ZoneName(*za->zone);
                    if (seenVisitZoneNames.insert(za->zone->name).second) {
                        questVisitZones.push_back(za->zone);
                    }
                }
            }
            for (const RepairNeed& rn : st.repairs) {
                if (rn.repaired && rn.refueled) continue;
                const WorldVehicleEntry* veh = findWorldVehicle(rn.truckId);
                if (!veh) continue;
                questRepairLegs.push_back(QuestRepairLeg{
                    rn.truckId, formatVehicleLabel(rn.truckId, veh), veh, !rn.repaired, !rn.refueled});
            }
        } else if (!q.stages.empty()) {
            const QuestStage& st = q.stages.front();
            int nextSyntheticActionId = 1;
            for (const StageDelivery& sd : st.deliveries) {
                if (!sd.map.empty() && sd.map != level.id) continue;
                if (sd.count <= 0) continue;
                if (ZoneAccum* za = getAccum(sd.zone)) {
                    const int s = strings.CargoSlots(sd.cargo);
                    za->cargos.push_back(PinCargoItem{sd.cargo, strings.CargoName(sd.cargo),
                                                      sd.count, sd.count, s,
                                                      nextSyntheticActionId++});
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
                    const WorldVehicleEntry* veh = findWorldVehicle(tr.truckId);
                    const std::string vLabel = formatVehicleLabel(tr.truckId, veh);
                    if (!za->nonCargo.empty()) za->nonCargo += ", ";
                    za->nonCargo += veh ? ("Tow " + vLabel) : FormatTruckDelivery(tr.truckId);
                    questTruckLegs.push_back(QuestTruckLeg{tr.truckId, vLabel, veh, za->zone});
                    if (!veh) hasUnresolvedCrossMapTruck = true;
                }
            }
            for (const StageZoneRef& vr : st.visits) {
                if (!vr.map.empty() && vr.map != level.id) continue;
                if (ZoneAccum* za = getAccum(vr.zone)) {
                    if (za->nonCargo.empty()) za->nonCargo = "Visit " + strings.ZoneName(*za->zone);
                    if (seenVisitZoneNames.insert(za->zone->name).second) {
                        questVisitZones.push_back(za->zone);
                    }
                }
            }
            for (const StageZoneRef& ar : st.actions) {
                if (!ar.map.empty() && ar.map != level.id) continue;
                if (ZoneAccum* za = getAccum(ar.zone)) {
                    if (za->nonCargo.empty()) za->nonCargo = "Action at " + strings.ZoneName(*za->zone);
                    if (seenVisitZoneNames.insert(za->zone->name).second) {
                        questVisitZones.push_back(za->zone);
                    }
                }
            }
            for (const StageTruck& rp : st.repairs) {
                if (!rp.map.empty() && rp.map != level.id) continue;
                const WorldVehicleEntry* veh = findWorldVehicle(rp.truckId);
                if (!veh) continue;
                questRepairLegs.push_back(QuestRepairLeg{
                    rp.truckId, formatVehicleLabel(rp.truckId, veh), veh, true, true});
            }
            // Unaccepted repair-first tasks (Stage 0 empty, Stage 1 tows the repaired truck):
            // surface the Stage 0 broken vehicle using Stage 1's truckId so repair tasks appear!
            if (zoneOrder.empty() && questRepairLegs.empty() && st.deliveries.empty() &&
                st.trucks.empty() && st.visits.empty() && st.actions.empty() &&
                q.stages.size() >= 2) {
                for (const StageTruck& tr : q.stages[1].trucks) {
                    if (!tr.map.empty() && tr.map != level.id) continue;
                    const WorldVehicleEntry* veh = findWorldVehicle(tr.truckId);
                    if (!veh) continue;
                    questRepairLegs.push_back(QuestRepairLeg{
                        tr.truckId, formatVehicleLabel(tr.truckId, veh), veh, true, true});
                }
            }
        }

        if (zoneOrder.empty() && questRepairLegs.empty()) continue;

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

        // Repair/refuel pins for broken vehicles on this map (when no delivery/visit zone exists)
        for (const QuestRepairLeg& rleg : questRepairLegs) {
            if (!rleg.veh) continue;
            const float dx = rleg.veh->x - gs.position.x;
            const float dz = rleg.veh->z - gs.position.z;
            const float dist = Dist2D(dx, dz);
            const float relAng = RelativeBearingRad(gs, cfg, dx, dz);
            const auto [onRoute, detour] =
                isTracked ? std::pair<bool, float>{false, 0.0f}
                          : evalRouteProximity(rleg.veh->x, rleg.veh->z);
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
                out.pins.push_back(std::move(pin));
            }
        }

        // Build Quick Wins & On-Route TripSuggestions for non-tracked open quests
        if (!isTracked) {
            const Zone* taskGiverZone =
                (status != QuestStatus::Active && q.kind == "task" && !q.giver.empty())
                    ? level.FindZone(q.giver)
                    : nullptr;
            const bool oneCargoLeft =
                (questCargoMap.size() == 1) && questTruckLegs.empty() && questVisitZones.empty() &&
                questRepairLegs.empty() && !hasMoreStages;
            bool emittedAnyForQuest = false;

            // SnowRunner progression force-multipliers:
            // 1. Clearing a bridge/roadblock that is CURRENTLY forcing our tracked route to detour!
            // 2. Unlocking a local warehouse/craft that supplies cargo our tracked mission lacks!
            // 3. Tiered infrastructure value (Garage > Gateway/Fuel > Bridge/Roadblock > Supply)
            //    plus downstream unlock count (quests waiting on this quest as a blocker).
            const bool clearsDetour = trackedRouteBlockerIds.count(q.id) != 0;
            const auto unlocksTrackedIt = trackedUnlockableQuests.find(q.id);
            const bool unlocksTrackedCargo = (unlocksTrackedIt != trackedUnlockableQuests.end());
            const int unlocksDownstream = [&]() {
                const auto dit = directUnlocksCount.find(q.id);
                return dit != directUnlocksCount.end() ? dit->second : 0;
            }();
            const int infraTierScore = [&]() {
                int s = std::min(6, unlocksDownstream) * 350;
                if (clearsDetour) s += 8500;
                if (unlocksTrackedCargo) s += 8200;
                if (q.infraTag == "UNLOCKS GARAGE") s += 4200;
                else if (q.infraTag == "UNLOCKS GATEWAY" || q.infraTag == "UNLOCKS FUEL") s += 3400;
                else if (q.infraTag == "BRIDGE" || q.infraTag == "ROADBLOCK") s += 2600;
                else if (!q.infraTag.empty()) s += 2400;
                return s;
            }();
            const int statusBonus = (status == QuestStatus::Active)
                                        ? 1400
                                        : (status == QuestStatus::Contract
                                               ? 950
                                               : (status == QuestStatus::Discovered ? 500 : 200));

            // A. Cargo delivery legs (multi-warehouse optimal source OR world-dropped cargo zones)
            for (const auto& [ckey, cdb] : questCargoMap) {
                (void)ckey;
                const std::string& cid = cdb.cargoId;
                if (!cdb.nearestDrop || cdb.totalRemaining <= 0) continue;

                const Zone* dp = cdb.nearestDrop;
                const auto scIt = surplusCarriedForOnboard.find(cid);
                const int surplusNow = (scIt != surplusCarriedForOnboard.end()) ? scIt->second : 0;
                // SnowRunner allows dropping onboard cargo into ANY already-accepted parallel
                // mission even while another mission is focused/tracked on the top HUD.
                // Surface onboard delivery for parallel Active missions when they clear a
                // detour blocking the tracked route OR lie closer than the tracked dropoff.
                int carriedNow = surplusNow;
                if (status == QuestStatus::Active) {
                    const float dpDistNow =
                        Dist2D(dp->x - gs.position.x, dp->z - gs.position.z);
                    const bool closerThanTracked =
                        !out.tracked.hasTargetZone ||
                        (dpDistNow <= 450.0f && dpDistNow + 80.0f < out.tracked.targetDist);
                    if (clearsDetour || closerThanTracked) {
                        carriedNow = std::max(surplusNow, getEffCarried(cid));
                    }
                }
                const int stillMissing = std::max(0, cdb.totalRemaining - carriedNow);

                // Collect remaining unpicked spawn spots early so partial-carry missions know
                // whether more scattered pickups fit before heading to dropoff.
                int rawStageSpawnCount = 0;
                std::vector<SpawnSpotEntry> spawnSpots;
                float nearestSpawnDist = 1e30f;
                if (currentStageIdx < q.stages.size()) {
                    spawnSpots = collectUnpickedSpawnSpots(q.stages[currentStageIdx], cid,
                                                           isActive, carriedNow, stillMissing,
                                                           &rawStageSpawnCount);
                    for (const SpawnSpotEntry& sp : spawnSpots) {
                        const float d =
                            Dist2D(sp.zone->x - gs.position.x, sp.zone->z - gs.position.z);
                        if (d < nearestSpawnDist) nearestSpawnDist = d;
                    }
                }

                const int perUnit = cdb.hasLogs ? 0 : std::max(1, cdb.perUnitSlots);
                const int fitMore = cdb.hasLogs ? 0 : (freeCarrySlots / perUnit);
                const int canPickMore = std::min(stillMissing, fitMore);
                const std::string qckey = q.id + "\n" + cid;
                const bool isSelectedKey =
                    (planner != nullptr && planner->selectedKeys.count(qckey) != 0);
                const bool isAutoRouting = (planner != nullptr && planner->autoBundle);
                const bool hasMultiSpots =
                    (spawnSpots.size() > 1 || rawStageSpawnCount > 1);
                const bool shouldTopUpFirst =
                    carriedNow > 0 && canPickMore > 0 &&
                    (isSelectedKey || isAutoRouting || hasMultiSpots);
                const bool overpackWouldFinish =
                    !allowOverpack && slotBudget > 0 && !cdb.hasLogs &&
                    stillMissing > canPickMore &&
                    (out.tracked.occupiedSlots + stillMissing * perUnit) <=
                        (slotBudget + kOverpackSlotAllowance);

                auto emitDeliveryOnly = [&]() {
                    const int deliverable = std::min(carriedNow, cdb.totalRemaining);
                    const auto [dpOnRoute, dpDet] = evalRouteProximity(dp->x, dp->z);
                    const bool sameDrop =
                        haveTrackedTarget &&
                        (dp->name == out.tracked.targetZoneId ||
                         Dist2D(dp->x - trackedTargetX, dp->z - trackedTargetZ) <= 150.0f);
                    float totalDist = cdb.dropDist;
                    int stops = 1;
                    if (taskGiverZone &&
                        Dist2D(taskGiverZone->x - dp->x, taskGiverZone->z - dp->z) > 60.0f) {
                        totalDist =
                            Dist2D(taskGiverZone->x - gs.position.x,
                                   taskGiverZone->z - gs.position.z) +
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
                    ts.dropoffZoneName = strings.ZoneName(*dp);
                    ts.dropoffX = dp->x;
                    ts.dropoffZ = dp->z;
                    ts.dropoffDist = cdb.dropDist;
                    ts.dropoffRelAngle = cdb.dropRelAngle;
                    ts.totalTripMeters = totalDist;
                    ts.onRoute = dpOnRoute || sameDrop;
                    ts.detourMeters = sameDrop ? 0.0f : dpDet;
                    ts.sameDropoff = sameDrop;
                    ts.clearsTrackedDetour = clearsDetour;
                    ts.unlocksTrackedCargo = unlocksTrackedCargo;
                    ts.actionHint = "Deliver onboard " + cdb.cargoName + " x" +
                                    std::to_string(deliverable);
                    if (sameDrop) ts.actionHint += " (same dropoff)";
                    else if (clearsDetour) ts.actionHint += " (clears route)";
                    ts.score = 20000 + (sameDrop ? 2500 : 0) + (dpOnRoute ? 1200 : 0) +
                               std::min(2500, infraTierScore / 3) + statusBonus / 2 -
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
                std::vector<std::string> extraPalletZoneIds;
                std::vector<PickupSpot> extraPalletSpots;

                // Choose optimal warehouse for (player -> warehouse -> dropoff), preferring
                // co-loading at a warehouse the tracked mission is ALREADY visiting, and also
                // consider sufficient free pre-loaded trailers / live loose cargo on this map!
                const LocalSource* chosenSrc = chooseBestSource(
                    cid, true, dp->x, dp->z, pickTarget, trackedPickupZones);
                const std::vector<WorldCargoSpot> qwWorldSpots =
                    spawnSpots.empty() ? collectWorldCargoSpots(cid)
                                       : std::vector<WorldCargoSpot>{};
                const WorldCargoSpot* qwBestWorld =
                    spawnSpots.empty()
                        ? chooseBestWorldSpot(qwWorldSpots, cid, pickTarget, true, dp->x, dp->z,
                                              trackedPickupZones, trackedCargos, false, chosenSrc)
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
                        if (isActive && !activeIt->second->zones.empty()) {
                            stZones = &activeIt->second->zones;
                        } else if (currentStageIdx < q.stages.size()) {
                            stZones = &q.stages[currentStageIdx].zones;
                        }
                        if (stZones) {
                            for (const std::string& zn : *stZones) {
                                if (zn == q.giver || zoneNeeds.count(zn)) continue;
                                if (const Zone* dz = level.FindZone(zn)) {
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
                        const bool startFromGiver =
                            pickupSpawnsOnAccept && taskGiverZone != nullptr;
                        float cx = startFromGiver ? taskGiverZone->x : gs.position.x;
                        float cz = startFromGiver ? taskGiverZone->z : gs.position.z;
                        const Zone* firstSpot = nullptr;
                        const Zone* prevSpot = nullptr;
                        int firstCount = pickTarget;
                        int assignedUnits = 0;
                        for (size_t step = 0;
                             step < droppedSpots.size() && assignedUnits < pickTarget; ++step) {
                            size_t bestI = droppedSpots.size();
                            float bestD = 1e30f;
                            for (size_t k = 0; k < droppedSpots.size(); ++k) {
                                if (used[k]) continue;
                                const float d = Dist2D(droppedSpots[k].zone->x - cx,
                                                       droppedSpots[k].zone->z - cz);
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
                                pkDist = Dist2D(curSpot->x - gs.position.x,
                                                curSpot->z - gs.position.z);
                                pkRelAngle = RelativeBearingRad(gs, cfg, curSpot->x - gs.position.x,
                                                                curSpot->z - gs.position.z);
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
                            primarySpotName = strings.ZoneName(*firstSpot);
                            pkDisplayName = primarySpotName;
                            const size_t pickedSpotCount = 1 + extraPalletSpots.size();
                            primarySpotCount = (pickedSpotCount == 1)
                                                   ? std::min(pickTarget, std::max(1, firstCount))
                                                   : std::max(1, firstCount);
                            if (pickedSpotCount > 1) {
                                pkDisplayName +=
                                    " (+" + std::to_string(pickedSpotCount - 1) + ")";
                            }
                            const float directHaul =
                                Dist2D(dp->x - firstSpot->x, dp->z - firstSpot->z);
                            const float tailToDrop =
                                Dist2D(dp->x - prevSpot->x, dp->z - prevSpot->z);
                            extraPalletHaul =
                                std::max(0.0f, extraPalletHaul + tailToDrop - directHaul);
                        }
                    }
                }
                if (!hasPk) {
                    if (carriedNow > 0) emitDeliveryOnly();
                    continue;
                }

                if (pkZoneId == dp->name) continue;
                const float haul =
                    Dist2D(dp->x - pkX, dp->z - pkZ) + extraPalletHaul;
                const GiverTripEval gEval = evalPickupDropoffWithGiver(
                    taskGiverZone, pkX, pkZ, dp->x, dp->z, pkDist, haul,
                    pickupSpawnsOnAccept);
                const float trip = gEval.totalMeters;
                const int legSlots =
                    cdb.hasLogs ? 0 : (cdb.perUnitSlots * std::max(1, deliverTarget));
                const int extraSlotsNeeded =
                    cdb.hasLogs ? 0 : (cdb.perUnitSlots * std::max(1, pickTarget));
                const bool shares = trackedCargos.count(cid) != 0;

                // Single-trip synergy multipliers:
                // - samePickupWarehouse: zero extra pickup stop (co-load at tracked warehouse/trailer!)
                // - sameDropoff: zero extra dropoff stop (deliver to same site as tracked!)
                // - isBackhaul: pickup sits right by tracked dropoff (chain after unloading!)
                const bool sameWh =
                    extraPalletStops == 0 && !trackedPickupZones.empty() &&
                    trackedPickupZones.count(pkZoneId) != 0 &&
                    (pkStock < 0 || pkStock >= pickTarget);
                const bool sameDrop =
                    haveTrackedTarget &&
                    (dp->name == out.tracked.targetZoneId ||
                     Dist2D(dp->x - trackedTargetX, dp->z - trackedTargetZ) <= 150.0f);
                const bool backhaul =
                    haveTrackedTarget && !sameWh &&
                    Dist2D(pkX - trackedTargetX, pkZ - trackedTargetZ) <= 320.0f;

                const auto [pkOnRoute, pkDet] = evalRouteProximity(pkX, pkZ);
                const auto [dpOnRoute, dpDet] = evalRouteProximity(dp->x, dp->z);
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
                                           !hasMoreStages && extraPalletStops == 0);

                int score = 0;
                TripBadgeKind badge = TripBadgeKind::Nearby;
                if (shouldTopUpFirst) {
                    score = (isSelectedKey || hasMultiSpots ? 20400 : 19400) +
                            (sameDrop ? 1500 : 0) + (legOnRoute ? 900 : 0) +
                            std::min(2500, infraTierScore / 3) + statusBonus / 2 -
                            static_cast<int>(trip * 0.5f);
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
                    score += infraTierScore + (legOnRoute && !q.infraTag.empty() ? 800 : 0);
                    score += statusBonus;
                    if (cdb.hasLogs || legSlots > 4) score -= 2500;
                    if (extraPalletStops > 0) score -= 450 * extraPalletStops;
                    if (trip > 1500.0f && !clearsDetour && !unlocksTrackedCargo) score -= 1800;
                    score -= std::min(4000, static_cast<int>(trip * 1.4f));

                    if (clearsDetour || unlocksTrackedCargo) badge = TripBadgeKind::Infra;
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
                ts.primaryPickupSpotName =
                    primarySpotName.empty() ? pkDisplayName : primarySpotName;
                ts.pickupX = pkX;
                ts.pickupZ = pkZ;
                ts.pickupDist = pkDist;
                ts.pickupRelAngle = pkRelAngle;
                ts.dropoffZoneId = dp->name;
                ts.dropoffZoneName = strings.ZoneName(*dp);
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
                ts.clearsTrackedDetour = clearsDetour;
                ts.unlocksTrackedCargo = unlocksTrackedCargo;
                if (shouldTopUpFirst) {
                    ts.actionHint = "Collect +" + std::to_string(canPickMore) + " " +
                                    cdb.cargoName + " (drop x" +
                                    std::to_string(deliverTarget) + ")";
                } else if (clearsDetour) {
                    ts.actionHint = "Clears detour blocking tracked route";
                } else if (unlocksTrackedCargo) {
                    ts.actionHint = "Unlocks " + unlocksTrackedIt->second + " locally";
                } else if (sameWh) ts.actionHint = "Co-load @ " + pkDisplayName;
                else if (sameDrop) ts.actionHint = "Same dropoff as tracked";
                else if (backhaul) ts.actionHint = "Backhaul from tracked dropoff";
                ts.score = score;
                tripCandidates.push_back(std::move(ts));
                emittedAnyForQuest = true;
            }

            // B. Vehicle / Trailer recovery tasks (2-leg: drive to stuck vehicle -> tow to dropoff)
            for (const QuestTruckLeg& tleg : questTruckLegs) {
                if (!tleg.dropZone || !tleg.veh) continue;
                const Zone* dp = tleg.dropZone;
                const float pkX = tleg.veh->x;
                const float pkZ = tleg.veh->z;
                const float pkDist = Dist2D(pkX - gs.position.x, pkZ - gs.position.z);
                const float dpDist = Dist2D(dp->x - gs.position.x, dp->z - gs.position.z);
                const float haul = Dist2D(dp->x - pkX, dp->z - pkZ);
                const GiverTripEval gEval = evalPickupDropoffWithGiver(
                    taskGiverZone, pkX, pkZ, dp->x, dp->z, pkDist, haul);
                const float trip = gEval.totalMeters;

                const bool backhaul =
                    haveTrackedTarget &&
                    Dist2D(pkX - trackedTargetX, pkZ - trackedTargetZ) <= 320.0f;
                const auto [pkOnRoute, pkDet] = evalRouteProximity(pkX, pkZ);
                const auto [dpOnRoute, dpDet] = evalRouteProximity(dp->x, dp->z);
                // Being near the dropoff farm does NOT make a swamp tow "on route" unless
                // the player passes the stuck vehicle itself or the whole round-trip is short.
                const bool legOnRoute = pkOnRoute || backhaul ||
                                        (dpOnRoute && pkDist <= 450.0f && haul <= 450.0f);
                const float bestDet =
                    (pkOnRoute && dpOnRoute) ? std::min(pkDet, dpDet)
                                             : (pkOnRoute ? pkDet : dpDet);

                const bool singleFinish = (questTruckLegs.size() == 1 && questCargoMap.empty() &&
                                           questVisitZones.empty() && questRepairLegs.empty() &&
                                           !hasMoreStages);
                const bool grabHere =
                    (pkDist <= 220.0f && haul <= 850.0f && gEval.giverExtraMeters <= 200.0f);
                const bool isQuickSmall = (singleFinish && trip <= 850.0f);

                int score = 0;
                if (grabHere) score += 8200;
                if (backhaul) score += 2800;
                if (isQuickSmall) score += 5200;
                if (legOnRoute) score += 4200 - std::min(1500, static_cast<int>(bestDet));
                if (singleFinish) score += 1400;
                score += infraTierScore + (legOnRoute && !q.infraTag.empty() ? 800 : 0);
                score += statusBonus;
                if (trip > 1500.0f && !clearsDetour && !unlocksTrackedCargo) score -= 1800;
                score -= std::min(4000, static_cast<int>(trip * 1.4f));

                TripBadgeKind badge = TripBadgeKind::Nearby;
                if (clearsDetour || unlocksTrackedCargo) badge = TripBadgeKind::Infra;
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
                ts.clearsTrackedDetour = clearsDetour;
                ts.unlocksTrackedCargo = unlocksTrackedCargo;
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
                    RelativeBearingRad(gs, cfg, pkX - gs.position.x, pkZ - gs.position.z);
                ts.dropoffZoneId = dp->name;
                ts.dropoffZoneName = strings.ZoneName(*dp);
                ts.dropoffX = dp->x;
                ts.dropoffZ = dp->z;
                ts.dropoffDist = dpDist;
                ts.dropoffRelAngle =
                    RelativeBearingRad(gs, cfg, dp->x - gs.position.x, dp->z - gs.position.z);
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
            if (questCargoMap.empty() && questTruckLegs.empty() && !questVisitZones.empty()) {
                bool needsGiverStop = false;
                float startX = gs.position.x;
                float startZ = gs.position.z;
                float prefixMeters = 0.0f;
                if (taskGiverZone) {
                    bool colocatedWithVisit = false;
                    for (const Zone* vz : questVisitZones) {
                        if (Dist2D(taskGiverZone->x - vz->x, taskGiverZone->z - vz->z) <= 60.0f) {
                            colocatedWithVisit = true;
                            break;
                        }
                    }
                    if (!colocatedWithVisit) {
                        needsGiverStop = true;
                        prefixMeters = Dist2D(taskGiverZone->x - gs.position.x,
                                              taskGiverZone->z - gs.position.z);
                        startX = taskGiverZone->x;
                        startZ = taskGiverZone->z;
                    }
                }

                // Nearest-neighbor tour across all remaining visit/action zones
                std::vector<const Zone*> tour;
                tour.reserve(questVisitZones.size());
                std::vector<bool> used(questVisitZones.size(), false);
                float cx = startX, cz = startZ;
                float tourMeters = prefixMeters;
                for (size_t step = 0; step < questVisitZones.size(); ++step) {
                    size_t bestI = questVisitZones.size();
                    float bestD = 1e30f;
                    for (size_t k = 0; k < questVisitZones.size(); ++k) {
                        if (used[k]) continue;
                        const float d =
                            Dist2D(questVisitZones[k]->x - cx, questVisitZones[k]->z - cz);
                        if (d < bestD) {
                            bestD = d;
                            bestI = k;
                        }
                    }
                    if (bestI >= questVisitZones.size()) break;
                    used[bestI] = true;
                    tour.push_back(questVisitZones[bestI]);
                    tourMeters += bestD;
                    cx = questVisitZones[bestI]->x;
                    cz = questVisitZones[bestI]->z;
                }

                if (!tour.empty()) {
                    const Zone* firstVz = tour.front();
                    const float firstDist =
                        Dist2D(firstVz->x - gs.position.x, firstVz->z - gs.position.z);
                    const bool backhaul =
                        haveTrackedTarget &&
                        Dist2D(firstVz->x - trackedTargetX, firstVz->z - trackedTargetZ) <= 320.0f;
                    const auto [ncOnRouteRaw, ncDet] = evalRouteProximity(firstVz->x, firstVz->z);
                    const bool ncOnRoute =
                        (ncOnRouteRaw || backhaul) && (tourMeters <= 950.0f) &&
                        (tour.size() <= 2 || tourMeters <= 750.0f);
                    const bool isQuickSmall =
                        (tourMeters <= 550.0f && tour.size() <= 2 && !hasMoreStages);

                    if (tourMeters <= 1250.0f || (ncOnRoute && tourMeters <= 1600.0f) ||
                        clearsDetour || unlocksTrackedCargo) {
                        int score = 0;
                        if (isQuickSmall) score += 5800;
                        if (backhaul) score += 2600;
                        if (ncOnRoute) score += 4200 - std::min(1500, static_cast<int>(ncDet));
                        score += infraTierScore;
                        score += statusBonus;
                        if (tour.size() > 1) {
                            score -= 400 * static_cast<int>(tour.size() - 1);
                        }
                        if (tourMeters > 1500.0f && !clearsDetour && !unlocksTrackedCargo) {
                            score -= 1800;
                        }
                        score -= std::min(4000, static_cast<int>(tourMeters * 1.5f));

                        TripBadgeKind badge = TripBadgeKind::Nearby;
                        if (clearsDetour || unlocksTrackedCargo) badge = TripBadgeKind::Infra;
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
                        ts.clearsTrackedDetour = clearsDetour;
                        ts.unlocksTrackedCargo = unlocksTrackedCargo;
                        ts.stopCount =
                            static_cast<int>(tour.size()) + (needsGiverStop ? 1 : 0);
                        if (taskGiverZone) ts.giverZoneId = q.giver;
                        ts.slots = 0;
                        ts.completesQuest = !hasMoreStages;
                        ts.dropoffZoneId = firstVz->name;
                        ts.dropoffZoneName = strings.ZoneName(*firstVz);
                        ts.dropoffX = firstVz->x;
                        ts.dropoffZ = firstVz->z;
                        ts.dropoffDist = firstDist;
                        ts.dropoffRelAngle = RelativeBearingRad(
                            gs, cfg, firstVz->x - gs.position.x, firstVz->z - gs.position.z);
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
                            const auto zit = zoneNeeds.find(firstVz->name);
                            ts.actionHint = (zit != zoneNeeds.end() && !zit->second.nonCargo.empty())
                                                ? zit->second.nonCargo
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
            if (questCargoMap.empty() && questTruckLegs.empty() && questVisitZones.empty() &&
                !questRepairLegs.empty()) {
                for (const QuestRepairLeg& rleg : questRepairLegs) {
                    if (!rleg.veh) continue;
                    const float rx = rleg.veh->x;
                    const float rz = rleg.veh->z;
                    const float rDist = Dist2D(rx - gs.position.x, rz - gs.position.z);
                    bool needsGiverStop = false;
                    float totalDist = rDist;
                    if (taskGiverZone && Dist2D(taskGiverZone->x - rx, taskGiverZone->z - rz) > 60.0f) {
                        needsGiverStop = true;
                        totalDist = Dist2D(taskGiverZone->x - gs.position.x,
                                           taskGiverZone->z - gs.position.z) +
                                    Dist2D(rx - taskGiverZone->x, rz - taskGiverZone->z);
                    }
                    const bool backhaul =
                        haveTrackedTarget &&
                        Dist2D(rx - trackedTargetX, rz - trackedTargetZ) <= 320.0f;
                    const auto [repOnRouteRaw, repDet] = evalRouteProximity(rx, rz);
                    const bool repOnRoute = (repOnRouteRaw || backhaul) && totalDist <= 1100.0f;
                    const bool isQuickSmall = (totalDist <= 650.0f && !hasMoreStages);
                    if (totalDist <= 1350.0f || repOnRoute || clearsDetour || unlocksTrackedCargo) {
                        int score = 0;
                        if (isQuickSmall) score += 5200;
                        if (backhaul) score += 2500;
                        if (repOnRoute) score += 4000 - std::min(1500, static_cast<int>(repDet));
                        score += infraTierScore + statusBonus;
                        score -= std::min(4000, static_cast<int>(totalDist * 1.4f));

                        TripBadgeKind badge = TripBadgeKind::Nearby;
                        if (clearsDetour || unlocksTrackedCargo) badge = TripBadgeKind::Infra;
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
                        ts.clearsTrackedDetour = clearsDetour;
                        ts.unlocksTrackedCargo = unlocksTrackedCargo;
                        ts.stopCount = 1 + (needsGiverStop ? 1 : 0);
                        if (taskGiverZone) ts.giverZoneId = q.giver;
                        ts.slots = 0;
                        ts.completesQuest = !hasMoreStages && questRepairLegs.size() == 1;
                        ts.dropoffZoneId = "__repair_" + rleg.truckId;
                        ts.dropoffZoneName = rleg.vehName;
                        ts.dropoffX = rx;
                        ts.dropoffZ = rz;
                        ts.dropoffDist = rDist;
                        ts.dropoffRelAngle =
                            RelativeBearingRad(gs, cfg, rx - gs.position.x, rz - gs.position.z);
                        ts.totalTripMeters = totalDist;
                        ts.onRoute = repOnRoute;
                        ts.detourMeters = repDet;
                        ts.actionHint = std::string(verb) + rleg.vehName +
                                        (needsGiverStop ? " (accept first)" : "");
                        ts.score = score;
                        tripCandidates.push_back(std::move(ts));
                        emittedAnyForQuest = true;
                        break;
                    }
                }
            }

            // D. Standalone Accept-while-passing hint ONLY when no completable leg could be built
            // (e.g. cargo/vehicle comes from another map) and the player is right next to the giver.
            if (!emittedAnyForQuest && taskGiverZone && !hasUnresolvedCrossMapTruck) {
                const float gdist = Dist2D(taskGiverZone->x - gs.position.x,
                                           taskGiverZone->z - gs.position.z);
                const auto [gOnRoute, gDet] =
                    evalRouteProximity(taskGiverZone->x, taskGiverZone->z);
                if (gdist <= 180.0f || (gOnRoute && gdist <= 260.0f)) {
                    TripSuggestion ts;
                    ts.questId = q.id;
                    ts.questTitle = qTitle;
                    ts.infraTag = q.infraTag;
                    ts.status = status;
                    ts.badge = TripBadgeKind::Accept;
                    ts.hasPickup = false;
                    ts.stopCount = 1;
                    ts.dropoffZoneId = taskGiverZone->name;
                    ts.dropoffZoneName = strings.ZoneName(*taskGiverZone);
                    ts.dropoffX = taskGiverZone->x;
                    ts.dropoffZ = taskGiverZone->z;
                    ts.dropoffDist = gdist;
                    ts.dropoffRelAngle = RelativeBearingRad(
                        gs, cfg, taskGiverZone->x - gs.position.x,
                        taskGiverZone->z - gs.position.z);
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
        out.allOpenQuests.push_back(std::move(oqs));
    }

    // futureMapDemand and regionFutureDemand are already memoized above in s_regionalMemo.

    // Backfill "other jobs needing same cargo" + future demand counts on TrackedCargoRow
    for (TrackedCargoRow& row : out.tracked.cargoRows) {
        if (auto dit = demandMap.find(row.cargoId); dit != demandMap.end()) {
            const int totalOther =
                std::max(0, dit->second.totalNeeded - dit->second.trackedNeeded);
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

    // Nearest same-cargo source on map (for minimap green chevron); skip rows already covered
    // by onboard cargo so the chevron guides to remaining pickups or hides once fully loaded.
    {
        std::unordered_map<std::string, int> carriedPool;
        for (const auto& [cid, cc] : effectiveCarried) {
            if (cc.total() > 0) carriedPool[cid] = cc.total();
        }
        for (const TrackedCargoRow& row : out.tracked.cargoRows) {
            if (row.kind != TrackedRowKind::Cargo) continue;
            const int rem = std::max(0, row.aim - row.cur);
            int& avail = carriedPool[row.cargoId];
            const int used = std::min(rem, avail);
            avail -= used;
            const int toLoad = rem - used;
            if (toLoad <= 0 || !row.hasLocalSource) continue;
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

    // Warehouse / Supply proximity alert (including dynamically unlocked loads/crafts).
    // Skip completely depleted loading yards (0 remaining stock and no crafts) so an empty
    // warehouse never shadows a nearby stocked loading zone.
    const Zone* nearSupply = nullptr;
    float nearSupplyDist = cfg.warehouseAlertMeters;
    for (const Zone& z : level.zones) {
        const auto dynLoadIt = sources.dynamicZoneLoads.find(z.name);
        const auto dynCraftIt = sources.dynamicZoneCrafts.find(z.name);
        const bool hasDynLoads = dynLoadIt != sources.dynamicZoneLoads.end();
        const bool hasDynCrafts = dynCraftIt != sources.dynamicZoneCrafts.end();
        if (z.loads.empty() && z.crafts.empty() && !hasDynLoads && !hasDynCrafts) continue;
        bool hasAnySupply = !z.crafts.empty() || hasDynCrafts;
        if (!hasAnySupply) {
            for (const ZoneCargo& ld : z.loads) {
                if (LookupZoneStock(save, level.id, z.name, ld.cargo, ld.count) != 0) {
                    hasAnySupply = true;
                    break;
                }
            }
        }
        if (!hasAnySupply && hasDynLoads) {
            for (const ZoneCargo& ld : dynLoadIt->second) {
                if (LookupZoneStock(save, level.id, z.name, ld.cargo, ld.count) != 0) {
                    hasAnySupply = true;
                    break;
                }
            }
        }
        if (!hasAnySupply) continue;
        const float d = Dist2D(z.x - gs.position.x, z.z - gs.position.z);
        if (d <= nearSupplyDist) {
            nearSupplyDist = d;
            nearSupply = &z;
        }
    }
    if (nearSupply) {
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
            const int st = LookupZoneStock(save, level.id, nearSupply->name, ld.cargo, ld.count);
            if (st != 0) recordSuppliedStock(ld.cargo, st);
        };
        for (const ZoneCargo& ld : nearSupply->loads) collectLoad(ld);
        if (auto it = sources.dynamicZoneLoads.find(nearSupply->name);
            it != sources.dynamicZoneLoads.end()) {
            for (const ZoneCargo& ld : it->second) collectLoad(ld);
        }
        for (const CraftRecipe& cr : nearSupply->crafts) recordSuppliedStock(cr.output, -1);
        if (auto it = sources.dynamicZoneCrafts.find(nearSupply->name);
            it != sources.dynamicZoneCrafts.end()) {
            for (const CraftRecipe& cr : it->second) recordSuppliedStock(cr.output, -1);
        }

        if (!supplied.empty()) {
            std::unordered_map<std::string, WarehouseMatchJob> bestMatchByKey;
            std::unordered_map<std::string, std::set<int>> seenWhActions;
            std::vector<std::string> matchOrder;
            for (const OpenPin& p : out.pins) {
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
            if (out.tracked.hasTracked && out.tracked.onCurrentMap) {
                for (const TrackedCargoRow& r : out.tracked.cargoRows) {
                    if (r.kind != TrackedRowKind::Cargo) continue;
                    const int rem = std::max(0, r.aim - r.cur);
                    if (rem > 0 && supplied.count(r.cargoId)) {
                        const Zone* rdz = !r.dropoffZoneId.empty() ? level.FindZone(r.dropoffZoneId)
                                                                   : nullptr;
                        const float dx = rdz ? (rdz->x - gs.position.x)
                                             : (trackedTargetX - gs.position.x);
                        const float dz = rdz ? (rdz->z - gs.position.z)
                                             : (trackedTargetZ - gs.position.z);
                        const float dDist = rdz ? Dist2D(dx, dz) : out.tracked.targetDist;
                        const float dAng = rdz ? RelativeBearingRad(gs, cfg, dx, dz)
                                               : out.tracked.targetRelAngle;
                        const std::string dName =
                            rdz ? strings.ZoneName(*rdz) : out.tracked.targetZoneName;
                        const float dX = rdz ? rdz->x : trackedTargetX;
                        const float dZ = rdz ? rdz->z : trackedTargetZ;

                        const std::string key = out.tracked.questId + "\n" + r.cargoId + "\n" +
                                                std::to_string(r.actionId);
                        auto it = bestMatchByKey.find(key);
                        if (it == bestMatchByKey.end()) {
                            WarehouseMatchJob m;
                            m.questId = out.tracked.questId;
                            m.questTitle = out.tracked.title;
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
                    // Sort warehouse matches: Tracked first -> On-Route -> Active -> nearest dropoff,
                    // then subtract already-carried onboard units so we don't nag to re-load cargo
                    // that is already on the truck.
                    std::sort(matches.begin(), matches.end(),
                              [](const WarehouseMatchJob& a, const WarehouseMatchJob& b) {
                                  if (a.status == QuestStatus::Tracked ||
                                      b.status == QuestStatus::Tracked) {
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
                    if (save.cargoTelemetryValid && !carriedCargoIds.empty()) {
                        std::unordered_map<std::string, int> whCarried;
                        for (const auto& [cid, cc] : effectiveCarried) {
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
                        out.warehouseAlert.matches = std::move(matches);
                        out.warehouseAlert.futureNeeds = std::move(futHints);
                    } else {
                        out.warehouseAlert.active = false;
                    }
                }
            }
        }
    }

    // Gateway "Don't Go Empty-Handed" proximity alert (unlocked gateways ONLY)
    const Zone* nearGw = nullptr;
    std::string nearGwDest;
    float nearGwDist = cfg.gatewayAlertMeters;
    for (const Zone& z : level.zones) {
        const std::string& gwDest = effectiveGatewayDest(z);
        if (gwDest.empty()) continue;
        if (isZoneLocked(z.name, "gateway")) continue;
        const float d = Dist2D(z.x - gs.position.x, z.z - gs.position.z);
        if (d <= nearGwDist) {
            nearGwDist = d;
            nearGw = &z;
            nearGwDest = gwDest;
        }
    }
    if (nearGw && !nearGwDest.empty()) {
        const LevelInfo* destLevel = nullptr;
        for (const LevelInfo& sib : siblings) {
            if (sib.id == nearGwDest) {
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
                bool directNeeded = false;
                std::string deeperMapName;
            };
            std::unordered_map<std::string, GwAcc> gwNeedMap;
            std::set<std::string> seenDestQuests;

            for (const Quest& q : destLevel->quests) {
                if (!seenDestQuests.insert(q.id).second) continue;
                if (save.HasFinishedQuest(q.id)) continue;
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
                        g.directNeeded = true;
                    }
                } else if (q.kind != "contest" && !QuestBlocked(q, save) && !q.stages.empty()) {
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
            if (siblings.size() >= 2) {
                std::unordered_map<std::string, std::vector<std::string>> gwAdj;
                for (const auto& [dest, gref] : gatewaysByDest) {
                    if (gref.zone) gwAdj[level.id].push_back(dest);
                }
                std::unordered_map<std::string, const LevelInfo*> sibById;
                for (const LevelInfo& sib : siblings) {
                    sibById[sib.id] = &sib;
                    if (sib.id == level.id) continue;
                    for (const Zone& z : sib.zones) {
                        std::string dest = z.gatewayToMap;
                        if (dest.empty()) {
                            const auto uit = unlockedGatewayDest.find(z.name);
                            if (uit != unlockedGatewayDest.end()) dest = uit->second;
                        }
                        if (!dest.empty()) gwAdj[sib.id].push_back(dest);
                    }
                }
                std::unordered_map<std::string, std::string> firstHopOf;
                std::unordered_map<std::string, std::string> parentOf;
                std::unordered_map<std::string, int> hopDist;
                std::vector<std::string> bfsQ;
                hopDist[level.id] = 0;
                bfsQ.push_back(level.id);
                for (size_t qi = 0; qi < bfsQ.size(); ++qi) {
                    const std::string cur = bfsQ[qi];
                    const auto ait = gwAdj.find(cur);
                    if (ait == gwAdj.end()) continue;
                    for (const std::string& nxt : ait->second) {
                        if (hopDist.count(nxt)) continue;
                        hopDist[nxt] = hopDist[cur] + 1;
                        parentOf[nxt] = cur;
                        firstHopOf[nxt] = (cur == level.id) ? nxt : firstHopOf[cur];
                        bfsQ.push_back(nxt);
                    }
                }

                for (const LevelInfo& sib : siblings) {
                    if (sib.id == level.id || sib.id == destLevel->id) continue;
                    const auto hit = hopDist.find(sib.id);
                    if (hit == hopDist.end() || hit->second < 2) continue;
                    const auto fit = firstHopOf.find(sib.id);
                    if (fit == firstHopOf.end() || fit->second != destLevel->id) continue;

                    // Collect cargos available anywhere along the onward chain (dest -> ... -> sib).
                    auto isSuppliedOnChain = [&](const std::string& cid) -> bool {
                        std::string cur = sib.id;
                        int guard = 0;
                        while (!cur.empty() && cur != level.id && guard++ < 8) {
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

                    const std::string deepName = strings.LevelName(sib.id);
                    std::set<std::string> seenDeepQuests;
                    for (const Quest& q : sib.quests) {
                        if (!seenDeepQuests.insert(q.id).second) continue;
                        if (save.HasFinishedQuest(q.id)) continue;
                        const auto aIt = activeById.find(q.id);
                        if (aIt != activeById.end()) {
                            std::set<int> seenAction;
                            for (const CargoNeed& cn : aIt->second->cargos) {
                                if (!cn.map.empty() && cn.map != sib.id) continue;
                                if (cn.actionId > 0 && !seenAction.insert(cn.actionId).second) {
                                    continue;
                                }
                                const int rem = std::max(0, cn.aim - cn.cur);
                                if (rem <= 0) continue;
                                if (sources.availableCargos.count(cn.cargo) == 0) continue;
                                if (isSuppliedOnChain(cn.cargo)) continue;
                                auto& g = gwNeedMap[cn.cargo];
                                g.total += rem;
                                g.jobs.insert(q.id);
                                if (!g.directNeeded && g.deeperMapName.empty()) {
                                    g.deeperMapName = deepName;
                                }
                            }
                        } else if (q.kind != "contest" && !QuestBlocked(q, save) &&
                                   !q.stages.empty()) {
                            for (const StageDelivery& sd : q.stages.front().deliveries) {
                                if (!sd.map.empty() && sd.map != sib.id) continue;
                                if (sd.count <= 0) continue;
                                if (sources.availableCargos.count(sd.cargo) == 0) continue;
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

            if (!gwNeedMap.empty()) {
                // Subtract cargo already carried on the truck so the "Don't Go Empty-Handed"
                // gateway alert only prompts for units still missing before crossing maps.
                std::vector<GatewayNeed> filteredNeeds;
                filteredNeeds.reserve(gwNeedMap.size());
                for (const auto& [cid, acc] : gwNeedMap) {
                    const int carried = save.cargoTelemetryValid ? getEffCarried(cid) : 0;
                    const int remNeed = std::max(0, acc.total - carried);
                    if (remNeed <= 0) continue;
                    GatewayNeed gn;
                    gn.cargoId = cid;
                    gn.cargoName = strings.CargoName(cid);
                    gn.totalNeeded = remNeed;
                    gn.jobCount = static_cast<int>(acc.jobs.size());
                    gn.slots = strings.CargoSlots(cid);
                    gn.availableHere = sources.availableCargos.count(cid) != 0;
                    if (!acc.directNeeded) gn.viaDeeperMapName = acc.deeperMapName;
                    filteredNeeds.push_back(std::move(gn));
                }
                if (!filteredNeeds.empty()) {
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
                    out.gatewayAlert.active = true;
                    out.gatewayAlert.zoneId = nearGw->name;
                    out.gatewayAlert.gatewayZoneName = strings.ZoneName(*nearGw);
                    out.gatewayAlert.destMapId = destLevel->id;
                    out.gatewayAlert.destMapName = strings.LevelName(destLevel->id);
                    out.gatewayAlert.x = nearGw->x;
                    out.gatewayAlert.z = nearGw->z;
                    out.gatewayAlert.dist = nearGwDist;
                    out.gatewayAlert.relAngle = RelativeBearingRad(
                        gs, cfg, nearGw->x - gs.position.x, nearGw->z - gs.position.z);
                    out.gatewayAlert.needs = std::move(filteredNeeds);
                }
            }
        }
    }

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
        for (const Quest& q : level.quests) {
            if (!seenSpQ.insert(q.id).second) continue;
            if (save.HasFinishedQuest(q.id)) continue;
            if (q.kind == "contest" && !activeById.count(q.id)) continue;
            const std::string qTitle = strings.QuestName(q.id, q.name);
            for (const QuestStage& st : q.stages) {
                for (const StageDelivery& sp : st.spawns) {
                    if (!sp.map.empty() && sp.map != level.id) continue;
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
    for (const LevelInfo& sib : siblings) {
        if (sib.id == level.id) continue;
        std::set<std::string> seenSibSpQ;
        for (const Quest& q : sib.quests) {
            if (!seenSibSpQ.insert(q.id).second) continue;
            if (save.HasFinishedQuest(q.id)) continue;
            for (const QuestStage& st : q.stages) {
                for (const StageDelivery& sp : st.spawns) {
                    if (!sp.map.empty() && sp.map != sib.id) continue;
                    regionSpawnCargos.insert(sp.cargo);
                }
            }
        }
    }

    std::set<std::string> allDemandCargos;
    for (const auto& [cid, _] : demandMap) allDemandCargos.insert(cid);
    for (const auto& [cid, fa] : futureMapDemand) {
        if (fa.total > 0) allDemandCargos.insert(cid);
    }
    for (const auto& [cid, ra] : regionFutureDemand) {
        if (ra.total > 0) allDemandCargos.insert(cid);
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
            row.futureStageNumber = fit->second.nextStage;
            if (!fit->second.nextZone.empty()) {
                if (const Zone* fz = level.FindZone(fit->second.nextZone)) {
                    row.futureStageZoneName = strings.ZoneName(*fz);
                } else {
                    row.futureStageZoneName = PrettifyName(fit->second.nextZone);
                }
            }
        }
        if (auto rit = regionFutureDemand.find(cid); rit != regionFutureDemand.end()) {
            row.regionFutureNeeded = rit->second.total;
            if (!rit->second.byMap.empty()) {
                std::vector<std::pair<std::string, int>> perMap;
                for (const auto& [mid, cnt] : rit->second.byMap) {
                    if (cnt > 0) perMap.emplace_back(strings.LevelName(mid), cnt);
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
        if (auto lspIt = localSpawnIndex.find(cid); lspIt != localSpawnIndex.end()) {
            row.localSpawnUnits = lspIt->second.units;
            row.localSpawnSummary = lspIt->second.firstTitle;
            if (lspIt->second.extraQuests > 0) {
                row.localSpawnSummary +=
                    " (+" + std::to_string(lspIt->second.extraQuests) + ")";
            }
        }
        row.hasRegionSpawn = regionSpawnCargos.count(cid) != 0;
        row.slots = strings.CargoSlots(cid);
        row.onTruck = getEffCarried(cid);
        row.shortfall =
            std::max(0, row.totalNeeded + row.futureStageNeeded - row.onTruck);
        row.covered = row.shortfall == 0;

        const LocalSource* bulkLocal = nullptr;
        const int hereTotalNeed = row.totalNeeded + row.futureStageNeeded;
        if (auto ait = sources.all.find(cid); ait != sources.all.end() && !ait->second.empty()) {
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
        const std::vector<WorldCargoSpot> looseSpots = collectWorldCargoSpots(cid);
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
            if (auto uit = sources.unlockableBy.find(cid); uit != sources.unlockableBy.end()) {
                row.unlockQuestTitle = uit->second;
                if (auto zit = sources.unlockableZoneByCargo.find(cid);
                    zit != sources.unlockableZoneByCargo.end()) {
                    row.unlockZoneName = zit->second;
                }
            } else if (auto bit = sources.blockedUnlockableBy.find(cid);
                       bit != sources.blockedUnlockableBy.end()) {
                row.unlockQuestTitle = bit->second;
                row.unlockBlocked = true;
                if (auto zit = sources.blockedUnlockableZoneByCargo.find(cid);
                    zit != sources.blockedUnlockableZoneByCargo.end()) {
                    row.unlockZoneName = zit->second;
                }
            }
            const RemoteCandidate rc = findRemoteSource(cid);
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
        out.cargoDemand.push_back(std::move(row));
    }
    std::sort(out.cargoDemand.begin(), out.cargoDemand.end(),
              [](const CargoDemandRow& a, const CargoDemandRow& b) {
                  const bool aHere = (a.totalNeeded + a.futureStageNeeded) > 0;
                  const bool bHere = (b.totalNeeded + b.futureStageNeeded) > 0;
                  if (aHere != bHere) return aHere;
                  if (a.trackedNeeded != b.trackedNeeded) return a.trackedNeeded > b.trackedNeeded;
                  if (a.totalNeeded != b.totalNeeded) return a.totalNeeded > b.totalNeeded;
                  if (a.futureStageNeeded != b.futureStageNeeded)
                      return a.futureStageNeeded > b.futureStageNeeded;
                  if (a.regionFutureNeeded != b.regionFutureNeeded)
                      return a.regionFutureNeeded > b.regionFutureNeeded;
                  return a.cargoName < b.cargoName;
              });

    // Collapse every shortfall into the single best loading stop: aggregate ALL shortfall
    // cargos across EVERY non-craft warehouse that physically stocks them (so multi-cargo
    // hubs never omit co-stocked items), prioritizing tracked & current-stage jobs over
    // future-stage filler before breaking ties by total units and nearest distance.
    {
        struct BulkZoneItem {
            const CargoDemandRow* row = nullptr;
            int stock = -1;
        };
        struct BulkZoneCandidate {
            const Zone* zone = nullptr;
            std::string zoneName;
            float dist = 1e30f;
            int trackedUnits = 0;
            int nowUnits = 0;
            int totalUnits = 0;
            std::vector<BulkZoneItem> items;
            std::unordered_set<std::string> seenCargos;
        };
        std::unordered_map<std::string, BulkZoneCandidate> byZone;
        for (const CargoDemandRow& row : out.cargoDemand) {
            if (row.shortfall <= 0) continue;
            const auto ait = sources.all.find(row.cargoId);
            if (ait == sources.all.end() || ait->second.empty()) continue;
            const int trackedShort = std::max(0, row.trackedNeeded - row.onTruck);
            const int nowShort = std::max(0, row.totalNeeded - row.onTruck);
            for (const LocalSource& src : ait->second) {
                if (src.isCraft || !src.zone || src.stock == 0) continue;
                auto& cand = byZone[src.zone->name];
                if (!cand.zone) {
                    cand.zone = src.zone;
                    cand.zoneName = src.zoneDisplayName;
                    cand.dist = src.dist;
                } else {
                    cand.dist = std::min(cand.dist, src.dist);
                }
                if (!cand.seenCargos.insert(row.cargoId).second) continue;
                auto capTake = [&](int need) {
                    return (src.stock > 0) ? std::min(need, src.stock) : need;
                };
                cand.trackedUnits += capTake(trackedShort);
                cand.nowUnits += capTake(nowShort);
                cand.totalUnits += capTake(row.shortfall);
                cand.items.push_back(BulkZoneItem{&row, src.stock});
            }
        }

        const BulkZoneCandidate* best = nullptr;
        for (const auto& [_, cand] : byZone) {
            if (cand.items.empty() || cand.totalUnits <= 0) continue;
            if (!best) {
                best = &cand;
                continue;
            }
            const bool candHasTracked = cand.trackedUnits > 0;
            const bool bestHasTracked = best->trackedUnits > 0;
            if (candHasTracked != bestHasTracked) {
                if (candHasTracked) best = &cand;
                continue;
            }
            if (candHasTracked && cand.trackedUnits != best->trackedUnits) {
                if (cand.trackedUnits > best->trackedUnits) best = &cand;
                continue;
            }
            const bool candHasNow = cand.nowUnits > 0;
            const bool bestHasNow = best->nowUnits > 0;
            if (candHasNow != bestHasNow) {
                if (candHasNow) best = &cand;
                continue;
            }
            if (cand.nowUnits != best->nowUnits) {
                if (cand.nowUnits > best->nowUnits) best = &cand;
                continue;
            }
            if (cand.totalUnits != best->totalUnits) {
                if (cand.totalUnits > best->totalUnits) best = &cand;
                continue;
            }
            if (cand.dist < best->dist) best = &cand;
        }
        if (best != nullptr && best->zone != nullptr && !best->items.empty()) {
            out.loadPlan.valid = true;
            out.loadPlan.zoneId = best->zone->name;
            out.loadPlan.zoneName = best->zoneName;
            out.loadPlan.zoneX = best->zone->x;
            out.loadPlan.zoneZ = best->zone->z;
            out.loadPlan.dist = best->dist;
            // Respect the same slot budget the route planner uses (Alt+S), so the load stop
            // never suggests more than the truck/trailer can carry. Rows arrive sorted
            // tracked & now-demand first, so the budget is spent on active stages before later ones.
            const bool manualBudget = (planner != nullptr) && planner->slotBudgetManual;
            const int budget =
                (out.tracked.capacityKnown && out.tracked.capacitySlots > 0 && !manualBudget)
                    ? out.tracked.capacitySlots
                    : ((planner != nullptr) ? planner->slotBudget : 0);
            const bool overpack = (planner != nullptr) && planner->allowOverpack;
            const int cap = (budget > 0 && overpack) ? budget + kOverpackSlotAllowance : budget;
            out.loadPlan.slotBudget = budget;
            out.loadPlan.overpack = overpack;
            for (const BulkZoneItem& bzi : best->items) {
                const CargoDemandRow* r = bzi.row;
                const int take = (bzi.stock > 0) ? std::min(r->shortfall, bzi.stock)
                                                 : r->shortfall;
                if (take <= 0) continue;
                if (r->slots < 0) {
                    out.loadPlan.hasLogs = true;
                    continue;
                }
                const int per = std::max(1, r->slots);
                out.loadPlan.requiredSlots += take * per;
            }
            out.loadPlan.overCapacity =
                budget > 0 && (out.loadPlan.requiredSlots + out.tracked.occupiedSlots) > budget;
            out.loadPlan.needsLogTrailer =
                !out.loadPlan.overCapacity && out.loadPlan.hasLogs &&
                out.loadPlan.requiredSlots == 0;
            if (out.loadPlan.overCapacity || out.loadPlan.needsLogTrailer) {
                // Point at the nearest suitable free trailer or trailer store so the player knows
                // how to carry the overflow or log load instead of silently truncating it.
                const bool wantLogOnly = out.loadPlan.needsLogTrailer;
                float bestTrailerDist = 1e30f;
                float bestTrailerX = 0.0f;
                float bestTrailerZ = 0.0f;
                std::string bestTrailer;
                if (worldVehicles != nullptr) {
                    for (const WorldVehicleEntry& v : *worldVehicles) {
                        if (!v.levelId.empty() && v.levelId != level.id) continue;
                        if (!IsUsableFreeCargoTrailer(v, wantLogOnly)) continue;
                        if (wantLogOnly) {
                            const std::string idLow = LowerAscii(v.id);
                            if (idLow.find("log") == std::string::npos) continue;
                        }
                        const float d = Dist2D(v.x - gs.position.x, v.z - gs.position.z);
                        if (d < bestTrailerDist) {
                            bestTrailerDist = d;
                            bestTrailerX = v.x;
                            bestTrailerZ = v.z;
                            bestTrailer = v.displayName.empty() ? v.id : v.displayName;
                        }
                    }
                }
                if (bestTrailer.empty()) {
                    for (const Zone& z : level.zones) {
                        if (!HasZoneBit(z, kZoneBitTrailer, "trailer")) continue;
                        const float d = Dist2D(z.x - gs.position.x, z.z - gs.position.z);
                        if (d < bestTrailerDist) {
                            bestTrailerDist = d;
                            bestTrailerX = z.x;
                            bestTrailerZ = z.z;
                            bestTrailer = strings.ZoneName(z);
                        }
                    }
                }
                if (!bestTrailer.empty()) {
                    out.loadPlan.trailerName = std::move(bestTrailer);
                    out.loadPlan.hasTrailerPos = true;
                    out.loadPlan.trailerX = bestTrailerX;
                    out.loadPlan.trailerZ = bestTrailerZ;
                    out.loadPlan.trailerDist = bestTrailerDist;
                }
            }
            int remainingSlots =
                cap > 0 ? std::max(0, cap - out.tracked.occupiedSlots) : -1;
            for (const BulkZoneItem& bzi : best->items) {
                const CargoDemandRow* r = bzi.row;
                LoadPlanItem it;
                it.cargoId = r->cargoId;
                it.cargoName = r->cargoName;
                it.stock = bzi.stock;
                it.slotsPerUnit = r->slots;
                it.take = (bzi.stock > 0) ? std::min(r->shortfall, bzi.stock) : r->shortfall;
                const bool isLog = (r->slots < 0);
                const int perUnit = isLog ? 0 : std::max(1, r->slots);
                if (!isLog && remainingSlots >= 0) {
                    it.take = std::min(it.take, remainingSlots / perUnit);
                    if (it.take <= 0) continue;
                    remainingSlots -= it.take * perUnit;
                }
                it.forLater = (r->totalNeeded == 0 && r->futureStageNeeded > 0);
                if (it.take <= 0) continue;
                out.loadPlan.units += it.take;
                if (isLog) {
                    out.loadPlan.hasLogs = true;
                } else {
                    out.loadPlan.slots += it.take * perUnit;
                }
                out.loadPlan.items.push_back(std::move(it));
            }
            std::sort(out.loadPlan.items.begin(), out.loadPlan.items.end(),
                      [](const LoadPlanItem& a, const LoadPlanItem& b) {
                          if (a.forLater != b.forLater) return !a.forLater;
                          if (a.take != b.take) return a.take > b.take;
                          return a.cargoName < b.cargoName;
                      });
            if (out.loadPlan.items.empty()) out.loadPlan = LoadPlan{};
        }
    }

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

    // Smart Onboard Mode: while cargo is on/near the truck, prioritize current-stage delivery
    // legs for that cargo, AND if you have surplus units (or loaded cargo "in advance" for a
    // later stage, locked contract, or connected sibling map), surface those pre-stage & open
    // gateway destinations so you always know where every loaded crate can go!
    // Preserve full open-job candidates before onboardHold filters them out, so After-Drop
    // backhaul preview can see pickups/tasks sitting right next to where the truck will unload.
    std::vector<TripSuggestion> postUnloadCandidates;
    if (out.onboardHold) {
        postUnloadCandidates = tripCandidates;
        std::erase_if(tripCandidates, [&](const TripSuggestion& ts) {
            if (ts.cargoId.empty() || !carriedCargoIds.count(ts.cargoId)) return true;
            return ts.hasPickup && !ts.isOnboardTopUp;
        });

        // Compute surplus onboard units after tracked mission + current-stage open dropoffs
        std::unordered_map<std::string, int> surplusCarried;
        std::unordered_map<std::string, int> currentStageMatchesByCargo;
        for (const auto& [cid, cc] : effectiveCarried) {
            if (cc.total() > 0) surplusCarried[cid] = cc.total();
        }
        if (out.tracked.hasTracked && out.tracked.onCurrentMap) {
            for (const TrackedCargoRow& r : out.tracked.cargoRows) {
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

        // 1. Pre-stage / advance dropoffs for later stages or locked quests on this map
        std::set<std::string> seenPreStageKey;
        for (const Quest& q : level.quests) {
            if (save.HasFinishedQuest(q.id)) continue;
            if (q.kind == "contest") continue;
            const auto aIt = activeById.find(q.id);
            const bool isAct = (aIt != activeById.end());
            const bool blocked = !isAct && QuestBlocked(q, save);
            size_t startStage = 0;
            if (!blocked) {
                const int curIdx =
                    isAct ? MatchStage(q, aIt->second->zones, aIt->second) : 0;
                startStage = static_cast<size_t>(std::max(0, curIdx) + 1);
            }
            const std::string qTitle = strings.QuestName(q.id, q.name);
            for (size_t si = startStage; si < q.stages.size(); ++si) {
                for (const StageDelivery& sd : q.stages[si].deliveries) {
                    if (!sd.map.empty() && sd.map != level.id) continue;
                    if (sd.count <= 0) continue;
                    if (!carriedCargoIds.count(sd.cargo)) continue;
                    if (surplusCarried[sd.cargo] <= 0) {
                        continue;
                    }
                    const Zone* dp = level.FindZone(sd.zone);
                    if (!dp) continue;
                    const std::string pkey = q.id + "\n" + sd.cargo;
                    if (!seenPreStageKey.insert(pkey).second) continue;

                    const int carried = surplusCarried[sd.cargo];
                    const int deliverable = std::min(carried, sd.count);
                    const float dist = Dist2D(dp->x - gs.position.x, dp->z - gs.position.z);
                    const auto [dpOnRoute, dpDet] = evalRouteProximity(dp->x, dp->z);

                    TripSuggestion ts;
                    ts.questId = q.id;
                    ts.questTitle = qTitle;
                    ts.infraTag = q.infraTag;
                    ts.status = isAct ? QuestStatus::Active : QuestStatus::Contract;
                    ts.badge = TripBadgeKind::Onboard;
                    ts.hasPickup = false;
                    ts.stopCount = 1;
                    ts.cargoId = sd.cargo;
                    ts.cargoName = strings.CargoName(sd.cargo);
                    ts.countNeeded = deliverable;
                    ts.slots = 0;
                    ts.hasLogs = (strings.CargoSlots(sd.cargo) < 0);
                    ts.completesQuest = false;
                    ts.dropoffZoneId = dp->name;
                    ts.dropoffZoneName = strings.ZoneName(*dp);
                    ts.dropoffX = dp->x;
                    ts.dropoffZ = dp->z;
                    ts.dropoffDist = dist;
                    ts.dropoffRelAngle =
                        RelativeBearingRad(gs, cfg, dp->x - gs.position.x, dp->z - gs.position.z);
                    ts.totalTripMeters = dist;
                    ts.onRoute = dpOnRoute;
                    ts.detourMeters = dpDet;
                    if (blocked) {
                        std::string bName;
                        for (const std::string& bid : q.blockers) {
                            if (!save.HasFinishedQuest(bid)) {
                                bName = blockerTitleOf(bid);
                                break;
                            }
                        }
                        ts.actionHint = "Pre-stage " + ts.cargoName + " x" +
                                        std::to_string(deliverable) +
                                        (bName.empty() ? " (locked)" : (" (after " + bName + ")"));
                    } else {
                        ts.actionHint = "Pre-stage for Stage " + std::to_string(si + 1) + ": " +
                                        ts.cargoName + " x" + std::to_string(deliverable);
                    }
                    ts.score = (blocked ? 13800 : 15200) + (dpOnRoute ? 900 : 0) -
                               static_cast<int>(dist * 0.5f);
                    tripCandidates.push_back(std::move(ts));
                }
            }
        }

        // 2. Sibling-map demand via UNLOCKED direct gateways for surplus onboard cargo
        for (const auto& [cid, cc] : effectiveCarried) {
            if (cc.total() <= 0) continue;
            if (surplusCarried[cid] <= 0) continue;
            for (const LevelInfo& sib : siblings) {
                if (sib.id == level.id) continue;
                const auto gwIt = gatewaysByDest.find(sib.id);
                if (gwIt == gatewaysByDest.end() || !gwIt->second.zone) continue;
                int sibNeed = 0;
                int sibJobs = 0;
                std::set<std::string> seenSibQ;
                for (const Quest& sq : sib.quests) {
                    if (!seenSibQ.insert(sq.id).second || save.HasFinishedQuest(sq.id)) continue;
                    if (sq.kind == "contest") continue;
                    int qNeed = 0;
                    const auto saIt = activeById.find(sq.id);
                    if (saIt != activeById.end()) {
                        std::set<int> seenAct;
                        for (const CargoNeed& cn : saIt->second->cargos) {
                            if (!cn.map.empty() && cn.map != sib.id) continue;
                            if (cn.cargo != cid) continue;
                            if (cn.actionId > 0 && !seenAct.insert(cn.actionId).second) continue;
                            qNeed += std::max(0, cn.aim - cn.cur);
                        }
                    } else if (!QuestBlocked(sq, save) && !sq.stages.empty()) {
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
                ts.questTitle = "Haul -> " + strings.LevelName(sib.id);
                ts.status = QuestStatus::Contract;
                ts.badge = TripBadgeKind::Onboard;
                ts.hasPickup = false;
                ts.stopCount = 1;
                ts.cargoId = cid;
                ts.cargoName = strings.CargoName(cid);
                ts.countNeeded = deliverable;
                ts.slots = 0;
                ts.dropoffZoneId = gwz->name;
                ts.dropoffZoneName = strings.ZoneName(*gwz);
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
            const std::string subKey = !ts.cargoId.empty() ? ts.cargoId : ts.pickupZoneId;
            const std::string qckey = ts.questId + "\n" + subKey;
            if (!seenQuestCargo.insert(qckey).second) continue;
            if (ts.badge == TripBadgeKind::Accept && perQuestCount[ts.questId] > 0) continue;
            if (perQuestCount[ts.questId] >= 2) continue;
            perQuestCount[ts.questId]++;
            ts.key = qckey;
            uniqueCandidates.push_back(std::move(ts));
        }
    }

    // Refine top candidates with road-following paths & broken-bridge detours BEFORE autoBundle
    // so broken-bridge detours are downgraded before autoBundle decides what to bundle!
    const size_t refineLimit = std::min<size_t>(uniqueCandidates.size(), 8);
    if (haveRoadGrid && gs.valid) {
        auto roadLenBetween = [&](float x0, float z0, float x1, float z1, bool staticEndpoints) {
            const float straight = Dist2D(x1 - x0, z1 - z0);
            if (straight < 12.0f) return straight;
            const RoadPathResult& rp = s_routeCache.GetOrComputeWithClearedMask(
                *level.roadGrid, x0, z0, x1, z1, levelClearedMask, true, staticEndpoints);
            return (rp.valid && rp.roadMeters > 0.0f) ? rp.roadMeters : straight;
        };

        for (size_t i = 0; i < refineLimit; ++i) {
            TripSuggestion& ts = uniqueCandidates[i];
            const float prevTripMeters = ts.totalTripMeters;
            const Zone* gz = !ts.giverZoneId.empty() ? level.FindZone(ts.giverZoneId) : nullptr;

            if (ts.hasPickup) {
                const float prePrimary = ts.pickupDist + ts.haulDist;
                const float extraTail = std::max(0.0f, prevTripMeters - prePrimary);

                if (!ts.isVehicleRecovery && !ts.isSpawnPickup && !ts.isWorldCargoPickup &&
                    ts.extraPickupZoneIds.empty() && !ts.cargoId.empty()) {
                    const auto ait = sources.all.find(ts.cargoId);
                    if (ait != sources.all.end() && ait->second.size() > 1) {
                        if (const LocalSource* bestRoadWh = chooseBestSource(
                                ts.cargoId, true, ts.dropoffX, ts.dropoffZ, ts.countNeeded,
                                trackedPickupZones, true);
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
                                trackedPickupZones.count(ts.pickupZoneId) != 0;
                        }
                    }
                }

                const RoadPathResult& p1 = s_routeCache.GetOrComputeWithClearedMask(
                    *level.roadGrid, gs.position.x, gs.position.z, ts.pickupX, ts.pickupZ,
                    levelClearedMask, true, false);
                // Static zone-to-zone haul uses symmetric 4m caching (reused in reverse legs & TSP).
                const RoadPathResult& p2 = s_routeCache.GetOrComputeWithClearedMask(
                    *level.roadGrid, ts.pickupX, ts.pickupZ, ts.dropoffX, ts.dropoffZ,
                    levelClearedMask, true, true);
                const float straightHaul = Dist2D(ts.dropoffX - ts.pickupX, ts.dropoffZ - ts.pickupZ);
                const float extraPalletOnly = std::max(0.0f, ts.haulDist - straightHaul);

                if (p1.valid && p1.points.size() >= 2) {
                    ts.pickupDist = p1.roadMeters;
                    ts.pickupRoadPoints = p1.points;
                    if (p1.detouredAroundBlocker) {
                        ts.detouredBridge = true;
                        ts.avoidedBlockerTitle = blockerTitleOf(p1.avoidedBlockerQuestId);
                    }
                }
                if (p2.valid && p2.points.size() >= 2) {
                    ts.haulDist = p2.roadMeters + extraPalletOnly;
                    ts.haulRoadPoints = p2.points;
                    if (p2.detouredAroundBlocker) {
                        ts.detouredBridge = true;
                        if (ts.avoidedBlockerTitle.empty()) {
                            ts.avoidedBlockerTitle = blockerTitleOf(p2.avoidedBlockerQuestId);
                        }
                    }
                }
                if (gz && Dist2D(gz->x - ts.pickupX, gz->z - ts.pickupZ) > 60.0f &&
                    Dist2D(gz->x - ts.dropoffX, gz->z - ts.dropoffZ) > 60.0f) {
                    const float rPtoG =
                        roadLenBetween(gs.position.x, gs.position.z, gz->x, gz->z, false);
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
                const RoadPathResult& p = s_routeCache.GetOrComputeWithClearedMask(
                    *level.roadGrid, gs.position.x, gs.position.z, ts.dropoffX, ts.dropoffZ,
                    levelClearedMask, true, false);
                if (p.valid && p.points.size() >= 2) {
                    ts.dropoffDist = p.roadMeters;
                    ts.haulRoadPoints = p.points;
                    if (p.detouredAroundBlocker) {
                        ts.detouredBridge = true;
                        ts.avoidedBlockerTitle = blockerTitleOf(p.avoidedBlockerQuestId);
                    }
                }
                // Compute full multi-stop road tour (including separate giver + extra visit zones)
                float totalRoad = ts.dropoffDist;
                if (gz && ts.badge != TripBadgeKind::Accept &&
                    Dist2D(gz->x - ts.dropoffX, gz->z - ts.dropoffZ) > 60.0f) {
                    const float rPtoG =
                        roadLenBetween(gs.position.x, gs.position.z, gz->x, gz->z, false);
                    const float rGtoFirst =
                        roadLenBetween(gz->x, gz->z, ts.dropoffX, ts.dropoffZ, true);
                    totalRoad = rPtoG + rGtoFirst;
                }
                float cx = ts.dropoffX, cz = ts.dropoffZ;
                for (const std::string& extraZid : ts.extraVisitZoneIds) {
                    if (const Zone* ez = level.FindZone(extraZid)) {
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
        std::stable_sort(uniqueCandidates.begin(),
                         uniqueCandidates.begin() + static_cast<std::ptrdiff_t>(refineLimit),
                         [](const TripSuggestion& a, const TripSuggestion& b) {
                             if (a.score != b.score) return a.score > b.score;
                             return a.totalTripMeters < b.totalTripMeters;
                         });
    }

    // Determine which road-verified suggestions are bundled into the multi-stop route plan
    const bool autoBundle = planner && planner->autoBundle;
    int overpackCandidates = 0;
    float overpackTripMeters = 0.0f;
    std::set<std::string> overpackCounted;
    std::set<std::string> activeBundledKeys;
    if (planner) {
        for (const TripSuggestion& ts : uniqueCandidates) {
            if (planner->selectedKeys.count(ts.key)) activeBundledKeys.insert(ts.key);
        }
    }

    int baseTrackedSlots =
        out.tracked.occupiedSlots +
        ((out.tracked.hasTracked && out.tracked.onCurrentMap) ? out.tracked.totalRemainingSlots : 0);
    int bundledSlotsUsed = baseTrackedSlots;
    int backhaulSlotsUsed = 0;
    for (const TripSuggestion& ts : uniqueCandidates) {
        if (!activeBundledKeys.count(ts.key)) continue;
        const int needSlots = ts.isOnboardTopUp ? ts.additionalSlots : ts.slots;
        if (ts.isBackhaul) backhaulSlotsUsed += needSlots;
        else bundledSlotsUsed += needSlots;
        if (ts.couldOverpackFull && overpackCounted.insert(ts.key).second) {
            ++overpackCandidates;
            overpackTripMeters += ts.totalTripMeters;
        }
    }

    if (autoBundle) {
        int autoAdded = static_cast<int>(activeBundledKeys.size());
        auto tryBundleCandidate = [&](const TripSuggestion& ts, bool allowSiblingFinish) -> bool {
            if (autoAdded >= 3) return false;
            if (activeBundledKeys.count(ts.key)) return false;
            if (ts.hasLogs) return false;
            const bool goodFit =
                allowSiblingFinish || ts.badge == TripBadgeKind::Onboard ||
                ts.badge == TripBadgeKind::GrabHere || ts.badge == TripBadgeKind::SameCargo ||
                ts.badge == TripBadgeKind::OnRoute || ts.samePickupWarehouse || ts.sameDropoff ||
                ts.isBackhaul || ts.clearsTrackedDetour || ts.unlocksTrackedCargo ||
                (ts.badge == TripBadgeKind::QuickWin && ts.totalTripMeters <= 950.0f) ||
                (ts.badge == TripBadgeKind::Accept && ts.dropoffDist <= 180.0f);
            if (!goodFit) return false;
            const int needSlots = ts.isOnboardTopUp ? ts.additionalSlots : ts.slots;
            // Backhaul legs load AFTER the tracked dropoff frees slots, so check against
            // backhaulSlotsUsed rather than adding on top of outbound baseTrackedSlots!
            if (slotBudget > 0 && needSlots > 0) {
                const int used = ts.isBackhaul ? backhaulSlotsUsed : bundledSlotsUsed;
                if (used + needSlots > bundleBudget) {
                    // Only the slot cap blocks this job: with overpack it would fit and save
                    // the separate trip. Report it once so the HUD can offer Alt+O.
                    if (!allowOverpack &&
                        used + needSlots <= slotBudget + kOverpackSlotAllowance &&
                        overpackCounted.insert(ts.key).second) {
                        ++overpackCandidates;
                        overpackTripMeters += ts.totalTripMeters;
                    }
                    return false;
                }
            }
            activeBundledKeys.insert(ts.key);
            if (ts.isBackhaul) backhaulSlotsUsed += needSlots;
            else bundledSlotsUsed += needSlots;
            if (ts.couldOverpackFull && overpackCounted.insert(ts.key).second) {
                ++overpackCandidates;
                overpackTripMeters += ts.totalTripMeters;
            }
            ++autoAdded;
            return true;
        };

        for (const TripSuggestion& ts : uniqueCandidates) {
            if (autoAdded >= 3) break;
            if (!tryBundleCandidate(ts, false)) continue;
            // Multi-cargo quest co-bundling: if we just bundled 1 cargo of a multi-cargo quest,
            // also grab its sibling cargo leg(s) if they fit in remaining bed slots so the whole
            // task/contract finishes in ONE trip!
            if (!ts.completesQuest && !ts.cargoId.empty()) {
                for (const TripSuggestion& sib : uniqueCandidates) {
                    if (autoAdded >= 3) break;
                    if (sib.questId != ts.questId || sib.key == ts.key) continue;
                    if (sib.totalTripMeters <= 1350.0f) {
                        tryBundleCandidate(sib, true);
                    }
                }
            }
        }
    }

    for (TripSuggestion& ts : uniqueCandidates) {
        ts.selected = activeBundledKeys.count(ts.key) != 0;
    }
    // Surface bundled/selected legs first so auto-bundled backhauls or co-bundled sibling
    // legs are always visible & toggleable in the 4-slot Quick Wins HUD, then fill with top unselected.
    for (const TripSuggestion& ts : uniqueCandidates) {
        if (!ts.selected) continue;
        if (out.quickWins.size() >= 4) break;
        TripSuggestion copy = ts;
        copy.rank = static_cast<int>(out.quickWins.size()) + 1;
        out.quickWins.push_back(std::move(copy));
    }
    for (const TripSuggestion& ts : uniqueCandidates) {
        if (ts.selected) continue;
        if (out.quickWins.size() >= 4) break;
        TripSuggestion copy = ts;
        copy.rank = static_cast<int>(out.quickWins.size()) + 1;
        out.quickWins.push_back(std::move(copy));
    }

    // ========================================================================
    // Precedence-Constrained Multi-Stop Route Optimizer
    // Builds a clear, ordered trip (PICK UP -> DROP OFF / ACCEPT / VISIT)
    // combining the tracked mission + any user-selected or auto-bundled stops.
    // ========================================================================
    {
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
        std::vector<LegSpec> legs;
        std::vector<ReloadHint> extraReloadHints;
        std::set<std::string> bundledQuestIds;

        // Track onboard cargo as a decremented pool across tracked + bundled legs so two
        // rows sharing a cargo type never double-count the same crates on the truck.
        std::unordered_map<std::string, int> remainingCarried;
        for (const auto& [cid, cc] : effectiveCarried) {
            if (cc.total() > 0) remainingCarried[cid] = cc.total();
        }

        // Track remaining finite stock per (zoneId, cargoId) across tracked legs so split
        // pickups and multi-row missions never over-ask a limited-stock warehouse.
        std::unordered_map<std::string, int> remainingZoneStock;
        for (const auto& [cid, vec] : sources.all) {
            for (const LocalSource& src : vec) {
                if (!src.zone || src.isCraft || src.stock < 0) continue;
                const std::string sk = src.zone->name + "|" + cid;
                auto it = remainingZoneStock.find(sk);
                if (it == remainingZoneStock.end() || src.stock > it->second) {
                    remainingZoneStock[sk] = src.stock;
                }
            }
        }

        // 1. Tracked mission legs on the current map
        if (out.tracked.hasTracked && out.tracked.onCurrentMap) {
            const Zone* fallbackDrop = out.tracked.hasTargetZone
                                           ? level.FindZone(out.tracked.targetZoneId)
                                           : nullptr;

            bool addedTrackedLeg = false;
            int trackedFreeSlots = freeCarrySlots;
            for (const TrackedCargoRow& row : out.tracked.cargoRows) {
                if (row.kind != TrackedRowKind::Cargo) continue;
                const int rem = std::max(0, row.aim - row.cur);
                if (rem <= 0) continue;
                const Zone* dz =
                    !row.dropoffZoneId.empty() ? level.FindZone(row.dropoffZoneId) : nullptr;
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
                if (!rowIsLogs && capacityAuthoritative && bundleBudget > 0) {
                    const int fitUnits = trackedFreeSlots / rowPerUnit;
                    if (covered > 0 || fitUnits > 0) {
                        tripPick = std::min(stillNeeded, fitUnits);
                    }
                    trackedFreeSlots = std::max(0, trackedFreeSlots - tripPick * rowPerUnit);
                }
                const int tripDeliver = covered + tripPick;

                // Tracked stage-spawned world cargo (e.g. Lost Bags) with >1 spot: collect up to
                // tripPick unpicked spots nearest-first before heading to the single dropoff.
                bool emittedSplitTrackedSpawns = false;
                if (tripPick > 0) {
                    const Quest* tq = level.FindQuest(out.tracked.questId);
                    if (tq != nullptr && !tq->stages.empty()) {
                        const size_t stIdx = std::min<size_t>(
                            static_cast<size_t>(std::max(0, out.tracked.stageIndex)),
                            tq->stages.size() - 1);
                        const std::vector<SpawnSpotEntry> trSpawns = collectUnpickedSpawnSpots(
                            tq->stages[stIdx], row.cargoId,
                            activeById.count(out.tracked.questId) != 0, covered, stillNeeded);
                        if (!trSpawns.empty()) {
                            std::vector<bool> used(trSpawns.size(), false);
                            std::vector<SpawnSpotEntry> ordered;
                            float cx = gs.position.x, cz = gs.position.z;
                            for (size_t step = 0; step < trSpawns.size(); ++step) {
                                size_t bestI = trSpawns.size();
                                float bestD = 1e30f;
                                for (size_t k = 0; k < trSpawns.size(); ++k) {
                                    if (used[k]) continue;
                                    const float d = Dist2D(trSpawns[k].zone->x - cx,
                                                           trSpawns[k].zone->z - cz);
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
                            if (ordered.size() > 1 && row.hasLocalSource &&
                                row.sourceZoneId == ordered[0].zone->name) {
                                int remToAssign = tripPick;
                                for (size_t si = 0; si < ordered.size() && remToAssign > 0; ++si) {
                                    const int spotCap = std::max(1, ordered[si].count);
                                    const int take = (si + 1 == ordered.size())
                                                         ? remToAssign
                                                         : std::min(remToAssign, spotCap);
                                    remToAssign -= take;
                                    LegSpec leg;
                                    leg.hasPickup = true;
                                    leg.pickupCount = take;
                                    leg.pickupZoneId = ordered[si].zone->name;
                                    leg.pickupZoneName = strings.ZoneName(*ordered[si].zone);
                                    leg.pickupX = ordered[si].zone->x;
                                    leg.pickupZ = ordered[si].zone->z;
                                    leg.dropKind = RouteStopKind::Dropoff;
                                    leg.dropoffZoneId = dz->name;
                                    leg.dropoffZoneName = strings.ZoneName(*dz);
                                    leg.dropoffX = dz->x;
                                    leg.dropoffZ = dz->z;
                                    leg.item.cargoId = row.cargoId;
                                    leg.item.cargoName = row.cargoName;
                                    leg.item.hasLogs = rowIsLogs;
                                    leg.item.questId = out.tracked.questId;
                                    leg.item.questTitle = out.tracked.title;
                                    leg.item.isTracked = true;
                                    leg.item.stageIndex = out.tracked.stageIndex;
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
                                emittedSplitTrackedSpawns = true;
                            }
                        }
                    }
                }
                if (emittedSplitTrackedSpawns) {
                    addedTrackedLeg = true;
                    continue;
                }

                // Dropped/world-spawn tracked cargo (no local warehouse): emit each dropped-pallet
                // stage zone as a Pickup prerequisite -> Dropoff so Lost Cargo routes cleanly!
                if (!row.hasLocalSource && tripPick > 0) {
                    const Quest* tq = level.FindQuest(out.tracked.questId);
                    const std::string giverId = tq ? tq->giver : std::string{};
                    std::set<std::string> allTrackedDrops;
                    allTrackedDrops.insert(dz->name);
                    if (fallbackDrop) allTrackedDrops.insert(fallbackDrop->name);
                    for (const TrackedCargoRow& dr : out.tracked.cargoRows) {
                        if (!dr.dropoffZoneId.empty()) allTrackedDrops.insert(dr.dropoffZoneId);
                    }
                    std::vector<const Zone*> dropSpots;
                    for (const std::string& zn : out.tracked.stageZoneIds) {
                        if (zn == giverId || allTrackedDrops.count(zn)) continue;
                        if (const Zone* pz = level.FindZone(zn)) {
                            if (std::find(dropSpots.begin(), dropSpots.end(), pz) == dropSpots.end()) {
                                dropSpots.push_back(pz);
                            }
                        }
                    }
                    if (covered > 0 && static_cast<int>(dropSpots.size()) > stillNeeded &&
                        gs.valid) {
                        std::vector<std::pair<float, const Zone*>> nearSpots;
                        for (const Zone* pz : dropSpots) {
                            const float d = Dist2D(pz->x - gs.position.x, pz->z - gs.position.z);
                            if (d <= 25.0f) nearSpots.emplace_back(d, pz);
                        }
                        std::sort(nearSpots.begin(), nearSpots.end());
                        for (const auto& [d, nZone] : nearSpots) {
                            (void)d;
                            if (static_cast<int>(dropSpots.size()) <= stillNeeded) break;
                            std::erase(dropSpots, nZone);
                        }
                    }
                    if (!dropSpots.empty()) {
                        std::sort(dropSpots.begin(), dropSpots.end(),
                                  [&](const Zone* a, const Zone* b) {
                                      return Dist2D(a->x - gs.position.x, a->z - gs.position.z) <
                                             Dist2D(b->x - gs.position.x, b->z - gs.position.z);
                                  });
                        const int maxSpots =
                            std::min<int>(static_cast<int>(dropSpots.size()), tripPick);
                        const int perSpotCount = std::max(1, tripPick / std::max(1, maxSpots));
                        int remainingEmit = tripPick;
                        for (int di = 0; di < maxSpots && remainingEmit > 0; ++di) {
                            const Zone* pz = dropSpots[static_cast<size_t>(di)];
                            const int cnt = (di + 1 == maxSpots)
                                                ? remainingEmit
                                                : std::min(perSpotCount, remainingEmit);
                            if (cnt <= 0) break;
                            remainingEmit -= cnt;
                            LegSpec leg;
                            leg.hasPickup = true;
                            leg.pickupCount = cnt;
                            leg.pickupZoneId = pz->name;
                            leg.pickupZoneName = strings.ZoneName(*pz);
                            leg.pickupX = pz->x;
                            leg.pickupZ = pz->z;
                            leg.dropKind = RouteStopKind::Dropoff;
                            leg.dropoffZoneId = dz->name;
                            leg.dropoffZoneName = strings.ZoneName(*dz);
                            leg.dropoffX = dz->x;
                            leg.dropoffZ = dz->z;
                            leg.item.cargoId = row.cargoId;
                            leg.item.cargoName = row.cargoName;
                            leg.item.count = (di == 0) ? tripDeliver : cnt;
                            leg.item.baselineCarried = (di == 0) ? covered : 0;
                            leg.item.hasLogs = rowIsLogs;
                            leg.item.slots = rowIsLogs ? 0 : (row.slots * leg.item.count);
                            leg.item.questId = out.tracked.questId;
                            leg.item.questTitle = out.tracked.title;
                            leg.item.isTracked = true;
                            leg.item.stageIndex = out.tracked.stageIndex;
                            leg.item.actionId = row.actionId;
                            leg.skipDropoffItem = (di > 0);
                            legs.push_back(std::move(leg));
                        }
                        addedTrackedLeg = true;
                        continue;
                    }
                }

                // Loose/unpacked world cargo or free pre-loaded map trailers: start at the
                // winning chosen spot (which accounts for road distance + multi-cargo synergy),
                // then chain nearest remaining spots only if more units are still needed.
                if (row.sourceIsWorldCargo && tripPick > 0) {
                    const std::vector<WorldCargoSpot> rawWorldSpots =
                        collectWorldCargoSpots(row.cargoId);
                    if (!rawWorldSpots.empty()) {
                        std::vector<bool> used(rawWorldSpots.size(), false);
                        std::vector<WorldCargoSpot> ordered;
                        float cx = gs.position.x, cz = gs.position.z;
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
                                const float d = Dist2D(rawWorldSpots[k].x - cx,
                                                       rawWorldSpots[k].z - cz);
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
                        if (!picks.empty()) {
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
                                wLeg.dropoffZoneName = strings.ZoneName(*dz);
                                wLeg.dropoffX = dz->x;
                                wLeg.dropoffZ = dz->z;
                                wLeg.item.cargoId = row.cargoId;
                                wLeg.item.cargoName = row.cargoName;
                                wLeg.item.hasLogs = rowIsLogs;
                                wLeg.item.questId = out.tracked.questId;
                                wLeg.item.questTitle = out.tracked.title;
                                wLeg.item.isTracked = true;
                                wLeg.item.stageIndex = out.tracked.stageIndex;
                                wLeg.item.actionId = row.actionId;
                                if (si == 0) {
                                    wLeg.item.count = covered + totalPicked;
                                    wLeg.item.baselineCarried = covered;
                                    wLeg.item.slots =
                                        rowIsLogs ? 0 : rowPerUnit * wLeg.item.count;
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
                                rh.zoneName = !row.remoteMapName.empty() ? row.remoteMapName
                                                                         : strings.ZoneName(*dz);
                                rh.cargoName = row.cargoName;
                                rh.count = stillNeeded - totalPicked;
                                extraReloadHints.push_back(std::move(rh));
                            }
                            addedTrackedLeg = true;
                            continue;
                        }
                    }
                }

                // No local warehouse/craft/world-cargo source on this map while units are still
                // needed: NEVER emit a bogus bare DELIVER stop when the truck is empty!
                // - If carrying partial units (`covered > 0`), deliver what's onboard first and
                //   note the remaining shortfall via the remote map.
                // - If empty (`covered == 0`) and an unlocked gateway reaches a map stocking this
                //   cargo, route GATEWAY -> DROP OFF so the driver is guided to fetch it.
                // - If empty and no unlocked gateway/source exists, suppress the impossible dropoff
                //   and emit a reload/unlock hint instead.
                if (!row.hasLocalSource && tripPick > 0) {
                    if (covered > 0) {
                        LegSpec partialLeg;
                        partialLeg.hasPickup = false;
                        partialLeg.dropKind = RouteStopKind::Dropoff;
                        partialLeg.dropoffZoneId = dz->name;
                        partialLeg.dropoffZoneName = strings.ZoneName(*dz);
                        partialLeg.dropoffX = dz->x;
                        partialLeg.dropoffZ = dz->z;
                        partialLeg.item.cargoId = row.cargoId;
                        partialLeg.item.cargoName = row.cargoName;
                        partialLeg.item.count = covered;
                        partialLeg.item.baselineCarried = covered;
                        partialLeg.item.hasLogs = rowIsLogs;
                        partialLeg.item.slots = rowIsLogs ? 0 : (rowPerUnit * covered);
                        partialLeg.item.questId = out.tracked.questId;
                        partialLeg.item.questTitle = out.tracked.title;
                        partialLeg.item.isTracked = true;
                        partialLeg.item.stageIndex = out.tracked.stageIndex;
                        partialLeg.item.actionId = row.actionId;
                        partialLeg.item.note =
                            std::to_string(stillNeeded) + " more" +
                            (!row.remoteMapName.empty() ? (" via " + row.remoteMapName)
                                                        : std::string{});
                        legs.push_back(std::move(partialLeg));
                        ReloadHint rh;
                        rh.zoneName =
                            !row.remoteMapName.empty() ? row.remoteMapName : strings.ZoneName(*dz);
                        rh.cargoName = row.cargoName;
                        rh.count = stillNeeded;
                        extraReloadHints.push_back(std::move(rh));
                        addedTrackedLeg = true;
                        continue;
                    }
                    if (row.hasGateway && !row.gatewayZoneName.empty()) {
                        LegSpec gwLeg;
                        gwLeg.hasPickup = true;
                        gwLeg.isGatewayPickup = true;
                        gwLeg.pickupCount = tripPick;
                        gwLeg.pickupZoneId =
                            "__gw_" +
                            (!row.gatewayZoneId.empty() ? row.gatewayZoneId : row.gatewayZoneName);
                        gwLeg.pickupZoneName =
                            !row.remoteMapName.empty() ? row.remoteMapName : row.gatewayZoneName;
                        gwLeg.pickupX = row.gatewayX;
                        gwLeg.pickupZ = row.gatewayZ;
                        gwLeg.dropKind = RouteStopKind::Dropoff;
                        gwLeg.dropoffZoneId = dz->name;
                        gwLeg.dropoffZoneName = strings.ZoneName(*dz);
                        gwLeg.dropoffX = dz->x;
                        gwLeg.dropoffZ = dz->z;
                        gwLeg.item.cargoId = row.cargoId;
                        gwLeg.item.cargoName = row.cargoName;
                        gwLeg.item.count = tripDeliver;
                        gwLeg.item.baselineCarried = 0;
                        gwLeg.item.hasLogs = rowIsLogs;
                        gwLeg.item.slots = rowIsLogs ? 0 : (rowPerUnit * tripDeliver);
                        gwLeg.item.questId = out.tracked.questId;
                        gwLeg.item.questTitle = out.tracked.title;
                        gwLeg.item.isTracked = true;
                        gwLeg.item.stageIndex = out.tracked.stageIndex;
                        gwLeg.item.actionId = row.actionId;
                        gwLeg.item.note =
                            !row.remoteZoneName.empty()
                                ? ("Fetch on " + row.remoteMapName + " (" + row.remoteZoneName + ")")
                                : ("Fetch on " +
                                   (!row.remoteMapName.empty() ? row.remoteMapName
                                                               : row.gatewayZoneName));
                        legs.push_back(std::move(gwLeg));
                        addedTrackedLeg = true;
                        continue;
                    }
                    ReloadHint rh;
                    rh.zoneName = !row.unlockQuestTitle.empty()
                                      ? ("Unlock: " + row.unlockQuestTitle)
                                      : strings.ZoneName(*dz);
                    rh.cargoName = row.cargoName;
                    rh.count = tripPick;
                    extraReloadHints.push_back(std::move(rh));
                    continue;
                }

                LegSpec leg;
                leg.dropKind = RouteStopKind::Dropoff;
                leg.dropoffZoneId = dz->name;
                leg.dropoffZoneName = strings.ZoneName(*dz);
                leg.dropoffX = dz->x;
                leg.dropoffZ = dz->z;
                leg.item.cargoId = row.cargoId;
                leg.item.cargoName = row.cargoName;
                leg.item.count = tripDeliver;
                leg.item.hasLogs = rowIsLogs;
                leg.item.slots = rowIsLogs ? 0 : (row.slots * tripDeliver);
                leg.item.questId = out.tracked.questId;
                leg.item.questTitle = out.tracked.title;
                leg.item.isTracked = true;
                leg.item.stageIndex = out.tracked.stageIndex;
                leg.item.actionId = row.actionId;

                if (row.hasLocalSource && tripPick > 0) {
                    if (const Zone* pz = level.FindZone(row.sourceZoneId);
                        pz && pz->name != dz->name) {
                        // Finite-stock multi-warehouse split routing: when the chosen warehouse
                        // has fewer units in stock than `tripPick`, cap the stop to its real
                        // stock and chain additional local warehouses until `tripPick` is met.
                        bool emittedSplitWarehouses = false;
                        if (!row.sourceIsCraft) {
                            const std::string primaryStockKey = pz->name + "|" + row.cargoId;
                            const auto pStockIt = remainingZoneStock.find(primaryStockKey);
                            const int primaryAvail =
                                (pStockIt != remainingZoneStock.end()) ? pStockIt->second : -1;
                            if (primaryAvail >= 0 && primaryAvail < tripPick) {
                                struct StockPick {
                                    const Zone* zone = nullptr;
                                    std::string name;
                                    int take = 0;
                                    bool finite = false;
                                };
                                std::vector<StockPick> picks;
                                std::set<std::string> usedWh;
                                int remPick = tripPick;
                                float curX = gs.position.x, curZ = gs.position.z;

                                auto pullFromZone = [&](const Zone* wz, const std::string& wname,
                                                        int avail) {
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
                                    pullFromZone(pz, strings.ZoneName(*pz), primaryAvail);
                                }
                                if (const auto ait = sources.all.find(row.cargoId);
                                    ait != sources.all.end()) {
                                    while (remPick > 0) {
                                        const LocalSource* nextSrc = nullptr;
                                        int nextAvail = 0;
                                        float bestScore = 1e30f;
                                        for (const LocalSource& cand : ait->second) {
                                            if (!cand.zone || cand.isCraft) continue;
                                            if (cand.zone->name == dz->name) continue;
                                            if (usedWh.count(cand.zone->name)) continue;
                                            const std::string cKey =
                                                cand.zone->name + "|" + row.cargoId;
                                            const auto cit = remainingZoneStock.find(cKey);
                                            const int cAvail =
                                                (cit != remainingZoneStock.end()) ? cit->second : -1;
                                            if (cAvail == 0) continue;
                                            float sc = Dist2D(cand.zone->x - curX,
                                                              cand.zone->z - curZ) +
                                                       Dist2D(dz->x - cand.zone->x,
                                                              dz->z - cand.zone->z) *
                                                           0.5f;
                                            if (trackedPickupZones.count(cand.zone->name)) {
                                                sc -= 350.0f;
                                            }
                                            if (sc < bestScore) {
                                                bestScore = sc;
                                                nextSrc = &cand;
                                                nextAvail = cAvail;
                                            }
                                        }
                                        if (!nextSrc) break;
                                        pullFromZone(nextSrc->zone, nextSrc->zoneDisplayName,
                                                     nextAvail);
                                    }
                                }

                                if (!picks.empty()) {
                                    int totalPicked = 0;
                                    for (const StockPick& sp : picks) totalPicked += sp.take;
                                    for (size_t si = 0; si < picks.size(); ++si) {
                                        const StockPick& sp = picks[si];
                                        if (sp.finite) {
                                            int& remSt =
                                                remainingZoneStock[sp.zone->name + "|" + row.cargoId];
                                            remSt = std::max(0, remSt - sp.take);
                                        }
                                        trackedPickupZones.insert(sp.zone->name);
                                        LegSpec whLeg;
                                        whLeg.hasPickup = true;
                                        whLeg.pickupCount = sp.take;
                                        whLeg.pickupZoneId = sp.zone->name;
                                        whLeg.pickupZoneName = sp.name;
                                        whLeg.pickupX = sp.zone->x;
                                        whLeg.pickupZ = sp.zone->z;
                                        whLeg.dropKind = RouteStopKind::Dropoff;
                                        whLeg.dropoffZoneId = dz->name;
                                        whLeg.dropoffZoneName = strings.ZoneName(*dz);
                                        whLeg.dropoffX = dz->x;
                                        whLeg.dropoffZ = dz->z;
                                        whLeg.item.cargoId = row.cargoId;
                                        whLeg.item.cargoName = row.cargoName;
                                        whLeg.item.hasLogs = rowIsLogs;
                                        whLeg.item.questId = out.tracked.questId;
                                        whLeg.item.questTitle = out.tracked.title;
                                        whLeg.item.isTracked = true;
                                        whLeg.item.stageIndex = out.tracked.stageIndex;
                                        whLeg.item.actionId = row.actionId;
                                        if (si == 0) {
                                            whLeg.item.count = covered + totalPicked;
                                            whLeg.item.baselineCarried = covered;
                                            whLeg.item.slots =
                                                rowIsLogs ? 0 : rowPerUnit * whLeg.item.count;
                                            whLeg.skipDropoffItem = false;
                                        } else {
                                            whLeg.item.count = sp.take;
                                            whLeg.item.slots = rowIsLogs ? 0 : rowPerUnit * sp.take;
                                            whLeg.skipDropoffItem = true;
                                        }
                                        legs.push_back(std::move(whLeg));
                                    }
                                    emittedSplitWarehouses = true;
                                }
                            } else if (pStockIt != remainingZoneStock.end()) {
                                pStockIt->second = std::max(0, pStockIt->second - tripPick);
                            }
                        }
                        if (emittedSplitWarehouses) {
                            addedTrackedLeg = true;
                            continue;
                        }

                        leg.hasPickup = true;
                        leg.pickupCount = tripPick;
                        leg.item.baselineCarried = covered;
                        leg.pickupZoneId = pz->name;
                        leg.pickupZoneName = strings.ZoneName(*pz);
                        leg.pickupX = pz->x;
                        leg.pickupZ = pz->z;

                        // Multi-stage crafting chain: when this cargo must be crafted at `pz`,
                        // select the best recipe (preferring already-onboard or locally supplied
                        // raw materials) and prepend prerequisite PICK UP stops for missing inputs
                        // so the route orders: Raw Material Pickup -> CRAFT @ Factory -> DROP OFF.
                        if (row.sourceIsCraft) {
                            leg.isCraftPickup = true;
                            leg.craftRecipeHint = row.craftRecipeHint;
                            std::vector<CraftRecipe> candRecipes;
                            for (const CraftRecipe& cr : pz->crafts) {
                                if (cr.output == row.cargoId && !cr.inputs.empty()) {
                                    candRecipes.push_back(cr);
                                }
                            }
                            if (const auto dcit = sources.dynamicZoneCrafts.find(pz->name);
                                dcit != sources.dynamicZoneCrafts.end()) {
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
                                    const LocalSource* inSrc = chooseBestSource(
                                        inp.cargo, true, pz->x, pz->z, pickIn, trackedPickupZones,
                                        false);
                                    if (!inSrc || !inSrc->zone || inSrc->zone->name == pz->name ||
                                        inSrc->isCraft) {
                                        ++missingLocal;
                                    } else {
                                        rawDist += inSrc->dist +
                                                   Dist2D(pz->x - inSrc->zone->x,
                                                          pz->z - inSrc->zone->z);
                                    }
                                }
                                const float score = static_cast<float>(missingLocal) * 100000.0f +
                                                    static_cast<float>(missingUnits) * 250.0f +
                                                    rawDist;
                                if (score < bestRecScore) {
                                    bestRecScore = score;
                                    bestRec = &cr;
                                }
                            }
                            if (bestRec != nullptr) {
                                leg.craftRecipeHint = FormatCraftHint(*bestRec, strings);
                                const int outCnt = std::max(1, bestRec->outCount);
                                const int batches = (tripPick + outCnt - 1) / outCnt;
                                for (const ZoneCargo& inp : bestRec->inputs) {
                                    const int needIn = std::max(1, inp.count) * batches;
                                    int& availIn = remainingCarried[inp.cargo];
                                    const int haveIn = std::min(needIn, availIn);
                                    availIn -= haveIn;
                                    const int pickIn = needIn - haveIn;
                                    if (pickIn <= 0) continue;
                                    const LocalSource* inSrc = chooseBestSource(
                                        inp.cargo, true, pz->x, pz->z, pickIn, trackedPickupZones,
                                        false);
                                    if (!inSrc || !inSrc->zone || inSrc->zone->name == pz->name ||
                                        inSrc->isCraft) {
                                        continue;
                                    }
                                    trackedPickupZones.insert(inSrc->zone->name);
                                    const int inSlots = strings.CargoSlots(inp.cargo);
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
                                    inLeg.item.cargoName = strings.CargoName(inp.cargo);
                                    inLeg.item.count = pickIn;
                                    inLeg.item.baselineCarried = haveIn;
                                    inLeg.item.hasLogs = (inSlots < 0);
                                    inLeg.item.slots =
                                        inLeg.item.hasLogs ? 0 : (std::max(1, inSlots) * pickIn);
                                    inLeg.item.questId = out.tracked.questId;
                                    inLeg.item.questTitle = out.tracked.title;
                                    inLeg.item.isTracked = true;
                                    inLeg.item.stageIndex = out.tracked.stageIndex;
                                    inLeg.item.note = "Craft input -> " + strings.ZoneName(*pz);
                                    legs.push_back(std::move(inLeg));
                                }
                            }
                        }
                    }
                }
                legs.push_back(std::move(leg));
                addedTrackedLeg = true;
            }

            // Emit proper 2-stop TOW -> DROP OFF legs for tracked vehicle/trailer recoveries,
            // multi-stop Visit legs for multi-zone visit/action tasks, and Repair stops even
            // when mixed with cargo deliveries on the same stage.
            {
                const auto trActIt = activeById.find(out.tracked.questId);
                auto emitTrackedTruckLeg = [&](const std::string& truckId,
                                               const std::string& dropZoneId) {
                    const Zone* dz = level.FindZone(dropZoneId);
                    if (!dz) dz = fallbackDrop;
                    if (!dz) return;
                    const WorldVehicleEntry* veh = findRegionVehicle(truckId);
                    const std::string vLabel = formatVehicleLabel(truckId, veh);
                    const bool hitched = isMissionTrailerHitched(truckId, veh);
                    const bool offMap =
                        veh != nullptr && !veh->levelId.empty() && veh->levelId != level.id;
                    LegSpec leg;
                    leg.dropKind = RouteStopKind::Dropoff;
                    leg.dropoffZoneId = dz->name;
                    leg.dropoffZoneName = strings.ZoneName(*dz);
                    leg.dropoffX = dz->x;
                    leg.dropoffZ = dz->z;
                    leg.item.questId = out.tracked.questId;
                    leg.item.questTitle = out.tracked.title;
                    leg.item.isTracked = true;
                    leg.item.note = hitched ? ("Deliver hitched " + vLabel)
                                            : (veh ? ("Tow " + vLabel) : FormatTruckDelivery(truckId));
                    if (hitched) {
                        // Already attached: skip pickup stop and route directly to dropoff.
                    } else if (offMap) {
                        // The trailer is on another map: route via the next gateway hop.
                        const GatewayHopResult gw = findNextGatewayToward(veh->levelId);
                        leg.item.note = "Via gateway: pick up " + vLabel + " on " +
                                        strings.LevelName(veh->levelId);
                        if (gw.gateway != nullptr) {
                            leg.hasPickup = true;
                            leg.isGatewayPickup = true;
                            leg.pickupZoneId = "__gw_" + gw.gateway->name;
                            leg.pickupZoneName = strings.LevelName(veh->levelId);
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
                    const Zone* vz = level.FindZone(zoneId);
                    if (!vz) return;
                    LegSpec leg;
                    leg.hasPickup = false;
                    leg.dropKind = RouteStopKind::Visit;
                    leg.dropoffZoneId = vz->name;
                    leg.dropoffZoneName = strings.ZoneName(*vz);
                    leg.dropoffX = vz->x;
                    leg.dropoffZ = vz->z;
                    leg.item.questId = out.tracked.questId;
                    leg.item.questTitle = out.tracked.title;
                    leg.item.isTracked = true;
                    leg.item.note = std::string(prefix) + strings.ZoneName(*vz);
                    legs.push_back(std::move(leg));
                    addedTrackedLeg = true;
                };

                if (trActIt != activeById.end()) {
                    for (const TruckNeed& tn : trActIt->second->trucks) {
                        if (tn.delivered) continue;
                        if (!tn.map.empty() && tn.map != level.id) continue;
                        emitTrackedTruckLeg(tn.truckId, tn.zone);
                    }
                    for (const VisitNeed& vn : trActIt->second->visits) {
                        if (vn.visited) continue;
                        if (!vn.map.empty() && vn.map != level.id) continue;
                        emitTrackedVisitLeg(vn.zone, "Visit ");
                    }
                    for (const RepairNeed& rn : trActIt->second->repairs) {
                        if (rn.repaired && rn.refueled) continue;
                        const WorldVehicleEntry* veh = findWorldVehicle(rn.truckId);
                        if (!veh) continue;
                        const std::string vLabel = formatVehicleLabel(rn.truckId, veh);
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
                        leg.item.questId = out.tracked.questId;
                        leg.item.questTitle = out.tracked.title;
                        leg.item.isTracked = true;
                        leg.item.note = std::string(verb) + vLabel;
                        legs.push_back(std::move(leg));
                        addedTrackedLeg = true;
                    }
                } else if (const Quest* tq = level.FindQuest(out.tracked.questId);
                           tq && !tq->stages.empty()) {
                    const size_t stIdx = std::min<size_t>(
                        static_cast<size_t>(std::max(0, out.tracked.stageIndex)),
                        tq->stages.size() - 1);
                    const QuestStage& tst = tq->stages[stIdx];
                    for (const StageTruck& tr : tst.trucks) {
                        if (!tr.map.empty() && tr.map != level.id) continue;
                        emitTrackedTruckLeg(tr.truckId, tr.zone);
                    }
                    for (const StageZoneRef& vr : tst.visits) {
                        if (!vr.map.empty() && vr.map != level.id) continue;
                        emitTrackedVisitLeg(vr.zone, "Visit ");
                    }
                    for (const StageZoneRef& ar : tst.actions) {
                        if (!ar.map.empty() && ar.map != level.id) continue;
                        emitTrackedVisitLeg(ar.zone, "Action at ");
                    }
                    for (const StageTruck& rp : tst.repairs) {
                        if (!rp.map.empty() && rp.map != level.id) continue;
                        const WorldVehicleEntry* veh = findWorldVehicle(rp.truckId);
                        if (!veh) continue;
                        const std::string vLabel = formatVehicleLabel(rp.truckId, veh);
                        LegSpec leg;
                        leg.hasPickup = false;
                        leg.dropKind = RouteStopKind::Visit;
                        leg.dropoffZoneId = "__repair_" + rp.truckId;
                        leg.dropoffZoneName = vLabel;
                        leg.dropoffX = veh->x;
                        leg.dropoffZ = veh->z;
                        leg.item.questId = out.tracked.questId;
                        leg.item.questTitle = out.tracked.title;
                        leg.item.isTracked = true;
                        leg.item.stageIndex = out.tracked.stageIndex;
                        leg.item.note = "Repair & Refuel " + vLabel;
                        legs.push_back(std::move(leg));
                        addedTrackedLeg = true;
                    }
                }
            }

            if (!addedTrackedLeg && extraReloadHints.empty() && fallbackDrop) {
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
        } else if (out.tracked.hasTracked && !out.tracked.onCurrentMap &&
                   !out.tracked.mapId.empty()) {
            // Player is on a sourcing/transit map for an off-map tracked contract: pick up any
            // mission trailer or locally supplied cargo on THIS map, then head to the gateway
            // back toward the tracked contract's map.
            const GatewayHopResult returnGw = findNextGatewayToward(out.tracked.mapId);
            if (returnGw.gateway != nullptr) {
                const Zone* gw = returnGw.gateway;
                const std::string gwName = strings.ZoneName(*gw);
                bool emittedCrossMap = false;
                const auto emitCrossMapTruck = [&](const std::string& truckId) {
                    const WorldVehicleEntry* veh = findRegionVehicle(truckId);
                    if (!veh) return;
                    if (!veh->levelId.empty() && veh->levelId != level.id) return;
                    const std::string vLabel = formatVehicleLabel(truckId, veh);
                    const bool hitched = isMissionTrailerHitched(truckId, veh);
                    LegSpec leg;
                    leg.dropKind = RouteStopKind::Visit;
                    leg.dropoffZoneId = gw->name;
                    leg.dropoffZoneName = gwName;
                    leg.dropoffX = gw->x;
                    leg.dropoffZ = gw->z;
                    leg.item.questId = out.tracked.questId;
                    leg.item.questTitle = out.tracked.title;
                    leg.item.isTracked = true;
                    if (!hitched) {
                        leg.hasPickup = true;
                        leg.pickupZoneId = "__veh_" + truckId;
                        leg.pickupZoneName = vLabel;
                        leg.pickupX = veh->x;
                        leg.pickupZ = veh->z;
                        leg.pickupCount = 0;
                        leg.item.note = "Tow " + vLabel + " -> " + out.tracked.mapName;
                    } else {
                        leg.item.note = "Take hitched " + vLabel + " -> " + out.tracked.mapName;
                    }
                    legs.push_back(std::move(leg));
                    emittedCrossMap = true;
                };
                if (const auto trActIt = activeById.find(out.tracked.questId);
                    trActIt != activeById.end()) {
                    for (const TruckNeed& tn : trActIt->second->trucks) {
                        if (!tn.delivered) emitCrossMapTruck(tn.truckId);
                    }
                }
                for (const TrackedCargoRow& row : out.tracked.cargoRows) {
                    if (row.kind != TrackedRowKind::Cargo) continue;
                    const int rem = std::max(0, row.aim - row.cur);
                    if (rem <= 0) continue;
                    int& availCarried = remainingCarried[row.cargoId];
                    const int covered = std::min(rem, availCarried);
                    availCarried -= covered;
                    const int stillNeeded = rem - covered;
                    if (stillNeeded <= 0 || !row.hasLocalSource) continue;
                    const Zone* pz = row.sourceIsWorldCargo ? nullptr : level.FindZone(row.sourceZoneId);
                    if (!row.sourceIsWorldCargo && (!pz || pz->name == gw->name)) continue;
                    LegSpec leg;
                    leg.hasPickup = true;
                    leg.isWorldCargoPickup = row.sourceIsWorldCargo;
                    leg.isPreloadedTrailerPickup = row.sourceIsPreloadedTrailer;
                    leg.pickupCount = stillNeeded;
                    leg.pickupZoneId = row.sourceIsWorldCargo ? row.sourceZoneId : pz->name;
                    leg.pickupZoneName =
                        row.sourceIsWorldCargo ? row.sourceZoneName : strings.ZoneName(*pz);
                    leg.pickupX = row.sourceIsWorldCargo ? row.sourceX : pz->x;
                    leg.pickupZ = row.sourceIsWorldCargo ? row.sourceZ : pz->z;
                    leg.dropKind = RouteStopKind::Visit;
                    leg.dropoffZoneId = gw->name;
                    leg.dropoffZoneName = gwName;
                    leg.dropoffX = gw->x;
                    leg.dropoffZ = gw->z;
                    leg.item.cargoId = row.cargoId;
                    leg.item.cargoName = row.cargoName;
                    leg.item.count = stillNeeded;
                    leg.item.baselineCarried = covered;
                    leg.item.hasLogs = (row.slots < 0);
                    leg.item.slots = leg.item.hasLogs ? 0 : (row.slots * stillNeeded);
                    leg.item.questId = out.tracked.questId;
                    leg.item.questTitle = out.tracked.title;
                    leg.item.isTracked = true;
                    leg.item.note = "Haul -> " + out.tracked.mapName;
                    legs.push_back(std::move(leg));
                    emittedCrossMap = true;
                }
                if (!emittedCrossMap) {
                    LegSpec leg;
                    leg.hasPickup = false;
                    leg.dropKind = RouteStopKind::Visit;
                    leg.dropoffZoneId = gw->name;
                    leg.dropoffZoneName = gwName;
                    leg.dropoffX = gw->x;
                    leg.dropoffZ = gw->z;
                    leg.item.questId = out.tracked.questId;
                    leg.item.questTitle = out.tracked.title;
                    leg.item.isTracked = true;
                    leg.item.note = "Return to " + out.tracked.mapName;
                    legs.push_back(std::move(leg));
                }
            }
        }

        // 2. Selected / Auto-Bundled suggestion legs
        for (const TripSuggestion& ts : uniqueCandidates) {
            if (!activeBundledKeys.count(ts.key)) continue;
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
                acceptGz = level.FindZone(ts.giverZoneId);
                if (acceptGz) {
                    leg.needsAccept = true;
                    leg.mustAcceptBeforePickup = ts.pickupSpawnsOnAccept;
                    leg.acceptZoneId = acceptGz->name;
                    leg.acceptZoneName = strings.ZoneName(*acceptGz);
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
                const int perUnit = ts.hasLogs
                                        ? 0
                                        : (ts.countNeeded > 0
                                               ? std::max(1, ts.slots / ts.countNeeded)
                                               : 1);
                int remToAssign = totalToPick;
                const int firstTake =
                    std::min(remToAssign, std::max(1, ts.primaryPickupCount));
                leg.pickupCount = firstTake;
                remToAssign = std::max(0, remToAssign - firstTake);
                legs.push_back(std::move(leg));

                for (size_t si = 0; si < ts.extraPickupSpots.size() && remToAssign > 0; ++si) {
                    const PickupSpot& sp = ts.extraPickupSpots[si];
                    const Zone* epz = level.FindZone(sp.zoneId);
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
                    epLeg.pickupZoneName = strings.ZoneName(*epz);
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
                        epLeg.acceptZoneName = strings.ZoneName(*acceptGz);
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
                if (const Zone* ez = level.FindZone(extraZid)) {
                    LegSpec extraLeg;
                    extraLeg.hasPickup = false;
                    extraLeg.dropKind = RouteStopKind::Visit;
                    extraLeg.dropoffZoneId = ez->name;
                    extraLeg.dropoffZoneName = strings.ZoneName(*ez);
                    extraLeg.dropoffX = ez->x;
                    extraLeg.dropoffZ = ez->z;
                    extraLeg.item.questId = ts.questId;
                    extraLeg.item.questTitle = ts.questTitle;
                    extraLeg.item.isTracked = false;
                    extraLeg.item.note = "Visit " + extraLeg.dropoffZoneName;
                    if (acceptGz && acceptGz->name != ez->name) {
                        extraLeg.needsAccept = true;
                        extraLeg.acceptZoneId = acceptGz->name;
                        extraLeg.acceptZoneName = strings.ZoneName(*acceptGz);
                        extraLeg.acceptX = acceptGz->x;
                        extraLeg.acceptZ = acceptGz->z;
                    }
                    legs.push_back(std::move(extraLeg));
                }
            }
        }

        // 3. Zero-Planning "What's Next?" Seamless Auto-Pilot:
        //    When nothing is tracked on this map, nothing is manually selected, and the bed is
        //    empty, auto-guide to the best immediately-actionable local job so the player can
        //    just keep driving without opening the map menu.
        bool autoSuggestedRoute = false;
        std::string autoSuggestedTitle;
        if (legs.empty() && !out.tracked.hasTracked && !out.onboardHold &&
            !uniqueCandidates.empty()) {
            const TripSuggestion* bestAuto = nullptr;
            for (const TripSuggestion& cand : uniqueCandidates) {
                if (cand.dropoffZoneId.empty() && !cand.hasPickup) continue;
                if (!cand.hasLogs) {
                    bestAuto = &cand;
                    break;
                }
                if (!bestAuto) bestAuto = &cand;
            }
            if (bestAuto) {
                autoSuggestedRoute = true;
                autoSuggestedTitle = bestAuto->questTitle;
                LegSpec leg;
                leg.hasPickup = bestAuto->hasPickup;
                leg.isWorldCargoPickup = bestAuto->isWorldCargoPickup;
                leg.isPreloadedTrailerPickup = bestAuto->isPreloadedTrailerPickup;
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
                leg.pickupCount = bestAuto->countNeeded;
                if (leg.dropKind != RouteStopKind::Accept && !bestAuto->giverZoneId.empty() &&
                    bestAuto->giverZoneId != bestAuto->dropoffZoneId &&
                    (bestAuto->status == QuestStatus::Unaccepted ||
                     bestAuto->status == QuestStatus::Discovered)) {
                    if (const Zone* gz = level.FindZone(bestAuto->giverZoneId)) {
                        leg.needsAccept = true;
                        leg.mustAcceptBeforePickup = bestAuto->pickupSpawnsOnAccept;
                        leg.acceptZoneId = gz->name;
                        leg.acceptZoneName = strings.ZoneName(*gz);
                        leg.acceptX = gz->x;
                        leg.acceptZ = gz->z;
                    }
                }
                legs.push_back(std::move(leg));
            }
        }

        if (!legs.empty()) {
            // Coalesce stops at the same (kind, zoneId) and build precedence masks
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
                rawStops.push_back(std::move(rs));
                stopMap.emplace(k, idx);
                return idx;
            };

            auto roadOrStraightDist = [&](float x0, float z0, float x1, float z1,
                                          bool staticEndpoints) -> float {
                const float straight = Dist2D(x1 - x0, z1 - z0);
                if (!haveRoadGrid || straight < 12.0f) return straight;
                const RoadPathResult& rp = s_routeCache.GetOrComputeWithClearedMask(
                    *level.roadGrid, x0, z0, x1, z1, levelClearedMask, true, staticEndpoints);
                return (rp.valid && rp.roadMeters > 0.0f) ? rp.roadMeters : straight;
            };

            float separateTripsMeters = 0.0f;
            struct CraftInputLink {
                int inputStopIdx = -1;
                std::string craftZoneId;
                int inputSlots = 0;
            };
            std::vector<CraftInputLink> craftInputLinks;
            for (const LegSpec& leg : legs) {
                int pkIdx = -1;
                int accIdx = -1;
                if (leg.needsAccept && !leg.acceptZoneId.empty()) {
                    accIdx = findOrCreateStop(RouteStopKind::Accept, leg.acceptZoneId,
                                              leg.acceptZoneName, leg.acceptX, leg.acceptZ);
                    RouteStopItem accItem = leg.item;
                    accItem.note =
                        (leg.mustAcceptBeforePickup && !leg.item.cargoName.empty())
                            ? ("Accept to spawn " + std::to_string(leg.item.count) + " " +
                               leg.item.cargoName)
                            : "Accept task first";
                    // Avoid duplicate accept items for same quest at same giver
                    bool dupAcc = false;
                    for (auto& existing : rawStops[static_cast<size_t>(accIdx)].items) {
                        if (existing.questId == accItem.questId) {
                            if (leg.mustAcceptBeforePickup &&
                                existing.note == "Accept task first") {
                                existing.note = accItem.note;
                            }
                            dupAcc = true;
                            break;
                        }
                    }
                    if (!dupAcc) rawStops[static_cast<size_t>(accIdx)].items.push_back(std::move(accItem));
                }
                if (leg.hasPickup && !leg.pickupZoneId.empty()) {
                    pkIdx = findOrCreateStop(RouteStopKind::Pickup, leg.pickupZoneId,
                                             leg.pickupZoneName, leg.pickupX, leg.pickupZ);
                    RouteStopItem pickupItem = leg.item;
                    if (leg.pickupCount > 0 && leg.pickupCount < pickupItem.count) {
                        const int perUnit = pickupItem.count > 0
                                                ? pickupItem.slots / pickupItem.count
                                                : 0;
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
                            roadOrStraightDist(gs.position.x, gs.position.z, leg.pickupX,
                                               leg.pickupZ, false) +
                            roadOrStraightDist(leg.pickupX, leg.pickupZ, leg.dropoffX,
                                               leg.dropoffZ, true);
                    } else {
                        separateTripsMeters += roadOrStraightDist(
                            gs.position.x, gs.position.z, leg.pickupX, leg.pickupZ, false);
                    }
                } else if (!leg.dropoffZoneId.empty()) {
                    separateTripsMeters += roadOrStraightDist(
                        gs.position.x, gs.position.z, leg.dropoffX, leg.dropoffZ, false);
                }
                if (!leg.dropoffZoneId.empty()) {
                    const int dpIdx = findOrCreateStop(leg.dropKind, leg.dropoffZoneId,
                                                       leg.dropoffZoneName, leg.dropoffX,
                                                       leg.dropoffZ);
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
                    std::to_string(static_cast<int>(RouteStopKind::Pickup)) + "|" +
                    link.craftZoneId;
                if (const auto cit = stopMap.find(craftKey);
                    cit != stopMap.end() && cit->second != link.inputStopIdx) {
                    RawStop& craftStop = rawStops[static_cast<size_t>(cit->second)];
                    craftStop.prereqIndices.insert(link.inputStopIdx);
                    // Raw material slots are consumed during crafting rather than stacked on top
                    // of the crafted output slots.
                    craftStop.deltaSlots -= link.inputSlots;
                }
            }

            // Compute cargo-aware visitKey + live truck bed / overpacked cargo coverage per stop
            // using a mutable pool of effectiveCarried so multiple pickups cannot double-count
            // the same crates. Reserve baselineCarried first across all pickups.
            std::unordered_map<std::string, int> pickupPackedPool;
            std::unordered_map<std::string, int> pickupTotalPool;
            for (const auto& [cid, cc] : effectiveCarried) {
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
                    const auto ecIt = effectiveCarried.find(cid);
                    const int packed = (ecIt != effectiveCarried.end()) ? ecIt->second.packedCount : 0;
                    const int loose = (ecIt != effectiveCarried.end()) ? ecIt->second.looseCount : 0;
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
                if (planner && planner->visitedPickupKeys.count(rs.visitKey)) {
                    rs.completed = true;
                    rs.completedByManual = true;
                } else if (rs.zoneId.rfind("__veh_", 0) == 0) {
                    const std::string vehTaskId = rs.zoneId.substr(6);
                    if (isMissionTrailerHitched(vehTaskId, findRegionVehicle(vehTaskId))) {
                        rs.completed = true;
                    }
                } else if (save.cargoTelemetryValid && (allPacked || allCarried)) {
                    rs.completed = true;
                    for (const auto& [cid, needed] : totalRequiredByCargo) {
                        pickupPackedPool[cid] = std::max(0, pickupPackedPool[cid] - needed);
                        pickupTotalPool[cid] = std::max(0, pickupTotalPool[cid] - needed);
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

            // Initial carried slots = max of live occupied slots and completed pickup deltas.
            int doneSlots = 0;
            for (int di : doneStops) doneSlots += std::max(0, rawStops[static_cast<size_t>(di)].deltaSlots);
            int initCarried = std::max(out.tracked.occupiedSlots, doneSlots);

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
                        roadOrStraightDist(gs.position.x, gs.position.z, ri.x, ri.z, false);
                    stopToStop[i][i] = 0.0f;
                    for (int j = i + 1; j < K; ++j) {
                        const RawStop& rj =
                            rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(j)])];
                        const float d = roadOrStraightDist(ri.x, ri.z, rj.x, rj.z, true);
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
                        cdists[nc] = (prevStopIdx < 0) ? playerToStop[i]
                                                       : stopToStop[prevStopIdx][i];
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
                        if (bundleBudget > 0 && rs.kind == RouteStopKind::Pickup &&
                            nextCarried > bundleBudget) {
                            stepCost += 800.0f * static_cast<float>(nextCarried - bundleBudget);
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
                float cx = gs.position.x, cz = gs.position.z;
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
                        std::partial_sort(eligible.begin(), eligible.begin() + evalCount,
                                          eligible.end());
                    }
                    int bestI = -1;
                    float bestD = 1e30f;
                    for (size_t e = 0; e < evalCount; ++e) {
                        const int i = eligible[e].second;
                        const RawStop& rs =
                            rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(i)])];
                        const float d = roadOrStraightDist(cx, cz, rs.x, rs.z, step > 0);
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
                for (const auto& [cid, cc] : effectiveCarried) {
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
                            if (std::find(doneStops.begin(), doneStops.end(), pr) ==
                                doneStops.end()) {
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

            // Build final RouteStop list with clear human-readable instructions + road polylines
            auto formatStop = [&](const RawStop& rs, int stepNum, float prevX, float prevZ) {
                RouteStop st;
                st.stepNumber = stepNum;
                st.kind = rs.kind;
                st.completed = rs.completed;
                st.visitKey = rs.visitKey;
                st.zoneId = rs.zoneId;
                st.zoneName = rs.zoneName;
                st.x = rs.x;
                st.z = rs.z;
                st.distFromPrev = Dist2D(rs.x - prevX, rs.z - prevZ);
                st.distFromPlayer = Dist2D(rs.x - gs.position.x, rs.z - gs.position.z);
                if (!rs.completed && haveRoadGrid) {
                    const bool prevIsPlayer = std::fabs(prevX - gs.position.x) < 1e-3f &&
                                              std::fabs(prevZ - gs.position.z) < 1e-3f;
                    if (st.distFromPrev >= 8.0f) {
                        const RoadPathResult& rp = s_routeCache.GetOrComputeWithClearedMask(
                            *level.roadGrid, prevX, prevZ, rs.x, rs.z, levelClearedMask, true,
                            !prevIsPlayer);
                        if (rp.valid && rp.points.size() >= 2) {
                            st.distFromPrev = rp.roadMeters;
                            st.legPoints = rp.points;
                            st.roadRouted = rp.usedRoadNetwork;
                            st.detouredAroundBlocker = rp.detouredAroundBlocker;
                            if (rp.detouredAroundBlocker) {
                                st.avoidedBlockerTitle = blockerTitleOf(rp.avoidedBlockerQuestId);
                            }
                            if (!rp.crossedBuiltBlockerQuestIds.empty()) {
                                st.crossedBuiltBridge = true;
                                st.crossedBuiltBridgeTitle =
                                    blockerTitleOf(rp.crossedBuiltBlockerQuestIds.front());
                            }
                        }
                    }
                    if (gs.valid && st.distFromPlayer >= 8.0f) {
                        if (prevIsPlayer) {
                            st.distFromPlayer = st.distFromPrev;
                        } else {
                            const RoadPathResult& pp = s_routeCache.GetOrComputeWithClearedMask(
                                *level.roadGrid, gs.position.x, gs.position.z, rs.x, rs.z,
                                levelClearedMask, true, false);
                            if (pp.valid && pp.roadMeters > 0.0f) {
                                st.distFromPlayer = pp.roadMeters;
                            }
                        }
                    }
                }
                st.relAngleFromPlayer =
                    RelativeBearingRad(gs, cfg, rs.x - gs.position.x, rs.z - gs.position.z);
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

                const bool isVehStop = (rs.zoneId.rfind("__veh_", 0) == 0);
                const char* verb = "VISIT";
                if (rs.kind == RouteStopKind::Pickup) {
                    verb = isVehStop
                               ? (rs.completed ? "TOWED" : "TOW")
                               : (rs.isGateway
                                      ? "GATEWAY"
                                      : (rs.isPreloadedTrailer
                                             ? (rs.completed ? "LOADED" : "TRAILER")
                                             : (rs.isCraft
                                                    ? (rs.completed ? "CRAFTED" : "CRAFT")
                                                    : (rs.completed ? "LOADED" : "PICK UP"))));
                } else if (rs.kind == RouteStopKind::Dropoff) {
                    verb = "DROP OFF";
                } else if (rs.kind == RouteStopKind::Accept) {
                    verb = "ACCEPT";
                }
                st.headline =
                    std::string(verb) + (rs.isGateway ? " -> " : " @ ") + rs.zoneName;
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
                        } else if (rs.kind == RouteStopKind::Pickup && rs.isGateway &&
                                   primaryItem) {
                            if (!primaryItem->cargoId.empty() && primaryItem->count > 0) {
                                st.reason = "fetch " + std::to_string(primaryItem->count) + " " +
                                            primaryItem->cargoName + " on " + rs.zoneName + " · " +
                                            why;
                            } else if (!primaryItem->note.empty()) {
                                st.reason = primaryItem->note + " · " + why;
                            } else {
                                st.reason = "travel to " + rs.zoneName + " · " + why;
                            }
                        } else if (rs.kind == RouteStopKind::Pickup && rs.isPreloadedTrailer &&
                                   primaryItem && !primaryItem->cargoId.empty() &&
                                   primaryItem->count > 0) {
                            std::string cargoList;
                            for (const RouteStopItem& it : rs.items) {
                                if (it.cargoId.empty() || it.count <= 0) continue;
                                if (!cargoList.empty()) cargoList += " + ";
                                cargoList += std::to_string(it.count) + " " + it.cargoName;
                            }
                            st.reason = "packed on trailer: " + cargoList + " · " + why;
                        } else if (rs.kind == RouteStopKind::Pickup && rs.isWorldCargo &&
                                   primaryItem && !primaryItem->cargoId.empty() &&
                                   primaryItem->count > 0) {
                            st.reason = "loose on map: " + std::to_string(primaryItem->count) +
                                        " " + primaryItem->cargoName + " · " + why;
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
                            st.reason = primaryItem->note + " (" +
                                        std::to_string(primaryItem->count) + " " +
                                        primaryItem->cargoName + ") · " + why;
                        } else if (rs.kind == RouteStopKind::Pickup && primaryItem &&
                                   !primaryItem->cargoId.empty() && primaryItem->count > 0) {
                            const int have = getEffCarried(primaryItem->cargoId);
                            st.reason = "need " + std::to_string(primaryItem->count) + " " +
                                        primaryItem->cargoName + " (carry " +
                                        std::to_string(have) + ")";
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
                            st.reason = (rs.kind == RouteStopKind::Pickup ? "load for "
                                                                         : "deliver for ") +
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
                        std::vector<std::string> quests;
                    };
                    std::unordered_map<std::string, MergedCargo> mc;
                    std::vector<std::string> order;
                    for (const RouteStopItem& it : rs.items) {
                        if (!it.cargoId.empty() && it.count <= 0) continue;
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
            // Track carried units along the ordered stop list: credit pending pickups as they
            // are visited and spend carried units once at each dropoff so a "carry 2, pick up 4,
            // deliver 6" route delivers all 6 while two competing dropoffs still detect reload.
            std::unordered_map<std::string, int> carriedByCargo;
            if (out.onboardHold) {
                for (const auto& [cid, cc] : effectiveCarried) carriedByCargo[cid] = cc.total();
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
                RawStop rs =
                    rawStops[static_cast<size_t>(pendingStops[static_cast<size_t>(pendIdx)])];
                if (out.onboardHold && rs.kind == RouteStopKind::Pickup) {
                    for (const RouteStopItem& it : rs.items) {
                        if (!it.cargoId.empty() && it.count > 0) {
                            carriedByCargo[it.cargoId] += it.count;
                        }
                    }
                } else if (out.onboardHold && rs.kind == RouteStopKind::Dropoff) {
                    std::unordered_map<std::string, int> shortfall;
                    const bool anyDeliverable =
                        ClampDropoffToCarried(rs.items, carriedByCargo, &shortfall);
                    for (const auto& [cid, n] : shortfall) {
                        if (n <= 0) continue;
                        ReloadHint rh;
                        rh.zoneName = rs.zoneName;
                        rh.cargoName = strings.CargoName(cid);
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
                RouteStop st = formatStop(rs, stepNum++, prevX, prevZ);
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
                if (slotBudget > 0 && carried > slotBudget) {
                    st.overpackSlots = carried - slotBudget;
                }
                prevX = rs.x;
                prevZ = rs.z;
                plan.stops.push_back(std::move(st));
            }
            plan.peakSlots = peak;
            plan.overpackCandidates = overpackCandidates;
            plan.overpackTripMeters = overpackTripMeters;
            if (plan.hasBundled && separateTripsMeters > plan.totalMeters + 40.0f) {
                plan.savedMeters = separateTripsMeters - plan.totalMeters;
            }
            plan.autoSuggested = autoSuggestedRoute;
            plan.autoSuggestedTitle = autoSuggestedTitle;
            bool fuelTankCritical = false;
            if (gs.fuelValid && plan.totalMeters > 100.0f) {
                const bool rangeShort =
                    gs.fuelRangeKm > 0.0f && gs.fuelRangeKm * 1000.0f < plan.totalMeters * 1.15f;
                fuelTankCritical =
                    gs.fuelMax > 1.0f && (gs.fuelCur / gs.fuelMax) < 0.20f &&
                    plan.totalMeters > 350.0f;
                plan.lowFuelForRoute = rangeShort || fuelTankCritical;
            }
            plan.reloadNeeded.insert(plan.reloadNeeded.end(), extraReloadHints.begin(),
                                     extraReloadHints.end());
            plan.active = !plan.stops.empty();
            out.route = std::move(plan);

            // Contextual "After Drop" Seamless Next-Step Preview:
            // Precomputed whenever the active stop is a Dropoff (or final Visit), and displayed
            // by the HUD strictly within <=95m of the dropoff so it stays invisible on the road.
            if (out.route.active && gs.valid && out.route.activeStopIndex >= 0 &&
                out.route.activeStopIndex < static_cast<int>(out.route.stops.size())) {
                int remainingUncompleted = 0;
                const RouteStop* nextQueuedStop = nullptr;
                for (size_t i = static_cast<size_t>(out.route.activeStopIndex);
                     i < out.route.stops.size(); ++i) {
                    if (out.route.stops[i].completed) continue;
                    ++remainingUncompleted;
                    if (remainingUncompleted == 2) nextQueuedStop = &out.route.stops[i];
                }
                const RouteStop& finalStop =
                    out.route.stops[static_cast<size_t>(out.route.activeStopIndex)];
                const bool canPreviewAfterDrop =
                    (finalStop.kind == RouteStopKind::Dropoff) ||
                    (remainingUncompleted == 1 && finalStop.kind == RouteStopKind::Visit);
                if (canPreviewAfterDrop) {
                    MapLogistics::AfterDropPreview preview;
                    preview.dropX = finalStop.x;
                    preview.dropZ = finalStop.z;
                    preview.dropDistMeters =
                        Dist2D(finalStop.x - gs.position.x, finalStop.z - gs.position.z);

                    // Priority 0: If a follow-up stop (e.g. auto-bundled backhaul pickup or
                    // second dropoff) is already queued right after this dropoff, preview it!
                    if (nextQueuedStop != nullptr) {
                        preview.valid = true;
                        preview.isNextStage = false;
                        preview.hasNextPos = true;
                        preview.nextX = nextQueuedStop->x;
                        preview.nextZ = nextQueuedStop->z;
                        preview.distFromDropMeters =
                            Dist2D(nextQueuedStop->x - finalStop.x,
                                   nextQueuedStop->z - finalStop.z);
                        preview.nextRelAngle = RelativeBearingRad(
                            gs, cfg, preview.nextX - gs.position.x,
                            preview.nextZ - gs.position.z);
                        std::string itemLbl;
                        if (!nextQueuedStop->items.empty()) {
                            const RouteStopItem& ni = nextQueuedStop->items.front();
                            preview.questId = ni.questId;
                            if (!ni.cargoName.empty()) {
                                itemLbl = ni.cargoName;
                                if (ni.count > 1) itemLbl += " x" + std::to_string(ni.count);
                            } else if (!ni.questTitle.empty()) {
                                itemLbl = ShortenUtf8(ni.questTitle, 22);
                            }
                        }
                        if (nextQueuedStop->isGateway) {
                            preview.summary =
                                "GATEWAY -> " + ShortenUtf8(nextQueuedStop->zoneName, 20) +
                                (itemLbl.empty() ? std::string{} : (" (" + itemLbl + ")"));
                        } else if (nextQueuedStop->isCraft) {
                            preview.summary =
                                "CRAFT " + (itemLbl.empty() ? std::string("cargo") : itemLbl) +
                                " @ " + ShortenUtf8(nextQueuedStop->zoneName, 18);
                        } else if (nextQueuedStop->kind == RouteStopKind::Pickup) {
                            preview.summary =
                                "PICKUP " + (itemLbl.empty() ? std::string("cargo") : itemLbl) +
                                " @ " + ShortenUtf8(nextQueuedStop->zoneName, 18);
                        } else if (nextQueuedStop->kind == RouteStopKind::Dropoff) {
                            preview.summary =
                                "DELIVER " + (itemLbl.empty() ? std::string("cargo") : itemLbl) +
                                " @ " + ShortenUtf8(nextQueuedStop->zoneName, 18);
                        } else if (nextQueuedStop->kind == RouteStopKind::Accept) {
                            preview.summary =
                                "ACCEPT " + (itemLbl.empty()
                                                 ? ShortenUtf8(nextQueuedStop->zoneName, 22)
                                                 : itemLbl);
                        } else {
                            preview.summary =
                                "VISIT " + ShortenUtf8(nextQueuedStop->zoneName, 22);
                        }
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
                    if (finishingQid.empty() && out.tracked.hasTracked) {
                        finishingQid = out.tracked.questId;
                    }
                    if (curStageIdx < 0 && out.tracked.hasTracked &&
                        finishingQid == out.tracked.questId) {
                        curStageIdx = out.tracked.stageIndex;
                    }
                    if (!preview.valid)
                    if (const Quest* fq = finishingQid.empty() ? nullptr
                                                               : level.FindQuest(finishingQid);
                        fq != nullptr && curStageIdx >= 0 &&
                        static_cast<size_t>(curStageIdx + 1) < fq->stages.size()) {
                        const QuestStage& nextSt = fq->stages[static_cast<size_t>(curStageIdx + 1)];
                        preview.isNextStage = true;
                        preview.questId = fq->id;
                        if (!nextSt.deliveries.empty()) {
                            const StageDelivery& sd = nextSt.deliveries.front();
                            std::string cargoLbl = strings.CargoName(sd.cargo);
                            if (sd.count > 1) cargoLbl += " x" + std::to_string(sd.count);
                            if (nextSt.deliveries.size() > 1) {
                                cargoLbl += " +" + std::to_string(nextSt.deliveries.size() - 1);
                            }
                            if (!sd.map.empty() && sd.map != level.id) {
                                preview.summary =
                                    "NEXT STAGE: " + cargoLbl + " (" + strings.LevelName(sd.map) + ")";
                                preview.valid = true;
                            } else {
                                const LocalSource* bestSrc = nullptr;
                                float bestSrcDist = 1e30f;
                                if (const auto sit = sources.all.find(sd.cargo);
                                    sit != sources.all.end()) {
                                    for (const LocalSource& ls : sit->second) {
                                        if (!ls.zone || ls.stock == 0) continue;
                                        const float d = Dist2D(ls.zone->x - finalStop.x,
                                                               ls.zone->z - finalStop.z);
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
                                        gs, cfg, preview.nextX - gs.position.x,
                                        preview.nextZ - gs.position.z);
                                    preview.summary =
                                        "NEXT STAGE: " + cargoLbl + " @ " +
                                        ShortenUtf8(bestSrc->zoneDisplayName, 18);
                                } else if (const Zone* dz = level.FindZone(sd.zone)) {
                                    preview.hasNextPos = true;
                                    preview.nextX = dz->x;
                                    preview.nextZ = dz->z;
                                    preview.distFromDropMeters =
                                        Dist2D(dz->x - finalStop.x, dz->z - finalStop.z);
                                    preview.nextRelAngle = RelativeBearingRad(
                                        gs, cfg, preview.nextX - gs.position.x,
                                        preview.nextZ - gs.position.z);
                                    preview.summary =
                                        "NEXT STAGE: " + cargoLbl + " -> " +
                                        ShortenUtf8(strings.ZoneName(*dz), 18);
                                } else {
                                    preview.summary = "NEXT STAGE: " + cargoLbl;
                                }
                                preview.valid = true;
                            }
                        } else if (!nextSt.trucks.empty()) {
                            const StageTruck& tr = nextSt.trucks.front();
                            preview.summary = "NEXT STAGE: Deliver vehicle";
                            if (const Zone* dz = level.FindZone(tr.zone)) {
                                preview.hasNextPos = true;
                                preview.nextX = dz->x;
                                preview.nextZ = dz->z;
                                preview.distFromDropMeters =
                                    Dist2D(dz->x - finalStop.x, dz->z - finalStop.z);
                                preview.nextRelAngle = RelativeBearingRad(
                                    gs, cfg, preview.nextX - gs.position.x,
                                    preview.nextZ - gs.position.z);
                                preview.summary += " -> " + ShortenUtf8(strings.ZoneName(*dz), 18);
                            }
                            preview.valid = true;
                        } else if (!nextSt.repairs.empty()) {
                            preview.summary = "NEXT STAGE: Repair & refuel vehicle";
                            preview.valid = true;
                        } else if (!nextSt.visits.empty() || !nextSt.actions.empty()) {
                            const StageZoneRef& ref = !nextSt.visits.empty()
                                                          ? nextSt.visits.front()
                                                          : nextSt.actions.front();
                            if (const Zone* vz = level.FindZone(ref.zone)) {
                                preview.hasNextPos = true;
                                preview.nextX = vz->x;
                                preview.nextZ = vz->z;
                                preview.distFromDropMeters =
                                    Dist2D(vz->x - finalStop.x, vz->z - finalStop.z);
                                preview.nextRelAngle = RelativeBearingRad(
                                    gs, cfg, preview.nextX - gs.position.x,
                                    preview.nextZ - gs.position.z);
                                preview.summary =
                                    "NEXT STAGE: Visit " + ShortenUtf8(strings.ZoneName(*vz), 20);
                            } else {
                                preview.summary =
                                    "NEXT STAGE: Visit " + ShortenUtf8(PrettifyName(ref.zone), 20);
                            }
                            preview.valid = true;
                        } else if (!nextSt.desc.empty()) {
                            preview.summary = "NEXT STAGE: " + ShortenUtf8(nextSt.desc, 30);
                            preview.valid = true;
                        }
                    }

                    // Priority 2: Nearest backhaul / next actionable job anchored at the dropoff
                    const std::vector<TripSuggestion>& backhaulPool =
                        !postUnloadCandidates.empty() ? postUnloadCandidates : uniqueCandidates;
                    if (!preview.valid && !backhaulPool.empty()) {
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
                            const bool usePickup =
                                ts.hasPickup && ts.badge != TripBadgeKind::Accept;
                            const float nx = usePickup ? ts.pickupX : ts.dropoffX;
                            const float nz = usePickup ? ts.pickupZ : ts.dropoffZ;
                            const float dDrop = Dist2D(nx - finalStop.x, nz - finalStop.z);
                            float score = dDrop;
                            if (!ts.hasLogs) score -= 220.0f;
                            if (!ts.infraTag.empty()) score -= 140.0f;
                            if (slotBudget > 0 && ts.slots > slotBudget) score += 180.0f;
                            if (score < bestScore) {
                                bestScore = score;
                                bestCand = &ts;
                                bestNextX = nx;
                                bestNextZ = nz;
                                bestDistFromDrop = dDrop;
                            }
                        }
                        if (bestCand != nullptr) {
                            preview.valid = true;
                            preview.isNextStage = false;
                            preview.questId = bestCand->questId;
                            preview.hasNextPos = true;
                            preview.nextX = bestNextX;
                            preview.nextZ = bestNextZ;
                            preview.distFromDropMeters = bestDistFromDrop;
                            preview.nextRelAngle = RelativeBearingRad(
                                gs, cfg, bestNextX - gs.position.x, bestNextZ - gs.position.z);
                            if (bestCand->badge == TripBadgeKind::Accept) {
                                preview.summary =
                                    "ACCEPT " + ShortenUtf8(bestCand->questTitle, 24);
                            } else if (bestCand->hasPickup && !bestCand->cargoName.empty()) {
                                std::string cLbl = bestCand->cargoName;
                                if (bestCand->countNeeded > 1) {
                                    cLbl += " x" + std::to_string(bestCand->countNeeded);
                                }
                                preview.summary =
                                    "PICKUP " + cLbl + " @ " +
                                    ShortenUtf8(bestCand->pickupZoneName, 18);
                            } else {
                                preview.summary =
                                    ShortenUtf8(bestCand->questTitle, 20) + " @ " +
                                    ShortenUtf8(bestCand->dropoffZoneName, 18);
                            }
                        }
                    }

                    if (preview.valid) {
                        out.afterDrop = std::move(preview);
                    }
                }
            }
        } else if (!extraReloadHints.empty()) {
            out.route.reloadNeeded = std::move(extraReloadHints);
        }
    }

    out.progression = BuildMapProgression(level, gs, save, strings, siblings, worldVehicles);
    return out;
}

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

    auto trailerIsHitched = [&](const std::string& truckId) -> bool {
        if (save.attachedTrailerName.empty() || truckId.empty()) return false;
        const std::string att = LowerAscii(save.attachedTrailerName);
        const std::string tid = LowerAscii(truckId);
        if (att == tid || att.find(tid) != std::string::npos ||
            tid.find(att) != std::string::npos) {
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
    };

    // Filter stationary off-bed warehouse yard stock (packed=0, loose>0, >6.5m away while
    // parked near a loading zone for this cargo) so locking a route and parking empty at a
    // warehouse yard does not falsely complete the pickup stop as LOADED.
    auto isLockedYardStock = [&](const std::string& cid, const CarriedCargo& cc) -> bool {
        if (cc.packedCount > 0 || cc.looseCount <= 0) return false;
        if (cc.minDistMeters <= 6.5f) return false;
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
        effectiveLockedCarried.emplace(cid, cc);
    }

    if (hasLockIdentity) {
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
                                (!tn.delivered && trailerIsHitched(row.truckId)) ? 1 : 0;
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
        if (save.cargoTelemetryValid) {
            int occ = 0;
            for (const auto& [cid, cc] : effectiveLockedCarried) {
                const int tot = cc.total();
                if (tot <= 0) continue;
                const int sl = strings ? strings->CargoSlots(cid) : 0;
                if (sl > 0) occ += tot * sl;
            }
            if (strings != nullptr) logi.tracked.occupiedSlots = occ;
        }
        logi.tracked.truckCapacitySlots = save.truckCargoCapacity;
        logi.tracked.trailerCapacitySlots = save.trailerCargoCapacity;
        logi.tracked.capacitySlots =
            save.cargoCapacityValid ? (save.truckCargoCapacity + save.trailerCargoCapacity) : 0;
        const bool pendingTrailerCap =
            save.trailerAttached && save.trailerCargoCapacity <= 0 && !save.cargoTelemetryRead;
        logi.tracked.capacityKnown = logi.tracked.capacitySlots > 0 && !pendingTrailerCap;
        logi.tracked.trailerAttached = save.trailerAttached;
        if (logi.tracked.capacityKnown) {
            const bool allowOver = planner != nullptr && planner->allowOverpack;
            const int needSlots = logi.tracked.occupiedSlots + logi.tracked.totalRemainingSlots;
            logi.tracked.overpackSlots = std::max(0, needSlots - logi.tracked.capacitySlots);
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
                logi.route.capacityNotice = "Trailer attached (" + std::to_string(curCap) +
                                            "s) - Alt+L to combine more";
            } else if (!save.trailerAttached) {
                logi.route.capacityNotice = "Trailer detached - keeping stop order";
            }
        }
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
                carriedPool[it.cargoId] =
                    std::max(0, carriedPool[it.cargoId] - it.baselineCarried);
            }
        }
    }

    auto isStopDeliveredInSave = [&](const RouteStop& st) -> bool {
        if (st.items.empty()) return false;
        bool hasKnownItem = false;
        for (const RouteStopItem& it : st.items) {
            if (it.questId.empty()) return false;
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
    };

    for (size_t i = 0; i < logi.route.stops.size(); ++i) {
        RouteStop& st = logi.route.stops[i];
        const bool manualStillPresent =
            (planner != nullptr && !st.visitKey.empty() &&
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
            if (isStopDeliveredInSave(st)) {
                st.completed = true;
                continue;
            }
        }
        if (st.kind == RouteStopKind::Pickup) {
            if (st.zoneId.rfind("__veh_", 0) == 0) {
                if (trailerIsHitched(st.zoneId.substr(6))) st.completed = true;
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
                    activeSt.distFromPlayer =
                        prox.minDistanceMeters + prox.remainingMeters;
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
            const bool tankCritical =
                gs.fuelMax > 1.0f && (gs.fuelCur / gs.fuelMax) < 0.20f &&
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

void HeldCargoTracker::Reset() { *this = HeldCargoTracker{}; }

void HeldCargoTracker::Update(const std::unordered_map<std::string, int>& worldNow,
                              const std::unordered_map<std::string, int>& packedNow,
                              const std::unordered_map<std::string, int>& deliveredNow,
                              float speedKmh, double nowSeconds, std::string* detail) {
    if (!primed) {
        prevWorld = worldNow;
        prevPacked = packedNow;
        prevDelivered = deliveredNow;
        primed = true;
        return;
    }
    std::set<std::string> ids;
    for (const auto& [k, v] : prevWorld) ids.insert(k);
    for (const auto& [k, v] : worldNow) ids.insert(k);
    for (const auto& [k, v] : prevPacked) ids.insert(k);
    for (const auto& [k, v] : packedNow) ids.insert(k);
    for (const auto& [k, v] : prevDelivered) ids.insert(k);
    for (const auto& [k, v] : deliveredNow) ids.insert(k);

    for (const std::string& cid : ids) {
        const int wPrev = prevWorld.count(cid) ? prevWorld.at(cid) : 0;
        const int wNow = worldNow.count(cid) ? worldNow.at(cid) : 0;
        const int pPrev = prevPacked.count(cid) ? prevPacked.at(cid) : 0;
        const int pNow = packedNow.count(cid) ? packedNow.at(cid) : 0;
        const int dPrev = prevDelivered.count(cid) ? prevDelivered.at(cid) : 0;
        const int dNow = deliveredNow.count(cid) ? deliveredNow.at(cid) : 0;
        int& h = held[cid];

        // A crane placing cargo into a bed slot raises the packed count without a world change.
        int packedGain = std::max(0, pNow - pPrev);
        if (packedGain > 0 && h > 0) {
            const int used = std::min(h, packedGain);
            h -= used;
            packedGain -= used;
        }
        // Delivered units are gone on purpose; never infer a hold for them.
        const int deliveredGain = std::max(0, dNow - dPrev);
        if (deliveredGain > 0 && h > 0) h = std::max(0, h - deliveredGain);
        if (dNow < dPrev) h = 0;  // objective reset (undo / mission restart)

        const int lost = wPrev - wNow;
        // Low / Low- gear mud crawls and slow crane hauls run at 1.2–4.0 km/h while stationary
        // menu deletions happen at ~0 km/h; keep held crates alive while actively driving.
        constexpr float kCraneCarryMinSpeedKmh = 1.2f;
        if (lost > 0) {
            const int accounted = std::min(lost, packedGain + deliveredGain);
            const int unattributed = lost - accounted;
            if (unattributed > 0 && speedKmh > kCraneCarryMinSpeedKmh) {
                h += unattributed;
                heldUntil[cid] = nowSeconds + 90.0;
                if (detail != nullptr) {
                    if (!detail->empty()) *detail += ", ";
                    *detail += "+" + std::to_string(unattributed) + " " + cid;
                }
            }
        }
        const int gained = wNow - wPrev;
        if (gained > 0 && h > 0) {
            const int back = std::min(h, gained);
            h -= back;
            if (detail != nullptr) {
                if (!detail->empty()) *detail += ", ";
                *detail += "-" + std::to_string(back) + " " + cid;
            }
        }
        if (h > 0) {
            // Only a Low-gear crawl is an in-progress crane haul, so only that band may extend the
            // 90 s hold. Refreshing at every speed turned the expiry off for any moving truck
            // (snapshot h6 expects a 15 km/h hold to expire) while crawls must survive (17c).
            constexpr float kCraneCarryMaxSpeedKmh = 4.0f;
            if (speedKmh > kCraneCarryMinSpeedKmh && speedKmh <= kCraneCarryMaxSpeedKmh) {
                heldUntil[cid] = nowSeconds + 90.0;
            }
            const auto it = heldUntil.find(cid);
            if (it == heldUntil.end() || nowSeconds > it->second) h = 0;
        }
    }
    prevWorld = worldNow;
    prevPacked = packedNow;
    prevDelivered = deliveredNow;
}

void ObservePackedCargo(PackedCargoTracker& tracker, const std::string& level,
                        const std::unordered_map<std::string, int>& world,
                        const std::unordered_map<std::string, int>& delivered,
                        PackedCargoUpdate* updateOut,
                        std::chrono::steady_clock::time_point now) {
    const bool wasPrimed = tracker.primed && tracker.level == level;
    const std::unordered_map<std::string, int> before = tracker.onTruck;
    if (!wasPrimed) {
        tracker.level = level;
        tracker.world = world;
        tracker.baseline = world;
        tracker.delivered = delivered;
        tracker.onTruck.clear();
        tracker.pendingDrop.clear();
        tracker.primed = true;
        if (updateOut) {
            updateOut->changed = !before.empty();
            updateOut->detail.clear();
        }
        return;
    }
    std::set<std::string> ids;
    for (const auto& [id, n] : world) ids.insert(id);
    for (const auto& [id, n] : tracker.world) ids.insert(id);
    for (const auto& [id, n] : delivered) ids.insert(id);
    for (const auto& [id, n] : tracker.onTruck) ids.insert(id);
    for (const auto& [id, _] : tracker.pendingDrop) ids.insert(id);

    std::string detail;
    for (const std::string& id : ids) {
        const auto wNowIt = world.find(id);
        const auto wPrevIt = tracker.world.find(id);
        const auto dNowIt = delivered.find(id);
        const auto dPrevIt = tracker.delivered.find(id);
        const int wNow = wNowIt == world.end() ? 0 : wNowIt->second;
        const int wPrev = wPrevIt == tracker.world.end() ? 0 : wPrevIt->second;
        const int dNow = dNowIt == delivered.end() ? 0 : dNowIt->second;
        const int dPrev = dPrevIt == tracker.delivered.end() ? 0 : dPrevIt->second;
        const auto bIt = tracker.baseline.find(id);
        const int base = bIt == tracker.baseline.end() ? 0 : bIt->second;
        const auto onIt = tracker.onTruck.find(id);
        int n = onIt == tracker.onTruck.end() ? 0 : onIt->second;
        const int dGain = std::max(0, dNow - dPrev);
        const int usedFromTruck = std::min(n, dGain);
        n -= usedFromTruck;  // consumed from the bed
        const int unattribDeliv = dGain - usedFromTruck;
        // When opening world stock existed (base > 0), a rise above base is a loading pad
        // spawning stock (so raise baseline); when base == 0, rising from 0 is unpacking.
        const int unpacked =
            (base > 0 && wNow > base) ? 0 : std::max(0, wNow - wPrev);
        if (base > 0 && wNow > base) {
            tracker.baseline[id] = wNow;
        }
        n -= std::min(n, unpacked);

        // Packing: the level dict oscillates by the number of crates on the truck every ~0.6 s
        // (measured: 13 <-> 8), so a drop only counts once it has persisted. Exclude units
        // consumed by mission deliveries in the same tick.
        if (wNow < wPrev - unattribDeliv) {
            auto& pd = tracker.pendingDrop[id];
            const int effPrev = wPrev - unattribDeliv;
            if (pd.baseline <= wNow) {
                pd.baseline = effPrev;
                pd.since = now;
            }
        } else if (unattribDeliv > 0) {
            if (const auto pit = tracker.pendingDrop.find(id); pit != tracker.pendingDrop.end()) {
                pit->second.baseline = std::max(0, pit->second.baseline - unattribDeliv);
            }
        }
        if (const auto pit = tracker.pendingDrop.find(id); pit != tracker.pendingDrop.end()) {
            const int dropBase = pit->second.baseline;
            const float heldSec =
                std::chrono::duration<float>(now - pit->second.since).count();
            if (wNow >= dropBase) {
                tracker.pendingDrop.erase(pit);  // recovered before confirming
            } else if (heldSec >= kPackedDropConfirmSeconds) {
                n += dropBase - wNow;
                tracker.pendingDrop.erase(pit);
            }
        }
        n = std::clamp(n, 0, 999);
        if (n > 0) {
            tracker.onTruck[id] = n;
            if (!detail.empty()) detail += ", ";
            detail += id + ":" + std::to_string(n);
        } else {
            tracker.onTruck.erase(id);
        }
    }
    tracker.world = world;
    tracker.delivered = delivered;

    if (updateOut) {
        updateOut->changed = tracker.onTruck != before;
        updateOut->detail = std::move(detail);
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
        auto isMinimalYardStock = [&](const std::string& cid, const CarriedCargo& cc) -> bool {
            if (!level || !level->loaded) return false;
            if (cc.packedCount > 0 || cc.looseCount <= 0) return false;
            if (cc.minDistMeters <= 6.5f) return false;
            if (gs && gs->valid && gs->speedKmh > 3.5f) return false;
            for (const Zone& z : level->zones) {
                bool supplies = false;
                for (const ZoneCargo& ld : z.loads) {
                    if (ld.cargo == cid && ld.count != 0) {
                        supplies = true;
                        break;
                    }
                }
                if (!supplies) continue;
                if (!gs || !gs->valid ||
                    Dist2D(z.x - gs->position.x, z.z - gs->position.z) <= 35.0f) {
                    return true;
                }
            }
            return false;
        };
        std::vector<std::pair<std::string, CarriedCargo>> filtered;
        filtered.reserve(save.carriedCargos.size());
        int totalUnits = 0;
        bool droppedAny = false;
        for (const auto& [cid, cc] : save.carriedCargos) {
            if (cc.total() <= 0) continue;
            if (isMinimalYardStock(cid, cc)) {
                droppedAny = true;
                continue;
            }
            totalUnits += cc.total();
            filtered.emplace_back(cid, cc);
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

namespace {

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
        HashCombine(h, req.planner.selectedKeys.size());
        HashCombine(h, req.planner.visitedPickupKeys.size());
        for (const std::string& k : req.planner.selectedKeys) HashString(h, k);
        for (const std::string& k : req.planner.visitedPickupKeys) HashString(h, k);
    }
    HashCombine(h, req.cfg.showUnacceptedQuests ? 1ULL : 0ULL);
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.nearbyRadiusMeters)));
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.warehouseAlertMeters)));
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.gatewayAlertMeters)));
    HashCombine(h, static_cast<uint64_t>(std::lround(req.cfg.routeCorridorMeters)));
    HashCombine(h, static_cast<uint64_t>(req.cfg.routeSlotBudget));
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
        const auto t1 = std::chrono::steady_clock::now();
        const uint64_t elapsedUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());

        auto res = std::make_shared<AsyncLogisticsResult>();
        res->levelId = req.level->id;
        res->requestHash = reqHash;
        res->computeUs = elapsedUs;
        res->logistics = std::move(built);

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
