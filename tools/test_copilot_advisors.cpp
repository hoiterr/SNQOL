// SPDX-License-Identifier: MIT
// Standalone headless verification suite for Next-Gen Co-Pilot Advisors against
// real committed SnowRunner map datasets (Black River, Pedro Bay, Island Lake, Drummond Island).
#include "copilot_advisors.h"
#include "json.hpp"
#include "road_graph.h"
#include "types.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string ReadText(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string GetStr(const json& j, const char* k, std::string def = {}) {
    auto it = j.find(k);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : def;
}

int GetInt(const json& j, const char* k, int def = 0) {
    auto it = j.find(k);
    if (it == j.end() || it->is_null()) return def;
    if (it->is_number_integer()) return it->get<int>();
    if (it->is_number()) return static_cast<int>(it->get<double>());
    return def;
}

float GetFlt(const json& j, const char* k, float def = 0.0f) {
    auto it = j.find(k);
    return (it != j.end() && it->is_number()) ? static_cast<float>(it->get<double>()) : def;
}

const json& GetArr(const json& j, const char* k) {
    static const json empty = json::array();
    auto it = j.find(k);
    return (it != j.end() && it->is_array()) ? *it : empty;
}

std::vector<std::string> GetStrs(const json& j) {
    std::vector<std::string> out;
    if (!j.is_array()) return out;
    for (const auto& x : j) {
        if (x.is_string()) out.push_back(x.get<std::string>());
    }
    return out;
}

Quest ParseQuestJson(const json& j) {
    Quest q;
    q.id = GetStr(j, "id");
    q.name = GetStr(j, "name", q.id);
    q.kind = GetStr(j, "kind");
    q.giver = GetStr(j, "giver");
    q.employer = GetStr(j, "employer");
    q.region = GetStr(j, "region");
    q.infraTag = GetStr(j, "infra");
    q.recommendedTruck = GetStr(j, "recommendedTruck");
    q.money = GetInt(j, "money");
    q.exp = GetInt(j, "exp");
    q.blockers = GetStrs(GetArr(j, "blockers"));
    for (const auto& u : GetArr(j, "unlocks")) {
        if (!u.is_object()) continue;
        QuestUnlock qu;
        qu.map = GetStr(u, "m");
        qu.zone = GetStr(u, "z");
        qu.kind = GetStr(u, "kind");
        for (const auto& l : GetArr(u, "loads")) {
            if (l.is_object()) qu.loads.push_back(ZoneCargo{GetStr(l, "c"), GetInt(l, "n", -1)});
        }
        q.unlocks.push_back(std::move(qu));
    }
    for (const auto& s : GetArr(j, "stages")) {
        if (!s.is_object()) continue;
        QuestStage st;
        st.zones = GetStrs(GetArr(s, "zones"));
        st.desc = GetStr(s, "desc");
        for (const auto& d : GetArr(s, "deliveries")) {
            if (!d.is_object()) continue;
            st.deliveries.push_back(
                StageDelivery{GetStr(d, "m"), GetStr(d, "z"), GetStr(d, "c"), GetInt(d, "n", 1)});
        }
        for (const auto& t : GetArr(s, "trucks")) {
            if (!t.is_object()) continue;
            st.trucks.push_back(StageTruck{GetStr(t, "m"), GetStr(t, "z"), GetStr(t, "t")});
        }
        for (const auto& v : GetArr(s, "visits")) {
            if (!v.is_object()) continue;
            st.visits.push_back(StageZoneRef{GetStr(v, "m"), GetStr(v, "z")});
        }
        for (const auto& a : GetArr(s, "actions")) {
            if (!a.is_object()) continue;
            st.actions.push_back(StageZoneRef{GetStr(a, "m"), GetStr(a, "z")});
        }
        q.stages.push_back(std::move(st));
    }
    return q;
}

bool LoadLevelWithRoads(const fs::path& dataDir, const std::string& id, LevelInfo& lv) {
    lv = LevelInfo{};
    lv.id = id;
    json j = json::parse(ReadText(dataDir / "levels" / (id + ".json")), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    lv.region = GetStr(j, "region");
    lv.image = GetStr(j, "image");
    lv.mapX = GetFlt(j, "mapX");
    lv.mapZ = GetFlt(j, "mapZ");
    for (const auto& z : GetArr(j, "zones")) {
        if (!z.is_object()) continue;
        Zone zn;
        zn.name = GetStr(z, "n");
        zn.label = GetStr(z, "label");
        zn.x = GetFlt(z, "x");
        zn.z = GetFlt(z, "z");
        zn.types = GetStrs(GetArr(z, "types"));
        zn.typeMask = ComputeZoneTypeMask(zn.types);
        zn.gatewayToMap = GetStr(z, "gwTo");
        for (const auto& ld : GetArr(z, "loads")) {
            if (ld.is_object()) zn.loads.push_back(ZoneCargo{GetStr(ld, "c"), GetInt(ld, "n", -1)});
        }
        lv.zones.push_back(std::move(zn));
    }
    for (const auto& q : GetArr(j, "tasks")) {
        if (q.is_object()) lv.quests.push_back(ParseQuestJson(q));
    }
    if (!lv.region.empty()) {
        json cj =
            json::parse(ReadText(dataDir / "contracts" / (lv.region + ".json")), nullptr, false);
        if (cj.is_array()) {
            for (const auto& q : cj) {
                if (q.is_object()) lv.quests.push_back(ParseQuestJson(q));
            }
        }
    }
    for (size_t i = 0; i < lv.zones.size(); ++i) lv.zoneIndex[lv.zones[i].name] = i;
    for (size_t i = 0; i < lv.quests.size(); ++i) lv.questIndex[lv.quests[i].id] = i;

    auto grid = std::make_shared<RoadNavGrid>();
    if (!grid->LoadFromFile((dataDir / "roads" / (id + ".rnav")).string())) return false;
    lv.roadGrid = std::move(grid);
    lv.loaded = true;
    return true;
}

bool LoadTrucksMap(const fs::path& trucksPath,
                   std::unordered_map<std::string, std::vector<WorldVehicleEntry>>& out) {
    out.clear();
    json j = json::parse(ReadText(trucksPath), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (!it.value().is_array()) continue;
        std::vector<WorldVehicleEntry> list;
        for (const auto& item : it.value()) {
            if (!item.is_object()) continue;
            WorldVehicleEntry v;
            v.levelId = it.key();
            v.id = GetStr(item, "id");
            v.kind = GetStr(item, "kind");
            v.task = GetStr(item, "task");
            v.x = GetFlt(item, "x");
            v.z = GetFlt(item, "z");
            v.fuelLitres = GetFlt(item, "fuel");
            v.displayName = PrettifyName(v.id);
            if (!v.id.empty()) list.push_back(std::move(v));
        }
        if (!list.empty()) out.emplace(it.key(), std::move(list));
    }
    return true;
}

RoutePlan MakeSingleStopRoute(float goalX, float goalZ, const std::string& questId = "TEST_CONTRACT") {
    RoutePlan rp;
    rp.active = true;
    rp.activeStopIndex = 0;
    RouteStop st;
    st.stepNumber = 1;
    st.kind = RouteStopKind::Dropoff;
    st.x = goalX;
    st.z = goalZ;
    RouteStopItem it;
    it.questId = questId;
    st.items.push_back(std::move(it));
    rp.stops.push_back(std::move(st));
    return rp;
}

const RoadBlocker* FindBlocker(const RoadNavGrid& grid, const std::string& questId) {
    for (const RoadBlocker& rb : grid.blockers()) {
        if (rb.questId == questId) return &rb;
    }
    return nullptr;
}

bool ContainsSubstring(const std::vector<std::string>& items, const std::string& needle) {
    for (const std::string& s : items) {
        if (s.find(needle) != std::string::npos) return true;
    }
    return false;
}

}  // namespace

