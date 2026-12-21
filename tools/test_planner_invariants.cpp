// SPDX-License-Identifier: MIT
// Planner invariant tests: visible route projection, capacity replay and mission
// first-trip projection. Synthetic fixtures only; no live game or UI required.
#include "level_loader.h"
#include "logistics.h"
#include "types.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;

namespace {

int gFailures = 0;

void Check(bool ok, const std::string& name, const std::string& detail = {}) {
    if (ok) return;
    ++gFailures;
    std::cout << "[FAIL] " << name;
    if (!detail.empty()) std::cout << ": " << detail;
    std::cout << "\n";
}

Zone MkZone(const std::string& id, const std::string& label, float x, float z,
            std::vector<std::string> types, std::vector<ZoneCargo> loads = {}) {
    Zone zn;
    zn.name = id;
    zn.label = label;
    zn.x = x;
    zn.z = z;
    zn.types = std::move(types);
    zn.typeMask = ComputeZoneTypeMask(zn.types);
    zn.loads = std::move(loads);
    return zn;
}

struct H3Fixture {
    LevelInfo level;
    GameState gs;
    SaveState save;
    Config cfg;
    RoutePlannerState plan;
    StringTable* strings = nullptr;

    H3Fixture(StringTable& st, int capacity, int planks, int beams, bool autoBundle,
              bool metalAtNorth = true) {
        strings = &st;
        level.id = "level_invariant_h3";
        level.loaded = true;
        level.zones = {
            MkZone("H3_NORTH", "North Lumber", 0.0f, 0.0f, {"pickup"},
                   {{"CargoWoodenPlanks", planks},
                    {"CargoMetalPlanks", metalAtNorth ? beams : 0}}),
            MkZone("H3_SOUTH", "South Yard", 150.0f, 0.0f, {"pickup"},
                   metalAtNorth ? std::vector<ZoneCargo>{} : std::vector<ZoneCargo>{{"CargoMetalPlanks", beams}}),
            MkZone("H3_BRIDGE", "River Bridge", 150.0f, 150.0f, {"dropoff"}),
            MkZone("H3_MILL", "Old Sawmill", 270.0f, 150.0f, {"dropoff"}),
        };
        for (size_t i = 0; i < level.zones.size(); ++i) {
            level.zoneIndex[level.zones[i].name] = i;
        }
        Quest planksQuest;
        planksQuest.id = "H3_Q_PLANKS";
        planksQuest.name = "Bridge Planks";
        planksQuest.kind = "task";
        QuestStage p0;
        p0.deliveries = {{level.id, "H3_BRIDGE", "CargoWoodenPlanks", planks}};
        planksQuest.stages = {p0};
        Quest beamsQuest;
        beamsQuest.id = "H3_Q_BEAMS";
        beamsQuest.name = "Mill Beams";
        beamsQuest.kind = "task";
        QuestStage b0;
        b0.deliveries = {{level.id, "H3_MILL", "CargoMetalPlanks", beams}};
        beamsQuest.stages = {b0};
        level.quests = {planksQuest, beamsQuest};
        level.questIndex.clear();
        level.questIndex[planksQuest.id] = 0;
        level.questIndex[beamsQuest.id] = 1;

        gs.valid = true;
        gs.levelId = level.id;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {1.0f, 0.0f, 0.0f};

        save.valid = true;
        save.revision = 6100;
        save.lastLevel = level.id;
        save.cargoTelemetryValid = true;
        save.cargoCapacityValid = true;
        save.truckCargoCapacity = capacity;
        save.trailerCargoCapacity = 0;
        save.trailerAttached = false;

        cfg.routeMode = static_cast<int>(RouteMode::Hauling);
        cfg.haulScope = 1;
        cfg.routeSlotBudget = capacity;
        plan.levelId = level.id;
        plan.routeMode = RouteMode::Hauling;
        plan.haulScope = 1;
        plan.slotBudget = capacity;
        plan.autoBundle = autoBundle;
    }

    MapLogistics Build() const {
        return BuildMapLogistics(level, gs, save, cfg, *strings, {}, &plan);
    }
};

struct M3Fixture {
    LevelInfo level;
    LevelInfo sibling;
    std::vector<LevelInfo> siblings;
    GameState gs;
    SaveState save;
    Config cfg;
    RoutePlannerState plan;
    StringTable* strings = nullptr;

    explicit M3Fixture(StringTable& st) {
        strings = &st;
        level.id = "level_invariant_m3";
        level.loaded = true;
        level.mapX = 2000.0f;
        level.mapZ = 2000.0f;
        sibling.id = "level_invariant_m3_sib";
        sibling.loaded = true;
        sibling.mapX = 2000.0f;
        sibling.mapZ = 2000.0f;
        Zone factory = MkZone("M3_FACTORY", "M3 Factory", 80.0f, 0.0f, {"pickup"});
        CraftRecipe craftBeams;
        craftBeams.output = "CargoMetalPlanks";
        craftBeams.outCount = 1;
        craftBeams.inputs = {{"CargoWoodenPlanks", 2}};
        factory.crafts.push_back(craftBeams);
        level.zones = {
            MkZone("M3_GIVER", "M3 Giver", 0.0f, 0.0f, {"objective"}),
            MkZone("M3_SOURCE", "M3 Concrete Yard", 20.0f, 0.0f, {"pickup"},
                   {{"CargoConcreteBlocks", -1}}),
            MkZone("M3_RAW", "M3 Raw Wood", 30.0f, 0.0f, {"pickup"},
                   {{"CargoWoodenPlanks", -1}}),
            factory,
            MkZone("M3_UNLOCK_SOURCE", "M3 Bricks Yard", 60.0f, 0.0f, {"pickup"}),
            MkZone("M3_DROP", "M3 Build Site", 200.0f, 0.0f, {"dropoff"}),
            MkZone("M3_VISIT", "M3 Lookout", 150.0f, 60.0f, {"visit"}),
            MkZone("M3_ACTION", "M3 Survey Point", 170.0f, -60.0f, {"visit"}),
        };
        {
            Zone gw = MkZone("M3_GW", "M3 Gateway", 250.0f, 0.0f, {"gateway"});
            gw.gatewayToMap = sibling.id;
            gw.gatewayToZone = "S3_GW";
            level.zones.push_back(std::move(gw));
        }
        for (size_t i = 0; i < level.zones.size(); ++i) {
            level.zoneIndex[level.zones[i].name] = i;
        }
        sibling.zones = {
            MkZone("S3_GW", "S3 Gateway", 0.0f, 0.0f, {"gateway"}),
            MkZone("S3_DROP", "S3 Remote Drop", 200.0f, 0.0f, {"dropoff"}),
        };
        sibling.zones[0].gatewayToMap = level.id;
        sibling.zones[0].gatewayToZone = "M3_GW";
        sibling.zoneIndex["S3_GW"] = 0;
        sibling.zoneIndex["S3_DROP"] = 1;
        siblings = {sibling};

        Quest unlock;
        unlock.id = "M3_Q_UNLOCK";
        unlock.name = "Unlock Bricks";
        unlock.kind = "task";
        unlock.giver = "M3_GIVER";
        QuestStage u0;
        u0.zones = {"M3_DROP"};
        u0.deliveries = {{level.id, "M3_DROP", "CargoConcreteBlocks", 1}};
        unlock.stages = {u0};
        QuestUnlock gwUnlock;
        gwUnlock.map = level.id;
        gwUnlock.zone = "M3_GW";
        gwUnlock.kind = "gateway";
        unlock.unlocks.push_back(gwUnlock);
        QuestUnlock supplyUnlock;
        supplyUnlock.map = level.id;
        supplyUnlock.zone = "M3_UNLOCK_SOURCE";
        supplyUnlock.kind = "supply";
        supplyUnlock.loads = {{"CargoBricks", -1}};
        unlock.unlocks.push_back(supplyUnlock);

        Quest target;
        target.id = "M3_Q_TARGET";
        target.name = "M3 Main Build";
        target.kind = "task";
        target.giver = "M3_GIVER";
        target.blockers = {"M3_Q_UNLOCK"};
        QuestStage t0;
        t0.zones = {"S3_DROP"};
        t0.deliveries = {{sibling.id, "S3_DROP", "CargoBricks", 1}};
        QuestStage t1;
        t1.zones = {"M3_DROP"};
        t1.deliveries = {{level.id, "M3_DROP", "CargoMetalPlanks", 1}};
        t1.visits = {StageZoneRef{level.id, "M3_VISIT"}};
        t1.actions = {StageZoneRef{level.id, "M3_ACTION"}};
        target.stages = {t0, t1};

        level.quests = {unlock, target};
        level.questIndex.clear();
        level.questIndex[unlock.id] = 0;
        level.questIndex[target.id] = 1;

        gs.valid = true;
        gs.levelId = level.id;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {1.0f, 0.0f, 0.0f};

        save.valid = true;
        save.revision = 6200;
        save.lastLevel = level.id;
        save.cargoTelemetryValid = true;
        save.cargoCapacityValid = true;
        save.truckCargoCapacity = 4;
        save.tracked = target.id;
        save.trackedMap = level.id;
        save.trackedMaps.insert(level.id);

        cfg.routeMode = static_cast<int>(RouteMode::Mission);
        cfg.haulScope = 1;
        plan.levelId = level.id;
        plan.routeMode = RouteMode::Mission;
        plan.slotBudget = 4;
    }

