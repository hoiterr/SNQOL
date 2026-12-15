// SPDX-License-Identifier: MIT
#include "level_loader.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string_view>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

fs::path Utf8ToPath(const std::string& utf8) {
    return fs::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string PathToUtf8(const fs::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string ReadFileTextPath(const fs::path& path) {
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) return {};
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    } catch (...) {
        return {};
    }
}

const json& EmptyArray() {
    static const json empty = json::array();
    return empty;
}

const json& GetArray(const json& j, const char* key) {
    if (!j.is_object()) return EmptyArray();
    const auto it = j.find(key);
    return (it != j.end() && it->is_array()) ? *it : EmptyArray();
}

std::string GetString(const json& j, const char* key, std::string fallback = {}) {
    if (!j.is_object()) return fallback;
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return fallback;
    return it->get<std::string>();
}

int GetInt(const json& j, const char* key, int fallback = 0) {
    if (!j.is_object()) return fallback;
    const auto it = j.find(key);
    if (it == j.end() || it->is_null()) return fallback;
    constexpr int64_t kMinInt = static_cast<int64_t>(std::numeric_limits<int>::min());
    constexpr int64_t kMaxInt = static_cast<int64_t>(std::numeric_limits<int>::max());
    if (it->is_number_integer()) {
        const int64_t v = it->get<int64_t>();
        return static_cast<int>(std::clamp(v, kMinInt, kMaxInt));
    }
    if (it->is_number_unsigned()) {
        const uint64_t v = it->get<uint64_t>();
        return static_cast<int>(std::min(v, static_cast<uint64_t>(kMaxInt)));
    }
    if (it->is_number_float()) {
        const double v = it->get<double>();
        if (!std::isfinite(v)) return fallback;
        const double clamped =
            std::clamp(v, static_cast<double>(kMinInt), static_cast<double>(kMaxInt));
        return static_cast<int>(clamped);
    }
    return fallback;
}

float GetFloat(const json& j, const char* key, float fallback = 0.0f) {
    if (!j.is_object()) return fallback;
    const auto it = j.find(key);
    if (it == j.end() || it->is_null() || !it->is_number()) return fallback;
    const double v = it->get<double>();
    return std::isfinite(v) ? static_cast<float>(v) : fallback;
}

std::vector<std::string> GetStrings(const json& j) {
    std::vector<std::string> out;
    if (!j.is_array()) return out;
    for (const auto& x : j) {
        if (x.is_string()) out.push_back(x.get<std::string>());
    }
    return out;
}

void ParseLoadsCrafts(const json& j, std::vector<ZoneCargo>& loads,
                      std::vector<CraftRecipe>& crafts) {
    for (const auto& ld : GetArray(j, "loads")) {
        if (!ld.is_object()) continue;
        ZoneCargo zc;
        zc.cargo = GetString(ld, "c");
        zc.count = GetInt(ld, "n", -1);
        if (!zc.cargo.empty()) loads.push_back(std::move(zc));
    }
    for (const auto& cr : GetArray(j, "crafts")) {
        if (!cr.is_object()) continue;
        CraftRecipe rec;
        rec.output = GetString(cr, "out");
        rec.outCount = GetInt(cr, "n", 1);
        for (const auto& in : GetArray(cr, "in")) {
            if (!in.is_object()) continue;
            ZoneCargo zc;
            zc.cargo = GetString(in, "c");
            zc.count = GetInt(in, "n", 1);
            if (!zc.cargo.empty()) rec.inputs.push_back(std::move(zc));
        }
        if (!rec.output.empty()) crafts.push_back(std::move(rec));
    }
}

}  // namespace

std::string ReadFileTextUtf8(const std::string& pathUtf8) {
    if (pathUtf8.empty()) return {};
    return ReadFileTextPath(Utf8ToPath(pathUtf8));
}