int main() {
    const fs::path dataDir = fs::path("data");
    assert(fs::exists(dataDir / "strings.json"));

    StringTable strings;
    assert(strings.LoadStringsJsonText(ReadText(dataDir / "strings.json")));
    assert(strings.LoadNamesJsonText(ReadText(dataDir / "names.json")));

    std::unordered_map<std::string, std::vector<WorldVehicleEntry>> allTrucks;
    assert(LoadTrucksMap(dataDir / "roads" / "trucks.json", allTrucks));

    Config cfg;

    // =========================================================================
    // TEST 1: Black River (level_us_01_01) — "Repair Bridge First" Advisor
    // =========================================================================
    {
        LevelInfo blackRiver;
        assert(LoadLevelWithRoads(dataDir, "level_us_01_01", blackRiver));
        assert(blackRiver.roadGrid && blackRiver.roadGrid->loaded());
        const RoadNavGrid& brGrid = *blackRiver.roadGrid;

        // 1A. Wooden Bridge (US_01_01_WOODEN_BRIDGE_TSK)
        const RoadBlocker* woodRb = FindBlocker(brGrid, "US_01_01_WOODEN_BRIDGE_TSK");
        assert(woodRb != nullptr);

        GameState gs;
        gs.valid = true;
        gs.levelId = "level_us_01_01";
        gs.position = Vec3{woodRb->x - 140.0f, 0.0f, woodRb->z + 20.0f};
        gs.forward = Vec3{1.0f, 0.0f, 0.0f};

        RoutePlan woodRoute = MakeSingleStopRoute(woodRb->x + 140.0f, woodRb->z - 20.0f);
        SaveState save;
        save.valid = true;

        std::vector<TripSuggestion> quickWins;
        TripSuggestion qw;
        qw.questId = "US_01_01_WOODEN_BRIDGE_TSK";
        qw.key = "US_01_01_WOODEN_BRIDGE_TSK\nCargoWoodenPlanks";
        quickWins.push_back(qw);

        BridgeFirstAdvice woodAdv = EvaluateBridgeFirstAdvice(
            blackRiver, gs, save, cfg, strings, woodRoute, 0ULL, &quickWins);
        std::cout << "[INFO] Wooden Bridge advice: active=" << woodAdv.active
                  << " id=" << woodAdv.blockerQuestId
                  << " title=\"" << woodAdv.blockerTitle << "\""
                  << " blocked=" << static_cast<int>(woodAdv.blockedRouteMeters) << "m"
                  << " unblocked=" << static_cast<int>(woodAdv.unblockedRouteMeters) << "m"
                  << " saved=" << static_cast<int>(woodAdv.detourSavedMeters) << "m"
                  << " slots=" << woodAdv.totalSlots
                  << " headline=\"" << woodAdv.headline << "\"\n";

        assert(woodAdv.active);
        assert(woodAdv.blockerQuestId == "US_01_01_WOODEN_BRIDGE_TSK");
        assert(woodAdv.blockerTitle == "Wooden Bridge");
        assert(woodAdv.infraTag == "BRIDGE");
        assert(woodAdv.detourSavedMeters > 700.0f);
        assert(woodAdv.blockedRouteMeters > woodAdv.unblockedRouteMeters + 700.0f);
        assert(woodAdv.questUnblocked);
        assert(woodAdv.missingPrereqTitle.empty());
        assert(ContainsSubstring(woodAdv.neededCargos, "2x Wooden Planks"));
        assert(woodAdv.totalSlots == 2);
        assert(woodAdv.bundleKey == "US_01_01_WOODEN_BRIDGE_TSK\nCargoWoodenPlanks");
        assert(woodAdv.headline.find("Wooden Bridge") != std::string::npos);
        assert(woodAdv.headline.find("saves") != std::string::npos);

        // Partial delivery progress: 1/2 Wooden Planks already delivered
        {
            SaveState partialSave = save;
            ObjectiveState obj;
            obj.id = "US_01_01_WOODEN_BRIDGE_TSK";
            obj.stageIndex = 0;
            obj.cargos.push_back(
                CargoNeed{"level_us_01_01", "US_01_01_WOODEN_BRIDGE_A", "CargoWoodenPlanks", 1, 2, 1});
            partialSave.active.push_back(std::move(obj));
            BridgeFirstAdvice partialAdv = EvaluateBridgeFirstAdvice(
                blackRiver, gs, partialSave, cfg, strings, woodRoute);
            assert(partialAdv.active);
            assert(ContainsSubstring(partialAdv.neededCargos, "1x Wooden Planks"));
            assert(partialAdv.totalSlots == 1);
        }

        // Suppress when bridge quest is marked finished in save.finished
        {
            SaveState doneSave = save;
            doneSave.finished.insert("US_01_01_WOODEN_BRIDGE_TSK");
            BridgeFirstAdvice doneAdv = EvaluateBridgeFirstAdvice(
                blackRiver, gs, doneSave, cfg, strings, woodRoute);
            assert(!doneAdv.active);
        }

        // Suppress when player is already tracking the bridge quest itself
        {
            SaveState trackedSave = save;
            trackedSave.tracked = "US_01_01_WOODEN_BRIDGE_TSK";
            BridgeFirstAdvice trackedAdv = EvaluateBridgeFirstAdvice(
                blackRiver, gs, trackedSave, cfg, strings, woodRoute);
            assert(!trackedAdv.active);
        }

        // Suppress when detour savings threshold exceeds actual detour
        {
            Config highThresh = cfg;
            highThresh.bridgeFirstDetourMeters = 10000.0f;
            BridgeFirstAdvice suppressedAdv = EvaluateBridgeFirstAdvice(
                blackRiver, gs, save, highThresh, strings, woodRoute);
            assert(!suppressedAdv.active);
        }

        std::cout << "[PASS] Black River Wooden Bridge Bridge-First Advisor\n";

        // 1B. Main River Bridge (US_01_01_BUILD_A_BRIDGE_OBJ)
        const RoadBlocker* mainRb = FindBlocker(brGrid, "US_01_01_BUILD_A_BRIDGE_OBJ");
        assert(mainRb != nullptr);

        GameState gsMain = gs;
        gsMain.position = Vec3{mainRb->x - 130.0f, 0.0f, mainRb->z + 10.0f};
        RoutePlan mainRoute = MakeSingleStopRoute(mainRb->x + 130.0f, mainRb->z - 10.0f);

        // Before Watchtower prerequisite is completed -> questUnblocked == false
        BridgeFirstAdvice mainLockedAdv =
            EvaluateBridgeFirstAdvice(blackRiver, gsMain, save, cfg, strings, mainRoute);
        std::cout << "[INFO] Main River Bridge advice: active=" << mainLockedAdv.active
                  << " id=" << mainLockedAdv.blockerQuestId
                  << " title=\"" << mainLockedAdv.blockerTitle << "\""
                  << " blocked=" << static_cast<int>(mainLockedAdv.blockedRouteMeters) << "m"
                  << " unblocked=" << static_cast<int>(mainLockedAdv.unblockedRouteMeters) << "m"
                  << " saved=" << static_cast<int>(mainLockedAdv.detourSavedMeters) << "m"
                  << " unblockedQuest=" << mainLockedAdv.questUnblocked
                  << " missingPrereq=\"" << mainLockedAdv.missingPrereqTitle << "\""
                  << " slots=" << mainLockedAdv.totalSlots
                  << " headline=\"" << mainLockedAdv.headline << "\"\n";

        assert(mainLockedAdv.active);
        assert(mainLockedAdv.blockerQuestId == "US_01_01_BUILD_A_BRIDGE_OBJ");
        assert(mainLockedAdv.infraTag == "BRIDGE");
        assert(mainLockedAdv.detourSavedMeters > 4000.0f);
        assert(!mainLockedAdv.questUnblocked);
        assert(mainLockedAdv.missingPrereqTitle == "The Watchtower");
        assert(ContainsSubstring(mainLockedAdv.neededCargos, "1x Metal Beams"));
        assert(ContainsSubstring(mainLockedAdv.neededCargos, "2x Wooden Planks"));
        assert(mainLockedAdv.totalSlots == 4);
        assert(!mainLockedAdv.bundleKey.empty());

        // After Watchtower prerequisite is completed -> questUnblocked == true
        SaveState watchtowerDoneSave = save;
        watchtowerDoneSave.finished.insert("US_01_01_EXPLORING_WATCHTOWER_OBJ");
        BridgeFirstAdvice mainOpenAdv = EvaluateBridgeFirstAdvice(
            blackRiver, gsMain, watchtowerDoneSave, cfg, strings, mainRoute);
        assert(mainOpenAdv.active);
        assert(mainOpenAdv.blockerQuestId == "US_01_01_BUILD_A_BRIDGE_OBJ");
        assert(mainOpenAdv.questUnblocked);
        assert(mainOpenAdv.missingPrereqTitle.empty());

        // Once Main River Bridge is completed -> advice suppressed!
        watchtowerDoneSave.finished.insert("US_01_01_BUILD_A_BRIDGE_OBJ");
        BridgeFirstAdvice mainDoneAdv = EvaluateBridgeFirstAdvice(
            blackRiver, gsMain, watchtowerDoneSave, cfg, strings, mainRoute);
        assert(!mainDoneAdv.active);

        std::cout << "[PASS] Black River Main River Bridge Bridge-First Advisor\n";

        // 1C. Mountain Bridge (US_01_01_MOUNTAIN_BRIDGE_TSK): verifies Concrete Blocks + Metal Beams
        const RoadBlocker* mtnRb = FindBlocker(brGrid, "US_01_01_MOUNTAIN_BRIDGE_TSK");
        assert(mtnRb != nullptr);
        GameState gsMtn = gs;
        gsMtn.position = Vec3{mtnRb->x - 72.0f, 0.0f, mtnRb->z - 44.0f};
        RoutePlan mtnRoute = MakeSingleStopRoute(mtnRb->x + 12.0f, mtnRb->z + 84.0f);
        BridgeFirstAdvice mtnAdv =
            EvaluateBridgeFirstAdvice(blackRiver, gsMtn, save, cfg, strings, mtnRoute);
        std::cout << "[INFO] Mountain Bridge advice: active=" << mtnAdv.active
                  << " id=" << mtnAdv.blockerQuestId
                  << " blocked=" << static_cast<int>(mtnAdv.blockedRouteMeters) << "m"
                  << " unblocked=" << static_cast<int>(mtnAdv.unblockedRouteMeters) << "m"
                  << " saved=" << static_cast<int>(mtnAdv.detourSavedMeters) << "m"
                  << " slots=" << mtnAdv.totalSlots
                  << " headline=\"" << mtnAdv.headline << "\"\n";
        assert(mtnAdv.active);
        assert(mtnAdv.blockerQuestId == "US_01_01_MOUNTAIN_BRIDGE_TSK");
        assert(mtnAdv.infraTag == "BRIDGE");
        assert(mtnAdv.detourSavedMeters >= cfg.bridgeFirstDetourMeters);
        assert(ContainsSubstring(mtnAdv.neededCargos, "1x Metal Beams"));
        assert(ContainsSubstring(mtnAdv.neededCargos, "2x Concrete Blocks"));
        assert(mtnAdv.totalSlots == 4);
        assert(!mtnAdv.questUnblocked);  // Blocked by US_01_01_EXPLORE_GARAGE_OBJ

        // 1D. Road Block (US_01_01_ROAD_BLOCKAGE_TSK): verifies ROADBLOCK infraTag & "Clear ..." verb
        {
            const RoadBlocker* blkRb = FindBlocker(brGrid, "US_01_01_ROAD_BLOCKAGE_TSK");
            assert(blkRb != nullptr);
            GameState gsBlk = gs;
            gsBlk.position = Vec3{blkRb->x - 80.0f, 0.0f, blkRb->z};
            RoutePlan blkRoute = MakeSingleStopRoute(blkRb->x + 60.0f, blkRb->z);
            Config lowCfg = cfg;
            lowCfg.bridgeFirstDetourMeters = 150.0f;
            BridgeFirstAdvice blkAdv =
                EvaluateBridgeFirstAdvice(blackRiver, gsBlk, save, lowCfg, strings, blkRoute);
            assert(blkAdv.active);
            assert(blkAdv.blockerQuestId == "US_01_01_ROAD_BLOCKAGE_TSK");
            assert(blkAdv.infraTag == "ROADBLOCK");
            assert(blkAdv.headline.rfind("Clear ", 0) == 0);
            assert(blkAdv.questUnblocked);
            assert(ContainsSubstring(blkAdv.neededCargos, "2x Service Spare Parts"));
        }

        // 1E. Built bridge deck must NOT emit false DeepWater hazards when builtBlockerMask is set
        {
            std::set<std::string> woodDone = {"US_01_01_WOODEN_BRIDGE_TSK"};
            const BlockerMasks masks = brGrid.ComputeBlockerMasks(&woodDone, true);
            RoadPathResult builtWoodPath = brGrid.FindPath(
                woodRb->x - 140.0f, woodRb->z + 20.0f, -33.4f, 76.7f, &woodDone, true);
            assert(builtWoodPath.valid && !builtWoodPath.crossedBuiltBlockerQuestIds.empty());
            RouteHazardSummary deckHz = AnalyzeRouteHazards(
                builtWoodPath.points, woodRb->x - 140.0f, woodRb->z + 20.0f, true, brGrid,
                masks.activeMask, masks.builtMask, false);
            assert(deckHz.valid);
            assert(!deckHz.hasWater);
        }

        std::cout << "[PASS] Black River Mountain Bridge, Road Block & Built-Bridge Deck Check\n";
    }

    // =========================================================================
    // TEST 2: Pedro Bay (level_us_02_04_new) & Island Lake — Route Terrain Hazard Scanner
    // =========================================================================
    {
        LevelInfo pedro;
        assert(LoadLevelWithRoads(dataDir, "level_us_02_04_new", pedro));
        assert(pedro.roadGrid && pedro.roadGrid->loaded());
        const RoadNavGrid& pGrid = *pedro.roadGrid;

        const Zone* zStart = pedro.FindZone("MAP_TRANSITION_02_04_A");
        const Zone* zDrill = pedro.FindZone("US_02_04_DRILLING_SITE");
        const Zone* zBoat = pedro.FindZone("US_02_04_BOAT_STATION");
        assert(zStart != nullptr && zDrill != nullptr && zBoat != nullptr);

        // Route across Pedro Bay from Gateway -> Boat Station -> Drilling Site
        RoadPathResult leg1 = pGrid.FindPath(zStart->x, zStart->z, zBoat->x, zBoat->z);
        RoadPathResult leg2 = pGrid.FindPath(zBoat->x, zBoat->z, zDrill->x, zDrill->z);
        assert(leg1.valid && leg1.points.size() >= 2);
        assert(leg2.valid && leg2.points.size() >= 2);

        RoutePlan pedroPlan;
        pedroPlan.active = true;
        pedroPlan.activeStopIndex = 0;
        {
            RouteStop s1;
            s1.stepNumber = 1;
            s1.x = zBoat->x;
            s1.z = zBoat->z;
            s1.legPoints = leg1.points;
            pedroPlan.stops.push_back(std::move(s1));

            RouteStop s2;
            s2.stepNumber = 2;
            s2.x = zDrill->x;
            s2.z = zDrill->z;
            s2.legPoints = leg2.points;
            pedroPlan.stops.push_back(std::move(s2));
        }

        GameState gsPedro;
        gsPedro.valid = true;
        gsPedro.levelId = "level_us_02_04_new";
        gsPedro.position = Vec3{zStart->x, 0.0f, zStart->z};

        // Real terrain layers from the level pak rasters must be present on this grid.
        assert(pGrid.HasTerrainLayers());

        RouteHazardSummary hz = AnalyzeRouteHazards(pedro, gsPedro, pedroPlan);
        std::cout << "[INFO] Pedro Bay hazards: valid=" << hz.valid
                  << " count=" << hz.hazards.size()
                  << " nearest=" << static_cast<int>(hz.nearestHazardMeters) << "m"
                  << " worstCost=" << hz.worstCost
                  << " prepTag=\"" << hz.prepTag << "\""
                  << " badge=\"" << hz.adviceBadge << "\""
                  << " flags(mud=" << hz.hasMud << ",water=" << hz.hasWater
                  << ",slope=" << hz.hasSlope << ",snow=" << hz.hasSnow << ")\n";
        for (size_t i = 0; i < hz.hazards.size(); ++i) {
            const auto& h = hz.hazards[i];
            std::cout << "  hazard[" << i << "] kind=" << static_cast<int>(h.kind)
                      << " dist=" << static_cast<int>(h.distAlongRouteMeters) << "m"
                      << " span=" << static_cast<int>(h.spanMeters) << "m"
                      << " sev=" << h.severity << " pos=(" << h.x << "," << h.z << ")\n";
        }

        // Winter map (snow present): the road itself is extrudable ground -> must NOT be
        // reported as DeepMud from the extrude layer (only real deep water/snow/slope).
        assert(hz.valid);
        assert(hz.hazards.size() <= 6);
        assert(!hz.hasMud);
        if (hz.hazards.empty()) {
            assert(hz.prepTag == "CLEAN ROAD");
            assert(hz.nearestHazardMeters < 0.0f);
        } else {
            assert(hz.nearestHazardMeters >= 0.0f);
            assert(std::fabs(hz.nearestHazardMeters - hz.hazards.front().distAlongRouteMeters) <
                   0.01f);
            assert(hz.prepTag != "CLEAN ROAD" && !hz.adviceBadge.empty());
        }
        for (size_t i = 0; i < hz.hazards.size(); ++i) {
            assert(hz.hazards[i].kind != HazardKind::DeepMud);  // winter map: no extrude mud
            assert(hz.hazards[i].severity > 0.0f && hz.hazards[i].severity <= 1.0f);
            assert(hz.hazards[i].spanMeters >= 8.0f);
            if (i > 0) {
                assert(hz.hazards[i].distAlongRouteMeters >=
                       hz.hazards[i - 1].distAlongRouteMeters);
            }
        }

        // Real DeepWater: a polyline crossing a cell with real water depth > 1.6 m
        // (water_height_map - height_map) must report a DeepWater hazard and the WATER badge.
        {
            const float halfX = pGrid.mapX() * 0.5f;
            const float halfZ = pGrid.mapZ() * 0.5f;
            bool foundDeep = false;
            float dwx = 0.0f, dwz = 0.0f;
            for (int iz = 10; iz < pGrid.gridH() - 10 && !foundDeep; iz += 2) {
                for (int ix = 20; ix < pGrid.gridW() - 20 && !foundDeep; ix += 2) {
                    const float wx = (static_cast<float>(ix) + 0.5f) * pGrid.cellMeters() - halfX;
                    const float wz = (static_cast<float>(iz) + 0.5f) * pGrid.cellMeters() - halfZ;
                    if (pGrid.SampleWaterClassAt(wx, wz) == 2 &&
                        pGrid.SampleWaterClassAt(wx + 8.0f, wz) == 2 &&
                        pGrid.SampleWaterClassAt(wx + 16.0f, wz) == 2) {
                        dwx = wx;
                        dwz = wz;
                        foundDeep = true;
                    }
                }
            }
            assert(foundDeep);
            RouteHazardSummary wzHz = AnalyzeRouteHazards(
                {Vec2{dwx, dwz}, Vec2{dwx + 16.0f, dwz}}, dwx, dwz, true, pGrid, 0ULL, 0ULL, true);
            assert(wzHz.valid && wzHz.hasWater && !wzHz.hazards.empty());
            assert(wzHz.hazards.front().kind == HazardKind::DeepWater);
            assert(wzHz.adviceBadge == "WATER / SNORKEL");
        }

        // Verify trimming ahead of player: moving forward along leg1 reduces distance to hazards
        if (leg1.points.size() >= 4) {
            const Vec2 midPt = leg1.points[leg1.points.size() / 2];
            RouteHazardSummary hzFull =
                AnalyzeRouteHazards(leg1.points, zStart->x, zStart->z, true, pGrid, 0ULL, 0ULL, true);
            RouteHazardSummary hzMid =
                AnalyzeRouteHazards(leg1.points, midPt.x, midPt.z, true, pGrid, 0ULL, 0ULL, true);
            assert(hzFull.valid && hzMid.valid);
            if (!hzFull.hazards.empty() && !hzMid.hazards.empty() &&
                hzFull.nearestHazardMeters > 100.0f) {
                assert(hzMid.nearestHazardMeters < hzFull.nearestHazardMeters ||
                       hzMid.hazards.size() <= hzFull.hazards.size());
            }
        }

        // Verify a short clean tarmac road segment produces "CLEAN ROAD"
        // Find a paved cell run on Pedro Bay and build a short 40m polyline on clean road
        {
            Vec2 cleanA{}, cleanB{};
            bool foundClean = false;
            const float halfX = pGrid.mapX() * 0.5f;
            const float halfZ = pGrid.mapZ() * 0.5f;
            for (int iz = 10; iz < pGrid.gridH() - 10 && !foundClean; iz += 2) {
                for (int ix = 10; ix < pGrid.gridW() - 25 && !foundClean; ix += 2) {
                    const float wx = (static_cast<float>(ix) + 0.5f) * pGrid.cellMeters() - halfX;
                    const float wz = (static_cast<float>(iz) + 0.5f) * pGrid.cellMeters() - halfZ;
                    bool allClean = true;
                    for (int k = 0; k <= 10; ++k) {
                        const float c = pGrid.SampleCostAt(wx + k * 4.0f, wz);
                        if (!(c > 0.0f && c <= 1.5f)) {
                            allClean = false;
                            break;
                        }
                    }
                    if (allClean) {
                        cleanA = Vec2{wx, wz};
                        cleanB = Vec2{wx + 40.0f, wz};
                        foundClean = true;
                    }
                }
            }
            assert(foundClean);
            RouteHazardSummary cleanHz =
                AnalyzeRouteHazards({cleanA, cleanB}, cleanA.x, cleanA.z, true, pGrid, 0ULL, 0ULL, true);
            assert(cleanHz.valid);
            assert(cleanHz.hazards.empty());
            assert(cleanHz.nearestHazardMeters < 0.0f);
            assert(cleanHz.prepTag == "CLEAN ROAD");
            assert(cleanHz.adviceBadge.empty());
        }

        // Also test a pure offroad mud stretch on Island Lake (non-snow map -> DeepMud / MUD / WINCH)
        {
            LevelInfo islandLake;
            assert(LoadLevelWithRoads(dataDir, "level_us_01_03", islandLake));
            const RoadNavGrid& ilGrid = *islandLake.roadGrid;
            const Zone* zDs1 = islandLake.FindZone("US_01_03_ABANDONED_DS_01");
            const Zone* zDs3 = islandLake.FindZone("US_01_03_ABANDONED_DS_03");
            assert(zDs1 != nullptr && zDs3 != nullptr);
            // Straight cross-swamp polyline guarantees deep mud/swamp stretches get clustered cleanly
            std::vector<Vec2> swampLine = {Vec2{zDs1->x, zDs1->z}, Vec2{zDs3->x, zDs3->z}};
            RouteHazardSummary ilHz = AnalyzeRouteHazards(
                swampLine, zDs1->x, zDs1->z, true, ilGrid, 0ULL, 0ULL, false);
            assert(ilHz.valid);
            assert(!ilHz.hazards.empty() && ilHz.hazards.size() <= 6);
            assert(ilHz.hasMud || ilHz.hasWater);
            assert(!ilHz.hasSnow);
            std::cout << "[INFO] Island Lake cross-swamp hazards: count=" << ilHz.hazards.size()
                      << " prepTag=\"" << ilHz.prepTag << "\" badge=\"" << ilHz.adviceBadge << "\"\n";
        }

        // Real summer-map mud: a straight line through a real deep-mud field (extrude_map 255)
        // on Black River must report DeepMud with the MUD / WINCH badge.
        {
            LevelInfo blackRiver;
            assert(LoadLevelWithRoads(dataDir, "level_us_01_01", blackRiver));
            const RoadNavGrid& brGrid = *blackRiver.roadGrid;
            const float halfX = brGrid.mapX() * 0.5f;
            const float halfZ = brGrid.mapZ() * 0.5f;
            bool foundMud = false;
            float mx0 = 0.0f, mz0 = 0.0f;
            for (int iz = 10; iz < brGrid.gridH() - 10 && !foundMud; iz += 2) {
                for (int ix = 10; ix < brGrid.gridW() - 12 && !foundMud; ix += 2) {
                    const float wx = (static_cast<float>(ix) + 0.5f) * brGrid.cellMeters() - halfX;
                    const float wz = (static_cast<float>(iz) + 0.5f) * brGrid.cellMeters() - halfZ;
                    if (brGrid.SampleMudClassAt(wx, wz) == 2 &&
                        brGrid.SampleMudClassAt(wx + 12.0f, wz) == 2 &&
                        brGrid.SampleMudClassAt(wx + 24.0f, wz) == 2) {
                        mx0 = wx;
                        mz0 = wz;
                        foundMud = true;
                    }
                }
            }
            assert(foundMud);
            RouteHazardSummary mudHz = AnalyzeRouteHazards(
                {Vec2{mx0, mz0}, Vec2{mx0 + 24.0f, mz0}}, mx0, mz0, true, brGrid, 0ULL, 0ULL,
                false);
            assert(mudHz.valid && mudHz.hasMud && !mudHz.hazards.empty());
            assert(mudHz.hazards.front().kind == HazardKind::DeepMud);
            assert(mudHz.adviceBadge == "MUD / WINCH");
        }

        std::cout << "[PASS] Pedro Bay & Island Lake Route Terrain Hazard Scanner\n";
    }

    // =========================================================================
    // TEST 3: Island Lake (level_us_01_03) & Drummond Island (level_us_01_04_new)
    //         — Smart Recovery / Fuel / Damage Advisor
    // =========================================================================
    {
        // 3A. Island Lake (level_us_01_03): NO garage, NO fuel station — pure free trailers!
        LevelInfo islandLake;
        assert(LoadLevelWithRoads(dataDir, "level_us_01_03", islandLake));
        std::vector<WorldVehicleEntry> ilVehicles = allTrucks["level_us_01_03"];
        assert(!ilVehicles.empty());

        GameState gs;
        gs.valid = true;
        gs.levelId = "level_us_01_03";
        gs.position = Vec3{180.0f, 0.0f, -200.0f};
        gs.forward = Vec3{0.0f, 0.0f, 1.0f};

        // Inject a synthetic WATER TANKER and an EMPTY fuel trailer right next to the player (15m!)
        // to prove both are strictly ignored.
        {
            WorldVehicleEntry waterTank;
            waterTank.id = "semitrailer_watertank";
            waterTank.displayName = "Water Tank Semi-Trailer";
            waterTank.kind = "fuel_trailer";
            waterTank.levelId = "level_us_01_03";
            waterTank.x = gs.position.x + 15.0f;
            waterTank.z = gs.position.z;
            waterTank.fuelLitres = 2000.0f;
            ilVehicles.push_back(waterTank);

            WorldVehicleEntry emptyFuel;
            emptyFuel.id = "trailer_oiltank";
            emptyFuel.displayName = "Fuel Trailer";
            emptyFuel.kind = "fuel_trailer";
            emptyFuel.levelId = "level_us_01_03";
            emptyFuel.x = gs.position.x - 15.0f;
            emptyFuel.z = gs.position.z;
            emptyFuel.fuelLitres = 0.0f;
            ilVehicles.push_back(emptyFuel);
        }

        SaveState save;
        save.valid = true;
        RoutePlan emptyRoute;

        // Healthy rig -> active == false
        gs.fuelValid = true;
        gs.fuelCur = 240.0f;
        gs.fuelMax = 300.0f;
        gs.fuelRangeKm = 4.5f;
        gs.truckIntegrity = 0.92f;
        gs.isSubmerged = false;
        gs.isSteaming = false;
        RecoveryAdvice healthyAdv = EvaluateRecoveryAdvice(
            islandLake, gs, save, cfg, strings, emptyRoute, &ilVehicles);
        assert(!healthyAdv.active);
        assert(healthyAdv.severity == RecoveryAdvice::Severity::None);
        assert(healthyAdv.need == RecoveryAdvice::NeedKind::None);

        // Low fuel (22%) -> finds real free fuel trailer, NOT water tanker and NOT empty trailer!
        gs.fuelCur = 66.0f;
        RecoveryAdvice lowFuelAdv = EvaluateRecoveryAdvice(
            islandLake, gs, save, cfg, strings, emptyRoute, &ilVehicles);
        std::cout << "[INFO] Island Lake Low Fuel: reason=\"" << lowFuelAdv.reason
                  << "\" target=\"" << lowFuelAdv.targetName
                  << "\" dist=" << static_cast<int>(lowFuelAdv.roadDistMeters) << "m"
                  << " freeTrailer=" << lowFuelAdv.isFreeTrailer << "\n";
        assert(lowFuelAdv.active);
        assert(lowFuelAdv.severity == RecoveryAdvice::Severity::Caution);
        assert(lowFuelAdv.need == RecoveryAdvice::NeedKind::Fuel);
        assert(lowFuelAdv.reason == "LOW FUEL (22%)");
        assert(lowFuelAdv.isFreeTrailer);
        assert(lowFuelAdv.targetName.find("Water") == std::string::npos);
        assert(lowFuelAdv.roadDistMeters > 50.0f);  // Must NOT have picked the 15m decoys!
        assert(std::isfinite(lowFuelAdv.relAngleRad));

        // Critical fuel (10%) -> Severity::Critical
        gs.fuelCur = 30.0f;
        RecoveryAdvice critFuelAdv = EvaluateRecoveryAdvice(
            islandLake, gs, save, cfg, strings, emptyRoute, &ilVehicles);
        assert(critFuelAdv.active);
        assert(critFuelAdv.severity == RecoveryAdvice::Severity::Critical);
        assert(critFuelAdv.need == RecoveryAdvice::NeedKind::Fuel);
        assert(critFuelAdv.isFreeTrailer);

        // LowFuelForRoute when tank is healthy (45%) but active route exceeds range
        gs.fuelCur = 135.0f;
        gs.fuelRangeKm = 0.8f;
        RoutePlan longRoute;
        longRoute.active = true;
        longRoute.totalMeters = 1400.0f;
        longRoute.lowFuelForRoute = true;
        RecoveryAdvice routeFuelAdv = EvaluateRecoveryAdvice(
            islandLake, gs, save, cfg, strings, longRoute, &ilVehicles);
        assert(routeFuelAdv.active);
        assert(routeFuelAdv.severity == RecoveryAdvice::Severity::Caution);
        assert(routeFuelAdv.need == RecoveryAdvice::NeedKind::LowFuelForRoute);
        assert(routeFuelAdv.isFreeTrailer);

        // Rig damaged (< 0.45 -> 0.34) -> finds real free Service Trailer (trailer_service_2)
        gs.fuelCur = 250.0f;
        gs.fuelRangeKm = 5.0f;
        gs.truckIntegrity = 0.34f;
        RecoveryAdvice damageAdv = EvaluateRecoveryAdvice(
            islandLake, gs, save, cfg, strings, emptyRoute, &ilVehicles);
        std::cout << "[INFO] Island Lake Damage: reason=\"" << damageAdv.reason
                  << "\" target=\"" << damageAdv.targetName
                  << "\" dist=" << static_cast<int>(damageAdv.roadDistMeters) << "m"
                  << " freeTrailer=" << damageAdv.isFreeTrailer << "\n";
        assert(damageAdv.active);
        assert(damageAdv.severity == RecoveryAdvice::Severity::Caution);
        assert(damageAdv.need == RecoveryAdvice::NeedKind::Repair);
        assert(damageAdv.reason == "DAMAGED RIG (34%)");
        assert(damageAdv.targetName == "Service Trailer");
        assert(damageAdv.isFreeTrailer);
        assert(damageAdv.roadDistMeters > 50.0f);

        // Engine steaming even when truckIntegrity is unknown (< 0) -> Critical Repair
        gs.truckIntegrity = -1.0f;
        gs.isSteaming = true;
        RecoveryAdvice steamAdv = EvaluateRecoveryAdvice(
            islandLake, gs, save, cfg, strings, emptyRoute, &ilVehicles);
        assert(steamAdv.active);
        assert(steamAdv.severity == RecoveryAdvice::Severity::Critical);
        assert(steamAdv.need == RecoveryAdvice::NeedKind::Repair);
        assert(steamAdv.reason == "ENGINE STEAMING");
        assert(steamAdv.targetName == "Service Trailer");
        gs.isSteaming = false;

        // Engine submerged -> Severity::Critical, NeedKind::Submerged
        gs.truckIntegrity = 0.85f;
        gs.isSubmerged = true;
        RecoveryAdvice subAdv = EvaluateRecoveryAdvice(
            islandLake, gs, save, cfg, strings, emptyRoute, &ilVehicles);
        std::cout << "[INFO] Island Lake Submerged: reason=\"" << subAdv.reason
                  << "\" target=\"" << subAdv.targetName
                  << "\" dist=" << static_cast<int>(subAdv.roadDistMeters) << "m\n";
        assert(subAdv.active);
        assert(subAdv.severity == RecoveryAdvice::Severity::Critical);
        assert(subAdv.need == RecoveryAdvice::NeedKind::Submerged);
        assert(subAdv.reason == "ENGINE SUBMERGED");
        assert(subAdv.targetName == "Service Trailer");
        assert(subAdv.isFreeTrailer);

        // 3B. Drummond Island (level_us_01_04_new): also verify fuel semi + service trailer + water decoy
        LevelInfo drummond;
        assert(LoadLevelWithRoads(dataDir, "level_us_01_04_new", drummond));
        std::vector<WorldVehicleEntry> drVehicles = allTrucks["level_us_01_04_new"];
        assert(!drVehicles.empty());

        GameState gsDr;
        gsDr.valid = true;
        gsDr.levelId = "level_us_01_04_new";
        gsDr.position = Vec3{0.0f, 0.0f, -120.0f};
        gsDr.forward = Vec3{1.0f, 0.0f, 0.0f};
        gsDr.fuelValid = true;
        gsDr.fuelCur = 200.0f;
        gsDr.fuelMax = 250.0f;
        gsDr.truckIntegrity = 0.95f;

        // Add water tanker right on top of player
        WorldVehicleEntry drWater;
        drWater.id = "trailer_watertank";
        drWater.kind = "fuel_trailer";
        drWater.levelId = "level_us_01_04_new";
        drWater.x = gsDr.position.x + 10.0f;
        drWater.z = gsDr.position.z;
        drWater.fuelLitres = 1800.0f;
        drVehicles.push_back(drWater);

        assert(!EvaluateRecoveryAdvice(drummond, gsDr, save, cfg, strings, emptyRoute, &drVehicles)
                    .active);

        // Low fuel near Fuel Semi (195, -361) & Fuel Station (182, -347)
        gsDr.position = Vec3{200.0f, 0.0f, -380.0f};
        drVehicles.back().x = gsDr.position.x + 10.0f;
        drVehicles.back().z = gsDr.position.z;
        gsDr.fuelCur = 40.0f;  // 16%
        RecoveryAdvice drFuel = EvaluateRecoveryAdvice(
            drummond, gsDr, save, cfg, strings, emptyRoute, &drVehicles);
        assert(drFuel.active);
        assert(drFuel.need == RecoveryAdvice::NeedKind::Fuel);
        assert(drFuel.targetName.find("Water") == std::string::npos);
        assert(drFuel.roadDistMeters >= 15.0f);

        // Damaged on Drummond Island -> finds Service Trailer at (-50.45, -98.84)
        gsDr.position = Vec3{0.0f, 0.0f, -120.0f};
        gsDr.fuelCur = 220.0f;
        gsDr.truckIntegrity = 0.30f;
        RecoveryAdvice drRepair = EvaluateRecoveryAdvice(
            drummond, gsDr, save, cfg, strings, emptyRoute, &drVehicles);
        assert(drRepair.active);
        assert(drRepair.need == RecoveryAdvice::NeedKind::Repair);
        assert(drRepair.targetName == "Service Trailer");
        assert(drRepair.isFreeTrailer);

        // 3C. Locked garage exclusion: verify locked garage is ignored until unlock quest finishes
        LevelInfo lockedGarageTest = islandLake;
        Zone fakeGarage;
        fakeGarage.name = "FAKE_LOCKED_GARAGE";
        fakeGarage.label = "FAKE_LOCKED_GARAGE";
        fakeGarage.x = gs.position.x + 20.0f;
        fakeGarage.z = gs.position.z;
        fakeGarage.types = {"garage"};
        fakeGarage.typeMask = kZoneBitGarage;
        lockedGarageTest.zones.push_back(fakeGarage);
        Quest unlockQuest;
        unlockQuest.id = "UNLOCK_FAKE_GARAGE_CNT";
        unlockQuest.unlocks.push_back(QuestUnlock{"level_us_01_03", "FAKE_LOCKED_GARAGE", "garage", {}, {}});
        lockedGarageTest.quests.push_back(unlockQuest);

        GameState gsLock = gs;
        gsLock.isSubmerged = false;
        gsLock.truckIntegrity = 0.30f;
        gsLock.fuelCur = 250.0f;
        RecoveryAdvice lockedAdv = EvaluateRecoveryAdvice(
            lockedGarageTest, gsLock, save, cfg, strings, emptyRoute, &ilVehicles);
        assert(lockedAdv.active);
        assert(lockedAdv.targetName == "Service Trailer");  // Skipped locked garage 20m away!

        SaveState unlockedSave = save;
        unlockedSave.finished.insert("UNLOCK_FAKE_GARAGE_CNT");
        RecoveryAdvice unlockedAdv = EvaluateRecoveryAdvice(
            lockedGarageTest, gsLock, unlockedSave, cfg, strings, emptyRoute, &ilVehicles);
        assert(unlockedAdv.active);
        assert(!unlockedAdv.isFreeTrailer);  // Now picks the unlocked Garage 20m away!
        assert(unlockedAdv.roadDistMeters < 40.0f);

        std::cout << "[PASS] Island Lake & Drummond Island Smart Recovery Advisor\n";
    }

    // =========================================================================
    // TEST 4: Aggregate EvaluateCoPilotAdvisors entry point
    // =========================================================================
    {
        LevelInfo blackRiver;
        assert(LoadLevelWithRoads(dataDir, "level_us_01_01", blackRiver));
        const RoadBlocker* woodRb = FindBlocker(*blackRiver.roadGrid, "US_01_01_WOODEN_BRIDGE_TSK");
        assert(woodRb != nullptr);

        GameState gs;
        gs.valid = true;
        gs.levelId = "level_us_01_01";
        gs.position = Vec3{woodRb->x - 140.0f, 0.0f, woodRb->z + 20.0f};
        gs.forward = Vec3{1.0f, 0.0f, 0.0f};
        gs.fuelValid = true;
        gs.fuelCur = 40.0f;
        gs.fuelMax = 250.0f;  // 16% -> Caution fuel
        gs.truckIntegrity = 0.90f;

        SaveState save;
        save.valid = true;

        MapLogistics logi;
        logi.route = MakeSingleStopRoute(woodRb->x + 140.0f, woodRb->z - 20.0f);
        RoadPathResult rp = blackRiver.roadGrid->FindPath(
            gs.position.x, gs.position.z, woodRb->x + 140.0f, woodRb->z - 20.0f, &save.finished, true);
        assert(rp.valid);
        logi.route.stops[0].legPoints = rp.points;

        CoPilotAdvisoryBundle bundle = EvaluateCoPilotAdvisors(
            blackRiver, gs, save, cfg, strings, logi, &allTrucks["level_us_01_01"]);
        assert(bundle.HasAnyActive());
        assert(bundle.bridgeFirst.active);
        assert(bundle.bridgeFirst.blockerQuestId == "US_01_01_WOODEN_BRIDGE_TSK");
        assert(bundle.routeHazards.valid);
        assert(bundle.recovery.active);
        assert(bundle.recovery.need == RecoveryAdvice::NeedKind::Fuel);

        // Verify cfg.showRouteHazards = false disables route hazard scan
        Config noHzCfg = cfg;
        noHzCfg.showRouteHazards = false;
        CoPilotAdvisoryBundle bundleNoHz = EvaluateCoPilotAdvisors(
            blackRiver, gs, save, noHzCfg, strings, logi, &allTrucks["level_us_01_01"]);
        assert(!bundleNoHz.routeHazards.valid);
        assert(bundleNoHz.bridgeFirst.active);
        assert(bundleNoHz.recovery.active);

        std::cout << "[PASS] Aggregate EvaluateCoPilotAdvisors Bundle\n";
    }

    std::cout << "\nALL CO-PILOT ADVISOR TESTS PASSED!\n";
    return 0;
}