    MapLogistics Build() const {
        return BuildMapLogistics(level, gs, save, cfg, *strings, siblings, &plan);
    }
};

struct ReplayResult {
    int peak = 0;
    bool negative = false;
    bool unbalanced = false;
    std::map<std::string, int> picked;
    std::map<std::string, int> dropped;
};

ReplayResult ReplayRoute(const MapLogistics& o) {
    ReplayResult r;
    std::map<std::string, int> carried;
    int occupied = 0;
    for (const RouteStop& st : o.route.stops) {
        for (const RouteStopItem& it : st.items) {
            if (it.cargoId.empty() || it.count <= 0) continue;
            const int slots = std::max(0, it.slots);
            if (st.kind == RouteStopKind::Pickup) {
                occupied += slots;
                carried[it.cargoId] += it.count;
                r.picked[it.cargoId] += it.count;
            } else if (st.kind == RouteStopKind::Dropoff) {
                occupied -= slots;
                carried[it.cargoId] -= it.count;
                r.dropped[it.cargoId] += it.count;
                if (carried[it.cargoId] < 0) r.negative = true;
            }
        }
        if (occupied < 0) r.negative = true;
        r.peak = std::max(r.peak, occupied);
    }
    for (const auto& [cid, qty] : carried) {
        if (qty != 0) r.unbalanced = true;
    }
    return r;
}

ReplayResult ReplayCampaign(const MapLogistics& o) {
    ReplayResult r;
    for (const HorizonTrip& t : o.campaign.trips) {
        std::map<std::string, int> carried;
        int occupied = 0;
        for (const HorizonTripStop& st : t.stops) {
            for (const HorizonTripItem& it : st.items) {
                if (it.cargoId.empty() || it.count <= 0) continue;
                const int slots = std::max(0, it.slots);
                if (st.kind == RouteStopKind::Pickup) {
                    occupied += slots;
                    carried[it.cargoId] += it.count;
                    r.picked[it.cargoId] += it.count;
                } else if (st.kind == RouteStopKind::Dropoff) {
                    occupied -= slots;
                    carried[it.cargoId] -= it.count;
                    r.dropped[it.cargoId] += it.count;
                    if (carried[it.cargoId] < 0) r.negative = true;
                }
            }
            if (occupied < 0) r.negative = true;
            r.peak = std::max(r.peak, occupied);
        }
        for (const auto& [cid, qty] : carried) {
            (void)cid;
            if (qty != 0) r.unbalanced = true;
        }
    }
    return r;
}

MapLogistics BuildH3Case(StringTable& st, int cap, int planks, int beams, bool autoBundle,
                         bool metalAtNorth, MapLogistics* out = nullptr) {
    H3Fixture fx(st, cap, planks, beams, autoBundle, metalAtNorth);
    MapLogistics o = fx.Build();
    if (out) *out = o;
    return o;
}

void CheckFirstTripMatchesRoute(const MapLogistics& o, int cap, bool allowOverpack,
                                const std::string& name) {
    Check(o.campaign.valid && !o.campaign.trips.empty(), name, "campaign has no trips");
    if (!o.campaign.valid || o.campaign.trips.empty()) return;
    const HorizonTrip& first = o.campaign.trips.front();

    std::map<std::string, int> tripByCargo;
    for (const HorizonTripItem& it : first.load) tripByCargo[it.cargoId] += it.count;
    std::map<std::string, int> planByCargo;
    for (const LoadPlanItem& li : o.loadPlan.items) planByCargo[li.cargoId] += li.take;
    Check(o.loadPlan.valid, name, "loadPlan invalid");
    Check(planByCargo == tripByCargo, name,
          "loadPlan manifest differs from campaign.trips[0]");
    Check(o.loadPlan.units == first.loadUnits, name,
          "loadPlan.units=" + std::to_string(o.loadPlan.units) +
              " firstTrip.loadUnits=" + std::to_string(first.loadUnits));
    Check(o.loadPlan.slots == first.loadSlots, name,
          "loadPlan.slots=" + std::to_string(o.loadPlan.slots) +
              " firstTrip.loadSlots=" + std::to_string(first.loadSlots));

    const ReplayResult rr = ReplayRoute(o);
    Check(!rr.negative, name, "route replay went negative");
    Check(!rr.unbalanced, name, "route replay has unaccounted cargo");
    if (!allowOverpack) {
        Check(rr.peak <= cap, name,
              "replay peak=" + std::to_string(rr.peak) + " cap=" + std::to_string(cap));
    }
    Check(o.route.peakSlots == rr.peak, name,
          "route.peakSlots=" + std::to_string(o.route.peakSlots) +
              " replay=" + std::to_string(rr.peak));
    Check(rr.picked == tripByCargo, name,
          "route pickup manifest differs from campaign.trips[0]");
    Check(rr.dropped == tripByCargo, name,
          "route drop manifest differs from first trip load");
    Check(o.route.stops.size() == first.stops.size(), name,
          "route stop count=" + std::to_string(o.route.stops.size()) +
              " firstTrip=" + std::to_string(first.stops.size()));
}

void TestRouteProjection(StringTable& st) {
    // The 252-case grid's failing shape: 6 slots, 4 planks + 3 beams at one hub.
    {
        const std::string name = "route_projection.never_exceeds_capacity_when_overpack_disabled";
        for (bool autoBundle : {false, true}) {
            for (auto [cap, planks, beams] :
                 std::vector<std::tuple<int, int, int>>{{6, 4, 3}, {6, 4, 4}, {8, 4, 5},
                                                        {6, 5, 3}}) {
                MapLogistics o =
                    BuildH3Case(st, cap, planks, beams, autoBundle, true);
                const std::string tag = name + " cap=" + std::to_string(cap) +
                                        " planks=" + std::to_string(planks) +
                                        " beams=" + std::to_string(beams) +
                                        " auto=" + (autoBundle ? "1" : "0");
                CheckFirstTripMatchesRoute(o, cap, false, tag);
            }
        }
    }

    // Two runs from the same hub must not collapse into one pickup stop.
    {
        const std::string name = "route_projection.same_hub_trips_stay_separate";
        MapLogistics o = BuildH3Case(st, 6, 4, 4, true, true);
        Check(o.campaign.trips.size() >= 2, name, "expected multiple trips");
        CheckFirstTripMatchesRoute(o, 6, false, name);
        for (const RouteStop& s : o.route.stops) {
            if (s.kind == RouteStopKind::Pickup) {
                Check(s.deltaSlots <= 6, name,
                      "pickup deltaSlots=" + std::to_string(s.deltaSlots));
            }
        }
    }

    // Two runs at different hubs: only the first trip's pickup appears in the route.
    {
        const std::string name = "route_projection.second_trip_not_merged_into_first";
        MapLogistics o = BuildH3Case(st, 4, 2, 2, true, false);
        Check(o.campaign.trips.size() >= 2, name, "expected multiple trips");
        CheckFirstTripMatchesRoute(o, 4, false, name);
        const HorizonTrip& first = o.campaign.trips.front();
        bool firstHasSouth = false, firstHasNorth = false;
        for (const HorizonTripStop& s : first.stops) {
            if (s.kind == RouteStopKind::Pickup && s.zoneId == "H3_SOUTH") firstHasSouth = true;
            if (s.kind == RouteStopKind::Pickup && s.zoneId == "H3_NORTH") firstHasNorth = true;
        }
        if (firstHasSouth && !firstHasNorth) {
            for (const RouteStop& s : o.route.stops) {
                Check(!(s.kind == RouteStopKind::Pickup && s.zoneId == "H3_NORTH"), name,
                      "second trip's pickup merged into first route");
            }
        }
    }
}

void TestMissionProjection(StringTable& st) {
    {
        const std::string name = "mission.first_trip_projected_to_route_and_loadplan";
        M3Fixture fx(st);
        MapLogistics o = fx.Build();
        Check(o.campaign.valid && !o.campaign.trips.empty(), name, "campaign has no trips");
        if (!o.campaign.valid || o.campaign.trips.empty()) return;
        const HorizonTrip& first = o.campaign.trips.front();
        Check(!o.route.stops.empty(), name, "route.stops empty in Mission mode");
        Check(o.loadPlan.valid, name, "loadPlan invalid in Mission mode");
        Check(o.loadPlan.units == first.loadUnits, name,
              "loadPlan.units=" + std::to_string(o.loadPlan.units) +
                  " first=" + std::to_string(first.loadUnits));
        Check(o.loadPlan.slots == first.loadSlots, name,
              "loadPlan.slots=" + std::to_string(o.loadPlan.slots) +
                  " first=" + std::to_string(first.loadSlots));
        Check(o.route.stops.size() == first.stops.size(), name,
              "route stops=" + std::to_string(o.route.stops.size()) +
                  " firstTrip stops=" + std::to_string(first.stops.size()));
        for (size_t i = 0; i < std::min(o.route.stops.size(), first.stops.size()); ++i) {
            Check(o.route.stops[i].kind == first.stops[i].kind && 
                      o.route.stops[i].zoneId == first.stops[i].zoneId,
                  name, "stop " + std::to_string(i) + " differs from first trip");
        }
        const ReplayResult rr = ReplayRoute(o);
        Check(!rr.negative && !rr.unbalanced, name, "mission route replay invalid");
        Check(rr.peak <= 4, name, "mission route peak=" + std::to_string(rr.peak));
        std::map<std::string, int> tripByCargo;
        for (const HorizonTripItem& it : first.load) tripByCargo[it.cargoId] += it.count;
        std::map<std::string, int> planByCargo;
        for (const LoadPlanItem& li : o.loadPlan.items) planByCargo[li.cargoId] += li.take;
        Check(planByCargo == tripByCargo, name, "mission loadPlan differs from first trip");
        Check(rr.picked == tripByCargo, name, "mission route pickups differ from first trip");

        bool sawAccept = false, sawPickup = false, sawDrop = false;
        for (const RouteStop& s : o.route.stops) {
            if (s.kind == RouteStopKind::Accept && s.zoneId == "M3_GIVER") sawAccept = true;
            if (s.kind == RouteStopKind::Pickup && s.zoneId == "M3_SOURCE") sawPickup = true;
            if (s.kind == RouteStopKind::Dropoff && s.zoneId == "M3_DROP") sawDrop = true;
        }
        Check(sawAccept && sawPickup && sawDrop, name,
              "expected accept -> pickup -> dropoff in mission route");
    }

    // Mission stage with visits/actions: projected stops keep Visit kind and zones.
    {
        const std::string name = "mission.first_trip_visit_stops_annotated";
        M3Fixture fx(st);
        fx.level.quests[0].stages[0].visits.push_back(StageZoneRef{fx.level.id, "M3_VISIT"});
        fx.level.quests[0].stages[0].actions.push_back(StageZoneRef{fx.level.id, "M3_ACTION"});
        MapLogistics o = fx.Build();
        Check(!o.route.stops.empty(), name, "route.stops empty");
        bool sawVisit = false, sawAction = false;
        for (const RouteStop& s : o.route.stops) {
            if (s.kind == RouteStopKind::Visit && s.zoneId == "M3_VISIT") sawVisit = true;
            if (s.kind == RouteStopKind::Visit && s.zoneId == "M3_ACTION") sawAction = true;
        }
        Check(sawVisit && sawAction, name, "visit/action stops not projected as Visit");
    }

    // Mission stage requiring a crafted item: the craft pickup stop is annotated.
    {
        const std::string name = "mission.first_trip_craft_stop_annotated";
        M3Fixture fx(st);
        fx.level.quests[0].stages[0].deliveries = {
            {fx.level.id, "M3_DROP", "CargoMetalPlanks", 1}};
        MapLogistics o = fx.Build();
        bool sawCraft = false;
        for (const RouteStop& s : o.route.stops) {
            if (s.zoneId == "M3_FACTORY" && s.isCraft) {
                sawCraft = true;
                Check(s.headline.find("CRAFT") != std::string::npos, name,
                      "craft stop headline='" + s.headline + "'");
            }
        }
        Check(sawCraft, name, "craft stop missing from projected mission route");
    }
}

int PickupCountFor(const MapLogistics& o, const std::string& zoneId,
                   const std::string& cargoId) {
    int total = 0;
    for (const HorizonTrip& t : o.campaign.trips) {
        for (const HorizonTripStop& st : t.stops) {
            if (st.kind != RouteStopKind::Pickup || st.zoneId != zoneId) continue;
            for (const HorizonTripItem& it : st.items) {
                if (it.cargoId == cargoId) total += it.count;
            }
        }
    }
    return total;
}

int DropCountFor(const MapLogistics& o, const std::string& zoneId,
                 const std::string& cargoId) {
    int total = 0;
    for (const HorizonTrip& t : o.campaign.trips) {
        for (const HorizonTripStop& st : t.stops) {
            if (st.kind != RouteStopKind::Dropoff || st.zoneId != zoneId) continue;
            for (const HorizonTripItem& it : st.items) {
                if (it.cargoId == cargoId) total += it.count;
            }
        }
    }
    return total;
}

bool HasStopZone(const MapLogistics& o, const std::string& zoneId) {
    for (const HorizonTrip& t : o.campaign.trips) {
        for (const HorizonTripStop& st : t.stops) {
            if (st.zoneId == zoneId) return true;
        }
    }
    return false;
}

bool HasShortfall(const MapLogistics& o, const std::string& questId,
                  const std::string& cargoId, int missing) {
    for (const CampaignShortfall& sf : o.campaign.shortfalls) {
        if ((!questId.empty() && sf.questId != questId) ||
            (!cargoId.empty() && sf.cargoId != cargoId)) {
            continue;
        }
        if (sf.missingUnits == missing && !sf.reason.empty()) return true;
    }
    return false;
}

bool HasStopKindZone(const MapLogistics& o, RouteStopKind kind,
                     const std::string& zoneId) {
    for (const HorizonTrip& t : o.campaign.trips) {
        for (const HorizonTripStop& st : t.stops) {
            if (st.kind == kind && st.zoneId == zoneId) return true;
        }
    }
    return false;
}

void TestMissionStateMachine(StringTable& st) {
    // No concrete source: no progress trip for the unlock, no fake unlock downstream.
    {
        const std::string name = "mission.missing_supply_blocks_dependents";
        M3Fixture fx(st);
        for (Zone& z : fx.level.zones) {
            if (z.name == "M3_SOURCE") z.loads.clear();
        }
        const MapLogistics o = fx.Build();
        Check(!HasStopZone(o, "M3_UNLOCK_SOURCE"), name, "downstream picked without unlock");
        Check(!HasStopZone(o, "S3_DROP"), name, "downstream delivered without unlock");
        Check(!HasStopZone(o, "M3_FACTORY"), name, "downstream crafted without unlock");
        Check(PickupCountFor(o, "M3_SOURCE", "CargoConcreteBlocks") == 0, name,
              "pickup without source stock");
        Check(!o.campaign.coverageComplete, name, "coverageComplete should be false");
        Check(HasShortfall(o, "M3_Q_UNLOCK", "CargoConcreteBlocks", 1), name,
              "missing concrete shortfall not recorded");
    }

    // Requirement 3, warehouse stock 1: partial delivery must not unlock the target.
    {
        const std::string name = "mission.partial_supply_does_not_unlock";
        M3Fixture fx(st);
        fx.level.quests[0].stages[0].deliveries[0].count = 3;
        for (Zone& z : fx.level.zones) {
            if (z.name == "M3_SOURCE") z.loads = {{"CargoConcreteBlocks", 1}};
        }
        const MapLogistics o = fx.Build();
        Check(PickupCountFor(o, "M3_SOURCE", "CargoConcreteBlocks") == 1, name,
              "should deliver only available 1 concrete");
        Check(DropCountFor(o, "M3_DROP", "CargoConcreteBlocks") == 1, name,
              "should drop only available 1 concrete");
        Check(!HasStopZone(o, "M3_UNLOCK_SOURCE"), name, "target picked after partial unlock");
        Check(!HasStopZone(o, "S3_DROP"), name, "target delivered after partial unlock");
        Check(!HasStopZone(o, "M3_FACTORY"), name, "craft after partial unlock");
        Check(!o.campaign.coverageComplete, name, "coverageComplete should be false");
        Check(HasShortfall(o, "M3_Q_UNLOCK", "CargoConcreteBlocks", 2), name,
              "partial concrete shortfall should report 2 missing");
    }

    // Demand 7 with capacity 4: split across trips, each within capacity, then unlock.
    {
        const std::string name = "mission.capacity_splits_stage_delivery";
        M3Fixture fx(st);
        fx.level.quests[0].stages[0].deliveries[0].count = 7;
        const MapLogistics o = fx.Build();
        for (const HorizonTrip& t : o.campaign.trips) {
            Check(t.loadSlots <= 4, name,
                  "trip loadSlots=" + std::to_string(t.loadSlots));
        }
        Check(PickupCountFor(o, "M3_SOURCE", "CargoConcreteBlocks") == 7, name,
              "delivered concrete count");
        Check(DropCountFor(o, "M3_DROP", "CargoConcreteBlocks") == 7, name,
              "dropped concrete count");
        int unlockTrips = 0;
        for (const HorizonTrip& t : o.campaign.trips) {
            for (const HorizonTripStop& s : t.stops) {
                for (const HorizonTripItem& it : s.items) {
                    if (it.questId == "M3_Q_UNLOCK") ++unlockTrips;
                }
            }
        }
        Check(unlockTrips >= 4, name, "expected accept + two concrete legs");
        Check(HasStopZone(o, "M3_UNLOCK_SOURCE"), name, "target not planned after exact 7/7");
        Check(o.campaign.coverageComplete, name, "exact demand should cover completely");
        Check(!o.campaign.truncated, name, "unexpected truncation");
    }

    // Completed visit on the active objective must be omitted; outstanding action stays.
    {
        const std::string name = "mission.completed_visit_not_replanned";
        M3Fixture fx(st);
        fx.save.finished.insert("M3_Q_UNLOCK");
        ObjectiveState obj;
        obj.id = "M3_Q_TARGET";
        obj.map = fx.level.id;
        obj.stageIndex = 1;
        obj.zones = {"M3_DROP"};
        obj.cargos.push_back(CargoNeed{fx.level.id, "M3_DROP", "CargoMetalPlanks", 0, 1, 0});
        obj.visits.push_back(VisitNeed{fx.level.id, "M3_VISIT", true});
        fx.save.active = {obj};
        const MapLogistics o = fx.Build();
        Check(!HasStopKindZone(o, RouteStopKind::Visit, "M3_VISIT"), name,
              "visited zone replanned");
        Check(HasStopKindZone(o, RouteStopKind::Visit, "M3_ACTION"), name,
              "unvisited action missing");
    }

    // Carried concrete satisfies the unlock: no duplicate pickup, still delivers it.
    {
        const std::string name = "mission.carried_cargo_consumed_once";
        M3Fixture fx(st);
        fx.save.carriedCargos["CargoConcreteBlocks"] =
            CarriedCargo{"CargoConcreteBlocks", 1, 0, 0.0f};
        fx.save.totalCarriedUnits = 1;
        const MapLogistics o = fx.Build();
        Check(PickupCountFor(o, "M3_SOURCE", "CargoConcreteBlocks") == 0, name,
              "carried concrete still picked up");
        Check(DropCountFor(o, "M3_DROP", "CargoConcreteBlocks") == 1, name,
              "carried concrete not delivered");
        Check(HasStopZone(o, "M3_UNLOCK_SOURCE"), name,
              "unlock did not complete from carried concrete");
    }

    // Requirement 3 with 1 carried: pickup reduces 3 -> 2, delivery stays 3.
    {
        const std::string name = "mission.carried_reduces_pickup";
        M3Fixture fx(st);
        fx.level.quests[0].stages[0].deliveries[0].count = 3;
        fx.save.carriedCargos["CargoConcreteBlocks"] =
            CarriedCargo{"CargoConcreteBlocks", 1, 0, 0.0f};
        fx.save.totalCarriedUnits = 1;
        const MapLogistics o = fx.Build();
        Check(PickupCountFor(o, "M3_SOURCE", "CargoConcreteBlocks") == 2, name,
              "expected pickup 2");
        Check(DropCountFor(o, "M3_DROP", "CargoConcreteBlocks") == 3, name,
              "expected delivered 3");
        for (const HorizonTrip& t : o.campaign.trips) {
            Check(t.loadSlots <= 4, name,
                  "trip loadSlots=" + std::to_string(t.loadSlots));
        }
    }

    // Multi-delivery stage with one missing type: deliver what exists, stop, no unlock.
    {
        const std::string name = "mission.multi_delivery_partial_missing_type";
        M3Fixture fx(st);
        fx.level.quests[0].stages[0].deliveries = {
            {fx.level.id, "M3_DROP", "CargoConcreteBlocks", 1},
            {fx.level.id, "M3_DROP", "CargoBricks", 1},
        };
        const MapLogistics o = fx.Build();
        Check(PickupCountFor(o, "M3_SOURCE", "CargoConcreteBlocks") == 1, name,
              "available cargo should still be planned");
        Check(!HasStopZone(o, "M3_UNLOCK_SOURCE"), name,
              "missing cargo still unlocked target");
        Check(!HasStopZone(o, "S3_DROP"), name,
              "downstream target planned despite missing stage cargo");
        Check(!o.campaign.coverageComplete, name, "coverageComplete should be false");
        Check(HasShortfall(o, "M3_Q_UNLOCK", "CargoBricks", 1), name,
              "missing Bricks shortfall not recorded");
    }

    // Crafted stage with missing raw input: never plan the craft without its inputs.
    {
        const std::string name = "mission.craft_without_inputs_not_planned";
        M3Fixture fx(st);
        for (Zone& z : fx.level.zones) {
            if (z.name == "M3_RAW") z.loads.clear();
        }
        const MapLogistics o = fx.Build();
        Check(!HasStopZone(o, "M3_FACTORY"), name, "craft planned without raw inputs");
        Check(DropCountFor(o, "M3_DROP", "CargoMetalPlanks") == 0, name,
              "crafted planks delivered without inputs");
        Check(!o.campaign.coverageComplete, name, "coverageComplete should be false");
        Check(HasShortfall(o, "M3_Q_TARGET", "CargoMetalPlanks", 1), name,
              "missing crafted cargo shortfall not recorded");
    }
    {
        const std::string name = "mission.partial_craft_inputs_not_left_on_route";
        M3Fixture fx(st);
        for (Zone& z : fx.level.zones) {
            if (z.name == "M3_RAW") z.loads = {{"CargoWoodenPlanks", 1}};
        }
        const MapLogistics o = fx.Build();
        Check(!HasStopZone(o, "M3_RAW"), name,
              "partial craft inputs left on route without crafting");
        Check(!HasStopZone(o, "M3_FACTORY"), name,
              "craft planned with only 1 of 2 raw inputs");
        Check(DropCountFor(o, "M3_DROP", "CargoMetalPlanks") == 0, name,
              "crafted planks delivered without full inputs");
    }

    // Partial visits: the visited one is skipped, the outstanding action is planned.
    {
        const std::string name = "mission.partial_visits_only_unvisited";
        M3Fixture fx(st);
        fx.level.quests[0].stages[0].visits.push_back(
            StageZoneRef{fx.level.id, "M3_VISIT"});
        fx.level.quests[0].stages[0].actions.push_back(
            StageZoneRef{fx.level.id, "M3_ACTION"});
        ObjectiveState obj;
        obj.id = "M3_Q_UNLOCK";
        obj.map = fx.level.id;
        obj.stageIndex = 0;
        obj.zones = {"M3_DROP"};
        obj.cargos.push_back(CargoNeed{fx.level.id, "M3_DROP", "CargoConcreteBlocks", 0, 1, 0});
        obj.visits.push_back(VisitNeed{fx.level.id, "M3_VISIT", true});
        fx.save.active = {obj};
        const MapLogistics o = fx.Build();
        bool unlockSawVisit = false, unlockSawAction = false;
        for (const HorizonTrip& t : o.campaign.trips) {
            if (t.summary.find("Unlock Bricks") == std::string::npos) continue;
            for (const HorizonTripStop& s : t.stops) {
                if (s.kind != RouteStopKind::Visit) continue;
                if (s.zoneId == "M3_VISIT") unlockSawVisit = true;
                if (s.zoneId == "M3_ACTION") unlockSawAction = true;
            }
        }
        Check(!unlockSawVisit, name, "completed visit still planned");
        Check(unlockSawAction, name, "unvisited action planned");
    }

    // Exact completion unlocks dependents, and a replan from the real post-unlock state
    // starts at the target without replaying the finished unlock quest.
    {
        const std::string name = "mission.exact_completion_unlocks_and_replans";
        M3Fixture fx(st);
        const MapLogistics o = fx.Build();
        Check(HasStopZone(o, "M3_UNLOCK_SOURCE"), name, "target not unlocked on exact 1/1");
        Check(DropCountFor(o, "S3_DROP", "CargoBricks") == 1, name,
              "target bricks not planned");
        Check(DropCountFor(o, "M3_DROP", "CargoMetalPlanks") == 1, name,
              "target crafted stage not planned");

        M3Fixture after(st);
        after.save.finished.insert("M3_Q_UNLOCK");
        ObjectiveState obj;
        obj.id = "M3_Q_TARGET";
        obj.map = after.level.id;
        obj.stageIndex = 0;
        obj.zones = {"S3_DROP"};
        obj.cargos.push_back(CargoNeed{after.sibling.id, "S3_DROP", "CargoBricks", 0, 1, 0});
        after.save.active = {obj};
        const MapLogistics replan = after.Build();
        Check(!HasStopZone(replan, "M3_SOURCE"), name,
              "finished unlock concrete replanned after completion");
        Check(PickupCountFor(replan, "M3_UNLOCK_SOURCE", "CargoBricks") == 1, name,
              "target bricks not picked from unlocked source");
        Check(DropCountFor(replan, "S3_DROP", "CargoBricks") == 1, name,
              "target bricks not dropped");
    }

    // Carried bricks for the active target: use onboarding instead of picking more.
    {
        const std::string name = "mission.active_target_carried_bricks";
        M3Fixture fx(st);
        fx.save.finished.insert("M3_Q_UNLOCK");
        ObjectiveState obj;
        obj.id = "M3_Q_TARGET";
        obj.map = fx.level.id;
        obj.stageIndex = 0;
        obj.zones = {"S3_DROP"};
        obj.cargos.push_back(CargoNeed{fx.sibling.id, "S3_DROP", "CargoBricks", 0, 1, 0});
        fx.save.active = {obj};
        fx.save.carriedCargos["CargoBricks"] = CarriedCargo{"CargoBricks", 1, 0, 0.0f};
        fx.save.totalCarriedUnits = 1;
        const MapLogistics o = fx.Build();
        Check(PickupCountFor(o, "M3_UNLOCK_SOURCE", "CargoBricks") == 0, name,
              "carried bricks still had a pickup");
        Check(DropCountFor(o, "S3_DROP", "CargoBricks") == 1, name,
              "carried bricks not delivered");
    }

    // Step order and locked gating: prerequisites precede target, target never starts early.
    {
        const std::string name = "mission.step_order_and_locked_gating";
        M3Fixture fx(st);
        const MapLogistics o = fx.Build();
        int firstUnlockStop = -1, firstTargetStop = -1, stopSeq = 0;
        bool targetBeforeUnlockComplete = false;
        bool unlockDone = false;
        for (const HorizonTrip& t : o.campaign.trips) {
            for (const HorizonTripStop& s : t.stops) {
                for (const HorizonTripItem& it : s.items) {
                    if (it.questId == "M3_Q_UNLOCK" && firstUnlockStop < 0) {
                        firstUnlockStop = stopSeq;
                    }
                    if (it.questId == "M3_Q_TARGET") {
                        if (firstTargetStop < 0) firstTargetStop = stopSeq;
                        if (!unlockDone) targetBeforeUnlockComplete = true;
                    }
                }
                ++stopSeq;
            }
            for (const HorizonTripStop& s : t.stops) {
                if (s.kind == RouteStopKind::Dropoff && s.zoneId == "M3_DROP") {
                    unlockDone = true;
                }
            }
        }
        Check(firstUnlockStop >= 0, name, "unlock work missing");
        Check(firstTargetStop > firstUnlockStop, name, "target planned before unlock");
        Check(!targetBeforeUnlockComplete, name, "target started before unlock completed");
    }
}

void TestHaulCoverage(StringTable& st) {
    // Tracked quest whose cargo is already onboard must not duplicate the forecast need.
    {
        const std::string name = "haul.carried_onboard_does_not_duplicate_plan";
        H3Fixture fx(st, 6, 2, 2, false, true);
        fx.save.tracked = "H3_Q_PLANKS";
        fx.save.trackedMap = fx.level.id;
        fx.save.carriedCargos["CargoWoodenPlanks"] =
            CarriedCargo{"CargoWoodenPlanks", 2, 0, 0.0f};
        fx.save.totalCarriedUnits = 2;
        const MapLogistics o = fx.Build();
        Check(PickupCountFor(o, "H3_NORTH", "CargoWoodenPlanks") == 0, name,
              "carried tracked planks planned a duplicate pickup");
        int plankNeeds = 0;
        for (const HorizonQuestForecast& q : o.campaign.quests) {
            for (const HorizonCargoNeed& n : q.cargoNeeds) {
                if (n.cargoId == "CargoWoodenPlanks") ++plankNeeds;
            }
        }
        Check(plankNeeds == 1, name,
              "planks needs=" + std::to_string(plankNeeds) + " expected 1");
    }

    // More than 96 runs must not be silently truncated.
    {
        const std::string name = "haul.coverage_over_96_runs";
        const int demand = 200;
        H3Fixture fx(st, 2, demand, 0, false, true);
        const MapLogistics o = fx.Build();
        Check(o.campaign.trips.size() >= 100, name,
              "trips=" + std::to_string(o.campaign.trips.size()));
        int planned = 0;
        for (const HorizonTrip& t : o.campaign.trips) {
            Check(t.loadSlots <= 2, name, "trip loadSlots=" + std::to_string(t.loadSlots));
            for (const HorizonTripItem& it : t.load) {
                if (it.cargoId == "CargoWoodenPlanks") planned += it.count;
            }
        }
        Check(planned == demand, name,
              "planned=" + std::to_string(planned) + " demand=" + std::to_string(demand));
        Check(o.campaign.coverageComplete, name, "coverageComplete should be true");
        Check(!o.campaign.truncated, name, "should not be truncated");
        Check(o.campaign.unservedCargoUnits == 0, name,
              "unserved=" + std::to_string(o.campaign.unservedCargoUnits));
    }

    // Missing stock in Haul records unserved cargo instead of presenting a complete plan.
    {
        const std::string name = "haul.missing_stock_reports_unserved";
        H3Fixture fx(st, 2, 4, 0, false, true);
        for (Zone& z : fx.level.zones) {
            if (z.name == "H3_NORTH") z.loads = {{"CargoWoodenPlanks", 2}};
        }
        const MapLogistics o = fx.Build();
        Check(PickupCountFor(o, "H3_NORTH", "CargoWoodenPlanks") == 2, name,
              "should only pick available stock");
        Check(!o.campaign.coverageComplete, name, "coverageComplete should be false");
        Check(o.campaign.unservedCargoUnits == 2, name,
              "unserved=" + std::to_string(o.campaign.unservedCargoUnits));
        Check(HasShortfall(o, "H3_Q_PLANKS", "CargoWoodenPlanks", 2), name,
              "unserved planks shortfall not recorded");
    }
}

StagedCargoEvidence ConfirmedEvidence(const std::string& mapId, const std::string& locationId,
                                      const std::string& cargoId, int quantity,
                                      uint64_t revision) {
    StagedCargoEvidence ev;
    ev.mapId = mapId;
    ev.locationId = locationId;
    ev.cargoId = cargoId;
    ev.quantity = quantity;
    ev.observed = true;
    ev.userConfirmed = true;
    ev.recoverable = true;
    ev.reachable = true;
    ev.unloadReloadFeasible = true;
    ev.evidenceRevision = revision;
    return ev;
}

LevelInfo StagingLevel() {
    LevelInfo lvl;
    lvl.id = "level_invariant_stage";
    lvl.loaded = true;
    lvl.zones = {
        MkZone("ST_HUB", "Staging Warehouse", 0.0f, 0.0f, {"pickup"},
               {{"CargoWoodenPlanks", -1}, {"CargoBricks", -1}}),
        MkZone("ST_STAGE", "Staging Spot", 150.0f, 0.0f, {"dropoff"}),
        MkZone("ST_DROP", "Build Site", 300.0f, 0.0f, {"dropoff"}),
    };
    for (size_t i = 0; i < lvl.zones.size(); ++i) {
        lvl.zoneIndex[lvl.zones[i].name] = i;
    }
    Quest q;
    q.id = "ST_Q_ACTIVE";
    q.name = "Staged Delivery";
    q.kind = "task";
    QuestStage s0;
    s0.deliveries = {{lvl.id, "ST_DROP", "CargoWoodenPlanks", 2}};
    q.stages = {s0};
    lvl.quests = {q};
    lvl.questIndex.clear();
    lvl.questIndex[q.id] = 0;
    return lvl;
}

void TestStagingEvidence(StringTable& st) {
    const LevelInfo lvl = StagingLevel();

    // Contradictory same-revision observations must never splice feasibility flags.
    {
        const std::string name = "staging.contradictory_evidence_is_unknown";
        SaveState sv;
        sv.valid = true;
        sv.revision = 7000;
        sv.lastLevel = lvl.id;
        StagedCargoEvidence a =
            ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2, sv.revision);
        StagedCargoEvidence b = a;
        a.unloadReloadFeasible = false;
        b.reachable = false;
        b.unloadReloadFeasible = true;
        sv.stagedCargoEvidence = {a, b};
        std::vector<StagedCargoRecord> recs = ReconcileStagedCargo(sv, lvl, st);
        Check(recs.size() == 1, name, "expected one merged record");
        if (!recs.empty()) {
            Check(!recs[0].Usable(), name, "contradictory record became usable");
            Check(recs[0].Available() == 0, name, "contradictory record offered stock");
            Check(!ReserveStagedCargo(recs, lvl.id, "ST_STAGE", "CargoWoodenPlanks", 1),
                  name, "contradictory record was reserved");
        }
    }