Quest ParseQuest(const nlohmann::json& j) {
    Quest q;
    if (!j.is_object()) return q;
    try {
        q.id = GetString(j, "id");
        q.name = GetString(j, "name", q.id);
        q.kind = GetString(j, "kind");
        q.giver = GetString(j, "giver");
        q.employer = GetString(j, "employer");
        q.region = GetString(j, "region");
        q.recommendedTruck = GetString(j, "recommendedTruck");
        q.infraTag = GetString(j, "infra");
        q.money = GetInt(j, "money", 0);
        q.exp = GetInt(j, "exp", 0);
        q.blockers = GetStrings(GetArray(j, "blockers"));
        for (const auto& u : GetArray(j, "unlocks")) {
            if (!u.is_object()) continue;
            QuestUnlock qu;
            qu.map = GetString(u, "m");
            qu.zone = GetString(u, "z");
            qu.kind = GetString(u, "kind");
            ParseLoadsCrafts(u, qu.loads, qu.crafts);
            if (!qu.zone.empty() || !qu.kind.empty()) q.unlocks.push_back(std::move(qu));
        }
        for (const auto& s : GetArray(j, "stages")) {
            if (!s.is_object()) continue;
            QuestStage st;
            st.zones = GetStrings(GetArray(s, "zones"));
            st.desc = GetString(s, "desc");
            for (const auto& d : GetArray(s, "deliveries")) {
                if (!d.is_object()) continue;
                StageDelivery sd;
                sd.map = GetString(d, "m");
                sd.zone = GetString(d, "z");
                sd.cargo = GetString(d, "c");
                sd.count = GetInt(d, "n", 1);
                if (!sd.zone.empty() && !sd.cargo.empty()) st.deliveries.push_back(std::move(sd));
            }
            for (const auto& sp : GetArray(s, "spawns")) {
                if (!sp.is_object()) continue;
                StageDelivery sd;
                sd.map = GetString(sp, "m");
                sd.zone = GetString(sp, "z");
                sd.cargo = GetString(sp, "c");
                sd.count = GetInt(sp, "n", 1);
                if (!sd.zone.empty() && !sd.cargo.empty()) st.spawns.push_back(std::move(sd));
            }
            for (const auto& t : GetArray(s, "trucks")) {
                if (!t.is_object()) continue;
                StageTruck tr;
                tr.map = GetString(t, "m");
                tr.zone = GetString(t, "z");
                tr.truckId = GetString(t, "t");
                if (!tr.zone.empty() || !tr.truckId.empty()) st.trucks.push_back(std::move(tr));
            }
            for (const auto& rp : GetArray(s, "repairs")) {
                if (!rp.is_object()) continue;
                StageTruck tr;
                tr.map = GetString(rp, "m");
                tr.zone = GetString(rp, "z");
                tr.truckId = GetString(rp, "t");
                if (!tr.zone.empty() || !tr.truckId.empty()) st.repairs.push_back(std::move(tr));
            }
            for (const auto& v : GetArray(s, "visits")) {
                if (!v.is_object()) continue;
                StageZoneRef ref;
                ref.map = GetString(v, "m");
                ref.zone = GetString(v, "z");
                if (!ref.zone.empty()) st.visits.push_back(std::move(ref));
            }
            for (const auto& a : GetArray(s, "actions")) {
                if (!a.is_object()) continue;
                StageZoneRef ref;
                ref.map = GetString(a, "m");
                ref.zone = GetString(a, "z");
                if (!ref.zone.empty()) st.actions.push_back(std::move(ref));
            }
            q.stages.push_back(std::move(st));
        }
    } catch (...) {
        return Quest{};
    }
    return q;
}

