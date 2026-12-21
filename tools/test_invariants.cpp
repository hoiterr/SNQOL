// SPDX-License-Identifier: MIT
// Property/invariant, HUD session transition, and logistics phase-budget test suite.
#include "config_schema.h"
#include "hud_session.h"
#include "level_loader.h"
#include "logistics.h"
#include "types.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string ReadText(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void TestHudSessionDecisions() {
    using namespace hud_session;

    // Alt+S slot-budget cycle: Auto -> 2 -> 4 -> 5 -> 6 -> 8 -> Unlimited -> Auto.
    {
        SlotBudgetCycleResult r{false, 4};
        const std::vector<std::pair<bool, int>> expected = {
            {true, 2}, {true, 4}, {true, 5}, {true, 6}, {true, 8}, {true, 0}, {false, 4},
        };
        for (const auto& e : expected) {
            r = NextSlotBudget(r.manual, r.budget);
            assert(r.manual == e.first && r.budget == e.second);
        }
        // Unknown manual value normalizes to 4 slots.
        const SlotBudgetCycleResult odd = NextSlotBudget(true, 3);
        assert(odd.manual && odd.budget == 4);
    }

    // Hub cycle: Auto (-1) -> hub 0 -> hub 1 -> Auto; stale override resets to Auto.
    {
        const std::vector<std::string> hubs = {"HUB_A", "HUB_B"};
        assert(CurrentHubCycleIndex("", hubs) == -1);
        assert(CurrentHubCycleIndex("HUB_B", hubs) == 1);
        assert(CurrentHubCycleIndex("GONE", hubs) == -1);
        assert(IsStaleHubOverride("GONE", hubs));
        assert(!IsStaleHubOverride("HUB_A", hubs));
        assert(!IsStaleHubOverride("", hubs));
        assert(!IsStaleHubOverride("GONE", {}));
        int idx = -1;
        idx = NextHubCycleIndex(idx, hubs.size());
        assert(idx == 0);
        idx = NextHubCycleIndex(idx, hubs.size());
        assert(idx == 1);
        idx = NextHubCycleIndex(idx, hubs.size());
        assert(idx == -1);
        assert(NextHubCycleIndex(-1, 0) == -1);
    }

    // Manual drawer peek toggles open/closed and carries manualPeek with it.
    {
        DrawerPeekResult r = ToggleDrawerPeek(false);
        assert(r.stoppedOpen && r.manualPeek);
        r = ToggleDrawerPeek(true);
        assert(!r.stoppedOpen && !r.manualPeek);
    }

    // Route lock requires visible HUD, same level, active route with stops.
    {
        assert(CanLockRoute(false, true, true, 2));
        assert(!CanLockRoute(true, true, true, 2));
        assert(!CanLockRoute(false, false, true, 2));
        assert(!CanLockRoute(false, true, false, 0));
        assert(!CanLockRoute(false, true, true, 0));
    }

    // Hotkey capture modal owns the keyboard only on the Settings tab while capturing.
    {
        assert(CaptureOwnsKeyboard(true, 4, 4, true));
        assert(!CaptureOwnsKeyboard(false, 4, 4, true));
        assert(!CaptureOwnsKeyboard(true, 0, 4, true));
        assert(!CaptureOwnsKeyboard(true, 4, 4, false));
    }
    std::cout << "[PASS] HUD session decisions (slot budget, hub cycle, drawer peek, lock/capture)\n";
}