    // Unrelated save revision changes must not stale user-confirmed evidence; cleared does.
    {
        const std::string name = "staging.confirmed_survives_unrelated_save_revision";
        SaveState sv;
        sv.valid = true;
        sv.revision = 7001;
        sv.lastLevel = lvl.id;
        sv.stagedCargoEvidence = {
            ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2, 7000)};
        std::vector<StagedCargoRecord> recs = ReconcileStagedCargo(sv, lvl, st);
        Check(recs.size() == 1, name, "expected one record");
        if (!recs.empty()) {
            Check(!recs[0].stale, name, "confirmed evidence staled on unrelated save");
            Check(recs[0].Usable(), name, "confirmed evidence not usable after unrelated save");
            Check(recs[0].Available() == 2, name, "confirmed stock unavailable");
        }
        sv.stagedCargoEvidence[0].cleared = true;
        recs = ReconcileStagedCargo(sv, lvl, st);
        Check(recs.size() == 1 && recs[0].stale, name,
              "cleared evidence did not stale");
        Check(recs.empty() || recs[0].Available() == 0, name,
              "cleared evidence still offered stock");

        // Unconfirmed observed evidence still ages out with a new save revision.
        StagedCargoEvidence obs =
            ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2, 7000);
        obs.userConfirmed = false;
        sv.stagedCargoEvidence = {obs};
        recs = ReconcileStagedCargo(sv, lvl, st);
        Check(recs.size() == 1 && recs[0].stale, name,
              "unconfirmed stale observation should age out");
    }

    // Confirmed evidence must still require every feasibility flag from one record.
    {
        const std::string name = "staging.unavailable_unrecoverable_never_used";
        SaveState sv;
        sv.valid = true;
        sv.revision = 7002;
        sv.lastLevel = lvl.id;
        StagedCargoEvidence ev =
            ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2, sv.revision);
        ev.reachable = false;
        sv.stagedCargoEvidence = {ev};
        auto recs = ReconcileStagedCargo(sv, lvl, st);
        Check(recs.size() == 1 && !recs[0].Usable(), name,
              "unreachable staged stock usable");
        ev = ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2, sv.revision);
        ev.unloadReloadFeasible = false;
        sv.stagedCargoEvidence = {ev};
        recs = ReconcileStagedCargo(sv, lvl, st);
        Check(recs.size() == 1 && !recs[0].Usable(), name,
              "infeasible unload/reload staged stock usable");
    }

    // Distinct lots at the same place/cargo must not OR their flags or max quantities.
    {
        const std::string name = "staging.distinct_lots_never_spliced";
        SaveState sv;
        sv.valid = true;
        sv.revision = 7003;
        sv.lastLevel = lvl.id;
        StagedCargoEvidence good =
            ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 1, sv.revision);
        good.lotId = "LOT_GOOD";
        StagedCargoEvidence bad = good;
        bad.lotId = "LOT_BAD";
        bad.quantity = 5;
        bad.reachable = false;
        sv.stagedCargoEvidence = {good, bad};
        auto recs = ReconcileStagedCargo(sv, lvl, st);
        Check(recs.size() == 2, name,
              "distinct lots merged, records=" + std::to_string(recs.size()));
        int usableUnits = 0;
        for (const StagedCargoRecord& r : recs) usableUnits += r.Available();
        Check(usableUnits == 1, name,
              "distinct lots spliced/maxed, usable=" + std::to_string(usableUnits));
        Check(!ReserveStagedCargo(recs, lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2), name,
              "reserved across unusable lot");
        Check(ReserveStagedCargo(recs, lvl.id, "ST_STAGE", "CargoWoodenPlanks", 1), name,
              "usable lot could not be reserved");

        StagedCargoEvidence good2 = good;
        good2.lotId = "LOT_GOOD2";
        bad.reachable = true;
        bad.quantity = 1;
        sv.stagedCargoEvidence = {good, good2};
        recs = ReconcileStagedCargo(sv, lvl, st);
        ReleaseStagedReservations(recs);
        Check(ReserveStagedCargo(recs, lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2), name,
              "reserve across two usable lots failed");
        int reservedTotal = 0;
        for (const StagedCargoRecord& r : recs) reservedTotal += r.reserved;
        Check(reservedTotal == 2, name,
              "reserved total=" + std::to_string(reservedTotal));
    }

    // Evidence ingestion/retrieval pure contracts: stable lot, explicit invalidation,
    // packed cargo sync after retrieval.
    {
        const std::string name = "staging.evidence_ingestion_and_retrieval_sync";
        std::vector<StagedCargoEvidence> evs;
        StagedCargoEvidence incoming =
            ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2, 7010);
        incoming.lotId = "LOT_A";
        Check(UpsertStagedCargoEvidence(evs, incoming), name, "initial upsert failed");
        Check(evs.size() == 1 && evs[0].lotId == "LOT_A", name,
              "stable lot identity not stored");
        StagedCargoEvidence confirmed = incoming;
        confirmed.userConfirmed = true;
        confirmed.evidenceRevision = 7011;
        Check(UpsertStagedCargoEvidence(evs, confirmed), name, "confirmation upsert failed");
        Check(evs.size() == 1, name, "same lot upsert duplicated record");
        // Same lot moves to a different location/cargo: old record must be explicitly cleared.
        StagedCargoEvidence moved = confirmed;
        moved.locationId = "ST_DROP";
        moved.cargoId = "CargoBricks";
        moved.quantity = 1;
        moved.evidenceRevision = 7012;
        Check(UpsertStagedCargoEvidence(evs, moved), name, "move upsert failed");
        Check(evs.size() == 2, name, "moved lot did not retain cleared old record");
        bool oldCleared = false;
        for (const StagedCargoEvidence& e : evs) {
            if (e.locationId == "ST_STAGE" && e.cleared) oldCleared = true;
        }
        Check(oldCleared, name, "old lot location not explicitly invalidated");

        std::unordered_map<std::string, CarriedCargo> carried;
        Check(RecordStagedCargoRetrieval(evs, carried, lvl.id, "ST_DROP", "CargoBricks", 1,
                                         7013),
              name, "retrieval sync failed");
        bool movedCleared = false;
        for (const StagedCargoEvidence& e : evs) {
            if (e.locationId == "ST_DROP" && e.cargoId == "CargoBricks") {
                movedCleared = e.cleared && e.quantity == 0;
            }
        }
        Check(movedCleared, name, "retrieved evidence not cleared");
        Check(carried["CargoBricks"].packedCount == 1, name,
              "retrieved cargo not synced into packed carried cargo");
        Check(!RecordStagedCargoRetrieval(evs, carried, lvl.id, "ST_DROP", "CargoBricks", 1,
                                          7014),
              name, "second retrieval consumed cleared evidence");
    }
}

