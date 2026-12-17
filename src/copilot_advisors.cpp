// SPDX-License-Identifier: MIT
#include "copilot_advisors.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace {

constexpr float kDegToRad = 0.01745329252f;

inline float Dist2D(float dx, float dz) noexcept {
    return std::sqrt(dx * dx + dz * dz);
}

std::string LowerAscii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        out[i] = static_cast<char>((c >= 'A' && c <= 'Z') ? (c + 32) : c);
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

float RelativeBearingRadLocal(const GameState& gs, const Config& cfg, float dx,
                              float dz) noexcept {
    if (!gs.valid) return 0.0f;
    const float mirrorX = cfg.mirrorMapX ? -1.0f : 1.0f;
    const float ang =
        std::atan2(gs.forward.x, -gs.forward.z) + cfg.headingOffsetDeg * kDegToRad;
    const float c = std::cos(ang);
    const float s = std::sin(ang);
    const float sx = mirrorX * (c * dx + s * dz);
    const float sy = -s * dx + c * dz;
    if (std::fabs(sx) < 1e-4f && std::fabs(sy) < 1e-4f) return 0.0f;
    return std::atan2(sx, -sy);
}

std::string FormatCompactMeters(float meters) {
    char buf[32];
    const float m = std::max(0.0f, std::isfinite(meters) ? meters : 0.0f);
    if (m < 1000.0f) {
        std::snprintf(buf, sizeof(buf), "%.0fm", m);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1fkm", m * 0.001f);
    }
    return buf;
}

bool HasZoneBitLocal(const Zone& z, uint32_t bit, const char* fallbackName) {
    if (z.typeMask != 0) return (z.typeMask & bit) != 0;
    for (const std::string& t : z.types) {
        if (t == fallbackName) return true;
    }
    return false;
}

bool IsSnowRegionOrLevel(const LevelInfo& level) {
    const std::string reg = LowerAscii(level.region);
    if (reg == "us_02" || reg == "ru_03" || reg == "us_04" || reg == "ru_04" ||
        reg == "us_06" || reg == "us_11" || reg == "us_15") {
        return true;
    }
    const std::string id = LowerAscii(level.id);
    return id.find("us_02_") != std::string::npos || id.find("ru_03_") != std::string::npos ||
           id.find("us_04_") != std::string::npos || id.find("ru_04_") != std::string::npos ||
           id.find("us_06_") != std::string::npos || id.find("us_11_") != std::string::npos ||
           id.find("us_15_") != std::string::npos;
}

bool IsWaterTankLocal(const WorldVehicleEntry& v) {
    const std::string idLow = LowerAscii(v.id);
    const std::string dispLow = LowerAscii(v.displayName);
    return idLow.find("watertank") != std::string::npos ||
           idLow.find("water_tank") != std::string::npos ||
           dispLow.find("water tank") != std::string::npos ||
           (v.kind == "fuel_trailer" &&
            (idLow.find("water") != std::string::npos ||
             dispLow.find("water") != std::string::npos));
}

bool IsRefuelableLocal(const WorldVehicleEntry& v) {
    if (v.fuelLitres <= 0.0f) return false;
    if (IsWaterTankLocal(v)) return false;
    if (v.kind == "fuel_trailer") return true;
    const std::string idLow = LowerAscii(v.id);
    return idLow.find("oiltank") != std::string::npos ||
           idLow.find("maintainer") != std::string::npos;
}

bool IsRepairServiceLocal(const WorldVehicleEntry& v) {
    if (IsWaterTankLocal(v)) return false;
    if (v.kind == "service_trailer") return true;
    const std::string idLow = LowerAscii(v.id);
    return idLow.find("service") != std::string::npos ||
           idLow.find("repair") != std::string::npos ||
           idLow.find("maint") != std::string::npos;
}

std::string FormatTrailerTargetName(const WorldVehicleEntry& v, bool forRepair) {
    const std::string idLow = LowerAscii(v.id);
    if (idLow.find("maintainer") != std::string::npos) return "Maintenance Trailer";
    if (forRepair) {
        if (idLow.find("scout") != std::string::npos &&
            (idLow.find("repair") != std::string::npos ||
             idLow.find("service") != std::string::npos)) {
            return "Scout Repair Trailer";
        }
        if (idLow.find("service") != std::string::npos ||
            idLow.find("repair") != std::string::npos) {
            return "Service Trailer";
        }
    }
    if (idLow.find("scout") != std::string::npos &&
        idLow.find("oiltank") != std::string::npos) {
        return "Scout Fuel Trailer";
    }
    if (idLow.find("heavy_oiltank") != std::string::npos) return "Heavy Fuel Semi";
    if (idLow.find("semitrailer") != std::string::npos &&
        idLow.find("oiltank") != std::string::npos) {
        return "Fuel Semi";
    }
    if (idLow.find("oiltank") != std::string::npos) return "Fuel Trailer";
    return !v.displayName.empty() ? v.displayName : PrettifyName(v.id);
}

const Quest* FindQuestCaseInsensitive(const LevelInfo& level, const std::string& questId,
                                      const std::vector<LevelInfo>* siblings = nullptr) {
    if (questId.empty()) return nullptr;
    if (const Quest* exact = level.FindQuest(questId)) return exact;
    const std::string targetLow = LowerAscii(questId);
    for (const Quest& q : level.quests) {
        if (LowerAscii(q.id) == targetLow) return &q;
    }
    if (siblings) {
        for (const LevelInfo& sib : *siblings) {
            if (sib.id == level.id) continue;
            if (const Quest* exact = sib.FindQuest(questId)) return exact;
            for (const Quest& q : sib.quests) {
                if (LowerAscii(q.id) == targetLow) return &q;
            }
        }
    }
    return nullptr;
}

std::string InferInfraTag(const Quest* q, const std::string& questId) {
    if (q && !q->infraTag.empty()) {
        if (q->infraTag == "BRIDGE" || q->infraTag == "ROADBLOCK") return q->infraTag;
    }
    const std::string up = UpperAscii(questId + (q ? (" " + q->name) : ""));
    if (up.find("LANDSLIDE") != std::string::npos || up.find("ROCKFALL") != std::string::npos ||
        up.find("BLOCKAGE") != std::string::npos || up.find("ROADBLOCK") != std::string::npos ||
        up.find("POWER_LINE") != std::string::npos || up.find("BROKEN_POLE") != std::string::npos ||
        up.find("PIPELINE") != std::string::npos || up.find("TUNNEL") != std::string::npos) {
        return "ROADBLOCK";
    }
    return "BRIDGE";
}

int MatchActiveStageLocal(const Quest& q, const ObjectiveState& act) {
    if (q.stages.empty()) return 0;
    if (act.stageIndex >= 0 && static_cast<size_t>(act.stageIndex) < q.stages.size()) {
        return act.stageIndex;
    }
    int bestIdx = 0;
    int bestScore = -1;
    for (size_t si = 0; si < q.stages.size(); ++si) {
        const QuestStage& st = q.stages[si];
        int score = 0;
        for (const CargoNeed& cn : act.cargos) {
            for (const StageDelivery& sd : st.deliveries) {
                if (sd.cargo == cn.cargo) score += 3;
                if (!cn.zone.empty() && sd.zone == cn.zone) score += 2;
            }
        }
        for (const std::string& az : act.zones) {
            for (const std::string& sz : st.zones) {
                if (az == sz) score += 2;
            }
        }
        if (score > bestScore) {
            bestScore = score;
            bestIdx = static_cast<int>(si);
        }
    }
    return bestIdx;
}

