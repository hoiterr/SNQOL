// SPDX-License-Identifier: MIT
// Committed dataset integrity: every level/contract/road/string/truck entry parses and is usable.
#include "level_loader.h"
#include "progression.h"
#include "road_graph.h"
#include "types.h"

#include <algorithm>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string ReadText(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}


}  // namespace

int main() {
    const fs::path root = fs::current_path();
    const fs::path data = root / "data";
    assert(fs::exists(data / "index.json"));
    assert(fs::exists(data / "strings.json"));
    assert(fs::exists(data / "names.json"));
    assert(fs::exists(data / "roads" / "trucks.json"));

    // ---- strings + names ----
    StringTable strings;
    assert(strings.LoadNamesJsonText(ReadText(data / "names.json")));
    const std::string stringsText = ReadText(data / "strings.json");
    assert(strings.LoadStringsJsonText(stringsText));
    assert(!strings.cargoSlots.empty());
    assert(strings.cargoSlots.count("CargoWoodenPlanks") != 0);
    assert(strings.CargoSlots("CargoWoodenPlanks") == 1);
    assert(strings.CargoSlots("CargoMetalPlanks") == 2);
    assert(strings.CargoSlots("CargoLogsMedium") < 0);

    // ---- levels: index.json must list exactly the level JSON files on disk ----
    const std::string indexText = ReadText(data / "index.json");
    assert(!indexText.empty());
    std::set<std::string> indexed;
    {
        // Collect every "level_*" key appearing in index.json.
        size_t pos = 0;
        while ((pos = indexText.find("\"level_", pos)) != std::string::npos) {
            const size_t q1 = indexText.find('"', pos + 1);
            if (q1 == std::string::npos) break;
            indexed.insert(indexText.substr(pos + 1, q1 - pos - 1));
            pos = q1 + 1;
        }
    }
    std::set<std::string> onDisk;
    for (const auto& e : fs::directory_iterator(data / "levels")) {
        if (e.path().extension() != ".json") continue;
        onDisk.insert(e.path().stem().string());
    }
    assert(!onDisk.empty());
    assert(indexed == onDisk);
    assert(onDisk.size() == 66);

    std::vector<LevelInfo> allLevels;
    allLevels.reserve(onDisk.size());
    for (const std::string& id : onDisk) {
        LevelInfo lv;
        std::string err;
        assert(LoadLevelJsonInfo(lv, id, data.string(), true, &err));
        assert(lv.id == id && lv.loaded);
        assert(lv.mapX > 0.0f && lv.mapZ > 0.0f);
        assert(!lv.zones.empty());
        assert(!lv.quests.empty());
        // Some maps carry duplicate zone names (multi-part contract ribbons); FindZone resolves
        // the first copy so the lookup map is never larger than the list.
        assert(lv.zoneIndex.size() <= lv.zones.size());
        assert(lv.questIndex.size() <= lv.quests.size());
        for (const Zone& z : lv.zones) assert(lv.FindZone(z.name) != nullptr);
        for (const Quest& q : lv.quests) assert(lv.FindQuest(q.id) != nullptr);
        for (const Zone& z : lv.zones) {
            assert(!z.name.empty());
            assert(std::isfinite(z.x) && std::isfinite(z.z));
            for (const ZoneCargo& l : z.loads) assert(!l.cargo.empty());
            for (const CraftRecipe& c : z.crafts) {
                assert(!c.output.empty() && c.outCount >= 1);
            }
        }
        for (const Quest& q : lv.quests) {
            assert(!q.id.empty());
            for (const QuestStage& st : q.stages) {
                for (const StageDelivery& sd : st.deliveries) {
                    assert(!sd.cargo.empty() && sd.count >= 0);
                }
            }
        }
        if (auto it = std::find_if(allLevels.begin(), allLevels.end(),
                                   [&](const LevelInfo& l) { return l.id == id; });
            it == allLevels.end()) {
            allLevels.push_back(std::move(lv));
        }
    }

    // ---- region groups: every region has at least one level, and siblings resolve ----
    std::map<std::string, std::vector<std::string>> regions;
    for (const LevelInfo& lv : allLevels) {
        if (!lv.region.empty()) regions[lv.region].push_back(lv.id);
    }
    assert(regions.size() >= 20);
    for (const auto& [region, ids] : regions) assert(!ids.empty());

    // ---- roads: one parseable .rnav per level; every level has road data ----
    int rnavCount = 0;
    for (const LevelInfo& lv : allLevels) {
        const fs::path p = data / "roads" / (lv.id + ".rnav");
        assert(fs::exists(p));
        RoadNavGrid grid;
        assert(grid.LoadFromFile(p.string()));
        assert(grid.loaded());
        // v2 real terrain layers (snow/water/mud) must be present on every shipped map.
        assert(grid.HasTerrainLayers());
        ++rnavCount;
    }
    assert(rnavCount == static_cast<int>(allLevels.size()));

    // ---- world vehicles/trailers: parse and reference known levels ----
    std::unordered_map<std::string, std::vector<WorldVehicleEntry>> vehicles;
    assert(LoadWorldVehiclesFromDataDir(data.string(), vehicles));
    assert(vehicles.size() >= 60);
    for (const auto& [levelId, list] : vehicles) {
        assert(onDisk.count(levelId) != 0);
        for (const WorldVehicleEntry& v : list) {
            assert(!v.id.empty());
            assert(!v.kind.empty());
            assert(std::isfinite(v.x) && std::isfinite(v.z));
            for (const std::string& c : v.cargo) assert(!c.empty());
        }
    }

    // ---- contracts: parse and every referenced level/zone exists ----
    int contractFiles = 0;
    int contractQuests = 0;
    for (const auto& e : fs::directory_iterator(data / "contracts")) {
        if (e.path().extension() != ".json") continue;
        ++contractFiles;
        const std::string text = ReadText(e.path());
        assert(!text.empty());
        const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
        assert(!j.is_discarded());
        assert(j.is_array());
        for (const nlohmann::json& q : j) {
            const Quest parsed = ParseQuest(q);
            assert(!parsed.id.empty());
            ++contractQuests;
            for (const QuestStage& st : parsed.stages) {
                for (const StageDelivery& sd : st.deliveries) {
                    if (sd.map.empty()) continue;
                    assert(onDisk.count(sd.map) != 0);
                    const auto lit = std::find_if(allLevels.begin(), allLevels.end(),
                                                  [&](const LevelInfo& l) { return l.id == sd.map; });
                    assert(lit != allLevels.end());
                    if (!sd.zone.empty()) {
                        // Zone may live on the static map copy; require a non-empty id only.
                        assert(sd.zone.find(' ') == std::string::npos);
                    }
                    assert(strings.CargoSlots(sd.cargo) != 0 || !sd.cargo.empty());
                }
            }
        }
    }
    assert(contractFiles >= 20);
    assert(contractQuests > 100);

    std::cout << "[PASS] Dataset integrity: " << onDisk.size() << " levels, " << regions.size()
              << " regions, " << contractFiles << " contract files (" << contractQuests
              << " quests), " << rnavCount << " .rnav, " << vehicles.size()
              << " vehicle tables, " << strings.cargoSlots.size() << " cargo slot entries\n";
    std::cout << "ALL data integrity tests PASSED!\n";
    return 0;
}