void TestStagingArrival(StringTable& st) {
    LevelInfo lvl;
    lvl.id = "level_invariant_arrival";
    lvl.loaded = true;
    lvl.zones = {
        MkZone("Z0", "Zone 0", 0.0f, 0.0f, {"dropoff"}),
        MkZone("Z1", "Zone 1", 100.0f, 0.0f, {"dropoff"}),
    };
    lvl.zoneIndex["Z0"] = 0;
    lvl.zoneIndex["Z1"] = 1;
    Quest q;
    q.id = "Q_ARRIVE";
    q.kind = "task";
    QuestStage s0;
    s0.deliveries = {{lvl.id, "Z0", "CargoWoodenPlanks", 1}};
    QuestStage s1;
    s1.deliveries = {{lvl.id, "Z1", "CargoWoodenPlanks", 1}};
    q.stages = {s0, s1};
    lvl.quests = {q};
    lvl.questIndex.clear();
    lvl.questIndex[q.id] = 0;

    SaveState sv;
    sv.valid = true;
    sv.revision = 7100;
    sv.lastLevel = lvl.id;
    ObjectiveState obj;
    obj.id = q.id;
    obj.map = lvl.id;
    obj.stageIndex = 1;
    obj.zones = {"Z1"};
    obj.cargos.push_back(
        CargoNeed{lvl.id, "Z1", "CargoWoodenPlanks", 0, 1, 0});
    sv.active = {obj};

    {
        const std::string name = "arrival.past_and_unknown_stage_never_deliver";
        Check(!StageTargetActiveAtArrival(&lvl, sv, q.id, 0), name,
              "past stage treated as active delivery");
        Check(StageTargetActiveAtArrival(&lvl, sv, q.id, 1), name,
              "active stage not recognized");
        Check(!StageTargetActiveAtArrival(&lvl, sv, "NoSuchQuest", 0), name,
              "unknown quest with level treated as active");
        Check(!StageTargetActiveAtArrival(nullptr, sv, "NoSuchQuest", 0), name,
              "unknown quest without level treated as active");
        SaveState finished = sv;
        finished.finished.insert(q.id);
        Check(!StageTargetActiveAtArrival(&lvl, finished, q.id, 1), name,
              "finished quest treated as active");
        Check(StageTargetActiveAtArrival(&lvl, sv, q.id, 1, "Z1", "CargoWoodenPlanks"),
              name, "matching outstanding need not recognized");
        Check(!StageTargetActiveAtArrival(&lvl, sv, q.id, 1, "Z0", "CargoWoodenPlanks"),
              name, "wrong stop location treated as outstanding need");
        Check(!StageTargetActiveAtArrival(&lvl, sv, q.id, 1, "Z1", "CargoBricks"),
              name, "wrong cargo type treated as outstanding need");
        SaveState fulfilled = sv;
        fulfilled.active[0].cargos[0].cur = 1;
        Check(!StageTargetActiveAtArrival(&lvl, fulfilled, q.id, 1, "Z1",
                                          "CargoWoodenPlanks"),
              name, "fulfilled need still treated as active");
    }

    {
        const std::string name = "arrival.recheck_keeps_past_stage_staging";
        RouteStop stop;
        stop.kind = RouteStopKind::Dropoff;
        stop.zoneId = "Z1";
        RouteStopItem past;
        past.cargoId = "CargoWoodenPlanks";
        past.count = 1;
        past.slots = 1;
        past.questId = q.id;
        past.stageIndex = 0;
        past.isPreStage = true;
        past.action = RouteItemAction::StageNearby;
        RouteStopItem current = past;
        current.stageIndex = 1;
        RouteStopItem unknown = past;
        unknown.questId = "NoSuchQuest";
        RouteStopItem retrieve = past;
        retrieve.stageIndex = 0;
        retrieve.action = RouteItemAction::RetrieveAndPack;
        retrieve.isPreStage = false;
        stop.items = {past, current, unknown, retrieve};
        RecheckRouteStopArrivalFlags(stop, &lvl, sv);
        Check(stop.items[0].action == RouteItemAction::StageNearby, name,
              "past stage promoted to Deliver");
        Check(stop.items[1].action == RouteItemAction::Deliver, name,
              "current stage not promoted to Deliver");
        Check(stop.items[2].action == RouteItemAction::StageNearby, name,
              "unknown quest promoted to Deliver");
        Check(stop.items[3].action == RouteItemAction::RetrieveAndPack, name,
              "retrieve-and-pack action overwritten");
    }

    // Live stage advance: a staged item becomes Deliver only when its exact stage is current.
    {
        const std::string name = "arrival.stage_change_rechecks_without_credit";
        SaveState early = sv;
        early.active[0].stageIndex = 0;
        early.active[0].zones = {"Z0"};
        early.active[0].cargos = {{lvl.id, "Z0", "CargoWoodenPlanks", 0, 1, 0}};
        RouteStop stop;
        stop.kind = RouteStopKind::Dropoff;
        stop.zoneId = "Z1";
        RouteStopItem stage1;
        stage1.cargoId = "CargoWoodenPlanks";
        stage1.count = 1;
        stage1.slots = 1;
        stage1.questId = q.id;
        stage1.stageIndex = 1;
        stage1.isPreStage = true;
        stage1.action = RouteItemAction::StageNearby;
        stop.items = {stage1};
        RecheckRouteStopArrivalFlags(stop, &lvl, early);
        Check(stop.items[0].action == RouteItemAction::StageNearby, name,
              "future stage promoted early");
        Check(!stop.completed, name, "staging credited as completed delivery");
        RecheckRouteStopArrivalFlags(stop, &lvl, sv);
        Check(stop.items[0].action == RouteItemAction::Deliver, name,
              "active stage not promoted on recheck");
        Check(!stop.completed, name, "recheck credited delivery automatically");
    }
}

MapLogistics BuildStagingCase(StringTable& st, RouteMode mode, bool hubHasStock,
                              bool withStaged, MapLogistics* out = nullptr) {
    LevelInfo lvl = StagingLevel();
    for (Zone& z : lvl.zones) {
        if (z.name == "ST_HUB" && !hubHasStock) z.loads.clear();
    }
    GameState gs;
    gs.valid = true;
    gs.levelId = lvl.id;
    gs.position = {0.0f, 0.0f, 0.0f};
    gs.forward = {1.0f, 0.0f, 0.0f};
    SaveState sv;
    sv.valid = true;
    sv.revision = 7200;
    sv.lastLevel = lvl.id;
    sv.cargoTelemetryValid = true;
    sv.cargoCapacityValid = true;
    sv.truckCargoCapacity = 4;
    ObjectiveState obj;
    obj.id = "ST_Q_ACTIVE";
    obj.map = lvl.id;
    obj.stageIndex = 0;
    obj.zones = {"ST_DROP"};
    obj.cargos.push_back(CargoNeed{lvl.id, "ST_DROP", "CargoWoodenPlanks", 0, 2, 0});
    sv.active = {obj};
    if (withStaged) {
        sv.stagedCargoEvidence = {
            ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2, sv.revision)};
    }
    Config cfg;
    cfg.routeMode = static_cast<int>(mode);
    cfg.haulScope = 1;
    cfg.routeSlotBudget = 4;
    RoutePlannerState plan;
    plan.levelId = lvl.id;
    plan.routeMode = mode;
    plan.haulScope = 1;
    plan.slotBudget = 4;
    MapLogistics o = BuildMapLogistics(lvl, gs, sv, cfg, st, {}, &plan);
    if (out) *out = o;
    return o;
}