float PointToSegmentDistSq(float px, float pz, float ax, float az, float bx, float bz) noexcept {
    const float dx = bx - ax;
    const float dz = bz - az;
    const float lenSq = dx * dx + dz * dz;
    if (lenSq <= 1e-6f) return (px - ax) * (px - ax) + (pz - az) * (pz - az);
    const float t = std::clamp(((px - ax) * dx + (pz - az) * dz) / lenSq, 0.0f, 1.0f);
    const float ex = px - (ax + t * dx);
    const float ez = pz - (az + t * dz);
    return ex * ex + ez * ez;
}

bool PolylinePassesNear(const std::vector<Vec2>& pts, float cx, float cz, float radius) noexcept {
    if (pts.size() < 2) return false;
    const float rSq = radius * radius;
    for (size_t i = 1; i < pts.size(); ++i) {
        if (PointToSegmentDistSq(cx, cz, pts[i - 1].x, pts[i - 1].z, pts[i].x, pts[i].z) <= rSq) {
            return true;
        }
    }
    return false;
}

int HazardKindPriority(HazardKind kind) noexcept {
    switch (kind) {
        case HazardKind::DeepWater: return 4;
        case HazardKind::SteepSlope: return 3;
        case HazardKind::HeavySnow: return 2;
        case HazardKind::DeepMud: return 1;
    }
    return 0;
}

std::string FormatHazardPrepTag(const RouteHazardPoint& h) {
    const bool immediate = h.distAlongRouteMeters < 15.0f;
    const std::string distSuffix =
        immediate ? std::string(" NOW") : (" " + FormatCompactMeters(h.distAlongRouteMeters));
    switch (h.kind) {
        case HazardKind::DeepWater:
            return "DEEP WATER" + distSuffix;
        case HazardKind::HeavySnow:
            return "HEAVY SNOW" + distSuffix;
        case HazardKind::SteepSlope:
            return "STEEP SLOPE" + distSuffix;
        case HazardKind::DeepMud:
            return (h.severity >= 0.55f ? "DEEP MUD" : "HEAVY OFFROAD") + distSuffix;
    }
    return "HAZARD" + distSuffix;
}

const char* FormatHazardAdviceBadge(HazardKind kind) noexcept {
    switch (kind) {
        case HazardKind::DeepWater: return "WATER / SNORKEL";
        case HazardKind::HeavySnow: return "SNOW / CHAINS";
        case HazardKind::SteepSlope: return "STEEP GRADE";
        case HazardKind::DeepMud: return "MUD / WINCH";
    }
    return "MUD / WINCH";
}

}  // namespace

