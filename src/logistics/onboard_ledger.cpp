// SPDX-License-Identifier: MIT
// Stage 2: Effective onboard carried cargo ledger (packed/loose/yard-stock filtering),
// rig bed & trailer slot capacity accounting, HeldCargoTracker, and ObservePackedCargo.
#include "internal.h"

#include <algorithm>
#include <chrono>

namespace logistics_detail {

void PopulateRigCapacitySummary(TrackedJobSummary& tracked, const SaveState& save,
                                const StringTable& strings, bool allowOverpack) {
    int packedSlots = 0;
    if (save.cargoTelemetryValid) {
        int occ = 0;
        for (const auto& [cid, cc] : save.carriedCargos) {
            const int tot = cc.total();
            if (tot <= 0) continue;
            const int sl = strings.CargoSlots(cid);
            if (sl > 0) {
                occ += tot * sl;
                if (cc.packedCount > 0) packedSlots += cc.packedCount * sl;
            }
        }
        tracked.occupiedSlots = occ;
    } else {
        tracked.occupiedSlots = 0;
    }
    tracked.cargoUnknown =
        save.cargoTelemetryRead && !save.cargoTelemetryValid && save.packedSlotWidth > 0;
    tracked.truckCapacitySlots = save.truckCargoCapacity;
    tracked.trailerCapacitySlots = save.trailerCargoCapacity;
    int capSlots =
        save.cargoCapacityValid ? (save.truckCargoCapacity + save.trailerCargoCapacity) : 0;
    // Physically packed cargo cannot exceed the rig's actual packed bed/trailer slot capacity;
    // guards against merged oversized HUD slot tiles (e.g. 5-slot Oil Rig Drill reported as 1 tile).
    // Only apply when cargoCapacityValid is already true so unmeasured rigs stay capacityKnown=false.
    if (save.cargoCapacityValid && packedSlots > 0 && capSlots < packedSlots) {
        capSlots = packedSlots;
    }
    tracked.capacitySlots = capSlots;
    const bool pendingTrailerCap =
        save.trailerAttached && save.trailerCargoCapacity <= 0 && !save.cargoTelemetryRead;
    tracked.capacityKnown = tracked.capacitySlots > 0 && !pendingTrailerCap;
    tracked.trailerAttached = save.trailerAttached;
    const int needSlots = tracked.occupiedSlots + tracked.totalRemainingSlots;
    if (tracked.capacityKnown) {
        // Strictly physical overload currently riding on the rig beyond its packed capacity.
        tracked.overpackSlots = std::max(0, tracked.occupiedSlots - tracked.capacitySlots);
        tracked.runCount =
            (allowOverpack || needSlots <= 0)
                ? 1
                : std::max(1, (needSlots + tracked.capacitySlots - 1) / tracked.capacitySlots);
    } else {
        tracked.overpackSlots = 0;
        tracked.runCount = 1;
    }
}

int GetEffectiveCarried(const LogisticsBuildContext& ctx, const std::string& cid, int* packedOut,
                        int* looseOut) {
    const auto it = ctx.effectiveCarried.find(cid);
    if (it == ctx.effectiveCarried.end()) {
        if (packedOut) *packedOut = 0;
        if (looseOut) *looseOut = 0;
        return 0;
    }
    if (packedOut) *packedOut = it->second.packedCount;
    if (looseOut) *looseOut = it->second.looseCount;
    return it->second.total();
}

std::string FormatOnboardSummary(const std::map<std::string, CarriedCargo>& carried,
                                 const StringTable& strings) {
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
}

void BuildOnboardLedger(LogisticsBuildContext& ctx) {
    // Cargo physically on/near the truck right now (packed bed slots + loose/overpacked
    // crates within OverpackRadiusMeters). Guard against warehouse yard stock: when the
    // truck is parked stationary next to a loading zone that supplies this cargo and all
    // detected crates are unpacked and sitting off-bed (>6.5m away), ignore them so an
    // empty truck parked at a warehouse does not trigger false onboard-hold mode.
    auto isStationaryYardStock = [&](const std::string& cid, const CarriedCargo& cc) -> bool {
        if (!ctx.gs.valid || ctx.gs.speedKmh >= 3.0f) return false;
        if (cc.packedCount > 0 || cc.looseCount <= 0) return false;
        if (cc.minDistMeters <= 6.5f) return false;
        const auto sit = ctx.sources.all.find(cid);
        if (sit == ctx.sources.all.end()) return false;
        for (const LocalSource& src : sit->second) {
            if (src.zone && src.dist <= 35.0f) return true;
        }
        return false;
    };

    ctx.effectiveCarried.clear();
    ctx.carriedCargoIds.clear();
    ctx.filteredYardStock = false;
    ctx.carriedTotalUnits = 0;
    for (const auto& [cid, cc] : ctx.save.carriedCargos) {
        if (cc.total() <= 0) continue;
        if (isStationaryYardStock(cid, cc)) {
            ctx.filteredYardStock = true;
            continue;
        }
        ctx.effectiveCarried.emplace(cid, cc);
        ctx.carriedCargoIds.insert(cid);
        ctx.carriedTotalUnits += cc.total();
    }

    ctx.out.onboardHold = ctx.save.cargoTelemetryValid && !ctx.carriedCargoIds.empty();
    ctx.out.onboardUnits =
        (!ctx.filteredYardStock && ctx.carriedTotalUnits == 0 && ctx.save.totalCarriedUnits > 0)
            ? ctx.save.totalCarriedUnits
            : ctx.carriedTotalUnits;
    if (ctx.out.onboardHold) {
        ctx.out.onboardSummary = FormatOnboardSummary(ctx.effectiveCarried, ctx.strings);
    }
}

void ComputeRigCapacityAndBudget(LogisticsBuildContext& ctx) {
    PopulateRigCapacitySummary(ctx.out.tracked, ctx.save, ctx.strings,
                               ctx.planner != nullptr && ctx.planner->allowOverpack);

    ctx.manualBudget = (ctx.planner != nullptr) && ctx.planner->slotBudgetManual;
    ctx.slotBudget = (ctx.out.tracked.capacityKnown && ctx.out.tracked.capacitySlots > 0 &&
                      !ctx.manualBudget)
                         ? ctx.out.tracked.capacitySlots
                         : (ctx.planner != nullptr ? ctx.planner->slotBudget
                                                   : ctx.cfg.routeSlotBudget);
    ctx.allowOverpack = (ctx.planner != nullptr) && ctx.planner->allowOverpack;
    ctx.bundleBudget = (ctx.slotBudget > 0 && ctx.allowOverpack)
                           ? (ctx.slotBudget + kOverpackSlotAllowance)
                           : ctx.slotBudget;
    ctx.capacityAuthoritative = ctx.out.tracked.capacityKnown || ctx.manualBudget;
    ctx.freeCarrySlots = (ctx.bundleBudget > 0)
                             ? std::max(0, ctx.bundleBudget - ctx.out.tracked.occupiedSlots)
                             : 9999;
}

}  // namespace logistics_detail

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
        const int unpacked = (base > 0 && wNow > base) ? 0 : std::max(0, wNow - wPrev);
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
            const float heldSec = std::chrono::duration<float>(now - pit->second.since).count();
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

void SyncHudPackedCargo(PackedCargoTracker& tracker,
                        const std::unordered_map<std::string, int>& hudPacked) {
    tracker.onTruck = hudPacked;
    tracker.pendingDrop.clear();
}