void AssertRouteInvariants(const MapLogistics& logi, const std::string& label) {
    const RoutePlan& plan = logi.route;
    assert(plan.active == !plan.stops.empty());
    assert(plan.peakSlots >= logi.tracked.occupiedSlots);
    assert(plan.totalMeters >= 0.0f && std::isfinite(plan.totalMeters));
    if (!plan.stops.empty()) {
        assert(plan.activeStopIndex >= 0 &&
               plan.activeStopIndex < static_cast<int>(plan.stops.size()));
    }
    // First pickup / dropoff index per (cargo, quest): pickup must precede dropoff when both
    // are explicitly routed. Empty/unknown quest ids still check cargo ordering.
    std::map<std::pair<std::string, std::string>, int> firstPickup;
    std::map<std::pair<std::string, std::string>, int> firstDropoff;
    for (size_t i = 0; i < plan.stops.size(); ++i) {
        const RouteStop& st = plan.stops[i];
        assert(st.stepNumber == static_cast<int>(i) + 1);
        assert(std::isfinite(st.distFromPrev) && st.distFromPrev >= 0.0f);
        assert(st.overpackSlots >= 0);
        assert(!st.zoneId.empty());
        if (st.kind == RouteStopKind::Pickup) assert(st.deltaSlots >= 0);
        if (st.kind == RouteStopKind::Dropoff) assert(st.deltaSlots <= 0);
        for (const RouteStopItem& it : st.items) {
            // Non-cargo stop items (e.g. tow-vehicle / trailer actions) may carry count 0.
            if (it.cargoId.empty()) {
                assert(it.slots >= 0);
                continue;
            }
            assert(it.count > 0);
            assert(it.slots >= 0);
            const auto key = std::make_pair(it.cargoId, it.questId);
            if (st.kind == RouteStopKind::Pickup) {
                firstPickup.try_emplace(key, static_cast<int>(i));
            } else if (st.kind == RouteStopKind::Dropoff) {
                firstDropoff.try_emplace(key, static_cast<int>(i));
            }
        }
    }
    for (const auto& [key, dropIdx] : firstDropoff) {
        const auto pit = firstPickup.find(key);
        if (pit == firstPickup.end()) continue;  // delivered from onboard cargo
        assert(pit->second < dropIdx);
    }

    const CampaignHorizonPlan& camp = logi.campaign;
    assert(camp.valid);
    assert(camp.mode == plan.routeMode || plan.routeMode == RouteMode::Mission ||
           plan.routeMode == RouteMode::Hauling);
    for (const HorizonTrip& trip : camp.trips) {
        int units = 0;
        int slots = 0;
        for (const HorizonTripItem& it : trip.load) {
            assert(it.count > 0);
            assert(std::isfinite(it.slotsPerUnit) || it.slotsPerUnit == -1);
            assert(!it.cargoId.empty() && !it.questId.empty());
            units += it.count;
            slots += it.slots;
            bool hasDropStop = false;
            for (const HorizonTripStop& hs : trip.stops) {
                if (hs.kind != RouteStopKind::Dropoff) continue;
                for (const HorizonTripItem& si : hs.items) {
                    if (si.cargoId == it.cargoId && si.questId == it.questId) {
                        hasDropStop = true;
                    }
                }
            }
            assert(hasDropStop);
        }
        assert(units == trip.loadUnits);
        assert(slots == trip.loadSlots);
        assert(!trip.pickupMapId.empty());
        for (const HorizonTripStop& hs : trip.stops) {
            assert(!hs.zoneId.empty());
            assert(std::isfinite(hs.x) && std::isfinite(hs.z));
        }
    }
    // Load plan items/allocations reconcile in Hauling mode.
    if (camp.mode == RouteMode::Hauling && logi.loadPlan.valid && !logi.loadPlan.items.empty()) {
        int takeSum = 0;
        int slotSum = 0;
        for (const LoadPlanItem& li : logi.loadPlan.items) {
            assert(li.take > 0);
            takeSum += li.take;
            slotSum += li.take * std::max(0, li.slotsPerUnit);
            int allocCount = 0;
            for (const LoadPlanAllocation& al : li.allocations) {
                assert(al.count > 0);
                allocCount += al.count;
            }
            if (!li.allocations.empty()) assert(allocCount == li.take);
        }
        assert(takeSum == logi.loadPlan.units);
        assert(slotSum == logi.loadPlan.slots);
    }
    for (const HorizonQuestForecast& qf : camp.quests) {
        for (const HorizonCargoNeed& n : qf.cargoNeeds) {
            assert(n.remainingUnits > 0);
            if (n.isLog) assert(n.remainingSlots == 0);
            else assert(n.remainingSlots == n.remainingUnits * std::max(1, n.slotsPerUnit));
        }
    }
    // Unlock prerequisite chain: a blocker present in unlockSteps must appear before its
    // dependent quest.
    std::map<std::string, size_t> order;
    for (size_t i = 0; i < camp.unlockSteps.size(); ++i) {
        order.emplace(camp.unlockSteps[i].questId, i);
    }
    for (size_t i = 0; i < camp.unlockSteps.size(); ++i) {
        const HorizonUnlockStep& step = camp.unlockSteps[i];
        for (const HorizonQuestForecast& qf : camp.quests) {
            if (qf.questId != step.questId) continue;
            for (const std::string& blocker : qf.missingBlockers) {
                const auto bit = order.find(blocker);
                if (bit != order.end()) assert(bit->second < i);
            }
        }
    }
    // Bulk hub options have at most one active hub and non-empty ids.
    int activeHubs = 0;
    for (const BulkHubOption& o : camp.hubOptions) {
        assert(!o.zoneId.empty());
        if (o.isActive) ++activeHubs;
    }
    assert(activeHubs <= 1);
    (void)label;
}