BridgeFirstAdvice EvaluateBridgeFirstAdvice(
    const LevelInfo& level, const GameState& gs, const SaveState& save, const Config& cfg,
    const StringTable& strings, const RoutePlan& route, uint64_t clearedBlockerMask,
    const std::vector<TripSuggestion>* quickWins, const std::vector<LevelInfo>* siblings) {
    BridgeFirstAdvice out;
    if (!route.active || route.stops.empty() || !level.roadGrid || !level.roadGrid->loaded()) {
        return out;
    }

    const RoadNavGrid& grid = *level.roadGrid;
    const auto& blockers = grid.blockers();
    if (blockers.empty()) return out;

    const size_t startStopIdx =
        (route.activeStopIndex >= 0 &&
         static_cast<size_t>(route.activeStopIndex) < route.stops.size())
            ? static_cast<size_t>(route.activeStopIndex)
            : 0;

    std::vector<const RouteStop*> activeStops;
    activeStops.reserve(route.stops.size() - startStopIdx);
    std::unordered_set<std::string> routeQuestIdsLower;
    if (!save.tracked.empty()) routeQuestIdsLower.insert(LowerAscii(save.tracked));
    for (size_t i = startStopIdx; i < route.stops.size(); ++i) {
        const RouteStop& st = route.stops[i];
        if (st.completed) continue;
        activeStops.push_back(&st);
        for (const RouteStopItem& item : st.items) {
            if (!item.questId.empty()) routeQuestIdsLower.insert(LowerAscii(item.questId));
        }
    }
    if (activeStops.empty()) return out;

    struct RouteLeg {
        float ax = 0.0f, az = 0.0f;
        float bx = 0.0f, bz = 0.0f;
        bool blockedValid = false;
        float blockedMeters = 0.0f;
        std::string avoidedQidLow;
    };
    std::vector<RouteLeg> legs;
    legs.reserve(activeStops.size());

    bool hasPrev = false;
    float prevX = 0.0f, prevZ = 0.0f;
    if (gs.valid) {
        prevX = gs.position.x;
        prevZ = gs.position.z;
        hasPrev = true;
    } else if (!activeStops.front()->legPoints.empty()) {
        prevX = activeStops.front()->legPoints.front().x;
        prevZ = activeStops.front()->legPoints.front().z;
        hasPrev = true;
    }

    for (const RouteStop* st : activeStops) {
        if (!hasPrev) {
            prevX = st->x;
            prevZ = st->z;
            hasPrev = true;
            continue;
        }
        if (Dist2D(st->x - prevX, st->z - prevZ) >= 12.0f) {
            legs.push_back(RouteLeg{prevX, prevZ, st->x, st->z, false, 0.0f, {}});
        }
        prevX = st->x;
        prevZ = st->z;
    }
    if (legs.empty()) return out;

    // Combine save.finished with any caller-provided partial/multi-stage cleared bits.
    const uint64_t effectiveClearedMask =
        grid.ComputeClearedMask(&save.finished, clearedBlockerMask);

    // Group unfinished blockers by lowercased quest ID.
    struct UnfinishedBlockerGroup {
        std::string canonicalQid;
        uint64_t maskBits = 0ULL;
        std::vector<size_t> indices;
    };
    std::unordered_map<std::string, UnfinishedBlockerGroup> unfinishedByQidLow;
    const size_t blockerLimit = std::min<size_t>(blockers.size(), 64);
    for (size_t i = 0; i < blockerLimit; ++i) {
        const uint64_t bit = (1ULL << i);
        if ((effectiveClearedMask & bit) != 0ULL) continue;
        const RoadBlocker& rb = blockers[i];
        if (rb.questId.empty()) continue;
        if (save.HasFinishedQuest(rb.questId)) continue;
        const std::string qLow = LowerAscii(rb.questId);
        if (routeQuestIdsLower.count(qLow) != 0) continue;  // Already fixing this bridge!
        auto& grp = unfinishedByQidLow[qLow];
        if (grp.canonicalQid.empty()) grp.canonicalQid = rb.questId;
        grp.maskBits |= bit;
        grp.indices.push_back(i);
    }
    if (unfinishedByQidLow.empty()) return out;

    auto blockerInLegEllipse = [&](const RouteLeg& leg, const RoadBlocker& rb,
                                   float extraMargin) -> bool {
        if (!leg.blockedValid) return true;
        const float viaDist = Dist2D(leg.ax - rb.x, leg.az - rb.z) +
                              Dist2D(leg.bx - rb.x, leg.bz - rb.z) -
                              (rb.radius * 2.0f + extraMargin);
        return viaDist < leg.blockedMeters;
    };

    // Pass 1: Evaluate blocked route legs & gather candidate unfinished blockers.
    std::set<std::string> candidateQidsLow;
    for (RouteLeg& leg : legs) {
        const RoadPathResult pBlocked = grid.FindPathWithClearedMask(
            leg.ax, leg.az, leg.bx, leg.bz, effectiveClearedMask, true);
        leg.blockedValid = pBlocked.valid;
        leg.blockedMeters = pBlocked.valid ? pBlocked.roadMeters : 0.0f;

        if (pBlocked.valid && pBlocked.detouredAroundBlocker &&
            !pBlocked.avoidedBlockerQuestId.empty()) {
            const std::string aLow = LowerAscii(pBlocked.avoidedBlockerQuestId);
            leg.avoidedQidLow = aLow;
            if (unfinishedByQidLow.count(aLow) != 0) {
                candidateQidsLow.insert(aLow);
            }
        }

        // Also check the all-open path when a leg is blocked/disconnected or has an unfinished
        // blocker inside its detour ellipse (catches bank-offset decks & multi-blocker legs).
        bool anyInEllipse = !leg.blockedValid;
        if (!anyInEllipse) {
            for (const auto& [qLow, grp] : unfinishedByQidLow) {
                if (qLow == leg.avoidedQidLow) continue;
                for (size_t bi : grp.indices) {
                    if (blockerInLegEllipse(leg, blockers[bi], 140.0f)) {
                        candidateQidsLow.insert(qLow);
                        anyInEllipse = true;
                        break;
                    }
                }
            }
        }
        if (anyInEllipse) {
            const RoadPathResult pAllOpen =
                grid.FindPathWithClearedMask(leg.ax, leg.az, leg.bx, leg.bz, ~0ULL, true);
            if (pAllOpen.valid) {
                for (const std::string& cqid : pAllOpen.crossedBuiltBlockerQuestIds) {
                    const std::string cLow = LowerAscii(cqid);
                    if (unfinishedByQidLow.count(cLow) != 0) {
                        candidateQidsLow.insert(cLow);
                    }
                }
                for (const auto& [qLow, grp] : unfinishedByQidLow) {
                    if (candidateQidsLow.count(qLow) != 0) continue;
                    for (size_t bi : grp.indices) {
                        const RoadBlocker& rb = blockers[bi];
                        if (PolylinePassesNear(pAllOpen.points, rb.x, rb.z, rb.radius + 20.0f)) {
                            candidateQidsLow.insert(qLow);
                            break;
                        }
                    }
                }
            }
        }
    }
    if (candidateQidsLow.empty()) return out;

    const float minDetourThreshold = std::max(0.0f, cfg.bridgeFirstDetourMeters);

    struct CandidateEval {
        std::string qLow;
        float blockedMeters = 0.0f;
        float unblockedMeters = 0.0f;
        float savedMeters = 0.0f;
        bool unlocksDisconnected = false;
        bool questUnblocked = true;
        int totalSlots = 0;
        size_t repBlockerIdx = 0;
    };
    CandidateEval bestCand;
    bool hasBest = false;

    // Pass 2: For each candidate blocker quest, toggle ONLY that quest's blocker bits ON and
    // measure the exact route savings across all active legs.
    for (const std::string& candQidLow : candidateQidsLow) {
        const auto grpIt = unfinishedByQidLow.find(candQidLow);
        if (grpIt == unfinishedByQidLow.end()) continue;
        const UnfinishedBlockerGroup& grp = grpIt->second;
        const uint64_t candMask = effectiveClearedMask | grp.maskBits;

        float blockedTotal = 0.0f;
        float unblockedTotal = 0.0f;
        bool unlocksDisconnected = false;

        for (const RouteLeg& leg : legs) {
            bool affectsLeg = !leg.blockedValid || (leg.avoidedQidLow == candQidLow);
            if (!affectsLeg) {
                for (size_t bi : grp.indices) {
                    if (blockerInLegEllipse(leg, blockers[bi], 160.0f)) {
                        affectsLeg = true;
                        break;
                    }
                }
            }
            if (!affectsLeg) {
                if (leg.blockedValid) {
                    blockedTotal += leg.blockedMeters;
                    unblockedTotal += leg.blockedMeters;
                }
                continue;
            }

            const RoadPathResult pCand =
                grid.FindPathWithClearedMask(leg.ax, leg.az, leg.bx, leg.bz, candMask, true);
            if (leg.blockedValid && pCand.valid) {
                blockedTotal += leg.blockedMeters;
                unblockedTotal += std::min(leg.blockedMeters, pCand.roadMeters);
            } else if (!leg.blockedValid && pCand.valid) {
                unlocksDisconnected = true;
                const float syntheticBlocked =
                    std::max(pCand.roadMeters * 3.0f,
                             pCand.roadMeters + std::max(minDetourThreshold, 1000.0f));
                blockedTotal += syntheticBlocked;
                unblockedTotal += pCand.roadMeters;
            } else if (leg.blockedValid) {
                blockedTotal += leg.blockedMeters;
                unblockedTotal += leg.blockedMeters;
            }
        }

        const float saved = std::max(0.0f, blockedTotal - unblockedTotal);
        if (!unlocksDisconnected && saved < minDetourThreshold) continue;

        const Quest* q = FindQuestCaseInsensitive(level, grp.canonicalQid, siblings);
        bool unblocked = true;
        if (q) {
            for (const std::string& bid : q->blockers) {
                if (!save.HasFinishedQuest(bid)) {
                    unblocked = false;
                    break;
                }
            }
        }
        int estSlots = 0;
        if (q) {
            for (const QuestStage& st : q->stages) {
                for (const StageDelivery& sd : st.deliveries) {
                    const int sl = strings.CargoSlots(sd.cargo);
                    if (sl > 0 && sd.count > 0) estSlots += sd.count * sl;
                }
            }
        }

        // Representative blocker anchor closest to player (or first leg start)
        size_t repIdx = grp.indices.front();
        float bestRepDist = 1e30f;
        const float refX = gs.valid ? gs.position.x : legs.front().ax;
        const float refZ = gs.valid ? gs.position.z : legs.front().az;
        for (size_t bi : grp.indices) {
            const float d = Dist2D(blockers[bi].x - refX, blockers[bi].z - refZ);
            if (d < bestRepDist) {
                bestRepDist = d;
                repIdx = bi;
            }
        }

        const bool isBetter =
            !hasBest ||
            (unlocksDisconnected != bestCand.unlocksDisconnected ? unlocksDisconnected
                                                                 : false) ||
            (unlocksDisconnected == bestCand.unlocksDisconnected &&
             (saved > bestCand.savedMeters + 25.0f ||
              (std::fabs(saved - bestCand.savedMeters) <= 25.0f &&
               (unblocked != bestCand.questUnblocked ? unblocked
                                                     : estSlots < bestCand.totalSlots))));
        if (isBetter) {
            bestCand = CandidateEval{candQidLow,          blockedTotal, unblockedTotal,
                                     saved,               unlocksDisconnected, unblocked,
                                     estSlots,            repIdx};
            hasBest = true;
        }
    }

    if (!hasBest) return out;

    const UnfinishedBlockerGroup& bestGrp = unfinishedByQidLow[bestCand.qLow];
    const RoadBlocker& repBlocker = blockers[bestCand.repBlockerIdx];
    const Quest* q = FindQuestCaseInsensitive(level, bestGrp.canonicalQid, siblings);

    out.active = true;
    out.blockerQuestId = q ? q->id : bestGrp.canonicalQid;
    out.blockerTitle = q ? strings.QuestName(q->id, q->name)
                         : strings.QuestName(bestGrp.canonicalQid);
    out.infraTag = InferInfraTag(q, out.blockerQuestId);
    out.blockedRouteMeters = bestCand.blockedMeters;
    out.unblockedRouteMeters = bestCand.unblockedMeters;
    out.detourSavedMeters = bestCand.savedMeters;
    out.blockerX = repBlocker.x;
    out.blockerZ = repBlocker.z;

    // Check prerequisite blockers against save.finished
    out.questUnblocked = true;
    if (q) {
        for (const std::string& bid : q->blockers) {
            if (!save.HasFinishedQuest(bid)) {
                out.questUnblocked = false;
                const Quest* pq = FindQuestCaseInsensitive(level, bid, siblings);
                out.missingPrereqTitle =
                    strings.QuestName(bid, pq ? pq->name : std::string{});
                break;
            }
        }
    }

    // Aggregate remaining required cargo & slot total across remaining stages
    std::vector<std::pair<std::string, int>> cargoOrder;
    auto addCargoNeed = [&](const std::string& cargoId, int count) {
        if (cargoId.empty() || count <= 0) return;
        for (auto& kv : cargoOrder) {
            if (kv.first == cargoId) {
                kv.second += count;
                return;
            }
        }
        cargoOrder.emplace_back(cargoId, count);
    };

    const ObjectiveState* activeObj = nullptr;
    for (const ObjectiveState& o : save.active) {
        if (!o.finished && SaveState::EqualsIgnoreCaseAscii(o.id, out.blockerQuestId)) {
            activeObj = &o;
            break;
        }
    }

    if (activeObj != nullptr) {
        std::set<int> seenAct;
        for (const CargoNeed& cn : activeObj->cargos) {
            if (cn.actionId > 0 && !seenAct.insert(cn.actionId).second) continue;
            const int rem = std::max(0, cn.aim - cn.cur);
            if (rem > 0) addCargoNeed(cn.cargo, rem);
        }
        if (q && !q->stages.empty()) {
            const int curStage = MatchActiveStageLocal(*q, *activeObj);
            for (size_t si = static_cast<size_t>(curStage) + 1; si < q->stages.size(); ++si) {
                for (const StageDelivery& sd : q->stages[si].deliveries) {
                    addCargoNeed(sd.cargo, sd.count);
                }
            }
        }
    } else if (q != nullptr) {
        for (const QuestStage& st : q->stages) {
            for (const StageDelivery& sd : st.deliveries) {
                addCargoNeed(sd.cargo, sd.count);
            }
        }
    }

    out.totalSlots = 0;
    for (const auto& [cid, count] : cargoOrder) {
        out.neededCargos.push_back(std::to_string(count) + "x " + strings.CargoName(cid));
        const int sl = strings.CargoSlots(cid);
        if (sl > 0) out.totalSlots += count * sl;
    }

    // Resolve bundleKey compatible with RoutePlannerState::selectedKeys (Alt+B)
    if (quickWins != nullptr) {
        for (const TripSuggestion& ts : *quickWins) {
            if (SaveState::EqualsIgnoreCaseAscii(ts.questId, out.blockerQuestId) &&
                !ts.key.empty()) {
                out.bundleKey = ts.key;
                break;
            }
        }
    }
    if (out.bundleKey.empty()) {
        if (!cargoOrder.empty()) {
            out.bundleKey = out.blockerQuestId + "\n" + cargoOrder.front().first;
        } else {
            out.bundleKey = out.blockerQuestId;
        }
    }

    const std::string verb = (out.infraTag == "ROADBLOCK") ? "Clear " : "Fix ";
    if (bestCand.unlocksDisconnected) {
        out.headline = verb + out.blockerTitle + " first · unlocks route";
    } else {
        out.headline = verb + out.blockerTitle + " first · saves " +
                       FormatCompactMeters(out.detourSavedMeters);
    }

    return out;
}