void TestStagingCampaign(StringTable& st) {
    // Confirmed staged stock is retrieved by Haul campaign instead of fetching warehouse stock.
    {
        const std::string name = "staging.confirmed_retrieval_reduces_pickup_haul";
        const MapLogistics o =
            BuildStagingCase(st, RouteMode::Hauling, true, true);
        Check(o.stagedCargo.size() == 1, name, "staged record missing");
        if (!o.stagedCargo.empty()) {
            Check(o.stagedCargo[0].reserved == 2, name,
                  "staged qty not reserved once, reserved=" +
                      std::to_string(o.stagedCargo[0].reserved));
            Check(!o.stagedCargo[0].stale && !o.stagedCargo[0].uncertain, name,
                  "confirmed staged record not usable");
        }
        Check(PickupCountFor(o, "ST_STAGE", "CargoWoodenPlanks") == 2, name,
              "staged retrieval not planned in Haul campaign");
        Check(PickupCountFor(o, "ST_HUB", "CargoWoodenPlanks") == 0, name,
              "warehouse pickup not reduced by staged retrieval");
        bool sawRetrieve = false;
        for (const HorizonTrip& t : o.campaign.trips) {
            for (const HorizonTripStop& s : t.stops) {
                if (s.kind == RouteStopKind::Pickup && s.zoneId == "ST_STAGE") {
                    for (const HorizonTripItem& it : s.items) {
                        if (it.cargoId == "CargoWoodenPlanks" && it.count == 2) {
                            sawRetrieve = true;
                        }
                    }
                }
            }
        }
        Check(sawRetrieve, name, "campaign pickup not planned at staged location");

        // Route projection surfaces the retrieval action and does not credit delivery.
        const RouteStop* pick = nullptr;
        const RouteStop* drop = nullptr;
        for (const RouteStop& s : o.route.stops) {
            if (s.kind == RouteStopKind::Pickup && s.zoneId == "ST_STAGE") pick = &s;
            if (s.kind == RouteStopKind::Dropoff && s.zoneId == "ST_DROP") drop = &s;
        }
        Check(pick != nullptr, name, "route missing staged retrieval stop");
        if (pick != nullptr) {
            Check(pick->headline.find("RETRIEVE & PACK") != std::string::npos, name,
                  "route pickup headline not Retrieve & Pack: " + pick->headline);
            for (const RouteStopItem& it : pick->items) {
                if (it.cargoId == "CargoWoodenPlanks") {
                    Check(it.action == RouteItemAction::RetrieveAndPack, name,
                          "route pickup item action not RetrieveAndPack");
                }
            }
        }
        Check(drop != nullptr && !drop->completed, name,
              "staged retrieval credited as delivered");
        const MapLogistics none =
            BuildStagingCase(st, RouteMode::Hauling, true, false);
        Check(PickupCountFor(none, "ST_HUB", "CargoWoodenPlanks") == 2, name,
              "baseline without staged should pickup warehouse");
    }

    // Confirmed staged stock is also used by the Mission campaign source ledger.
    {
        const std::string name = "staging.confirmed_retrieval_reduces_pickup_mission";
        const MapLogistics o =
            BuildStagingCase(st, RouteMode::Mission, true, true);
        Check(o.stagedCargo.size() == 1 && o.stagedCargo[0].reserved == 2, name,
              "mission staged qty not reserved once");
        Check(PickupCountFor(o, "ST_STAGE", "CargoWoodenPlanks") == 2, name,
              "staged retrieval not planned in Mission campaign");
        Check(PickupCountFor(o, "ST_HUB", "CargoWoodenPlanks") == 0, name,
              "mission warehouse pickup not reduced by staged retrieval");
        Check(DropCountFor(o, "ST_DROP", "CargoWoodenPlanks") == 2, name,
              "mission staged retrieval not linked to delivery");
    }

    // Unusable/unconfirmed staged evidence is never planned.
    {
        const std::string name = "staging.unconfirmed_evidence_never_planned";
        LevelInfo lvl = StagingLevel();
        for (Zone& z : lvl.zones) {
            if (z.name == "ST_HUB") z.loads.clear();
        }
        GameState gs;
        gs.valid = true;
        gs.levelId = lvl.id;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {1.0f, 0.0f, 0.0f};
        SaveState sv;
        sv.valid = true;
        sv.revision = 7205;
        sv.lastLevel = lvl.id;
        sv.cargoTelemetryValid = true;
        sv.cargoCapacityValid = true;
        sv.truckCargoCapacity = 4;
        ObjectiveState obj;
        obj.id = "ST_Q_ACTIVE";
        obj.map = lvl.id;
        obj.stageIndex = 0;
        obj.zones = {"ST_DROP"};
        obj.cargos.push_back(CargoNeed{lvl.id, "ST_DROP", "CargoWoodenPlanks", 0, 2, 0});
        sv.active = {obj};
        StagedCargoEvidence obs =
            ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2, sv.revision);
        obs.userConfirmed = false;
        obs.recoverable = false;
        obs.unloadReloadFeasible = false;
        sv.stagedCargoEvidence = {obs};
        Config cfg;
        cfg.routeMode = static_cast<int>(RouteMode::Hauling);
        cfg.haulScope = 1;
        cfg.routeSlotBudget = 4;
        RoutePlannerState plan;
        plan.levelId = lvl.id;
        plan.routeMode = RouteMode::Hauling;
        plan.haulScope = 1;
        plan.slotBudget = 4;
        const MapLogistics o = BuildMapLogistics(lvl, gs, sv, cfg, st, {}, &plan);
        Check(PickupCountFor(o, "ST_STAGE", "CargoWoodenPlanks") == 0, name,
              "unconfirmed staged cargo planned");
        Check(!o.campaign.coverageComplete, name, "missing stock not reported");
    }

    // Two quests sharing one staged lot: stock is reserved once, not per group.
    {
        const std::string name = "staging.reserve_once_across_two_groups";
        LevelInfo lvl = StagingLevel();
        for (Zone& z : lvl.zones) {
            if (z.name == "ST_HUB") z.loads.clear();
        }
        Quest q2;
        q2.id = "ST_Q_SECOND";
        q2.kind = "task";
        QuestStage s2;
        s2.deliveries = {{lvl.id, "ST_DROP", "CargoWoodenPlanks", 2}};
        q2.stages = {s2};
        lvl.quests.push_back(q2);
        lvl.questIndex[q2.id] = 1;
        GameState gs;
        gs.valid = true;
        gs.levelId = lvl.id;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {1.0f, 0.0f, 0.0f};
        SaveState sv;
        sv.valid = true;
        sv.revision = 7210;
        sv.lastLevel = lvl.id;
        sv.cargoTelemetryValid = true;
        sv.cargoCapacityValid = true;
        sv.truckCargoCapacity = 4;
        sv.stagedCargoEvidence = {
            ConfirmedEvidence(lvl.id, "ST_STAGE", "CargoWoodenPlanks", 2, sv.revision)};
        Config cfg;
        cfg.routeMode = static_cast<int>(RouteMode::Hauling);
        cfg.haulScope = 1;
        cfg.routeSlotBudget = 4;
        RoutePlannerState plan;
        plan.levelId = lvl.id;
        plan.routeMode = RouteMode::Hauling;
        plan.haulScope = 1;
        plan.slotBudget = 4;
        const MapLogistics o = BuildMapLogistics(lvl, gs, sv, cfg, st, {}, &plan);
        Check(o.stagedCargo.size() == 1, name, "expected one staged lot");
        if (!o.stagedCargo.empty()) {
            Check(o.stagedCargo[0].reserved == 2, name,
                  "staged stock reserved more than once, reserved=" +
                      std::to_string(o.stagedCargo[0].reserved));
        }
        Check(PickupCountFor(o, "ST_STAGE", "CargoWoodenPlanks") == 2, name,
              "two groups over-claimed staged stock");
        Check(!o.campaign.coverageComplete, name,
              "unserved second group not reported");
        Check(HasShortfall(o, "ST_Q_SECOND", "CargoWoodenPlanks", 2), name,
              "second group shortfall missing");
    }
}

void TestPackingGrid(StringTable& st) {
    // Oracle formula applies only to this deliberately simple fixture: one source,
    // unit planks (1 slot), beams (2 slots), two destinations.
    int failures = 0;
    std::string first;
    for (int autoBundle = 0; autoBundle <= 1; ++autoBundle) {
        for (int cap = 2; cap <= 8; ++cap) {
            for (int a = 1; a <= 6; ++a) {
                for (int b = 1; b <= 6; ++b) {
                    H3Fixture fx(st, cap, a, b, autoBundle != 0, true);
                    const MapLogistics o = fx.Build();
                    const int minimum =
                        std::max((a + 2 * b + cap - 1) / cap,
                                 (b + cap / 2 - 1) / (cap / 2));
                    bool bad = static_cast<int>(o.campaign.trips.size()) != minimum;
                    if (!bad &&
                        (o.campaign.objectiveLowerBoundTrips != minimum ||
                         !o.campaign.provenOptimal || o.campaign.searchNodesExpanded <= 0)) {
                        bad = true;
                    }
                    std::string why;
                    if (!bad) {
                        const ReplayResult rr = ReplayRoute(o);
                        if (rr.peak > cap || rr.negative || rr.unbalanced) bad = true;
                        std::map<std::string, int> tripByCargo;
                        for (const HorizonTripItem& it : o.campaign.trips.front().load) {
                            tripByCargo[it.cargoId] += it.count;
                        }
                        std::map<std::string, int> planByCargo;
                        for (const LoadPlanItem& li : o.loadPlan.items) {
                            planByCargo[li.cargoId] += li.take;
                        }
                        if (rr.picked != tripByCargo || planByCargo != tripByCargo ||
                            o.loadPlan.units != o.campaign.trips.front().loadUnits) {
                            bad = true;
                        }
                    }
                    if (bad) {
                        if (first.empty()) {
                            first = "auto=" + std::to_string(autoBundle) +
                                    " cap=" + std::to_string(cap) +
                                    " planks=" + std::to_string(a) +
                                    " beams=" + std::to_string(b) +
                                    " runs=" + std::to_string(o.campaign.trips.size()) +
                                    " minimum=" + std::to_string(minimum);
                        }
                        ++failures;
                    }
                }
            }
        }
    }
    Check(failures == 0, "packing.grid_matches_minimum_runs",
          "failures=" + std::to_string(failures) + " first=" + first);
}

void TestSecondPickupChoice(StringTable& st) {
    // Two second-pickup candidates have the same extra capacity; the one on the route
    // to the destination (not merely the closer hub) should be chosen.
    LevelInfo lvl;
    lvl.id = "level_invariant_second_choice";
    lvl.loaded = true;
    lvl.zones = {
        MkZone("H_NORTH", "North", 0.0f, 0.0f, {"pickup"},
               {{"CargoWoodenPlanks", 2}}),
        MkZone("H_SIDE", "Side Yard", 60.0f, 0.0f, {"pickup"},
               {{"CargoMetalPlanks", 2}}),
        MkZone("H_ONWAY", "On Way Yard", 0.0f, 70.0f, {"pickup"},
               {{"CargoMetalPlanks", 2}}),
        MkZone("DROP_BRIDGE", "Bridge", 0.0f, 150.0f, {"dropoff"}),
        MkZone("DROP_MILL", "Mill", 0.0f, 300.0f, {"dropoff"}),
    };
    for (size_t i = 0; i < lvl.zones.size(); ++i) lvl.zoneIndex[lvl.zones[i].name] = i;
    Quest qp;
    qp.id = "Q_PLANKS";
    qp.kind = "task";
    QuestStage qps;
    qps.deliveries = {{lvl.id, "DROP_BRIDGE", "CargoWoodenPlanks", 2}};
    qp.stages = {qps};
    Quest qb;
    qb.id = "Q_BEAMS";
    qb.kind = "task";
    QuestStage qbs;
    qbs.deliveries = {{lvl.id, "DROP_MILL", "CargoMetalPlanks", 2}};
    qb.stages = {qbs};
    lvl.quests = {qp, qb};
    lvl.questIndex.clear();
    lvl.questIndex[qp.id] = 0;
    lvl.questIndex[qb.id] = 1;
    GameState gs;
    gs.valid = true;
    gs.levelId = lvl.id;
    gs.position = {0.0f, 0.0f, 0.0f};
    gs.forward = {1.0f, 0.0f, 0.0f};
    SaveState sv;
    sv.valid = true;
    sv.revision = 7300;
    sv.lastLevel = lvl.id;
    sv.cargoTelemetryValid = true;
    sv.cargoCapacityValid = true;
    sv.truckCargoCapacity = 6;
    Config cfg;
    cfg.routeMode = static_cast<int>(RouteMode::Hauling);
    cfg.haulScope = 1;
    cfg.routeSlotBudget = 6;
    RoutePlannerState plan;
    plan.levelId = lvl.id;
    plan.routeMode = RouteMode::Hauling;
    plan.haulScope = 1;
    plan.slotBudget = 6;
    const MapLogistics o = BuildMapLogistics(lvl, gs, sv, cfg, st, {}, &plan);
    Check(o.campaign.trips.size() == 1, "packing.second_pickup_prefers_route_detour",
          "trips=" + std::to_string(o.campaign.trips.size()));
    if (o.campaign.trips.empty()) return;
    const HorizonTrip& t = o.campaign.trips.front();
    bool pickedOnWay = false, pickedSide = false;
    for (const HorizonTripStop& s : t.stops) {
        if (s.kind == RouteStopKind::Pickup && s.zoneId == "H_ONWAY") pickedOnWay = true;
        if (s.kind == RouteStopKind::Pickup && s.zoneId == "H_SIDE") pickedSide = true;
    }
    Check(pickedOnWay && !pickedSide, "packing.second_pickup_prefers_route_detour",
          "side=" + std::to_string(pickedSide) + " onway=" + std::to_string(pickedOnWay));
    float replay = 0.0f;
    float px = gs.position.x, pz = gs.position.z;
    for (const HorizonTripStop& s : t.stops) {
        replay += std::hypot(s.x - px, s.z - pz);
        px = s.x;
        pz = s.z;
    }
    Check(std::fabs(t.estimatedMeters - replay) < 1.0f,
          "packing.second_pickup_prefers_route_detour", "estimate mismatch");
}