void AssertSameOutcome(const MapLogistics& a, const MapLogistics& b) {
    assert(a.route.stops.size() == b.route.stops.size());
    assert(a.route.peakSlots == b.route.peakSlots);
    assert(a.route.totalMeters == b.route.totalMeters);
    assert(a.route.activeStopIndex == b.route.activeStopIndex);
    for (size_t i = 0; i < a.route.stops.size(); ++i) {
        const RouteStop& x = a.route.stops[i];
        const RouteStop& y = b.route.stops[i];
        assert(x.kind == y.kind && x.zoneId == y.zoneId && x.stepNumber == y.stepNumber);
        assert(x.deltaSlots == y.deltaSlots && x.overpackSlots == y.overpackSlots);
        assert(x.items.size() == y.items.size());
        for (size_t j = 0; j < x.items.size(); ++j) {
            assert(x.items[j].cargoId == y.items[j].cargoId);
            assert(x.items[j].questId == y.items[j].questId);
            assert(x.items[j].count == y.items[j].count);
        }
    }
    assert(a.quickWins.size() == b.quickWins.size());
    for (size_t i = 0; i < a.quickWins.size(); ++i) {
        assert(a.quickWins[i].questId == b.quickWins[i].questId);
        assert(a.quickWins[i].cargoId == b.quickWins[i].cargoId);
        assert(a.quickWins[i].countNeeded == b.quickWins[i].countNeeded);
    }
    assert(a.loadPlan.valid == b.loadPlan.valid);
    assert(a.loadPlan.items.size() == b.loadPlan.items.size());
    assert(a.campaign.trips.size() == b.campaign.trips.size());
    assert(a.campaign.unlockSteps.size() == b.campaign.unlockSteps.size());
    assert(a.campaign.hubOptions.size() == b.campaign.hubOptions.size());
}