RouteHazardSummary AnalyzeRouteHazards(const std::vector<Vec2>& polyline, float playerX,
                                       float playerZ, bool hasPlayerPos, const RoadNavGrid& grid,
                                       uint64_t activeBlockerMask, uint64_t builtBlockerMask,
                                       bool isSnowMap) {
    RouteHazardSummary out;
    if (!grid.loaded() || polyline.size() < 2) return out;

    std::vector<Vec2> trimmed;
    if (hasPlayerPos) {
        TrimPolylineFromPlayerInto(polyline, playerX, playerZ, trimmed, 85.0f);
    } else {
        trimmed = polyline;
    }
    if (trimmed.size() < 2) return out;

    out.valid = true;

    struct RawSample {
        bool isHazard = false;
        HazardKind kind = HazardKind::DeepMud;
        float x = 0.0f;
        float z = 0.0f;
        float distAlong = 0.0f;
        float severity = 0.0f;
        float normCost = 0.0f;
    };

    constexpr float kStepMeters = 8.0f;
    const float neighborStep = std::max(grid.cellMeters(), 4.0f);
    std::vector<RawSample> samples;
    samples.reserve(256);

    float accumDist = 0.0f;
    for (size_t i = 1; i < trimmed.size(); ++i) {
        const Vec2& a = trimmed[i - 1];
        const Vec2& b = trimmed[i];
        const float dx = b.x - a.x;
        const float dz = b.z - a.z;
        const float segLen = std::hypot(dx, dz);
        if (segLen < 0.25f) continue;

        const int steps = std::max(1, static_cast<int>(std::ceil(segLen / kStepMeters)));
        const float subLen = segLen / static_cast<float>(steps);
        for (int s = 0; s < steps; ++s) {
            const float midFrac = (static_cast<float>(s) + 0.5f) / static_cast<float>(steps);
            const float mx = a.x + dx * midFrac;
            const float mz = a.z + dz * midFrac;
            const float distAtSample = accumDist + (static_cast<float>(s) + 0.5f) * subLen;

            const float effCost =
                grid.SampleEffectiveCostAt(mx, mz, activeBlockerMask, builtBlockerMask);
            const float baseCost = grid.SampleCostAt(mx, mz);

            RawSample rs;
            rs.x = mx;
            rs.z = mz;
            rs.distAlong = distAtSample;

            bool nearBuiltBridge = false;
            if (builtBlockerMask != 0ULL) {
                const auto& blks = grid.blockers();
                const size_t lim = std::min<size_t>(blks.size(), 64);
                for (size_t bi = 0; bi < lim; ++bi) {
                    if ((builtBlockerMask & (1ULL << bi)) == 0ULL) continue;
                    const float pad = std::max(blks[bi].radius, 24.0f) + 12.0f;
                    if (Dist2D(mx - blks[bi].x, mz - blks[bi].z) <= pad) {
                        nearBuiltBridge = true;
                        break;
                    }
                }
            }

            // Normalize cost invariant to blocker-layer offroad scaling (2.0x) and blocker pads.
            const bool realLayers = grid.HasTerrainLayers();
            if (realLayers) {
                // ---- Ground-truth hazard classification from the level pak rasters ----
                // DeepWater: real water depth > 1.6 m (water_height_map - height_map).
                // HeavySnow: real snow depth >= 128 (snow_map.pct).
                // DeepMud:   real extrude/mud depth class 2 (extrude_map.pct), summer maps only
                //            (on winter maps extrude is a soft-ground mask; snow_map governs).
                // Anything else (off-road, grass, rocks, light mud) is NOT a hazard.
                const uint8_t wCls = grid.SampleWaterClassAt(mx, mz);
                const uint8_t sCls = grid.SampleSnowClassAt(mx, mz);
                const uint8_t mCls = grid.SampleMudClassAt(mx, mz);
                rs.normCost = baseCost;

                if (wCls >= 2 && !nearBuiltBridge) {
                    rs.isHazard = true;
                    rs.kind = HazardKind::DeepWater;
                    rs.severity = 1.0f;
                    out.worstCost = std::max(out.worstCost, 25.0f);
                } else if (!isSnowMap && mCls >= 2) {
                    rs.isHazard = true;
                    rs.kind = HazardKind::DeepMud;
                    rs.severity = std::clamp(0.55f + 0.45f * (mCls == 2 ? 1.0f : 0.0f), 0.4f, 1.0f);
                    out.worstCost = std::max(out.worstCost, rs.normCost);
                } else if (sCls >= 3) {
                    rs.isHazard = true;
                    rs.kind = HazardKind::HeavySnow;
                    rs.severity = std::clamp(0.45f + 0.55f * ((sCls - 2) / 2.0f), 0.4f, 1.0f);
                    out.worstCost = std::max(out.worstCost, rs.normCost);
                } else if (baseCost > 0.0f && baseCost <= 3.2f && effCost <= 3.2f &&
                           baseCost >= 2.35f) {
                    // Steep graded road (build_roads.py raises road cost with slope grade).
                    rs.isHazard = true;
                    rs.kind = HazardKind::SteepSlope;
                    rs.severity = std::clamp((baseCost - 2.15f) / 0.85f, 0.30f, 0.85f);
                    out.worstCost = std::max(out.worstCost, rs.normCost);
                } else if (wCls == 0 && mCls == 0 && sCls == 0 && baseCost >= 18.0f) {
                    // Steep off-road bank (cost raised by slope grade only).
                    rs.isHazard = true;
                    rs.kind = HazardKind::SteepSlope;
                    rs.severity = std::clamp((baseCost - 14.0f) / 10.0f, 0.55f, 1.0f);
                    out.worstCost = std::max(out.worstCost, rs.normCost);
                }
            } else if (effCost > 0.0f && effCost <= 1.28f) {
                // Paved tarmac or built bridge deck: clean road.
                rs.normCost = effCost;
                out.worstCost = std::max(out.worstCost, rs.normCost);
            } else if (baseCost > 0.0f && baseCost <= 3.0f && effCost <= 3.2f) {
                // Mapped dirt or graded road: build_roads.py raises cost above 1.35 via slope grade.
                rs.normCost = baseCost;
                out.worstCost = std::max(out.worstCost, rs.normCost);
                if (baseCost >= 2.35f) {
                    rs.isHazard = true;
                    rs.kind = HazardKind::SteepSlope;
                    rs.severity = std::clamp((baseCost - 2.15f) / 0.85f, 0.30f, 0.85f);
                }
            } else if (effCost <= 0.0f) {
                if (nearBuiltBridge) {
                    // Polyline corner clipping beside a built bridge deck: not an actual ford.
                    rs.normCost = 1.2f;
                    out.worstCost = std::max(out.worstCost, rs.normCost);
                } else {
                    // Impassable water / ford / cliff fallback (not covered by a built bridge).
                    rs.normCost = 25.0f;
                    out.worstCost = std::max(out.worstCost, rs.normCost);
                    rs.isHazard = true;
                    rs.kind = HazardKind::DeepWater;
                    rs.severity = 1.0f;
                }
            } else if (baseCost > 3.2f) {
                // Legacy v1 path (no real terrain layers): off-road cost heuristics.
                rs.normCost = baseCost;
                out.worstCost = std::max(out.worstCost, rs.normCost);
                const bool nearWater =
                    !nearBuiltBridge &&
                    (grid.SampleEffectiveCostAt(mx + neighborStep, mz, activeBlockerMask,
                                                builtBlockerMask) <= 0.0f ||
                     grid.SampleEffectiveCostAt(mx - neighborStep, mz, activeBlockerMask,
                                                builtBlockerMask) <= 0.0f ||
                     grid.SampleEffectiveCostAt(mx, mz + neighborStep, activeBlockerMask,
                                                builtBlockerMask) <= 0.0f ||
                     grid.SampleEffectiveCostAt(mx, mz - neighborStep, activeBlockerMask,
                                                builtBlockerMask) <= 0.0f);
                rs.isHazard = true;
                if (nearWater && baseCost >= 14.0f) {
                    rs.kind = HazardKind::DeepWater;
                    rs.severity = std::clamp((baseCost - 11.0f) / 11.0f, 0.55f, 1.0f);
                } else if (!nearWater && baseCost >= 18.0f) {
                    rs.kind = HazardKind::SteepSlope;
                    rs.severity = std::clamp((baseCost - 14.0f) / 10.0f, 0.55f, 1.0f);
                } else if (isSnowMap && baseCost >= 12.0f) {
                    rs.kind = HazardKind::HeavySnow;
                    rs.severity = std::clamp((baseCost - 9.5f) / 10.5f, 0.40f, 1.0f);
                } else {
                    rs.kind = HazardKind::DeepMud;
                    rs.severity = std::clamp((baseCost - 9.0f) / 11.0f, 0.35f, 1.0f);
                }
            } else {
                // Road cell inside unfinished blocker soft-fallback core (handled by Bridge Advisor).
                rs.normCost = baseCost > 0.0f ? baseCost : 1.4f;
                out.worstCost = std::max(out.worstCost, rs.normCost);
            }

            samples.push_back(rs);
        }
        accumDist += segLen;
    }

    // Cluster contiguous hazard samples (bridging short dry gaps <= 24m).
    struct HazardCluster {
        HazardKind kind = HazardKind::DeepMud;
        float entryDist = 0.0f;
        float endDist = 0.0f;
        float peakSeverity = 0.0f;
        float peakNormCost = 0.0f;
        std::vector<size_t> memberIndices;
    };

    auto kindsCompatible = [](HazardKind a, HazardKind b) noexcept -> bool {
        if (a == b) return true;
        const bool aBog = (a == HazardKind::DeepMud || a == HazardKind::HeavySnow);
        const bool bBog = (b == HazardKind::DeepMud || b == HazardKind::HeavySnow);
        return aBog && bBog;
    };

    constexpr float kBridgeGapMeters = 24.0f;
    std::vector<HazardCluster> clusters;
    for (size_t idx = 0; idx < samples.size(); ++idx) {
        const RawSample& rs = samples[idx];
        if (!rs.isHazard) continue;

        if (!clusters.empty()) {
            HazardCluster& cur = clusters.back();
            const float gap = rs.distAlong - cur.endDist;
            if (gap <= kBridgeGapMeters && kindsCompatible(cur.kind, rs.kind)) {
                cur.endDist = rs.distAlong;
                cur.memberIndices.push_back(idx);
                if (rs.severity > cur.peakSeverity + 0.05f ||
                    (std::fabs(rs.severity - cur.peakSeverity) <= 0.05f &&
                     HazardKindPriority(rs.kind) > HazardKindPriority(cur.kind))) {
                    cur.kind = rs.kind;
                }
                cur.peakSeverity = std::max(cur.peakSeverity, rs.severity);
                cur.peakNormCost = std::max(cur.peakNormCost, rs.normCost);
                continue;
            }
        }

        HazardCluster cl;
        cl.kind = rs.kind;
        cl.entryDist = rs.distAlong;
        cl.endDist = rs.distAlong;
        cl.peakSeverity = rs.severity;
        cl.peakNormCost = rs.normCost;
        cl.memberIndices.push_back(idx);
        clusters.push_back(std::move(cl));
    }

    // Convert validated clusters into crisp RouteHazardPoint entries.
    std::vector<RouteHazardPoint> points;
    points.reserve(clusters.size());
    for (const HazardCluster& cl : clusters) {
        const bool isRoadSlopeOnly =
            (cl.kind == HazardKind::SteepSlope && cl.peakNormCost <= 3.2f);
        if (isRoadSlopeOnly && cl.memberIndices.size() < 2) {
            continue;  // Suppress isolated 1-cell road-grade bumps.
        }
        if (!isRoadSlopeOnly && cl.memberIndices.size() < 2 && cl.peakSeverity < 0.55f) {
            continue;  // Suppress tiny corner-grazing offroad blips.
        }

        // Place marker on the median member sample so it sits cleanly on the route polyline.
        const size_t midMemberIdx = cl.memberIndices[cl.memberIndices.size() / 2];
        const RawSample& anchor = samples[midMemberIdx];
        const float span = std::max(kStepMeters, (cl.endDist - cl.entryDist) + kStepMeters);

        RouteHazardPoint hp;
        hp.kind = cl.kind;
        hp.x = anchor.x;
        hp.z = anchor.z;
        hp.distAlongRouteMeters = std::max(0.0f, cl.entryDist);
        hp.severity = std::clamp(cl.peakSeverity, 0.0f, 1.0f);
        hp.spanMeters = span;
        points.push_back(hp);
    }

    // Keep at most 6 most significant clusters ahead of the truck (always preserving the nearest).
    constexpr size_t kMaxHazards = 6;
    if (points.size() > kMaxHazards) {
        auto scoreHazard = [](const RouteHazardPoint& h) noexcept -> float {
            const float spanFactor = 0.60f + 0.40f * std::min(h.spanMeters / 60.0f, 2.0f);
            const float nearBonus = (h.distAlongRouteMeters < 500.0f) ? 0.30f : 0.0f;
            const float waterBonus = (h.kind == HazardKind::DeepWater) ? 0.25f : 0.0f;
            return h.severity * spanFactor + nearBonus + waterBonus;
        };

        std::vector<size_t> rest;
        rest.reserve(points.size() - 1);
        for (size_t i = 1; i < points.size(); ++i) rest.push_back(i);
        std::sort(rest.begin(), rest.end(), [&](size_t a, size_t b) {
            const float sa = scoreHazard(points[a]);
            const float sb = scoreHazard(points[b]);
            if (sa != sb) return sa > sb;
            return points[a].distAlongRouteMeters < points[b].distAlongRouteMeters;
        });

        std::vector<size_t> chosen;
        chosen.reserve(kMaxHazards);
        chosen.push_back(0);
        for (size_t i = 0; i < rest.size() && chosen.size() < kMaxHazards; ++i) {
            chosen.push_back(rest[i]);
        }
        std::sort(chosen.begin(), chosen.end(), [&](size_t a, size_t b) {
            return points[a].distAlongRouteMeters < points[b].distAlongRouteMeters;
        });

        std::vector<RouteHazardPoint> pruned;
        pruned.reserve(chosen.size());
        for (size_t idx : chosen) pruned.push_back(points[idx]);
        points = std::move(pruned);
    }

    out.hazards = std::move(points);
    for (const RouteHazardPoint& h : out.hazards) {
        switch (h.kind) {
            case HazardKind::DeepMud: out.hasMud = true; break;
            case HazardKind::DeepWater: out.hasWater = true; break;
            case HazardKind::SteepSlope: out.hasSlope = true; break;
            case HazardKind::HeavySnow: out.hasSnow = true; break;
        }
    }

    if (out.hazards.empty()) {
        out.nearestHazardMeters = -1.0f;
        out.prepTag = "CLEAN ROAD";
        out.adviceBadge.clear();
    } else {
        const RouteHazardPoint& nearest = out.hazards.front();
        out.nearestHazardMeters = nearest.distAlongRouteMeters;
        out.nearestKind = nearest.kind;
        out.prepTag = FormatHazardPrepTag(nearest);
        out.adviceBadge = FormatHazardAdviceBadge(nearest.kind);
    }

    return out;
}