bool LoadLevelJsonInfo(LevelInfo& out, const std::string& levelId, const std::string& dataDirUtf8,
                       bool loadRoadGrid, std::string* errOut) {
    out = LevelInfo{};
    out.id = levelId;
    if (errOut) errOut->clear();

    try {
        if (levelId.empty() || dataDirUtf8.empty()) {
            if (errOut) *errOut = "empty levelId or dataDir";
            return false;
        }

        const fs::path baseDir = Utf8ToPath(dataDirUtf8);
        const fs::path levelPath = baseDir / "levels" / Utf8ToPath(levelId + ".json");
        const std::string levelPathUtf8 = PathToUtf8(levelPath);
        const std::string text = ReadFileTextPath(levelPath);
        if (text.empty()) {
            if (errOut) *errOut = "missing " + levelPathUtf8;
            return false;
        }

        const json j = json::parse(text, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            if (errOut) *errOut = "invalid JSON " + levelPathUtf8;
            return false;
        }

        out.region = GetString(j, "region");
        out.image = GetString(j, "image");
        out.mapX = GetFloat(j, "mapX", 0.0f);
        out.mapZ = GetFloat(j, "mapZ", 0.0f);
        out.mapHeight = GetFloat(j, "mapHeight", 0.0f);
        if (!std::isfinite(out.mapX) || !std::isfinite(out.mapZ) || out.mapX <= 0.0f ||
            out.mapZ <= 0.0f) {
            if (errOut) *errOut = "bad map bounds for " + levelId;
            return false;
        }

        for (const auto& z : GetArray(j, "zones")) {
            if (!z.is_object()) continue;
            Zone zone;
            zone.name = GetString(z, "n");
            zone.icon = GetString(z, "icon");
            zone.label = GetString(z, "label");
            zone.x = GetFloat(z, "x", 0.0f);
            zone.z = GetFloat(z, "z", 0.0f);
            zone.sx = GetFloat(z, "sx", 0.0f);
            zone.sz = GetFloat(z, "sz", 0.0f);
            zone.show = GetInt(z, "show", 0);
            zone.types = GetStrings(GetArray(z, "types"));
            zone.typeMask = ComputeZoneTypeMask(zone.types);
            zone.props = GetStrings(GetArray(z, "props"));
            zone.task = GetString(z, "task");
            zone.contract = GetString(z, "contract");
            zone.gatewayToMap = GetString(z, "gwTo");
            zone.gatewayToZone = GetString(z, "gwZone");
            ParseLoadsCrafts(z, zone.loads, zone.crafts);
            out.zones.push_back(std::move(zone));
        }

        for (const auto& q : GetArray(j, "tasks")) {
            if (q.is_object()) out.quests.push_back(ParseQuest(q));
        }

        if (!out.region.empty()) {
            const fs::path contractsPath = baseDir / "contracts" / Utf8ToPath(out.region + ".json");
            const std::string contractsText = ReadFileTextPath(contractsPath);
            if (!contractsText.empty()) {
                const json cj = json::parse(contractsText, nullptr, false);
                if (cj.is_array()) {
                    for (const auto& q : cj) {
                        if (q.is_object()) out.quests.push_back(ParseQuest(q));
                    }
                } else if (errOut) {
                    *errOut = "invalid contracts JSON for " + out.region;
                }
            }
        }

        if (loadRoadGrid) {
            const fs::path roadPath = baseDir / "roads" / Utf8ToPath(levelId + ".rnav");
            auto grid = std::make_shared<RoadNavGrid>();
            if (grid->LoadFromFile(PathToUtf8(roadPath))) {
                out.roadGrid = std::move(grid);
            }
        }

        for (size_t i = 0; i < out.zones.size(); ++i) out.zoneIndex.emplace(out.zones[i].name, i);
        for (size_t i = 0; i < out.quests.size(); ++i) out.questIndex.emplace(out.quests[i].id, i);
        out.loaded = true;
        return true;
    } catch (const std::exception& e) {
        out = LevelInfo{};
        if (errOut) *errOut = std::string("level load exception: ") + e.what();
        return false;
    } catch (...) {
        out = LevelInfo{};
        if (errOut) *errOut = "level load unknown exception";
        return false;
    }
}

bool LoadWorldVehiclesFromDataDir(
    const std::string& dataDirUtf8,
    std::unordered_map<std::string, std::vector<WorldVehicleEntry>>& out, std::string* errOut) {
    out.clear();
    if (errOut) errOut->clear();

    try {
        if (dataDirUtf8.empty()) {
            if (errOut) *errOut = "empty dataDir";
            return false;
        }
        const fs::path trucksPath = Utf8ToPath(dataDirUtf8) / "roads" / "trucks.json";
        const std::string trucksPathUtf8 = PathToUtf8(trucksPath);
        std::error_code ec;
        if (!fs::exists(trucksPath, ec)) {
            if (errOut) *errOut = "missing " + trucksPathUtf8;
            return false;
        }
        const std::string text = ReadFileTextPath(trucksPath);
        if (text.empty()) {
            if (errOut) *errOut = "invalid roads/trucks.json";
            return false;
        }
        if (!LoadWorldVehiclesJson(text, out)) {
            if (errOut) *errOut = "invalid roads/trucks.json";
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        out.clear();
        if (errOut) *errOut = std::string("roads/trucks.json load exception: ") + e.what();
        return false;
    } catch (...) {
        out.clear();
        if (errOut) *errOut = "roads/trucks.json load unknown exception";
        return false;
    }
}