void TestRealRegionInvariantsAndBudgets(const fs::path& dataDir,
                                        const StringTable& strings,
                                        const std::unordered_map<std::string, LevelInfo>& levels,
                                        const std::unordered_map<std::string,
                                                                 std::vector<WorldVehicleEntry>>&
                                            vehicles) {
    const std::string curId = "level_us_02_04_new";  // Pedro Bay (Alaska, 4-map region)
    const std::vector<std::string> sibIds = {
        "level_us_02_02_new", "level_us_02_01", "level_us_02_03_new"};
    const LevelInfo& cur = levels.at(curId);
    std::vector<LevelInfo> sibs;
    for (const std::string& id : sibIds) sibs.push_back(levels.at(id));

    std::vector<WorldVehicleEntry> worldVehs;
    if (const auto wit = vehicles.find(curId); wit != vehicles.end()) {
        worldVehs = wit->second;
    }
    std::vector<WorldVehicleEntry> regionVehs = worldVehs;
    for (const std::string& id : sibIds) {
        if (const auto wit = vehicles.find(id); wit != vehicles.end()) {
            regionVehs.insert(regionVehs.end(), wit->second.begin(), wit->second.end());
        }
    }

    GameState gs;
    gs.valid = true;
    gs.levelId = curId;
    gs.position = {120.0f, 0.0f, -120.0f};
    gs.forward = {0.0f, 0.0f, -1.0f};
    gs.speedKmh = 0.0f;
    gs.fuelValid = true;
    gs.fuelCur = 210.0f;
    gs.fuelMax = 300.0f;
    gs.fuelRangeKm = 5.4f;

    SaveState save;
    save.valid = true;
    save.revision = 5001;
    save.lastLevel = curId;
    save.cargoTelemetryValid = true;
    save.cargoCapacityValid = true;
    save.truckCargoCapacity = 2;
    save.trailerCargoCapacity = 2;
    save.trailerAttached = true;
    save.tracked = "US_02_04_SERVICE_HUB_REACTIVATION_CNT";
    save.trackedMap = curId;
    save.trackedMaps.insert(curId);
    ObjectiveState obj;
    obj.id = save.tracked;
    obj.map = curId;
    obj.stageIndex = 0;
    obj.zones = {"US_02_04_SERVICE_REACTIVATION"};
    obj.cargos.push_back(
        CargoNeed{curId, "US_02_04_SERVICE_REACTIVATION", "CargoConcreteBlocks", 0, 2, 1});
    obj.cargos.push_back(
        CargoNeed{curId, "US_02_04_SERVICE_REACTIVATION", "CargoCrateLarge", 0, 2, 2});
    save.active.push_back(obj);

    Config cfg;
    cfg.routeSlotBudget = 4;
    cfg.routeMode = static_cast<int>(RouteMode::Hauling);
    cfg.haulScope = 0;

    for (int mode = 0; mode < 2; ++mode) {
        cfg.routeMode = static_cast<int>(mode == 0 ? RouteMode::Mission : RouteMode::Hauling);
        RoutePlannerState planner;
        planner.levelId = curId;
        planner.routeMode = static_cast<RouteMode>(cfg.routeMode);
        planner.slotBudget = 4;

        // Warmup (road route cache / thread_local memo) then measure 3 builds.
        const MapLogistics first =
            BuildMapLogistics(cur, gs, save, cfg, strings, sibs, &planner, &worldVehs,
                              &regionVehs);
        AssertRouteInvariants(first, "first");
        const MapLogistics second =
            BuildMapLogistics(cur, gs, save, cfg, strings, sibs, &planner, &worldVehs,
                              &regionVehs);
        AssertSameOutcome(first, second);
        AssertRouteInvariants(second, "second");

        double bestTotal = 1e30, bestCampaign = 0, bestForecast = 0, bestPlan = 0;
        double bestOpp = 0, bestRoute = 0;
        for (int rep = 0; rep < 3; ++rep) {
            const auto t0 = std::chrono::steady_clock::now();
            const MapLogistics lg =
                BuildMapLogistics(cur, gs, save, cfg, strings, sibs, &planner, &worldVehs,
                                  &regionVehs);
            const double wallMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                    .count();
            AssertRouteInvariants(lg, "rep");
            const double total = std::min(wallMs, lg.timings.totalMs);
            if (total < bestTotal) {
                bestTotal = total;
                bestCampaign = lg.timings.campaignMs;
                bestForecast = lg.timings.campaignForecastMs;
                bestPlan = lg.timings.campaignPlanMs;
                bestOpp = lg.timings.opportunitiesMs;
                bestRoute = lg.timings.routeMs;
            }
        }
        const bool hauling = mode == 1;
        std::cout << "[INFO] 4-map Alaska " << (hauling ? "Hauling" : "Mission")
                  << " stops=" << first.route.stops.size()
                  << " quickWins=" << first.quickWins.size()
                  << " trips=" << first.campaign.trips.size()
                  << " timings(ms): total=" << bestTotal << " campaign=" << bestCampaign
                  << " (forecast=" << bestForecast << ", plan=" << bestPlan << ")"
                  << " opportunities=" << bestOpp << " route=" << bestRoute << "\n";

        // Generous CI-safe budgets: catch order-of-magnitude regressions without flaking on
        // shared runners while still documenting the expected envelope.
        assert(bestTotal < 700.0);
        assert(bestCampaign < 250.0);
        assert(bestOpp < 350.0);
        assert(bestRoute < 250.0);
    }
    std::cout << "[PASS] Real 4-map region invariants, determinism, and phase budgets\n";
}