void TestRoadDistances(StringTable& st) {
    const fs::path dataDir = fs::current_path() / "data";
    {
        const std::string name = "distance.pedro_route_matches_road_replay";
        LevelInfo pedro, mountain, northPort, whiteValley;
        Check(LoadLevelJsonInfo(pedro, "level_us_02_04_new", dataDir.string(), false) &&
                  LoadLevelJsonInfo(mountain, "level_us_02_02_new", dataDir.string(), false) &&
                  LoadLevelJsonInfo(northPort, "level_us_02_01", dataDir.string(), false) &&
                  LoadLevelJsonInfo(whiteValley, "level_us_02_03_new", dataDir.string(), false),
              name, "could not load Pedro Bay fixture data");
        auto grid = std::make_shared<RoadNavGrid>();
        Check(grid->LoadFromFile((dataDir / "roads" / "level_us_02_04_new.rnav").string()),
              name, "could not load Pedro road grid");
        if (!grid->loaded()) return;
        pedro.roadGrid = grid;
        std::vector<LevelInfo> sibs{mountain, northPort, whiteValley};
        GameState gs;
        gs.valid = true;
        gs.levelId = pedro.id;
        gs.position = {120.0f, 0.0f, -120.0f};
        gs.forward = {0.0f, 0.0f, -1.0f};
        SaveState save;
        save.valid = true;
        save.revision = 3701;
        save.lastLevel = pedro.id;
        save.tracked = "US_02_04_SERVICE_HUB_OBJ";
        save.trackedMap = pedro.id;
        save.cargoTelemetryValid = true;
        save.cargoCapacityValid = true;
        save.truckCargoCapacity = 2;
        save.trailerCargoCapacity = 2;
        save.trailerAttached = true;
        for (int modeIdx = 0; modeIdx < 2; ++modeIdx) {
            const RouteMode mode = modeIdx == 0 ? RouteMode::Mission : RouteMode::Hauling;
            Config cfg;
            cfg.hudPreset = 0;
            cfg.routeSlotBudget = 4;
            cfg.routeMode = static_cast<int>(mode);
            RoutePlannerState plan;
            plan.levelId = pedro.id;
            plan.routeMode = mode;
            plan.slotBudget = 4;
            const MapLogistics o =
                BuildMapLogistics(pedro, gs, save, cfg, st, sibs, &plan);
            Check(!o.route.stops.empty(), name,
                  modeIdx == 0 ? "Mission route empty" : "Haul route empty");
            float prevX = gs.position.x, prevZ = gs.position.z;
            float replay = 0.0f;
            int checked = 0;
            for (const RouteStop& s : o.route.stops) {
                if (std::hypot(s.x - prevX, s.z - prevZ) > 12.0f) {
                    const RoadPathResult road = grid->FindPathWithClearedMask(
                        prevX, prevZ, s.x, s.z,
                        grid->ComputeClearedMask(&save.finished, o.clearedBlockerMask), true);
                    replay += road.roadMeters;
                    const float tol = std::max(2.0f, road.roadMeters * 0.01f);
                    Check(std::fabs(s.distFromPrev - road.roadMeters) <= tol, name,
                          "stop distFromPrev=" + std::to_string(s.distFromPrev) +
                              " roadReplay=" + std::to_string(road.roadMeters));
                    Check(s.roadRouted || road.usedRoadNetwork == false, name,
                          "road-routed stop marked estimate");
                    Check(!s.legPoints.empty(), name, "road legPoints missing");
                    ++checked;
                }
                prevX = s.x;
                prevZ = s.z;
            }
            Check(checked > 0, name, "no measured legs in fixture");
            Check(std::fabs(o.route.totalMeters - replay) <=
                      std::max(2.0f, replay * 0.01f),
                  name,
                  "route totalMeters=" + std::to_string(o.route.totalMeters) +
                      " roadReplay=" + std::to_string(replay));
            Check(o.route.costBasis == RouteCostBasis::Road, name,
                  "route costBasis is not Road");
            Check(!o.route.roadBudgetExhausted, name, "route budget marked exhausted");
        }
    }

    {
        const std::string name = "distance.blocked_bridge_detour_retained_in_route";
        LevelInfo br;
        Check(LoadLevelJsonInfo(br, "level_us_01_01", dataDir.string(), false), name,
              "could not load Black River fixture data");
        auto grid = std::make_shared<RoadNavGrid>();
        Check(grid->LoadFromFile((dataDir / "roads" / "level_us_01_01.rnav").string()), name,
              "could not load Black River road grid");
        if (!grid->loaded()) return;
        const RoadBlocker* blocker = nullptr;
        for (const RoadBlocker& rb : grid->blockers()) {
            if (rb.questId == "US_01_01_BUILD_A_BRIDGE_OBJ") {
                blocker = &rb;
                break;
            }
        }
        Check(blocker != nullptr, name, "main bridge blocker missing");
        if (blocker == nullptr) return;
        br.roadGrid = grid;
        br.loaded = true;
        const float sx = blocker->x - 130.0f;
        const float sz = blocker->z + 10.0f;
        const float gx = blocker->x + 130.0f;
        const float gz = blocker->z - 10.0f;
        br.zones = {
            MkZone("BR_PICK", "Bridge Approach", sx, sz, {"pickup"},
                   {{"CargoWoodenPlanks", -1}}),
            MkZone("BR_DROP", "Bridge Far Side", gx, gz, {"dropoff"}),
        };
        br.zoneIndex["BR_PICK"] = 0;
        br.zoneIndex["BR_DROP"] = 1;
        Quest q;
        q.id = "BR_Q_CROSS";
        q.kind = "task";
        QuestStage qs;
        qs.deliveries = {{br.id, "BR_DROP", "CargoWoodenPlanks", 1}};
        q.stages = {qs};
        br.quests = {q};
        br.questIndex.clear();
        br.questIndex[q.id] = 0;
        GameState gs;
        gs.valid = true;
        gs.levelId = br.id;
        gs.position = {sx, 0.0f, sz};
        gs.forward = {1.0f, 0.0f, 0.0f};
        Config cfg;
        cfg.routeMode = static_cast<int>(RouteMode::Hauling);
        cfg.haulScope = 1;
        cfg.routeSlotBudget = 4;
        RoutePlannerState plan;
        plan.levelId = br.id;
        plan.routeMode = RouteMode::Hauling;
        plan.haulScope = 1;
        plan.slotBudget = 4;
        SaveState blockedSave;
        blockedSave.valid = true;
        blockedSave.revision = 7400;
        blockedSave.lastLevel = br.id;
        blockedSave.cargoTelemetryValid = true;
        blockedSave.cargoCapacityValid = true;
        blockedSave.truckCargoCapacity = 4;
        SaveState builtSave = blockedSave;
        builtSave.revision = 7401;
        builtSave.finished.insert("US_01_01_BUILD_A_BRIDGE_OBJ");
        const MapLogistics blocked =
            BuildMapLogistics(br, gs, blockedSave, cfg, st, {}, &plan);
        const MapLogistics built =
            BuildMapLogistics(br, gs, builtSave, cfg, st, {}, &plan);
        Check(!blocked.route.stops.empty() && !built.route.stops.empty(), name,
              "route empty");
        if (blocked.route.stops.empty() || built.route.stops.empty()) return;
        const RouteStop& blockedDrop = blocked.route.stops.back();
        const RouteStop& builtDrop = built.route.stops.back();
        Check(blockedDrop.distFromPrev > builtDrop.distFromPrev + 100.0f, name,
              "blocked=" + std::to_string(blockedDrop.distFromPrev) +
                  " built=" + std::to_string(builtDrop.distFromPrev));
        const RoadPathResult blockedRoad = grid->FindPathWithClearedMask(
            sx, sz, gx, gz,
            grid->ComputeClearedMask(&blockedSave.finished, blocked.clearedBlockerMask),
            true);
        Check(std::fabs(blockedDrop.distFromPrev - blockedRoad.roadMeters) <=
                  std::max(2.0f, blockedRoad.roadMeters * 0.01f),
              name, "blocked route distance not from road graph");
        Check(blockedDrop.roadRouted && !blockedDrop.legPoints.empty(), name,
              "blocked detour stop not road routed");
        Check(blocked.route.costBasis == RouteCostBasis::Road, name,
              "blocked route costBasis is not Road");
        Check(!blocked.campaign.trips.empty(), name, "blocked campaign has no trip");
        if (!blocked.campaign.trips.empty()) {
            const HorizonTrip& t = blocked.campaign.trips.front();
            Check(!t.estimatedMetersIsEstimate, name,
                  "Haul trip estimate not road unified");
            const float tol = std::max(2.0f, blockedRoad.roadMeters * 0.01f);
            Check(std::fabs(t.estimatedMeters - blockedRoad.roadMeters) <= tol, name,
                  "Haul trip estimate=" + std::to_string(t.estimatedMeters) +
                      " road=" + std::to_string(blockedRoad.roadMeters));
        }
    }
}

void TestConstraints(StringTable& st) {
    // Wildcard and exact exclusions survive campaign planning and later auto-fill.
    for (bool autoBundle : {false, true}) {
        for (const std::string& key :
             {"H3_Q_BEAMS\n*", "H3_Q_BEAMS\nCargoMetalPlanks"}) {
            H3Fixture fx(st, 6, 2, 2, autoBundle, true);
            fx.plan.excludedKeys.insert(key);
            const MapLogistics o = fx.Build();
            const std::string name = "constraints.excluded_keys_survive_campaign";
            Check(PickupCountFor(o, "H3_NORTH", "CargoWoodenPlanks") == 2, name,
                  "non-excluded planks missing for key=" + key);
            Check(PickupCountFor(o, "H3_NORTH", "CargoMetalPlanks") == 0 &&
                      PickupCountFor(o, "H3_SOUTH", "CargoMetalPlanks") == 0,
                  name, "excluded beams still picked for key=" + key);
            Check(DropCountFor(o, "H3_MILL", "CargoMetalPlanks") == 0, name,
                  "excluded beams still delivered for key=" + key);
            int planBeams = 0;
            for (const LoadPlanItem& li : o.loadPlan.items) {
                if (li.cargoId == "CargoMetalPlanks") planBeams += li.take;
            }
            Check(planBeams == 0, name, "excluded beams in loadPlan for key=" + key);
            for (const HorizonTrip& t : o.campaign.trips) {
                for (const HorizonTripStop& s : t.stops) {
                    for (const HorizonTripItem& it : s.items) {
                        Check(!(it.cargoId == "CargoMetalPlanks" &&
                                it.questId == "H3_Q_BEAMS"),
                              name, "excluded beams in campaign trip for key=" + key);
                    }
                }
            }
            for (const RouteStop& s : o.route.stops) {
                for (const RouteStopItem& it : s.items) {
                    Check(!(it.cargoId == "CargoMetalPlanks" &&
                            it.questId == "H3_Q_BEAMS"),
                          name, "excluded beams in visible route for key=" + key);
                }
            }
        }
    }

    // Excluding an active/tracked cargo job must remove it from campaign and route.
    {
        const std::string name = "constraints.excluded_tracked_active_job";
        H3Fixture fx(st, 6, 2, 2, false, true);
        fx.save.tracked = "H3_Q_BEAMS";
        fx.save.trackedMap = fx.level.id;
        ObjectiveState obj;
        obj.id = "H3_Q_BEAMS";
        obj.map = fx.level.id;
        obj.stageIndex = 0;
        obj.zones = {"H3_MILL"};
        obj.cargos.push_back(
            CargoNeed{fx.level.id, "H3_MILL", "CargoMetalPlanks", 0, 2, 0});
        fx.save.active = {obj};
        fx.plan.excludedKeys.insert("H3_Q_BEAMS\nCargoMetalPlanks");
        const MapLogistics o = fx.Build();
        Check(PickupCountFor(o, "H3_NORTH", "CargoMetalPlanks") == 0 &&
                  PickupCountFor(o, "H3_SOUTH", "CargoMetalPlanks") == 0,
              name, "excluded tracked cargo still picked");
        Check(DropCountFor(o, "H3_MILL", "CargoMetalPlanks") == 0, name,
              "excluded tracked cargo still dropped");
        for (const RouteStop& s : o.route.stops) {
            for (const RouteStopItem& it : s.items) {
                Check(!(it.cargoId == "CargoMetalPlanks" &&
                        it.questId == "H3_Q_BEAMS"),
                      name, "excluded tracked cargo in visible route");
            }
        }
    }

    // Selected key wins a finite shared stock over an earlier-order quest and can span trips.
    {
        const std::string name = "constraints.selected_key_planned_with_scarce_stock";
        LevelInfo lvl;
        lvl.id = "level_invariant_selected";
        lvl.loaded = true;
        lvl.zones = {
            MkZone("SEL_HUB", "Selected Hub", 0.0f, 0.0f, {"pickup"},
                   {{"CargoWoodenPlanks", 2}}),
            MkZone("SEL_DROP", "Selected Drop", 200.0f, 0.0f, {"dropoff"}),
        };
        lvl.zoneIndex["SEL_HUB"] = 0;
        lvl.zoneIndex["SEL_DROP"] = 1;
        Quest qa;
        qa.id = "SEL_Q_A";
        qa.kind = "task";
        QuestStage sa;
        sa.deliveries = {{lvl.id, "SEL_DROP", "CargoWoodenPlanks", 2}};
        qa.stages = {sa};
        Quest qb;
        qb.id = "SEL_Q_B";
        qb.kind = "task";
        QuestStage sb;
        sb.deliveries = {{lvl.id, "SEL_DROP", "CargoWoodenPlanks", 2}};
        qb.stages = {sb};
        lvl.quests = {qa, qb};
        lvl.questIndex.clear();
        lvl.questIndex[qa.id] = 0;
        lvl.questIndex[qb.id] = 1;
        GameState gs;
        gs.valid = true;
        gs.levelId = lvl.id;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {1.0f, 0.0f, 0.0f};
        SaveState sv;
        sv.valid = true;
        sv.revision = 7500;
        sv.lastLevel = lvl.id;
        sv.cargoTelemetryValid = true;
        sv.cargoCapacityValid = true;
        sv.truckCargoCapacity = 4;
        Config cfg;
        cfg.routeMode = static_cast<int>(RouteMode::Hauling);
        cfg.haulScope = 1;
        cfg.routeSlotBudget = 4;
        RoutePlannerState plan;
        plan.levelId = lvl.id;
        plan.routeMode = RouteMode::Hauling;
        plan.haulScope = 1;
        plan.slotBudget = 4;
        plan.selectedKeys.insert("SEL_Q_B\nCargoWoodenPlanks");
        const MapLogistics o = BuildMapLogistics(lvl, gs, sv, cfg, st, {}, &plan);
        int qaPlanned = 0, qbPlanned = 0;
        for (const HorizonTrip& t : o.campaign.trips) {
            for (const HorizonTripStop& s : t.stops) {
                for (const HorizonTripItem& it : s.items) {
                    if (s.kind == RouteStopKind::Pickup &&
                        it.cargoId == "CargoWoodenPlanks") {
                        if (it.questId == qa.id) qaPlanned += it.count;
                        if (it.questId == qb.id) qbPlanned += it.count;
                    }
                }
            }
        }
        Check(qbPlanned == 2, name,
              "selected quest not planned, qb=" + std::to_string(qbPlanned));
        Check(qaPlanned == 0, name,
              "unselected quest consumed scarce stock, qa=" + std::to_string(qaPlanned));
        Check(PickupCountFor(o, "SEL_HUB", "CargoWoodenPlanks") == 2, name,
              "total pickup exceeds stock");
        Check(!o.campaign.coverageComplete, name,
              "unserved other quest not reported");
        Check(HasShortfall(o, qa.id, "CargoWoodenPlanks", 2), name,
              "other quest shortfall missing");

        // Selected demand larger than capacity must span trips, never overpack silently.
        H3Fixture big(st, 2, 5, 0, false, true);
        big.plan.selectedKeys.insert("H3_Q_PLANKS\nCargoWoodenPlanks");
        const MapLogistics bigO = big.Build();
        Check(bigO.campaign.trips.size() >= 3, name,
              "selected over-capacity trips=" +
                  std::to_string(bigO.campaign.trips.size()));
        Check(PickupCountFor(bigO, "H3_NORTH", "CargoWoodenPlanks") == 5, name,
              "selected over-capacity units not all planned");
        for (const HorizonTrip& t : bigO.campaign.trips) {
            Check(t.loadSlots <= 2, name,
                  "trip over capacity=" + std::to_string(t.loadSlots));
        }
    }

    // Manual unlimited slot budget and overpack configuration survive campaign authority.
    {
        const std::string name = "constraints.manual_unlimited_and_overpack";
        H3Fixture fx(st, 8, 8, 0, false, true);
        fx.plan.slotBudgetManual = true;
        fx.plan.slotBudget = 2;
        fx.cfg.routeSlotBudget = 2;
        const MapLogistics limited = fx.Build();
        Check(limited.campaign.trips.size() >= 4, name,
              "manual 2-slot trips=" +
                  std::to_string(limited.campaign.trips.size()));
        for (const HorizonTrip& t : limited.campaign.trips) {
            Check(t.loadSlots <= 2, name,
                  "manual budget trip loadSlots=" + std::to_string(t.loadSlots));
        }
        RoutePlannerState unlimitedPlan = fx.plan;
        unlimitedPlan.slotBudget = 0;
        Config unlimitedCfg = fx.cfg;
        unlimitedCfg.routeSlotBudget = 0;
        const MapLogistics unlimited = BuildMapLogistics(
            fx.level, fx.gs, fx.save, unlimitedCfg, st, {}, &unlimitedPlan);
        Check(unlimited.campaign.trips.size() == 1, name,
              "unlimited trips=" + std::to_string(unlimited.campaign.trips.size()));
        Check(unlimited.campaign.trips[0].loadSlots == 8, name,
              "unlimited loadSlots=" +
                  std::to_string(unlimited.campaign.trips[0].loadSlots));

        RoutePlannerState overPlan = fx.plan;
        overPlan.allowOverpack = true;
        const MapLogistics overpack = fx.Build();
        (void)overpack;
        const MapLogistics over = BuildMapLogistics(
            fx.level, fx.gs, fx.save, fx.cfg, st, {}, &overPlan);
        Check(over.loadPlan.overpack, name, "overpack flag not retained in loadPlan");
        Check(over.campaign.trips.size() >= 2, name,
              "overpack trips=" + std::to_string(over.campaign.trips.size()));
    }

    // Hub override stays authoritative for the chosen hub.
    {
        const std::string name = "constraints.hub_override_survives_campaign";
        H3Fixture fx(st, 6, 2, 2, false, true);
        fx.plan.bulkHubOverrideZoneId = "H3_NORTH";
        const MapLogistics o = fx.Build();
        Check(o.loadPlan.zoneId == "H3_NORTH", name,
              "active load hub=" + o.loadPlan.zoneId);
        Check(PickupCountFor(o, "H3_NORTH", "CargoWoodenPlanks") == 2, name,
              "override hub pickup missing");
        Check(PickupCountFor(o, "H3_NORTH", "CargoMetalPlanks") == 2, name,
              "override hub beams missing");
        for (const RouteStop& s : o.route.stops) {
            if (s.kind != RouteStopKind::Pickup) continue;
            Check(s.zoneId == "H3_NORTH", name,
                  "route pickup outside override hub=" + s.zoneId);
        }
    }

    // Auto-bundle is explicit in Haul mode: disabled adds no quick-win bundles; enabled may.
    {
        const std::string name = "constraints.auto_bundle_false_vs_true";
        H3Fixture off(st, 6, 2, 2, false, true);
        off.save.carriedCargos["CargoWoodenPlanks"] =
            CarriedCargo{"CargoWoodenPlanks", 2, 0, 0.0f};
        off.save.totalCarriedUnits = 2;
        const MapLogistics oFalse = off.Build();
        int falseSelected = 0;
        for (const TripSuggestion& qw : oFalse.quickWins) {
            if (qw.selected) ++falseSelected;
        }
        Check(falseSelected == 0, name,
              "autoBundle=false auto-selected " + std::to_string(falseSelected));
        H3Fixture on = off;
        on.plan.autoBundle = true;
        const MapLogistics oTrue = on.Build();
        int trueSelected = 0;
        for (const TripSuggestion& qw : oTrue.quickWins) {
            if (qw.selected) ++trueSelected;
        }
        Check(trueSelected >= 1, name, "autoBundle=true added no auto-selected bundle");
    }

    // Both modes expose the remaining ordered itinerary with tentative later trips.
    {
        const std::string name = "itinerary.rest_exposed_with_tentative_flags";
        H3Fixture fx(st, 3, 2, 2, false, true);
        const MapLogistics haul = fx.Build();
        Check(haul.campaign.trips.size() >= 2, name, "Haul expected >=2 trips");
        if (haul.campaign.trips.size() >= 2) {
            Check(!haul.campaign.trips.front().tentative, name,
                  "first Haul trip marked tentative");
            Check(haul.campaign.trips.back().tentative, name,
                  "later Haul trip not tentative");
            bool laterStopTentative = false;
            for (const HorizonTripStop& s : haul.campaign.trips.back().stops) {
                if (s.tentative) laterStopTentative = true;
            }
            Check(laterStopTentative, name, "later Haul stop not tentative");
        }
        M3Fixture mfx(st);
        const MapLogistics mission = mfx.Build();
        Check(mission.campaign.trips.size() >= 2, name, "Mission expected >=2 trips");
        if (mission.campaign.trips.size() >= 2) {
            Check(!mission.campaign.trips.front().tentative, name,
                  "first Mission trip marked tentative");
            Check(mission.campaign.trips.back().tentative, name,
                  "later Mission trip not tentative");
        }
    }
}