RouteHazardSummary AnalyzeRouteHazards(const LevelInfo& level, const GameState& gs,
                                       const RoutePlan& route, uint64_t activeBlockerMask,
                                       uint64_t builtBlockerMask) {
    RouteHazardSummary out;
    if (!route.active || route.stops.empty() || !level.roadGrid || !level.roadGrid->loaded()) {
        return out;
    }

    const RoadNavGrid& grid = *level.roadGrid;
    const size_t startStopIdx =
        (route.activeStopIndex >= 0 &&
         static_cast<size_t>(route.activeStopIndex) < route.stops.size())
            ? static_cast<size_t>(route.activeStopIndex)
            : 0;

    std::vector<Vec2> combined;
    combined.reserve(128);
    bool havePrevStop = gs.valid;
    float prevX = gs.valid ? gs.position.x : 0.0f;
    float prevZ = gs.valid ? gs.position.z : 0.0f;
    bool firstUncompleted = true;

    auto appendPolyline = [&](const std::vector<Vec2>& pts) {
        for (const Vec2& p : pts) {
            if (combined.empty() ||
                Dist2D(p.x - combined.back().x, p.z - combined.back().z) >= 0.5f) {
                combined.push_back(p);
            }
        }
    };

    for (size_t i = startStopIdx; i < route.stops.size(); ++i) {
        const RouteStop& st = route.stops[i];
        if (st.completed) continue;

        if (st.legPoints.size() >= 2) {
            if (firstUncompleted && gs.valid) {
                std::vector<Vec2> trimmedFirst;
                TrimPolylineFromPlayerInto(st.legPoints, gs.position.x, gs.position.z,
                                           trimmedFirst, 85.0f);
                appendPolyline(trimmedFirst);
            } else {
                appendPolyline(st.legPoints);
            }
        } else if (havePrevStop && Dist2D(st.x - prevX, st.z - prevZ) >= 6.0f) {
            const RoadPathResult rp = grid.FindPathWithClearedMask(
                prevX, prevZ, st.x, st.z, builtBlockerMask, activeBlockerMask != 0ULL);
            if (rp.valid && rp.points.size() >= 2) {
                appendPolyline(rp.points);
            } else {
                appendPolyline({Vec2{prevX, prevZ}, Vec2{st.x, st.z}});
            }
        }

        prevX = st.x;
        prevZ = st.z;
        havePrevStop = true;
        firstUncompleted = false;
    }

    if (combined.size() < 2) return out;

    // Combined polyline is already trimmed from the player on the first active leg.
    return AnalyzeRouteHazards(combined, 0.0f, 0.0f, false, grid, activeBlockerMask,
                               builtBlockerMask, IsSnowRegionOrLevel(level));
}