// Every committed region: build logistics for each map with its real siblings and assert the
// invariants + deterministic output, plus a generous per-region budget.
void TestAllRegionsInvariants(const StringTable& strings,
                              const std::unordered_map<std::string, LevelInfo>& levels,
                              const std::map<std::string, std::vector<std::string>>& regions,
                              const std::unordered_map<std::string,
                                                       std::vector<WorldVehicleEntry>>& vehicles) {
    int mapsChecked = 0;
    int modesChecked = 0;
    double worstMs = 0.0;
    std::string worstMap;
    for (const auto& [region, ids] : regions) {
        for (const std::string& id : ids) {
            const auto curIt = levels.find(id);
            if (curIt == levels.end()) continue;
            const LevelInfo& cur = curIt->second;
            // Regions like trials or DLC clusters are larger than the 4-map budgets measured
            // above; scale the per-build budget with the sibling count (base 700 ms for 4 maps).
            // Sanitizer builds run 3-6x slower; the budget exists to catch algorithmic blowups,
            // not to police debug instrumentation.
#if defined(__SANITIZE_ADDRESS__)
            const double budgetScale = 4.0;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer)
            const double budgetScale = 4.0;
#else
            const double budgetScale = 1.0;
#endif
#else
            const double budgetScale = 1.0;
#endif
            const double budgetMs =
                (700.0 + 150.0 * static_cast<double>(std::max<size_t>(0, ids.size() - 4))) *
                budgetScale;
            std::vector<LevelInfo> sibs;
            for (const std::string& sid : ids) {
                if (sid == id) continue;
                if (const auto sit = levels.find(sid); sit != levels.end()) {
                    sibs.push_back(sit->second);
                }
            }
            std::vector<WorldVehicleEntry> regionVehs;
            for (const std::string& sid : ids) {
                if (const auto vit = vehicles.find(sid); vit != vehicles.end()) {
                    regionVehs.insert(regionVehs.end(), vit->second.begin(), vit->second.end());
                }
            }
            GameState gs;
            gs.valid = true;
            gs.levelId = id;
            gs.position = {0.0f, 0.0f, 0.0f};
            gs.forward = {1.0f, 0.0f, 0.0f};
            SaveState save;
            save.valid = true;
            save.revision = 7000;
            save.lastLevel = id;
            save.cargoTelemetryValid = true;
            save.cargoCapacityValid = true;
            save.truckCargoCapacity = 2;
            save.trailerCargoCapacity = 2;
            save.trailerAttached = true;
            // Track the first unfinished quest on this map that has a cargo delivery.
            const Quest* trackedQ = nullptr;
            for (const Quest& q : cur.quests) {
                if (q.kind == "contest" || q.stages.empty()) continue;
                for (const StageDelivery& sd : q.stages.front().deliveries) {
                    if (sd.cargo.empty() || sd.count <= 0) continue;
                    if (!sd.map.empty() && sd.map != id) continue;
                    if (cur.FindZone(sd.zone) == nullptr) continue;
                    trackedQ = &q;
                    ObjectiveState obj;
                    obj.id = q.id;
                    obj.map = id;
                    obj.stageIndex = 0;
                    obj.zones = {sd.zone};
                    obj.cargos.push_back(
                        CargoNeed{id, sd.zone, sd.cargo, 0, sd.count, 1});
                    save.active.push_back(obj);
                    save.tracked = q.id;
                    save.trackedMap = id;
                    save.trackedMaps.insert(id);
                    break;
                }
                if (trackedQ != nullptr) break;
            }
            for (int mode = 0; mode < 2; ++mode) {
                Config cfg;
                cfg.routeMode =
                    static_cast<int>(mode == 0 ? RouteMode::Mission : RouteMode::Hauling);
                cfg.haulScope = 0;
                RoutePlannerState planner;
                planner.levelId = id;
                planner.routeMode = static_cast<RouteMode>(cfg.routeMode);
                planner.slotBudget = 4;
                planner.slotBudgetManual = true;

                const MapLogistics first = BuildMapLogistics(
                    cur, gs, save, cfg, strings, sibs, &planner, &regionVehs);
                AssertRouteInvariants(first, id);
                const MapLogistics second = BuildMapLogistics(
                    cur, gs, save, cfg, strings, sibs, &planner, &regionVehs);
                AssertSameOutcome(first, second);
                if (first.timings.totalMs > worstMs) {
                    worstMs = first.timings.totalMs;
                    worstMap = id + (mode == 0 ? " Mission" : " Hauling");
                }
                // The campaign planner owns most routing work on full regions; under
                // sanitizers a single slow scan/pattern pass can legitimately exceed half
                // the total budget without indicating an algorithmic blowup.
                const double campaignShare =
                    budgetScale > 1.0 ? 0.85 : 0.5;
                assert(first.timings.totalMs < budgetMs);
                assert(first.timings.campaignMs < budgetMs * campaignShare);
                ++modesChecked;
            }
            ++mapsChecked;
        }
    }
    std::cout << "[PASS] All-region invariants: " << mapsChecked << " maps, " << modesChecked
              << " builds (" << regions.size() << " regions), worst=" << worstMs << " ms ("
              << worstMap << ")\n";
    assert(mapsChecked == 66);
}

