// SPDX-License-Identifier: MIT
// Planner invariant tests: visible route projection, capacity replay and mission
// first-trip projection. Synthetic fixtures only; no live game or UI required.
#include "level_loader.h"
#include "logistics.h"
#include "types.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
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
    TestExistingPackingFixtures(strings);
    if (gFailures == 0) {
        std::cout << "[PASS] test_planner_invariants: route projection, mission projection, "
                     "existing packing fixtures\n";
        return 0;
    }
    std::cout << "[FAIL] test_planner_invariants: " << gFailures << " failing checks\n";
    return 1;
}