RecoveryAdvice EvaluateRecoveryAdvice(
    const LevelInfo& level, const GameState& gs, const SaveState& save, const Config& cfg,
    const StringTable& strings, const RoutePlan& route,
    const std::vector<WorldVehicleEntry>* worldVehicles, uint64_t clearedBlockerMask,
    const std::vector<LevelInfo>* siblings) {
    RecoveryAdvice out;
    if (!gs.valid) return out;

    const bool hasFuel = gs.fuelValid && std::isfinite(gs.fuelCur) && std::isfinite(gs.fuelMax) &&
                         gs.fuelMax > 1.0f;
    const float fuelFrac = hasFuel ? std::clamp(gs.fuelCur / gs.fuelMax, 0.0f, 1.0f) : 1.0f;
    const int fuelPct = static_cast<int>(std::lround(fuelFrac * 100.0f));

    const bool hasIntegrity = std::isfinite(gs.truckIntegrity) && gs.truckIntegrity >= 0.0f;
    const float integrity = hasIntegrity ? std::clamp(gs.truckIntegrity, 0.0f, 1.0f) : 1.0f;
    const int integrityPct = static_cast<int>(std::lround(integrity * 100.0f));

    const bool critFuel =
        hasFuel && (fuelFrac <= 0.15f ||
                    (gs.fuelRangeKm >= 0.0f && gs.fuelRangeKm < 0.35f && fuelFrac < 0.30f));
    const bool lowFuel = hasFuel && fuelFrac <= 0.28f;
    const bool lowFuelForRoute =
        route.active &&
        (route.lowFuelForRoute ||
         (hasFuel && gs.fuelRangeKm > 0.0f && route.totalMeters > 100.0f &&
          gs.fuelRangeKm * 1000.0f < route.totalMeters * 1.15f));

    const bool critDamage =
        (hasIntegrity && integrity <= 0.25f) ||
        (gs.isSteaming && (!hasIntegrity || integrity <= 0.35f));
    const bool cautionDamage =
        (hasIntegrity && integrity < 0.45f) || gs.isSteaming;

    // Priority order: Submerged > Critical Fuel > Critical Damage > Caution Fuel/Damage > LowFuelForRoute
    if (gs.isSubmerged) {
        out.severity = RecoveryAdvice::Severity::Critical;
        out.need = RecoveryAdvice::NeedKind::Submerged;
        out.reason = "ENGINE SUBMERGED";
    } else if (critFuel) {
        out.severity = RecoveryAdvice::Severity::Critical;
        out.need = RecoveryAdvice::NeedKind::Fuel;
        out.reason = "CRITICAL FUEL (" + std::to_string(fuelPct) + "%)";
    } else if (critDamage) {
        out.severity = RecoveryAdvice::Severity::Critical;
        out.need = RecoveryAdvice::NeedKind::Repair;
        if (hasIntegrity) {
            out.reason = "DAMAGED RIG (" + std::to_string(integrityPct) + "%)";
        } else {
            out.reason = "ENGINE STEAMING";
        }
    } else if (lowFuel && cautionDamage) {
        if (gs.isSteaming || (hasIntegrity && integrity < 0.35f && fuelFrac > 0.20f)) {
            out.severity = RecoveryAdvice::Severity::Caution;
            out.need = RecoveryAdvice::NeedKind::Repair;
            out.reason = hasIntegrity
                             ? ("DAMAGED RIG (" + std::to_string(integrityPct) + "%)")
                             : "ENGINE STEAMING";
        } else {
            out.severity = RecoveryAdvice::Severity::Caution;
            out.need = RecoveryAdvice::NeedKind::Fuel;
            out.reason = "LOW FUEL (" + std::to_string(fuelPct) + "%)";
        }
    } else if (cautionDamage) {
        out.severity = RecoveryAdvice::Severity::Caution;
        out.need = RecoveryAdvice::NeedKind::Repair;
        if (hasIntegrity) {
            out.reason = "DAMAGED RIG (" + std::to_string(integrityPct) + "%)";
        } else {
            out.reason = "ENGINE STEAMING";
        }
    } else if (lowFuel) {
        out.severity = RecoveryAdvice::Severity::Caution;
        out.need = RecoveryAdvice::NeedKind::Fuel;
        out.reason = "LOW FUEL (" + std::to_string(fuelPct) + "%)";
    } else if (lowFuelForRoute) {
        out.severity = RecoveryAdvice::Severity::Caution;
        out.need = RecoveryAdvice::NeedKind::LowFuelForRoute;
        if (hasFuel) {
            out.reason = "LOW FUEL FOR ROUTE (" + std::to_string(fuelPct) + "%)";
        } else {
            out.reason = "LOW FUEL FOR ROUTE";
        }
    } else {
        return out;  // Rig is healthy
    }

    out.active = true;

    // Identify locked/unlocked zones (garages & fuel stations) from quest unlocks.
    std::unordered_map<std::string, std::set<std::string>> lockedZoneKinds;
    std::unordered_map<std::string, std::set<std::string>> unlockedZoneKinds;
    std::unordered_set<std::string> finishedDeliveredVehicleTags;
    {
        std::set<std::string> seenQuests;
        auto scanQuests = [&](const std::vector<Quest>& qs) {
            for (const Quest& q : qs) {
                if (!seenQuests.insert(q.id).second) continue;
                const bool done = save.HasFinishedQuest(q.id);
                if (done) {
                    for (const QuestStage& st : q.stages) {
                        for (const StageTruck& tr : st.trucks) {
                            if (!tr.truckId.empty()) {
                                finishedDeliveredVehicleTags.insert(LowerAscii(tr.truckId));
                            }
                        }
                    }
                }
                for (const QuestUnlock& u : q.unlocks) {
                    if (!u.map.empty() && u.map != level.id) continue;
                    if (u.zone.empty() || u.kind.empty()) continue;
                    if (done) unlockedZoneKinds[u.zone].insert(u.kind);
                    else lockedZoneKinds[u.zone].insert(u.kind);
                }
            }
        };
        scanQuests(level.quests);
        if (siblings) {
            for (const LevelInfo& sib : *siblings) {
                if (sib.id != level.id) scanQuests(sib.quests);
            }
        }
    }
    auto isZoneLocked = [&](const std::string& zname, const char* kind) -> bool {
        const auto it = lockedZoneKinds.find(zname);
        return it != lockedZoneKinds.end() && it->second.count(kind) != 0;
    };
    auto isZoneUnlocked = [&](const std::string& zname, const char* kind) -> bool {
        const auto it = unlockedZoneKinds.find(zname);
        return it != unlockedZoneKinds.end() && it->second.count(kind) != 0;
    };

    // Case-insensitive live position overrides for towed mission trailers.
    std::unordered_map<std::string, Vec3> livePosLower;
    for (const auto& [k, pos] : save.liveObjectivePositions) {
        if (!k.empty()) livePosLower.try_emplace(LowerAscii(k), pos);
    }
    auto resolveVehicle = [&](const WorldVehicleEntry& raw) -> WorldVehicleEntry {
        WorldVehicleEntry v = raw;
        auto applyLiveLevel = [&](const std::string& key) {
            if (key.empty()) return;
            if (const auto lit = save.liveObjectiveTruckLevels.find(key);
                lit != save.liveObjectiveTruckLevels.end() && !lit->second.empty()) {
                v.levelId = lit->second;
            }
        };
        applyLiveLevel(v.task);
        if (v.task.empty() || v.levelId.empty()) applyLiveLevel(v.id);
        auto applyLivePos = [&](const std::string& key) -> bool {
            if (key.empty()) return false;
            if (!v.levelId.empty() && v.levelId != level.id) return false;
            if (const auto it = livePosLower.find(LowerAscii(key)); it != livePosLower.end()) {
                v.x = it->second.x;
                v.z = it->second.z;
                v.levelId = level.id;
                return true;
            }
            return false;
        };
        if (!applyLivePos(v.task)) applyLivePos(v.id);
        return v;
    };

    struct RescueCandidate {
        std::string name;
        float x = 0.0f;
        float z = 0.0f;
        float straightDist = 0.0f;
        float penalty = 0.0f;
        bool isFreeTrailer = false;
    };

    const bool wantFuel = (out.need == RecoveryAdvice::NeedKind::Fuel ||
                           out.need == RecoveryAdvice::NeedKind::LowFuelForRoute);
    const bool wantRepair = (out.need == RecoveryAdvice::NeedKind::Repair ||
                             out.need == RecoveryAdvice::NeedKind::Submerged);

    std::vector<RescueCandidate> candidates;
    std::vector<RescueCandidate> fallbackCandidates;

    for (const Zone& z : level.zones) {
        const float d = Dist2D(z.x - gs.position.x, z.z - gs.position.z);
        const bool isGarage =
            HasZoneBitLocal(z, kZoneBitGarage, "garage") || isZoneUnlocked(z.name, "garage");
        const bool isFuel = HasZoneBitLocal(z, kZoneBitFuel, "fuel") ||
                            HasZoneBitLocal(z, kZoneBitRefuel, "refuel") ||
                            isZoneUnlocked(z.name, "fuel");
        const bool isTrailerStore = HasZoneBitLocal(z, kZoneBitTrailer, "trailer");

        if (isGarage && !isZoneLocked(z.name, "garage")) {
            const std::string zn = strings.ZoneName(z);
            candidates.push_back(
                RescueCandidate{zn.empty() ? "Garage" : zn, z.x, z.z, d, 0.0f, false});
        }
        if (isFuel && !isZoneLocked(z.name, "fuel")) {
            const std::string zn = strings.ZoneName(z);
            if (wantFuel) {
                candidates.push_back(
                    RescueCandidate{zn.empty() ? "Fuel Station" : zn, z.x, z.z, d, 0.0f, false});
            } else if (out.need == RecoveryAdvice::NeedKind::Submerged) {
                fallbackCandidates.push_back(RescueCandidate{
                    zn.empty() ? "Fuel Station" : zn, z.x, z.z, d, 500.0f, false});
            }
        }
        if (isTrailerStore && wantRepair) {
            const std::string zn = strings.ZoneName(z);
            fallbackCandidates.push_back(RescueCandidate{
                zn.empty() ? "Trailer Store" : zn, z.x, z.z, d, 350.0f, false});
        }
    }

    if (worldVehicles != nullptr) {
        for (const WorldVehicleEntry& rawV : *worldVehicles) {
            if (IsWaterTankLocal(rawV)) continue;
            if (!rawV.task.empty()) {
                if (save.HasFinishedQuest(rawV.task) ||
                    finishedDeliveredVehicleTags.count(LowerAscii(rawV.task)) != 0) {
                    continue;
                }
            }
            const WorldVehicleEntry v = resolveVehicle(rawV);
            if (!v.levelId.empty() && v.levelId != level.id) continue;

            const float d = Dist2D(v.x - gs.position.x, v.z - gs.position.z);
            const bool isFree = v.task.empty();
            const float taskPenalty = isFree ? 0.0f : 350.0f;

            if (wantFuel && IsRefuelableLocal(v)) {
                candidates.push_back(RescueCandidate{FormatTrailerTargetName(v, false), v.x, v.z, d,
                                                     taskPenalty, isFree});
            } else if (wantRepair && IsRepairServiceLocal(v)) {
                candidates.push_back(RescueCandidate{FormatTrailerTargetName(v, true), v.x, v.z, d,
                                                     taskPenalty, isFree});
            } else if (out.need == RecoveryAdvice::NeedKind::Submerged && IsRefuelableLocal(v)) {
                fallbackCandidates.push_back(RescueCandidate{
                    FormatTrailerTargetName(v, false), v.x, v.z, d, taskPenalty + 500.0f, isFree});
            }
        }
    }

    if (candidates.empty()) {
        candidates = std::move(fallbackCandidates);
    }
    if (candidates.empty()) return out;

    std::sort(candidates.begin(), candidates.end(),
              [](const RescueCandidate& a, const RescueCandidate& b) {
                  const float sa = a.straightDist + a.penalty;
                  const float sb = b.straightDist + b.penalty;
                  if (sa != sb) return sa < sb;
                  return a.straightDist < b.straightDist;
              });

    const bool haveGrid = (level.roadGrid && level.roadGrid->loaded());
    const uint64_t effectiveClearedMask =
        haveGrid ? level.roadGrid->ComputeClearedMask(&save.finished, clearedBlockerMask) : 0ULL;

    const size_t evalLimit = std::min<size_t>(candidates.size(), 10);
    bool foundReachable = false;
    float bestScore = 1e30f;
    size_t bestIdx = 0;
    float bestRoadDist = candidates.front().straightDist;

    for (size_t i = 0; i < evalLimit; ++i) {
        const RescueCandidate& c = candidates[i];
        float dist = c.straightDist;
        bool reachable = true;
        if (haveGrid && c.straightDist >= 12.0f) {
            const RoadPathResult rp = level.roadGrid->FindPathWithClearedMask(
                gs.position.x, gs.position.z, c.x, c.z, effectiveClearedMask, true);
            if (rp.valid && rp.roadMeters > 0.0f) {
                dist = rp.roadMeters;
            } else {
                reachable = false;
            }
        }
        const float score = dist + c.penalty;
        if (reachable) {
            if (!foundReachable || score < bestScore) {
                foundReachable = true;
                bestScore = score;
                bestIdx = i;
                bestRoadDist = dist;
            }
        } else if (!foundReachable && score < bestScore) {
            bestScore = score;
            bestIdx = i;
            bestRoadDist = dist;
        }
    }

    const RescueCandidate& chosen = candidates[bestIdx];
    out.targetName = chosen.name;
    out.targetX = chosen.x;
    out.targetZ = chosen.z;
    out.roadDistMeters = bestRoadDist;
    out.relAngleRad =
        RelativeBearingRadLocal(gs, cfg, chosen.x - gs.position.x, chosen.z - gs.position.z);
    out.isFreeTrailer = chosen.isFreeTrailer;
    return out;
}