void TestHudSessionAndConfigEdges() {
    // Config/schema edges that the HUD relies on (no ImGui needed beyond headers).
    Config cfg;
    assert(FindConfigField("RouteSlotBudgetManual") != nullptr);
    assert(FindConfigField("RouteSlotBudget") != nullptr);
    assert(cfg.routeSlotBudgetManual == false);
    const Config parsed = ParseConfigIniText("RouteSlotBudgetManual=1\nRouteSlotBudget=8\n");
    assert(parsed.routeSlotBudgetManual && parsed.routeSlotBudget == 8);
    // Reserved Alt route chords are flagged; regular Alt hotkeys are not.
    const ConfigFieldDesc* modeF = FindConfigField("HotkeyCycleRouteMode");
    assert(modeF != nullptr);
    assert(HasSteamKeyConflict('A', &cfg, "HotkeyCycleRouteMode", true) == "Reserved Alt route");
    assert(HasSteamKeyConflict('K', &cfg, "HotkeyCycleRouteMode", true).empty());
    std::cout << "[PASS] HUD config edges (RouteSlotBudgetManual parse, reserved Alt chords)\n";
}

void TestSyntheticStressInvariants(const StringTable& strings) {
    LevelInfo lvl;
    lvl.id = "level_invariant_stress";
    lvl.loaded = true;
    const std::vector<std::string> cargos = {
        "CargoWoodenPlanks", "CargoMetalPlanks", "CargoBricks", "CargoPipesSmall",
        "CargoConcreteSlab", "CargoBags"};
    const std::vector<std::string> hubIds = {"HUB_A", "HUB_B", "HUB_C", "HUB_D"};
    for (size_t i = 0; i < hubIds.size(); ++i) {
        Zone z;
        z.name = hubIds[i];
        z.label = hubIds[i];
        z.x = 100.0f + 50.0f * static_cast<float>(i);
        z.z = 0.0f;
        z.types = {"pickup"};
        z.typeMask = ComputeZoneTypeMask(z.types);
        for (size_t c = 0; c < cargos.size(); ++c) {
            if ((i + c) % 3 == 0) continue;  // partial stock coverage per hub
            z.loads.push_back(ZoneCargo{cargos[c], (i == 0 ? -1 : static_cast<int>(2 + (i * 3 + c) % 5))});
        }
        lvl.zones.push_back(std::move(z));
    }
    const int kQuests = 10;
    for (int q = 0; q < kQuests; ++q) {
        for (int d = 0; d < 2; ++d) {
            Zone z;
            z.name = "DROP_" + std::to_string(q) + "_" + std::to_string(d);
            z.label = z.name;
            z.x = 300.0f + 40.0f * static_cast<float>(q);
            z.z = -200.0f + 60.0f * static_cast<float>(d);
            z.types = {"dropoff"};
            z.typeMask = ComputeZoneTypeMask(z.types);
            lvl.zones.push_back(std::move(z));
        }
    }
    for (size_t i = 0; i < lvl.zones.size(); ++i) lvl.zoneIndex[lvl.zones[i].name] = i;

    for (int q = 0; q < kQuests; ++q) {
        Quest quest;
        quest.id = "STRESS_Q" + std::to_string(q);
        quest.name = quest.id;
        quest.kind = (q % 3 == 0) ? "task" : "contract";
        if (q > 0 && q % 4 == 0) quest.blockers.push_back("STRESS_Q" + std::to_string(q - 1));
        if (q == 5) quest.unlocks.push_back(QuestUnlock{lvl.id, "HUB_D", "gateway", {}, {}});
        quest.giver = (quest.kind == "task") ? "HUB_A" : "";
        for (int st = 0; st < 2; ++st) {
            QuestStage stage;
            const std::string drop = "DROP_" + std::to_string(q) + "_" + std::to_string(st);
            stage.zones.push_back(drop);
            const std::string cargo = cargos[static_cast<size_t>((q + st * 2) % cargos.size())];
            const int count = 1 + ((q * 3 + st) % 3);
            stage.deliveries.push_back(StageDelivery{lvl.id, drop, cargo, count});
            if (st == 1 && q % 3 == 0) {
                stage.visits.push_back(StageZoneRef{lvl.id, "HUB_A"});
            }
            quest.stages.push_back(std::move(stage));
        }
        lvl.quests.push_back(std::move(quest));
        lvl.questIndex[lvl.quests.back().id] = lvl.quests.size() - 1;
    }

    GameState gs;
    gs.valid = true;
    gs.levelId = lvl.id;
    gs.position = {0.0f, 0.0f, 0.0f};
    gs.forward = {1.0f, 0.0f, 0.0f};

    SaveState save;
    save.valid = true;
    save.revision = 6000;
    save.lastLevel = lvl.id;
    save.cargoTelemetryValid = true;
    save.cargoCapacityValid = true;
    save.truckCargoCapacity = 2;
    save.trailerCargoCapacity = 2;
    save.trailerAttached = true;
    // Mid-progress save: Q2 finished, Q4 active, Q1 tracked with live cargo row (1/2 done).
    save.finished.insert("STRESS_Q2");
    ObjectiveState active;
    active.id = "STRESS_Q4";
    active.map = lvl.id;
    active.stageIndex = 0;
    active.zones = {"DROP_4_0"};
    active.cargos.push_back(CargoNeed{lvl.id, "DROP_4_0", "CargoBricks", 1, 2, 1});
    save.active.push_back(active);
    save.tracked = "STRESS_Q1";
    save.trackedMap = lvl.id;
    save.trackedMaps.insert(lvl.id);
    ObjectiveState trackedObj;
    trackedObj.id = save.tracked;
    trackedObj.map = lvl.id;
    trackedObj.stageIndex = 1;
    trackedObj.zones = {"DROP_1_1"};
    trackedObj.cargos.push_back(
        CargoNeed{lvl.id, "DROP_1_1", "CargoMetalPlanks", 1, 2, 1});
    save.active.push_back(trackedObj);

    for (int mode = 0; mode < 2; ++mode) {
        for (int scope = 0; scope < 3; ++scope) {
            for (int budget : {2, 4, 6}) {
                Config cfg;
                cfg.routeMode = static_cast<int>(mode == 0 ? RouteMode::Mission : RouteMode::Hauling);
                cfg.haulScope = scope;
                RoutePlannerState planner;
                planner.levelId = lvl.id;
                planner.routeMode = static_cast<RouteMode>(cfg.routeMode);
                planner.haulScope = scope;
                planner.slotBudget = budget;
                planner.slotBudgetManual = true;
                const MapLogistics a =
                    BuildMapLogistics(lvl, gs, save, cfg, strings, {}, &planner);
                AssertRouteInvariants(a, "stress");
                const MapLogistics b =
                    BuildMapLogistics(lvl, gs, save, cfg, strings, {}, &planner);
                AssertSameOutcome(a, b);
            }
        }
    }
    std::cout << "[PASS] Synthetic multi-stage/locked/active stress invariants across modes/scopes/budgets\n";
}

}  // namespace