struct OracleRng {
    uint64_t state = 0;
    explicit OracleRng(uint64_t seed) : state(seed) {}
    uint32_t Next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<uint32_t>(state);
    }
    int Range(int lo, int hi) {
        return lo + static_cast<int>(Next() % static_cast<uint32_t>(hi - lo + 1));
    }
};

int OracleMinTrips(const std::vector<int>& demand, const std::vector<int>& slots, int cap) {
    std::map<std::vector<int>, int> memo;
    std::function<int(const std::vector<int>&)> solve = [&](const std::vector<int>& rem) -> int {
        bool allZero = true;
        for (int v : rem) {
            if (v > 0) {
                allZero = false;
                break;
            }
        }
        if (allZero) return 0;
        if (const auto it = memo.find(rem); it != memo.end()) return it->second;
        int first = 0;
        while (first < static_cast<int>(rem.size()) && rem[static_cast<size_t>(first)] <= 0) {
            ++first;
        }
        int best = 1000000;
        const int m = static_cast<int>(rem.size());
        std::vector<int> take(static_cast<size_t>(m), 0);
        std::function<void(int, int)> gen = [&](int idx, int left) {
            if (idx == m) {
                if (take[static_cast<size_t>(first)] <= 0) return;
                std::vector<int> next = rem;
                for (int i = 0; i < m; ++i) next[static_cast<size_t>(i)] -= take[static_cast<size_t>(i)];
                best = std::min(best, 1 + solve(next));
                return;
            }
            int minTake = (idx == first) ? 1 : 0;
            int maxTake = std::min(rem[static_cast<size_t>(idx)], left / slots[static_cast<size_t>(idx)]);
            for (int k = minTake; k <= maxTake; ++k) {
                take[static_cast<size_t>(idx)] = k;
                gen(idx + 1, left - k * slots[static_cast<size_t>(idx)]);
            }
            take[static_cast<size_t>(idx)] = 0;
        };
        gen(0, cap);
        memo.emplace(rem, best);
        return best;
    };
    return solve(demand);
}

void TestRandomizedOracle(StringTable& st) {
    // Captured seed corpus: deterministic xorshift stream over small synthetic Haul
    // problems (2-4 cargo types, capacity 1..8, finite/unlimited stock, 2-3 drop
    // destinations, chained prerequisite quests and multi-stage quests).
    const uint64_t kOracleSeed = 0x51A7C0DEULL;
    struct CargoDef {
        const char* id;
    };
    const CargoDef pool[] = {
        {"CargoWoodenPlanks"}, {"CargoConcreteBlocks"}, {"CargoMetalPlanks"},
        {"CargoConcreteSlab"}, {"CargoTransformer"},
    };
    OracleRng rng(kOracleSeed);
    const int kCases = 24;
    for (int ci = 0; ci < kCases; ++ci) {
        const std::string name = "oracle.randomized_small_problems";
        const std::string tag = "case=" + std::to_string(ci) + " seed=" + std::to_string(kOracleSeed);
        const int cap = rng.Range(1, 8);
        std::vector<std::string> avail;
        for (const CargoDef& cd : pool) {
            const int slots = std::max(1, st.CargoSlots(cd.id));
            if (slots <= cap) avail.emplace_back(cd.id);
        }
        // cap 1 still has two 1-slot cargo choices in the pool; all capacities have >=2.
        for (int i = static_cast<int>(avail.size()) - 1; i > 0; --i) {
            std::swap(avail[static_cast<size_t>(i)],
                      avail[static_cast<size_t>(rng.Range(0, i))]);
        }
        const int nTypes = std::min<int>(static_cast<int>(avail.size()), rng.Range(2, 4));
        avail.resize(static_cast<size_t>(nTypes));
        std::vector<int> slots;
        for (const std::string& cid : avail) {
            slots.push_back(std::max(1, st.CargoSlots(cid)));
        }
        const int numDrops = rng.Range(2, 3);
        const int numQuests = rng.Range(2, 3);
        const int numDeliveries = rng.Range(std::max(nTypes, 4), std::min(6, nTypes + 3));
        std::vector<int> stagesPerQuest(static_cast<size_t>(numQuests), 1);
        int totalStages = numQuests;
        for (int q = 0; q < numQuests && totalStages < numDeliveries; ++q) {
            if (rng.Range(0, 1) == 1 || q == 0) {
                ++stagesPerQuest[static_cast<size_t>(q)];
                ++totalStages;
            }
        }
        while (totalStages < numDeliveries && totalStages < numQuests * 2) {
            for (int q = 0; q < numQuests && totalStages < numDeliveries; ++q) {
                if (stagesPerQuest[static_cast<size_t>(q)] < 2) {
                    ++stagesPerQuest[static_cast<size_t>(q)];
                    ++totalStages;
                }
            }
        }

        struct OracleDelivery {
            int cargoIdx = 0;
            int count = 1;
            int dropIdx = 0;
            int questIdx = 0;
            int stageIdx = 0;
        };
        std::vector<OracleDelivery> deliveries;
        std::vector<std::pair<int, int>> stageSlots;
        for (int q = 0; q < numQuests; ++q) {
            for (int s = 0; s < stagesPerQuest[static_cast<size_t>(q)]; ++s) {
                stageSlots.emplace_back(q, s);
            }
        }
        for (int i = 0; i < numDeliveries; ++i) {
            OracleDelivery d;
            d.cargoIdx = (i < nTypes) ? i : rng.Range(0, nTypes - 1);
            d.count = 1;
            if (numDeliveries <= 4 && i == 0 && rng.Range(0, 1) == 1) d.count = 2;
            d.dropIdx = (i < numDrops) ? i : rng.Range(0, numDrops - 1);
            const auto [q, s] = stageSlots[static_cast<size_t>(i % totalStages)];
            d.questIdx = q;
            d.stageIdx = s;
            deliveries.push_back(d);
        }
        std::vector<int> demand(static_cast<size_t>(nTypes), 0);
        for (const OracleDelivery& d : deliveries) {
            demand[static_cast<size_t>(d.cargoIdx)] += d.count;
        }
        const int oracleMin = OracleMinTrips(demand, slots, cap);
        const bool finite = rng.Range(0, 1) == 1;

        LevelInfo lvl;
        lvl.id = "level_oracle_" + std::to_string(ci);
        lvl.loaded = true;
        std::vector<ZoneCargo> hubLoads;
        for (int t = 0; t < nTypes; ++t) {
            hubLoads.push_back({avail[static_cast<size_t>(t)],
                                finite ? demand[static_cast<size_t>(t)] : -1});
        }
        lvl.zones.push_back(MkZone("O_HUB", "Oracle Hub", 0.0f, 0.0f, {"pickup"}, hubLoads));
        for (int d = 0; d < numDrops; ++d) {
            lvl.zones.push_back(MkZone("O_DROP_" + std::to_string(d),
                                       "Oracle Drop " + std::to_string(d),
                                       140.0f + 45.0f * d, 90.0f + 20.0f * d, {"dropoff"}));
        }
        for (size_t i = 0; i < lvl.zones.size(); ++i) {
            lvl.zoneIndex[lvl.zones[i].name] = i;
        }
        std::vector<Quest> quests(static_cast<size_t>(numQuests));
        for (int q = 0; q < numQuests; ++q) {
            Quest& quest = quests[static_cast<size_t>(q)];
            quest.id = "O_Q_" + std::to_string(q);
            quest.name = "Oracle Quest " + std::to_string(q);
            quest.kind = "task";
            if (q > 0) quest.blockers.push_back("O_Q_" + std::to_string(q - 1));
            quest.stages.resize(static_cast<size_t>(stagesPerQuest[static_cast<size_t>(q)]));
        }
        for (const OracleDelivery& d : deliveries) {
            QuestStage& stage = quests[static_cast<size_t>(d.questIdx)]
                                    .stages[static_cast<size_t>(d.stageIdx)];
            const int dropIdx = d.dropIdx % numDrops;
            stage.deliveries.push_back(
                {lvl.id, "O_DROP_" + std::to_string(dropIdx),
                 avail[static_cast<size_t>(d.cargoIdx)], d.count});
        }
        lvl.quests = quests;
        lvl.questIndex.clear();
        for (int q = 0; q < numQuests; ++q) {
            lvl.questIndex[lvl.quests[static_cast<size_t>(q)].id] = q;
        }
        GameState gs;
        gs.valid = true;
        gs.levelId = lvl.id;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {1.0f, 0.0f, 0.0f};
        SaveState sv;
        sv.valid = true;
        sv.revision = 8000 + static_cast<uint64_t>(ci);
        sv.lastLevel = lvl.id;
        sv.cargoTelemetryValid = true;
        sv.cargoCapacityValid = true;
        sv.truckCargoCapacity = cap;
        Config cfg;
        cfg.routeMode = static_cast<int>(RouteMode::Hauling);
        cfg.haulScope = 2;
        cfg.routeSlotBudget = cap;
        RoutePlannerState plan;
        plan.levelId = lvl.id;
        plan.routeMode = RouteMode::Hauling;
        plan.haulScope = 2;
        plan.slotBudget = cap;
        plan.autoBundle = (rng.Range(0, 1) != 0);
        const MapLogistics o = BuildMapLogistics(lvl, gs, sv, cfg, st, {}, &plan);

        std::string summary = tag + " cap=" + std::to_string(cap) +
                              " types=" + std::to_string(nTypes) +
                              " drops=" + std::to_string(numDrops) +
                              " quests=" + std::to_string(numQuests) +
                              " deliveries=" + std::to_string(numDeliveries) +
                              " finite=" + std::to_string(finite ? 1 : 0) +
                              " oracle=" + std::to_string(oracleMin) +
                              " actual=" + std::to_string(o.campaign.trips.size());
        Check(o.campaign.valid, name, "campaign invalid " + summary);
        Check(static_cast<int>(o.campaign.trips.size()) == oracleMin, name, summary);
        Check(o.campaign.coverageComplete, name, "coverage incomplete " + summary);
        Check(!o.campaign.truncated, name, "unexpected truncation " + summary);
        Check(!o.campaign.searchBudgetHit, name, "unexpected search budget hit " + summary);
        Check(o.campaign.unservedCargoUnits == 0, name,
              "unserved=" + std::to_string(o.campaign.unservedCargoUnits) + " " + summary);
        Check(o.campaign.objectiveLowerBoundTrips <= oracleMin, name,
              "lowerBound=" + std::to_string(o.campaign.objectiveLowerBoundTrips) + " " + summary);
        Check(o.campaign.provenOptimal, name, "solver did not prove optimum " + summary);
        const ReplayResult rr = ReplayCampaign(o);
        Check(rr.peak <= cap && !rr.negative && !rr.unbalanced, name,
              "campaign replay peak=" + std::to_string(rr.peak) +
                  " neg=" + std::to_string(rr.negative ? 1 : 0) +
                  " unbal=" + std::to_string(rr.unbalanced ? 1 : 0) + " " + summary);
        auto replayCount = [](const std::map<std::string, int>& m, const std::string& key) {
            const auto it = m.find(key);
            return it == m.end() ? 0 : it->second;
        };
        for (int t = 0; t < nTypes; ++t) {
            Check(replayCount(rr.picked, avail[static_cast<size_t>(t)]) ==
                          demand[static_cast<size_t>(t)] &&
                      replayCount(rr.dropped, avail[static_cast<size_t>(t)]) ==
                          demand[static_cast<size_t>(t)],
                  name, "cargo replay mismatch for " + avail[static_cast<size_t>(t)] + " " +
                            summary);
        }
        for (const HorizonTrip& trip : o.campaign.trips) {
            Check(trip.loadSlots <= cap, name,
                  "trip loadSlots=" + std::to_string(trip.loadSlots) + " " + summary);
        }
    }
}