CoPilotAdvisoryBundle EvaluateCoPilotAdvisors(
    const LevelInfo& level, const GameState& gs, const SaveState& save, const Config& cfg,
    const StringTable& strings, const MapLogistics& logistics,
    const std::vector<WorldVehicleEntry>* worldVehicles, const std::vector<LevelInfo>* siblings) {
    CoPilotAdvisoryBundle bundle;

    bundle.bridgeFirst = EvaluateBridgeFirstAdvice(
        level, gs, save, cfg, strings, logistics.route, logistics.clearedBlockerMask,
        &logistics.quickWins, siblings);

    if (cfg.showRouteHazards) {
        uint64_t activeMask = logistics.activeBlockerMask;
        uint64_t builtMask = logistics.builtBlockerMask;
        if (activeMask == 0ULL && builtMask == 0ULL && level.roadGrid &&
            level.roadGrid->loaded()) {
            const BlockerMasks masks = level.roadGrid->ComputeBlockerMasks(
                &save.finished, true, logistics.clearedBlockerMask);
            activeMask = masks.activeMask;
            builtMask = masks.builtMask;
        }
        bundle.routeHazards =
            AnalyzeRouteHazards(level, gs, logistics.route, activeMask, builtMask);
    }

    const std::vector<WorldVehicleEntry>* vehicles = worldVehicles;
    if (vehicles == nullptr && !logistics.progression.vehicles.empty()) {
        vehicles = &logistics.progression.vehicles;
    }

    bundle.recovery = EvaluateRecoveryAdvice(level, gs, save, cfg, strings, logistics.route,
                                             vehicles, logistics.clearedBlockerMask, siblings);
    return bundle;
}