int main() {
    const fs::path root = fs::current_path();
    const fs::path dataDir = root / "data";

    TestHudSessionDecisions();
    TestHudSessionAndConfigEdges();

    StringTable strings;
    assert(strings.LoadNamesJsonText(ReadText(dataDir / "names.json")));
    assert(strings.LoadStringsJsonText(ReadText(dataDir / "strings.json")));

    std::unordered_map<std::string, std::vector<WorldVehicleEntry>> vehicles;
    assert(LoadWorldVehiclesFromDataDir(dataDir.string(), vehicles));

    // Load every committed level (index.json is the authoritative list).
    std::unordered_map<std::string, LevelInfo> levels;
    std::map<std::string, std::vector<std::string>> regions;
    for (const auto& e : fs::directory_iterator(dataDir / "levels")) {
        if (e.path().extension() != ".json") continue;
        const std::string id = e.path().stem().string();
        LevelInfo lv;
        assert(LoadLevelJsonInfo(lv, id, dataDir.string(), true));
        if (!lv.region.empty()) regions[lv.region].push_back(id);
        levels.emplace(id, std::move(lv));
    }
    for (auto& [region, ids] : regions) std::sort(ids.begin(), ids.end());
    assert(levels.size() == 66);

    TestAllRegionsInvariants(strings, levels, regions, vehicles);
    TestRealRegionInvariantsAndBudgets(dataDir, strings, levels, vehicles);
    TestSyntheticStressInvariants(strings);

    std::cout << "ALL invariant / session / phase-budget tests PASSED!\n";
    return 0;
}