void TestScaleAndDeterminism(StringTable& st) {
    // 24 cargo groups, 5 hubs, 240 units at capacity 2 -> 120 trips. Must complete
    // deterministically without pattern-search truncation or silent cargo loss.
    {
        const std::string name = "stress.100plus_trips_20plus_groups_many_hubs";
        LevelInfo lvl;
        lvl.id = "level_invariant_stress";
        lvl.loaded = true;
        for (int h = 0; h < 5; ++h) {
            lvl.zones.push_back(MkZone(
                "ST_HUB_" + std::to_string(h), "Stress Hub " + std::to_string(h),
                20.0f * h, 15.0f * h, {"pickup"}, {{"CargoWoodenPlanks", 60}}));
        }
        for (int d = 0; d < 4; ++d) {
            lvl.zones.push_back(MkZone(
                "ST_DROP_" + std::to_string(d), "Stress Drop " + std::to_string(d),
                300.0f + 40.0f * d, 180.0f + 15.0f * d, {"dropoff"}));
        }
        for (size_t i = 0; i < lvl.zones.size(); ++i) lvl.zoneIndex[lvl.zones[i].name] = i;
        for (int q = 0; q < 24; ++q) {
            Quest quest;
            quest.id = "ST_Q_" + std::to_string(q);
            quest.name = "Stress Quest " + std::to_string(q);
            quest.kind = "task";
            QuestStage stage;
            stage.deliveries.push_back({lvl.id, "ST_DROP_" + std::to_string(q % 4),
                                        "CargoWoodenPlanks", 10});
            quest.stages = {stage};
            lvl.quests.push_back(quest);
            lvl.questIndex[quest.id] = q;
        }
        GameState gs;
        gs.valid = true;
        gs.levelId = lvl.id;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {1.0f, 0.0f, 0.0f};
        SaveState sv;
        sv.valid = true;
        sv.revision = 9000;
        sv.lastLevel = lvl.id;
        sv.cargoTelemetryValid = true;
        sv.cargoCapacityValid = true;
        sv.truckCargoCapacity = 2;
        Config cfg;
        cfg.routeMode = static_cast<int>(RouteMode::Hauling);
        cfg.haulScope = 1;
        cfg.routeSlotBudget = 2;
        RoutePlannerState plan;
        plan.levelId = lvl.id;
        plan.routeMode = RouteMode::Hauling;
        plan.haulScope = 1;
        plan.slotBudget = 2;
        auto fingerprint = [](const MapLogistics& o) {
            std::string fp;
            for (const HorizonTrip& t : o.campaign.trips) {
                fp += t.hubZoneId;
                fp += "|";
                fp += std::to_string(t.loadSlots);
                fp += "|";
                fp += std::to_string(t.loadUnits);
                fp += "|";
                fp += std::to_string(t.stops.size());
                fp += "|";
                fp += std::to_string(static_cast<int>(std::lround(t.estimatedMeters)));
                for (const HorizonTripItem& it : t.load) {
                    fp += "|";
                    fp += it.questId;
                    fp += ":";
                    fp += it.cargoId;
                    fp += ":";
                    fp += std::to_string(it.count);
                }
                fp += ";";
            }
            return fp;
        };
        const auto t0 = std::chrono::steady_clock::now();
        const MapLogistics o = BuildMapLogistics(lvl, gs, sv, cfg, st, {}, &plan);
        const double firstMs = std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - t0)
                                   .count();
        int groupCount = 0;
        for (const HorizonQuestForecast& qf : o.campaign.quests) {
            groupCount += static_cast<int>(qf.cargoNeeds.size());
        }
        Check(groupCount >= 20, name, "groups=" + std::to_string(groupCount));
        Check(o.campaign.trips.size() == 120, name,
              "trips=" + std::to_string(o.campaign.trips.size()));
        Check(o.campaign.coverageComplete && !o.campaign.truncated, name,
              "stress campaign incomplete/truncated");
        Check(!o.campaign.searchBudgetHit, name, "unexpected search budget hit");
        Check(o.campaign.unservedCargoUnits == 0, name,
              "unserved=" + std::to_string(o.campaign.unservedCargoUnits));
        Check(o.campaign.shortfalls.empty(), name,
              "shortfalls=" + std::to_string(o.campaign.shortfalls.size()));
        Check(!o.campaign.provenOptimal && o.campaign.objectiveLowerBoundTrips == 0, name,
              "large greedy-only case must not claim pattern proof");
        std::set<std::string> hubsUsed;
        int units = 0;
        for (const HorizonTrip& t : o.campaign.trips) {
            Check(t.loadSlots <= 2, name,
                  "trip loadSlots=" + std::to_string(t.loadSlots));
            if (!t.hubZoneId.empty()) hubsUsed.insert(t.hubZoneId);
            for (const HorizonTripItem& it : t.load) units += it.count;
        }
        Check(units == 240, name, "units=" + std::to_string(units));
        Check(hubsUsed.size() >= 4, name,
              "distinct hubs used=" + std::to_string(hubsUsed.size()));
        const ReplayResult rr = ReplayCampaign(o);
        const int pickedPlanks =
            rr.picked.count("CargoWoodenPlanks") ? rr.picked.at("CargoWoodenPlanks") : 0;
        const int droppedPlanks =
            rr.dropped.count("CargoWoodenPlanks") ? rr.dropped.at("CargoWoodenPlanks") : 0;
        Check(rr.peak <= 2 && !rr.negative && !rr.unbalanced &&
                  pickedPlanks == 240 && droppedPlanks == 240,
              name, "stress campaign replay invariant failed");

        const auto t1 = std::chrono::steady_clock::now();
        const MapLogistics o2 = BuildMapLogistics(lvl, gs, sv, cfg, st, {}, &plan);
        const double secondMs = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - t1)
                                    .count();
        Check(fingerprint(o) == fingerprint(o2), name,
              "identical inputs produced different stress plans");
        std::cout << "[INFO] stress 120 trips / 24 groups / 5 hubs: first=" << firstMs
                  << "ms second=" << secondMs << "ms\n";
        Check(firstMs < 8000.0, name,
              "stress build too slow: " + std::to_string(firstMs) + "ms");
    }

    // A bounded pattern search must publish its budget status, not hide truncation.
    {
        const std::string name = "stress.search_budget_status_is_explicit";
        LevelInfo lvl;
        lvl.id = "level_invariant_budget";
        lvl.loaded = true;
        std::vector<ZoneCargo> loads = {{"CargoWoodenPlanks", 12},
                                        {"CargoConcreteBlocks", 12},
                                        {"CargoMetalPlanks", 12},
                                        {"CargoTransformer", 12}};
        lvl.zones.push_back(MkZone("BD_HUB", "Budget Hub", 0.0f, 0.0f, {"pickup"}, loads));
        for (int d = 0; d < 4; ++d) {
            lvl.zones.push_back(MkZone("BD_DROP_" + std::to_string(d),
                                       "Budget Drop " + std::to_string(d),
                                       150.0f + 20.0f * d, 100.0f, {"dropoff"}));
        }
        for (size_t i = 0; i < lvl.zones.size(); ++i) lvl.zoneIndex[lvl.zones[i].name] = i;
        const char* cargos[] = {"CargoWoodenPlanks", "CargoConcreteBlocks",
                                "CargoMetalPlanks", "CargoTransformer"};
        for (int q = 0; q < 4; ++q) {
            Quest quest;
            quest.id = "BD_Q_" + std::to_string(q);
            quest.kind = "task";
            QuestStage stage;
            stage.deliveries.push_back(
                {lvl.id, "BD_DROP_" + std::to_string(q), cargos[q], 12});
            quest.stages = {stage};
            lvl.quests.push_back(quest);
            lvl.questIndex[quest.id] = q;
        }
        GameState gs;
        gs.valid = true;
        gs.levelId = lvl.id;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {1.0f, 0.0f, 0.0f};
        SaveState sv;
        sv.valid = true;
        sv.revision = 9001;
        sv.lastLevel = lvl.id;
        sv.cargoTelemetryValid = true;
        sv.cargoCapacityValid = true;
        sv.truckCargoCapacity = 8;
        Config cfg;
        cfg.routeMode = static_cast<int>(RouteMode::Hauling);
        cfg.haulScope = 1;
        cfg.routeSlotBudget = 8;
        RoutePlannerState plan;
        plan.levelId = lvl.id;
        plan.routeMode = RouteMode::Hauling;
        plan.haulScope = 1;
        plan.slotBudget = 8;
        const MapLogistics o = BuildMapLogistics(lvl, gs, sv, cfg, st, {}, &plan);
        const int totalDemand = 48;
        int planned = 0;
        for (const HorizonTrip& t : o.campaign.trips) {
            for (const HorizonTripItem& it : t.load) planned += it.count;
        }
        Check(o.campaign.searchBudgetHit, name, "pattern budget hit not reported");
        Check(o.campaign.truncated, name, "budget hit did not mark truncated");
        Check(!o.campaign.coverageComplete, name,
              "budget hit presented as coverage complete");
        Check(planned + o.campaign.unservedCargoUnits == totalDemand, name,
              "planned=" + std::to_string(planned) +
                  " unserved=" + std::to_string(o.campaign.unservedCargoUnits));
        if (o.campaign.unservedCargoUnits > 0) {
            bool budgetShortfall = false;
            for (const CampaignShortfall& sf : o.campaign.shortfalls) {
                if (sf.reason.find("Search budget") != std::string::npos) {
                    budgetShortfall = true;
                    break;
                }
            }
            Check(budgetShortfall, name, "unserved cargo lacks search-budget shortfall");
        }
    }
}

void TestExistingPackingFixtures(StringTable& st) {
    // Six slots, North planks -> South beams -> Bridge -> Mill, one run.
    {
        const std::string name = "existing.six_slot_second_pickup_one_run";
        H3Fixture fx(st, 6, 2, 2, false, false);
        fx.level.zones[0].loads = {{"CargoWoodenPlanks", 2}};
        fx.level.zones[1].loads = {{"CargoMetalPlanks", 2}};
        MapLogistics o = fx.Build();
        Check(o.campaign.trips.size() == 1, name,
              "trips=" + std::to_string(o.campaign.trips.size()));
        if (o.campaign.trips.empty()) return;
        const HorizonTrip& t = o.campaign.trips.front();
        Check(t.hasSecondPickup, name, "expected en-route second pickup");
        Check(t.loadSlots == 6, name, "loadSlots=" + std::to_string(t.loadSlots));
        float replay = 0.0f;
        float px = fx.gs.position.x, pz = fx.gs.position.z;
        for (const HorizonTripStop& s : t.stops) {
            replay += std::hypot(s.x - px, s.z - pz);
            px = s.x;
            pz = s.z;
        }
        Check(replay > 400.0f && replay < 440.0f, name,
              "connected replay=" + std::to_string(replay));
        Check(std::fabs(t.estimatedMeters - replay) < 1.0f, name,
              "estimatedMeters=" + std::to_string(t.estimatedMeters) +
                  " replay=" + std::to_string(replay));
        CheckFirstTripMatchesRoute(o, 6, false, name);
    }

    // Three slots, two 1-slot planks and two 2-slot beams: two mixed runs.
    {
        const std::string name = "existing.three_slot_two_mixed_runs";
        MapLogistics o = BuildH3Case(st, 3, 2, 2, false, true);
        Check(o.campaign.trips.size() == 2, name,
              "trips=" + std::to_string(o.campaign.trips.size()));
        if (o.campaign.trips.size() != 2) return;
        float replayMeters = 0.0f;
        float plannerMeters = 0.0f;
        float px = 0.0f, pz = 0.0f;
        bool havePrev = true;
        for (const HorizonTrip& t : o.campaign.trips) {
            Check(t.loadSlots <= 3, name, "trip loadSlots=" + std::to_string(t.loadSlots));
            std::set<std::string> kinds;
            for (const HorizonTripItem& it : t.load) kinds.insert(it.cargoId);
            Check(kinds.size() >= 2, name, "expected mixed-cargo trip");
            const float before = replayMeters;
            for (const HorizonTripStop& s : t.stops) {
                if (havePrev) replayMeters += std::hypot(s.x - px, s.z - pz);
                px = s.x;
                pz = s.z;
                havePrev = true;
            }
            Check(std::fabs(t.estimatedMeters - (replayMeters - before)) < 1.0f, name,
                  "trip estimate differs from replay");
            plannerMeters += t.estimatedMeters;
        }
        Check(std::fabs(plannerMeters - replayMeters) < 1.0f, name,
              "planner=" + std::to_string(plannerMeters) +
                  " replay=" + std::to_string(replayMeters));
        CheckFirstTripMatchesRoute(o, 3, false, name);
    }
}

}  // namespace

int main() {
    const fs::path dataDir = fs::current_path() / "data";
    StringTable strings;
    if (!strings.LoadNamesJsonText(ReadFileTextUtf8((dataDir / "names.json").string())) ||
        !strings.LoadStringsJsonText(ReadFileTextUtf8((dataDir / "strings.json").string()))) {
        std::cout << "[FAIL] could not load data/strings\n";
        return 1;
    }
    TestRouteProjection(strings);
    TestMissionProjection(strings);
    TestMissionStateMachine(strings);
    TestHaulCoverage(strings);
    TestStagingEvidence(strings);
    TestStagingArrival(strings);
    TestStagingCampaign(strings);
    TestPackingGrid(strings);
    TestSecondPickupChoice(strings);
    TestRoadDistances(strings);
    TestConstraints(strings);
    TestRandomizedOracle(strings);
    TestScaleAndDeterminism(strings);
    TestExistingPackingFixtures(strings);
    if (gFailures == 0) {
        std::cout << "[PASS] test_planner_invariants: route projection, mission projection, "
                     "existing packing fixtures\n";
        return 0;
    }
    std::cout << "[FAIL] test_planner_invariants: " << gFailures << " failing checks\n";
    return 1;
}
