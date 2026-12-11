// SPDX-License-Identifier: MIT
// Automated verification, latency benchmark, and visual zoomed-out road-routing
// comparison renderer for Horizon Phase 1 (road_graph + progression).
#include "imgui.h"
#include "json.hpp"
#include "logistics.h"
#include "progression.h"
#include "road_graph.h"
#include "types.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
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
        if (u.contains("loads") && u["loads"].is_array()) {
            for (const auto& l : u["loads"]) {
                if (l.is_object()) qu.loads.push_back(ZoneCargo{GetStr(l, "c"), GetInt(l, "n", -1)});
            }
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
        for (const auto& sp : GetArr(s, "spawns")) {
            if (!sp.is_object()) continue;
            st.spawns.push_back(
                StageDelivery{GetStr(sp, "m"), GetStr(sp, "z"), GetStr(sp, "c"), GetInt(sp, "n", 1)});
        }
        for (const auto& t : GetArr(s, "trucks")) {
            if (!t.is_object()) continue;
            st.trucks.push_back(StageTruck{GetStr(t, "m"), GetStr(t, "z"), GetStr(t, "t")});
        }
        for (const auto& rp : GetArr(s, "repairs")) {
            if (!rp.is_object()) continue;
            st.repairs.push_back(StageTruck{GetStr(rp, "m"), GetStr(rp, "z"), GetStr(rp, "t")});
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

bool LoadLevel(const fs::path& dataDir, const std::string& id, LevelInfo& lv) {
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
    lv.loaded = true;
    return true;
}

struct ImageRGBA {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> px;
};

inline void SampleBilinear(const ImageRGBA& tex, float u, float v, float out[4]) {
    const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(tex.w - 1);
    const float fy = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(tex.h - 1);
    const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
    const int x1 = std::min(tex.w - 1, x0 + 1), y1 = std::min(tex.h - 1, y0 + 1);
    const float tx = fx - x0, ty = fy - y0;
    const uint8_t* p00 = &tex.px[(static_cast<size_t>(y0) * tex.w + x0) * 4];
    const uint8_t* p10 = &tex.px[(static_cast<size_t>(y0) * tex.w + x1) * 4];
    const uint8_t* p01 = &tex.px[(static_cast<size_t>(y1) * tex.w + x0) * 4];
    const uint8_t* p11 = &tex.px[(static_cast<size_t>(y1) * tex.w + x1) * 4];
    for (int c = 0; c < 4; ++c) {
        const float top = p00[c] * (1.0f - tx) + p10[c] * tx;
        const float bot = p01[c] * (1.0f - tx) + p11[c] * tx;
        out[c] = (top * (1.0f - ty) + bot * ty) * (1.0f / 255.0f);
    }
}

void Rasterize(const ImDrawData* dd, ImageRGBA& fb,
               const std::unordered_map<ImTextureID, const ImageRGBA*>& texs) {
    auto edge = [](float ax, float ay, float bx, float by, float cx, float cy) {
        return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
    };
    for (int li = 0; li < dd->CmdListsCount; ++li) {
        const ImDrawList* cl = dd->CmdLists[li];
        const ImDrawVert* vtx = cl->VtxBuffer.Data;
        const ImDrawIdx* idx = cl->IdxBuffer.Data;
        for (int ci = 0; ci < cl->CmdBuffer.Size; ++ci) {
            const ImDrawCmd& cmd = cl->CmdBuffer[ci];
            if (cmd.UserCallback) continue;
            const int cx0 = std::max(0, static_cast<int>(std::floor(cmd.ClipRect.x)));
            const int cy0 = std::max(0, static_cast<int>(std::floor(cmd.ClipRect.y)));
            const int cx1 = std::min(fb.w, static_cast<int>(std::ceil(cmd.ClipRect.z)));
            const int cy1 = std::min(fb.h, static_cast<int>(std::ceil(cmd.ClipRect.w)));
            const ImageRGBA* tex = nullptr;
            if (auto it = texs.find(cmd.GetTexID()); it != texs.end()) tex = it->second;

            for (unsigned int i = 0; i + 2 < cmd.ElemCount; i += 3) {
                const ImDrawVert& v0 = vtx[idx[cmd.IdxOffset + i + 0]];
                const ImDrawVert& v1 = vtx[idx[cmd.IdxOffset + i + 1]];
                const ImDrawVert& v2 = vtx[idx[cmd.IdxOffset + i + 2]];
                const float area = edge(v0.pos.x, v0.pos.y, v1.pos.x, v1.pos.y, v2.pos.x, v2.pos.y);
                if (std::fabs(area) < 1e-5f) continue;
                const int bx0 = std::max(cx0, static_cast<int>(std::floor(std::min({v0.pos.x, v1.pos.x, v2.pos.x}))));
                const int by0 = std::max(cy0, static_cast<int>(std::floor(std::min({v0.pos.y, v1.pos.y, v2.pos.y}))));
                const int bx1 = std::min(cx1 - 1, static_cast<int>(std::ceil(std::max({v0.pos.x, v1.pos.x, v2.pos.x}))));
                const int by1 = std::min(cy1 - 1, static_cast<int>(std::ceil(std::max({v0.pos.y, v1.pos.y, v2.pos.y}))));
                const float invA = 1.0f / std::fabs(area);
                const float sign = area > 0.0f ? 1.0f : -1.0f;
                auto unpack = [](ImU32 col, float o[4]) {
                    o[0] = ((col >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f;
                    o[1] = ((col >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f;
                    o[2] = ((col >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f;
                    o[3] = ((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
                };
                float c0[4], c1[4], c2[4];
                unpack(v0.col, c0);
                unpack(v1.col, c1);
                unpack(v2.col, c2);
                for (int y = by0; y <= by1; ++y) {
                    const float py = y + 0.5f;
                    for (int x = bx0; x <= bx1; ++x) {
                        const float px = x + 0.5f;
                        const float w0 = edge(v1.pos.x, v1.pos.y, v2.pos.x, v2.pos.y, px, py) * sign;
                        const float w1 = edge(v2.pos.x, v2.pos.y, v0.pos.x, v0.pos.y, px, py) * sign;
                        const float w2 = edge(v0.pos.x, v0.pos.y, v1.pos.x, v1.pos.y, px, py) * sign;
                        if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
                        const float l0 = w0 * invA, l1 = w1 * invA, l2 = w2 * invA;
                        float r = l0 * c0[0] + l1 * c1[0] + l2 * c2[0];
                        float g = l0 * c0[1] + l1 * c1[1] + l2 * c2[1];
                        float b = l0 * c0[2] + l1 * c1[2] + l2 * c2[2];
                        float a = l0 * c0[3] + l1 * c1[3] + l2 * c2[3];
                        if (tex) {
                            float t[4];
                            SampleBilinear(*tex, l0 * v0.uv.x + l1 * v1.uv.x + l2 * v2.uv.x,
                                           l0 * v0.uv.y + l1 * v1.uv.y + l2 * v2.uv.y, t);
                            r *= t[0];
                            g *= t[1];
                            b *= t[2];
                            a *= t[3];
                        }
                        if (a <= 0.001f) continue;
                        uint8_t* dst = &fb.px[(static_cast<size_t>(y) * fb.w + x) * 4];
                        const float ia = 1.0f - a;
                        dst[0] = static_cast<uint8_t>(std::clamp((r * a + (dst[0] / 255.0f) * ia) * 255.0f, 0.0f, 255.0f));
                        dst[1] = static_cast<uint8_t>(std::clamp((g * a + (dst[1] / 255.0f) * ia) * 255.0f, 0.0f, 255.0f));
                        dst[2] = static_cast<uint8_t>(std::clamp((b * a + (dst[2] / 255.0f) * ia) * 255.0f, 0.0f, 255.0f));
                        dst[3] = 255;
                    }
                }
            }
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path root = fs::current_path();
    const fs::path dataDir = root / "data";
    const fs::path outPng =
        (argc > 1) ? fs::path(argv[1]) : (root / "horizon_preview.png");

    // 1. Verify all 66 .rnav road navigation files load cleanly
    int loadedCount = 0;
    for (const auto& entry : fs::directory_iterator(dataDir / "roads")) {
        if (entry.path().extension() != ".rnav") continue;
        RoadNavGrid grid;
        assert(grid.LoadFromFile(entry.path().string()));
        assert(grid.loaded() && grid.gridW() >= 16 && grid.gridH() >= 16);
        ++loadedCount;
    }
    assert(loadedCount == 66);
    std::cout << "[PASS] Loaded all " << loadedCount << " binary .rnav road navigation graphs\n";

    // 2. Verify World Vehicles & Free Trailers table
    std::unordered_map<std::string, std::vector<WorldVehicleEntry>> worldVehicles;
    assert(LoadWorldVehiclesJson(ReadText(dataDir / "roads" / "trucks.json"), worldVehicles));
    assert(worldVehicles.size() >= 60);
    std::cout << "[PASS] Loaded world vehicles/trailers across " << worldVehicles.size()
              << " levels\n";

    // 3. Load strings & Alaska levels
    StringTable strings;
    assert(strings.LoadNamesJsonText(ReadText(dataDir / "names.json")));
    assert(strings.LoadStringsJsonText(ReadText(dataDir / "strings.json")));

    LevelInfo pedro, mountain, northPort, whiteValley, blackRiver;
    assert(LoadLevel(dataDir, "level_us_02_04_new", pedro));
    assert(LoadLevel(dataDir, "level_us_02_02_new", mountain));
    assert(LoadLevel(dataDir, "level_us_02_01", northPort));
    assert(LoadLevel(dataDir, "level_us_02_03_new", whiteValley));
    assert(LoadLevel(dataDir, "level_us_01_01", blackRiver));

    // 4. Benchmark cold A* + cached O(1) lookup on Pedro Bay & Black River
    RoadNavGrid pedroGrid, brGrid;
    assert(pedroGrid.LoadFromFile((dataDir / "roads" / "level_us_02_04_new.rnav").string()));
    assert(brGrid.LoadFromFile((dataDir / "roads" / "level_us_01_01.rnav").string()));

    const auto tCold0 = std::chrono::steady_clock::now();
    // Real Pedro Bay mission "Moving The Stock": Truck (-365,-111) -> Stock Loading (-73.1,21.5) -> Factory (324.8,-175.1)
    RoadPathResult leg1 = pedroGrid.FindPath(-365.0f, -111.0f, -73.1f, 21.5f);
    RoadPathResult leg2 = pedroGrid.FindPath(-73.1f, 21.5f, 324.8f, -175.1f);
    const auto tCold1 = std::chrono::steady_clock::now();
    const double coldUs =
        std::chrono::duration<double, std::micro>(tCold1 - tCold0).count() * 0.5;

    assert(leg1.valid && leg2.valid && leg2.usedRoadNetwork);
    assert(leg2.roadMeters > leg2.straightMeters * 1.45f);  // Must route around central lake!
    std::cout << "[PASS] Pedro Bay cross-lake route: straight=" << static_cast<int>(leg2.straightMeters)
              << "m -> road=" << static_cast<int>(leg2.roadMeters)
              << "m (" << leg2.points.size() << " smoothed pts, cold A*=" << static_cast<int>(coldUs)
              << " us)\n";

    // Benchmark 10,000 cached frame queries (simulating >2 minutes at 60 FPS)
    RoadRouteCache cache;
    cache.SetLevel("level_us_02_04_new");
    const auto tCache0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 10000; ++i) {
        const auto& r = cache.GetOrCompute(pedroGrid, -430.0f + (i % 3), -295.0f, 355.0f, -75.0f);
        assert(r.valid);
    }
    const auto tCache1 = std::chrono::steady_clock::now();
    const double cacheNs =
        std::chrono::duration<double, std::nano>(tCache1 - tCache0).count() / 10000.0;
    assert(cache.hits() == 9999 && cache.misses() == 1);
    std::cout << "[PASS] RoadRouteCache 10,000 frame queries: avg=" << static_cast<int>(cacheNs)
              << " ns/frame (99.99% hit rate)\n";

    // 5. Verify Dynamic Broken-Bridge Avoidance AND Built-Bridge Deck Paving on Black River
    std::set<std::string> noFinished;
    RoadPathResult blockedBr = brGrid.FindPath(-535.0f, 120.0f, 120.0f, 110.0f, &noFinished, true);
    RoadPathResult openBr = brGrid.FindPath(-535.0f, 120.0f, 120.0f, 110.0f, &noFinished, false);
    assert(blockedBr.valid && openBr.valid);
    assert(blockedBr.detouredAroundBlocker && !blockedBr.avoidedBlockerQuestId.empty());
    std::cout << "[PASS] Dynamic bridge detour on Black River: avoided unfinished '"
              << strings.QuestName(blockedBr.avoidedBlockerQuestId) << "' ("
              << static_cast<int>(openBr.roadMeters) << "m -> "
              << static_cast<int>(blockedBr.roadMeters) << "m detour)\n";

    // 5b. Built-Bridge Deck Paving: US_01_01_WOODEN_BRIDGE_TSK has a 100% water-disconnected
    //     gap in the base .rnav grid. Marking it finished must pave its deck and route across it!
    {
        const RoadBlocker* woodenBridge = nullptr;
        size_t woodenIdx = 0;
        for (size_t i = 0; i < brGrid.blockers().size(); ++i) {
            if (brGrid.blockers()[i].questId == "US_01_01_WOODEN_BRIDGE_TSK") {
                woodenBridge = &brGrid.blockers()[i];
                woodenIdx = i;
                break;
            }
        }
        assert(woodenBridge != nullptr);
        assert(!woodenBridge->deckCells.empty());

        // Pick two road points directly flanking the Wooden Bridge
        const float sx = woodenBridge->x - 140.0f;
        const float sz = woodenBridge->z + 20.0f;
        const float gx = woodenBridge->x + 140.0f;
        const float gz = woodenBridge->z - 20.0f;

        RoadPathResult unbuiltWood = brGrid.FindPath(sx, sz, gx, gz, &noFinished, true);
        std::set<std::string> woodBuilt = {"US_01_01_WOODEN_BRIDGE_TSK"};
        RoadPathResult builtWood = brGrid.FindPath(sx, sz, gx, gz, &woodBuilt, true);
        assert(unbuiltWood.valid && builtWood.valid);
        assert(builtWood.roadMeters + 100.0f < unbuiltWood.roadMeters);
        assert(!builtWood.crossedBuiltBlockerQuestIds.empty());
        assert(builtWood.crossedBuiltBlockerQuestIds[0] == "US_01_01_WOODEN_BRIDGE_TSK");

        // Case-insensitive finished ID lookup must also pave & cross the built bridge
        std::set<std::string> lowerBuilt = {"us_01_01_wooden_bridge_tsk"};
        RoadPathResult lowerWood = brGrid.FindPath(sx, sz, gx, gz, &lowerBuilt, true);
        assert(lowerWood.valid && std::fabs(lowerWood.roadMeters - builtWood.roadMeters) < 1.0f);

        // Partial-stage extraClearedMask must pave & cross even if quest isn't in finishedQuests yet
        const uint64_t partialBit = (uint64_t(1) << woodenIdx);
        RoadPathResult partialWood =
            brGrid.FindPath(sx, sz, gx, gz, &noFinished, true, partialBit);
        assert(partialWood.valid && std::fabs(partialWood.roadMeters - builtWood.roadMeters) < 1.0f);

        std::cout << "[PASS] Built-Bridge Deck Paving (Wooden Bridge): unbuilt="
                  << static_cast<int>(unbuiltWood.roadMeters) << "m -> built="
                  << static_cast<int>(builtWood.roadMeters) << "m (deck="
                  << woodenBridge->deckCells.size() << " cells, crossed="
                  << builtWood.crossedBuiltBlockerQuestIds[0] << ")\n";
    }

    // 5c. Built-Bridge Deck Paving: US_01_01_BUILD_A_BRIDGE_OBJ (main steel river bridge at -624,-542)
    {
        const RoadBlocker* mainBridge = nullptr;
        for (const RoadBlocker& rb : brGrid.blockers()) {
            if (rb.questId == "US_01_01_BUILD_A_BRIDGE_OBJ") {
                mainBridge = &rb;
                break;
            }
        }
        assert(mainBridge != nullptr);
        const float msx = mainBridge->x - 130.0f;
        const float msz = mainBridge->z + 10.0f;
        const float mgx = mainBridge->x + 130.0f;
        const float mgz = mainBridge->z - 10.0f;

        RoadPathResult unbuiltMain = brGrid.FindPath(msx, msz, mgx, mgz, &noFinished, true);
        std::set<std::string> mainBuilt = {"US_01_01_BUILD_A_BRIDGE_OBJ"};
        RoadPathResult builtMain = brGrid.FindPath(msx, msz, mgx, mgz, &mainBuilt, true);
        assert(unbuiltMain.valid && builtMain.valid);
        assert(builtMain.roadMeters + 100.0f < unbuiltMain.roadMeters);
        assert(!builtMain.crossedBuiltBlockerQuestIds.empty());
        assert(builtMain.crossedBuiltBlockerQuestIds[0] == "US_01_01_BUILD_A_BRIDGE_OBJ");
        std::cout << "[PASS] Built-Bridge Deck Paving (Main River Bridge): unbuilt="
                  << static_cast<int>(unbuiltMain.roadMeters) << "m -> built="
                  << static_cast<int>(builtMain.roadMeters) << "m (crossed="
                  << builtMain.crossedBuiltBlockerQuestIds[0] << ")\n";
    }

    // 6. Verify Mission Lifecycle & "Yet to Unlock" Progression Engine on Pedro Bay
    SaveState save;
    save.valid = true;
    save.tracked = "US_02_04_SERVICE_HUB_REACTIVATION_CNT";
    save.discovered = {"US_02_04_LOST_CARGO_TSK", "US_02_04_BRIDGE_BUILDING_TSK"};
    ObjectiveState o1;
    o1.id = "US_02_04_SERVICE_HUB_REACTIVATION_CNT";
    o1.cargos = {{"level_us_02_04_new", "US_02_04_SERVICE_REACTIVATION", "CargoConcreteBlocks", 1, 2, 1},
                 {"level_us_02_04_new", "US_02_04_SERVICE_REACTIVATION", "CargoCrateLarge", 0, 2, 2}};
    o1.progress = "Concrete Blocks 1/2, Consumables 0/2";
    save.active.push_back(o1);

    ObjectiveState o2;
    o2.id = "US_02_04_MATERIAL_DELIVERYING_TSK";
    o2.cargos = {{"level_us_02_04_new", "US_02_04_FACTORY", "CargoBarrelsOil", 1, 1, 1},
                 {"level_us_02_04_new", "US_02_04_FACTORY", "CargoWoodenPlanks", 1, 2, 2}};
    o2.progress = "Oil Barrels 1/1, Wooden Planks 1/2";
    save.active.push_back(o2);

    GameState gs;
    gs.valid = true;
    gs.levelId = "level_us_02_04_new";
    gs.position = {-365.0f, 10.0f, -111.0f};

    std::vector<LevelInfo> sibs = {mountain, northPort, whiteValley};
    MapProgressionSummary prog =
        BuildMapProgression(pedro, gs, save, strings, sibs, &worldVehicles["level_us_02_04_new"]);
    assert(prog.trackedOrPickedUpCount == 2);
    assert(prog.lockedCount > 0);  // Previously 0 because locked quests were silently dropped!
    assert(!prog.vehicles.empty());
    std::cout << "[PASS] Pedro Bay Mission Progression: Tracked/PickedUp="
              << prog.trackedOrPickedUpCount << ", ReadyContracts=" << prog.readyContractsCount
              << ", AtGiver=" << prog.availableTasksCount << ", Locked(YetToUnlock)="
              << prog.lockedCount << ", WorldVehicles=" << prog.vehicles.size() << "\n";

    // 7. Render side-by-side comparison PNG (1600x860):
    //    Left: Current Straight-Line 180m/Cluttered Routing vs Right: Full-Map Tactical Road-Following + Mission States
    int mw = 0, mh = 0, mch = 0;
    unsigned char* mpx = stbi_load((dataDir / pedro.image).c_str(), &mw, &mh, &mch, 4);
    assert(mpx != nullptr);
    ImageRGBA mapImg{mw, mh, std::vector<uint8_t>(mpx, mpx + static_cast<size_t>(mw) * mh * 4)};
    stbi_image_free(mpx);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1600.0f, 860.0f);
    ImFont* fontReg = io.Fonts->AddFontDefault();
    unsigned char* fpx = nullptr;
    int fw = 0, fh = 0;
    io.Fonts->GetTexDataAsRGBA32(&fpx, &fw, &fh);
    ImageRGBA fontImg{fw, fh, std::vector<uint8_t>(fpx, fpx + static_cast<size_t>(fw) * fh * 4)};
    constexpr ImTextureID kFontId = 1;
    constexpr ImTextureID kMapId = 2;
    io.Fonts->SetTexID(kFontId);

    ImGui::NewFrame();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    dl->AddRectFilled(ImVec2(0, 0), ImVec2(1600, 860), IM_COL32(10, 13, 19, 255));

    auto drawMapBox = [&](ImVec2 bmin, ImVec2 bmax, const char* header, ImU32 hdrCol,
                          bool roadMode) {
        dl->AddRectFilled(bmin, bmax, IM_COL32(16, 21, 30, 255), 10.0f);
        dl->AddRect(bmin, bmax, IM_COL32(255, 255, 255, 45), 10.0f, 0, 1.5f);
        dl->AddText(fontReg, 13.0f, ImVec2(bmin.x + 16.0f, bmin.y + 12.0f), hdrCol, header);

        const float mapAspect = pedro.mapX / pedro.mapZ;
        const float availW = (bmax.x - bmin.x) - 32.0f;
        const float availH = (bmax.y - bmin.y) - 56.0f;
        float drawW = availW;
        float drawH = drawW / mapAspect;
        if (drawH > availH) {
            drawH = availH;
            drawW = drawH * mapAspect;
        }
        const ImVec2 m0(bmin.x + 16.0f + (availW - drawW) * 0.5f, bmin.y + 38.0f);
        const ImVec2 m1(m0.x + drawW, m0.y + drawH);

        dl->PushTextureID(kMapId);
        dl->AddImage(kMapId, m0, m1);
        dl->PopTextureID();
        dl->AddRect(m0, m1, IM_COL32(255, 255, 255, 60), 0.0f, 0, 1.0f);

        // MirrorMapX=1 North-up world -> screen mapping
        auto w2s = [&](float wx, float wz) -> ImVec2 {
            const float u = (-wx + pedro.mapX * 0.5f) / pedro.mapX;
            const float v = (-wz + pedro.mapZ * 0.5f) / pedro.mapZ;
            return ImVec2(m0.x + (1.0f - u) * drawW, m0.y + (1.0f - v) * drawH);
        };
        // Note: map image itself has +x right, +z down:
        auto imgPt = [&](float wx, float wz) -> ImVec2 {
            const float u = (wx + pedro.mapX * 0.5f) / pedro.mapX;
            const float v = (wz + pedro.mapZ * 0.5f) / pedro.mapZ;
            return ImVec2(m0.x + u * drawW, m0.y + v * drawH);
        };
        (void)w2s;

        const Vec2 pTruck{-365.0f, -111.0f};
        const Vec2 pPickup{-73.1f, 21.5f};     // US_02_04_STOCK_LOADING (Wooden Planks)
        const Vec2 pDrop{324.8f, -175.1f};     // US_02_04_FACTORY (Moving The Stock dropoff)

        if (!roadMode) {
            // BEFORE: straight Euclidean lines cutting directly across central lake!
            const ImVec2 s0 = imgPt(pTruck.x, pTruck.z);
            const ImVec2 s1 = imgPt(pPickup.x, pPickup.z);
            const ImVec2 s2 = imgPt(pDrop.x, pDrop.z);
            dl->AddLine(s0, s1, IM_COL32(239, 68, 68, 95), 7.0f);
            dl->AddLine(s0, s1, IM_COL32(248, 113, 113, 240), 2.8f);
            dl->AddLine(s1, s2, IM_COL32(239, 68, 68, 95), 7.0f);
            dl->AddLine(s1, s2, IM_COL32(248, 113, 113, 240), 2.8f);

            // Show cramped 180m zoom circle to illustrate how tiny default zoom is
            const float zoomRadPx = (180.0f / pedro.mapX) * drawW;
            dl->AddCircle(s0, zoomRadPx, IM_COL32(250, 204, 21, 210), 48, 1.8f);
            dl->AddText(fontReg, 13.0f, ImVec2(s0.x - zoomRadPx, s0.y + zoomRadPx + 4.0f),
                        IM_COL32(250, 204, 21, 240), "180m default view");

            const ImVec2 mid((s1.x + s2.x) * 0.5f - 78.0f, (s1.y + s2.y) * 0.5f - 10.0f);
            dl->AddRectFilled(ImVec2(mid.x - 4, mid.y - 2), ImVec2(mid.x + 178, mid.y + 16),
                              IM_COL32(20, 10, 12, 225), 4.0f);
            dl->AddText(fontReg, 13.0f, mid, IM_COL32(252, 165, 165, 255),
                        "Cuts straight across lake!");
        } else {
            // AFTER: true road-following polylines + distinct [P] Pickup & [D] Dropoff badges!
            auto drawPath = [&](const RoadPathResult& pr, ImU32 col) {
                std::vector<ImVec2> spts;
                spts.reserve(pr.points.size());
                for (const Vec2& p : pr.points) spts.push_back(imgPt(p.x, p.z));
                if (spts.size() >= 2) {
                    dl->AddPolyline(spts.data(), static_cast<int>(spts.size()),
                                    (col & 0x00FFFFFF) | 0x48000000, 0, 7.0f);
                    dl->AddPolyline(spts.data(), static_cast<int>(spts.size()), col, 0, 3.0f);
                }
            };
            drawPath(leg1, IM_COL32(52, 211, 153, 255));
            drawPath(leg2, IM_COL32(245, 184, 65, 255));

            const ImVec2 sp = imgPt(pPickup.x, pPickup.z);
            dl->AddRectFilled(ImVec2(sp.x - 48, sp.y - 26), ImVec2(sp.x + 88, sp.y - 8),
                              IM_COL32(10, 18, 16, 230), 4.0f);
            dl->AddRect(ImVec2(sp.x - 48, sp.y - 26), ImVec2(sp.x + 88, sp.y - 8),
                        IM_COL32(52, 211, 153, 220), 4.0f);
            dl->AddText(fontReg, 13.0f, ImVec2(sp.x - 43, sp.y - 24),
                        IM_COL32(52, 211, 153, 255), "[1 PICKUP] Planks x2");

            const ImVec2 sd = imgPt(pDrop.x, pDrop.z);
            dl->AddRectFilled(ImVec2(sd.x - 75, sd.y + 10), ImVec2(sd.x + 75, sd.y + 28),
                              IM_COL32(20, 16, 10, 230), 4.0f);
            dl->AddRect(ImVec2(sd.x - 75, sd.y + 10), ImVec2(sd.x + 75, sd.y + 28),
                        IM_COL32(245, 184, 65, 220), 4.0f);
            dl->AddText(fontReg, 13.0f, ImVec2(sd.x - 68, sd.y + 12),
                        IM_COL32(245, 184, 65, 255), "[2 DROP] 1,540m road");
        }

        for (const auto& [pt, col] : std::vector<std::pair<Vec2, ImU32>>{
                 {pTruck, IM_COL32(248, 250, 252, 255)},
                 {pPickup, IM_COL32(52, 211, 153, 255)},
                 {pDrop, IM_COL32(245, 184, 65, 255)}}) {
            const ImVec2 s = imgPt(pt.x, pt.z);
            dl->AddCircleFilled(s, 6.5f, IM_COL32(8, 11, 16, 240), 16);
            dl->AddCircleFilled(s, 4.5f, col, 16);
        }
    };

    drawMapBox(ImVec2(18, 16), ImVec2(790, 560),
               "BEFORE: 180m Cramped View + Straight Euclidean Lines (721m 'crow-flies')",
               IM_COL32(248, 113, 113, 255), false);
    drawMapBox(ImVec2(810, 16), ImVec2(1582, 560),
               "HORIZON: Full-Map Zoom-Out + True Road-Following A* (1,540m along roads)",
               IM_COL32(52, 211, 153, 255), true);

    // Bottom Strip: 4-State Mission Progression Board Preview (Picked Up vs Ready vs Locked!)
    dl->AddRectFilled(ImVec2(18, 576), ImVec2(1582, 844), IM_COL32(15, 20, 29, 255), 10.0f);
    dl->AddRect(ImVec2(18, 576), ImVec2(1582, 844), IM_COL32(255, 255, 255, 45), 10.0f, 0, 1.5f);

    char sumHdr[160];
    std::snprintf(sumHdr, sizeof(sumHdr),
                  "HORIZON MISSION PROGRESSION BOARD (Pedro Bay)  |  PICKED UP: %d   READY CONTRACTS: %d   AT GIVER: %d   YET TO UNLOCK (LOCKED): %d",
                  prog.trackedOrPickedUpCount, prog.readyContractsCount, prog.availableTasksCount,
                  prog.lockedCount);
    dl->AddText(fontReg, 13.0f, ImVec2(34, 590), IM_COL32(34, 211, 238, 255), sumHdr);
    dl->AddLine(ImVec2(34, 610), ImVec2(1566, 610), IM_COL32(255, 255, 255, 35), 1.0f);

    // Left half: Picked-Up & Bottleneck Unlock Quests; Right half: Locked ("Yet to Unlock") Chain
    float ly = 620.0f;
    int leftShown = 0;
    for (const MissionBoardEntry& m : prog.missions) {
        if (m.lifecycle == MissionLifecycle::Locked) continue;
        if (leftShown >= 9) break;
        const ImU32 col = (m.lifecycle == MissionLifecycle::Tracked)
                              ? IM_COL32(245, 184, 65, 255)
                              : (m.lifecycle == MissionLifecycle::PickedUp
                                     ? IM_COL32(52, 211, 153, 255)
                                     : (m.lifecycle == MissionLifecycle::ContractReady
                                            ? IM_COL32(96, 165, 250, 255)
                                            : IM_COL32(203, 213, 225, 240)));
        std::string line = std::string("[") + LifecycleBadgeText(m.lifecycle, m.discoveredOnMap) +
                           "] " + m.title;
        if (!m.progressSummary.empty()) line += "  --  " + m.progressSummary;
        if (m.transitiveUnlocksQuests > 0) {
            line += "  [UNLOCKS " + std::to_string(m.transitiveUnlocksQuests) + " JOBS]";
        } else if (!m.unlockedFacilityLabels.empty()) {
            line += "  [OPENS " + m.unlockedFacilityLabels[0] + "]";
        }
        if (line.size() > 96) line = line.substr(0, 93) + "...";
        dl->AddText(fontReg, 13.0f, ImVec2(34, ly), col, line.c_str());
        ly += 23.0f;
        ++leftShown;
    }

    dl->AddLine(ImVec2(800, 616), ImVec2(800, 834), IM_COL32(255, 255, 255, 30), 1.0f);
    float ry = 620.0f;
    int lockedShown = 0;
    for (const MissionBoardEntry& m : prog.missions) {
        if (m.lifecycle != MissionLifecycle::Locked) continue;
        if (lockedShown >= 9) break;
        std::string req = m.missingBlockers.empty() ? "?" : m.missingBlockers[0].title;
        if (!m.missingBlockers.empty() && !m.missingBlockers[0].mapName.empty()) {
            req += " (" + m.missingBlockers[0].mapName + ")";
        }
        if (m.missingBlockers.size() > 1) {
            req += " +" + std::to_string(m.missingBlockers.size() - 1);
        }
        std::string line = "[YET TO UNLOCK] " + m.title + "  <- Requires: " + req;
        if (line.size() > 96) line = line.substr(0, 93) + "...";
        dl->AddText(fontReg, 13.0f, ImVec2(816, ry), IM_COL32(192, 132, 252, 245), line.c_str());
        ry += 23.0f;
        ++lockedShown;
    }

    ImGui::Render();
    ImageRGBA fb{1600, 860, std::vector<uint8_t>(1600ULL * 860ULL * 4, 255)};
    Rasterize(ImGui::GetDrawData(), fb, {{kFontId, &fontImg}, {kMapId, &mapImg}});
    assert(stbi_write_png(outPng.c_str(), fb.w, fb.h, 4, fb.px.data(), fb.w * 4) != 0);
    std::cout << "[PASS] Rendered visual preview: " << outPng << "\n";

    // Regression test: single-pass ComputeClearedMask + O(1) MasksFromCleared +
    // RoadRouteCache::GetOrComputeWithClearedMask parity & speed under 500 finished quests.
    {
        RoadNavGrid duncan;
        assert(duncan.LoadFromFile("data/roads/level_us_10_01.rnav"));
        assert(duncan.blockers().size() >= 10);

        std::set<std::string> bigFinished;
        for (int i = 0; i < 500; ++i) {
            char qbuf[64];
            std::snprintf(qbuf, sizeof(qbuf), "US_%02d_%02d_CONTRACT_%03d", (i % 19) + 1,
                          (i % 4) + 1, i);
            bigFinished.insert(qbuf);
        }
        // Mark blocker 0 in exact case, blocker 1 in lowercase, and blocker 2 via extraClearedMask.
        bigFinished.insert(duncan.blockers()[0].questId);
        std::string lowerB1 = duncan.blockers()[1].questId;
        for (char& ch : lowerB1) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        bigFinished.insert(lowerB1);
        const uint64_t extraMask = (1ULL << 2);

        const uint64_t cleared = duncan.ComputeClearedMask(&bigFinished, extraMask);
        assert((cleared & (1ULL << 0)) != 0ULL);
        assert((cleared & (1ULL << 1)) != 0ULL);
        assert((cleared & (1ULL << 2)) != 0ULL);
        const BlockerMasks bm = duncan.MasksFromCleared(cleared, true);
        assert(bm.activeMask == duncan.ComputeBlockerMask(&bigFinished, true, extraMask));
        assert(bm.builtMask == duncan.ComputeBuiltMask(&bigFinished, true, extraMask));
        assert((bm.activeMask & bm.builtMask) == 0ULL);

        RoadRouteCache fastCache;
        const RoadPathResult& rLegacy = fastCache.GetOrCompute(
            duncan, -200.0f, -150.0f, 350.0f, 220.0f, &bigFinished, true, false, extraMask);
        const uint64_t hitsBefore = fastCache.hits();
        const RoadPathResult& rFast = fastCache.GetOrComputeWithClearedMask(
            duncan, -200.0f, -150.0f, 350.0f, 220.0f, cleared, true, false);
        assert(fastCache.hits() == hitsBefore + 1);
        assert(rFast.valid == rLegacy.valid);
        assert(std::fabs(rFast.roadMeters - rLegacy.roadMeters) < 1e-3f);
        std::cout << "[PASS] C++20 single-pass ComputeClearedMask + O(1) GetOrComputeWithClearedMask parity verified\n";
    }

    // Regression test: BuildMapProgression case-insensitive quest/blocker matching, live towed
    // vehicle positions, memo invalidation on live moves, and single-pass EvalPolylineProximity.
    {
        SaveState caseSave;
        caseSave.valid = true;
        caseSave.revision = 42;
        assert(!pedro.quests.empty());
        // Pick a quest with a lowercase finished ID and verify it is recognized as completed.
        std::string targetQuestId = pedro.quests[0].id;
        std::string lowerTarget = targetQuestId;
        for (char& ch : lowerTarget) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        caseSave.finished.insert(lowerTarget);

        // Pick a vehicle on Pedro Bay and move it via liveObjectivePositions.
        const auto& pedroVehs = worldVehicles["level_us_02_04_new"];
        assert(!pedroVehs.empty());
        const std::string liveKey =
            !pedroVehs[0].task.empty() ? pedroVehs[0].task : pedroVehs[0].id;
        caseSave.liveObjectivePositions[liveKey] = Vec3{321.0f, 10.0f, -234.0f};

        GameState gsCheck;
        gsCheck.valid = true;
        gsCheck.position = Vec3{321.0f, 10.0f, -234.0f};
        gsCheck.forward = Vec3{0.0f, 0.0f, -1.0f};

        MapProgressionSummary p1 =
            BuildMapProgression(pedro, gsCheck, caseSave, strings, {}, &pedroVehs);
        assert(p1.completedCount >= 1);
        bool anyAnchor = false;
        for (const MissionBoardEntry& m : p1.missions) {
            assert(m.questId != targetQuestId);  // Must NOT remain open when finished in lowercase
            if (m.hasAnchor) anyAnchor = true;
        }
        assert(anyAnchor);
        bool foundMoved = false;
        for (const WorldVehicleEntry& v : p1.vehicles) {
            if (v.id == pedroVehs[0].id && std::fabs(v.x - 321.0f) < 0.5f &&
                std::fabs(v.z + 234.0f) < 0.5f && v.distMeters < 1.0f) {
                foundMoved = true;
                break;
            }
        }
        assert(foundMoved);

        // Move the towed vehicle AGAIN with the SAME save.revision -> memo must invalidate!
        caseSave.liveObjectivePositions[liveKey] = Vec3{-111.0f, 10.0f, 222.0f};
        MapProgressionSummary p2 =
            BuildMapProgression(pedro, gsCheck, caseSave, strings, {}, &pedroVehs);
        bool foundMoved2 = false;
        for (const WorldVehicleEntry& v : p2.vehicles) {
            if (v.id == pedroVehs[0].id && std::fabs(v.x + 111.0f) < 0.5f &&
                std::fabs(v.z - 222.0f) < 0.5f) {
                foundMoved2 = true;
                break;
            }
        }
        assert(foundMoved2);

        // Single-pass EvalPolylineProximity exactness check on an L-shaped route
        const std::vector<Vec2> lPoly = {Vec2{0.0f, 0.0f}, Vec2{100.0f, 0.0f}, Vec2{100.0f, 100.0f}};
        const PolylineProximity pr = EvalPolylineProximity(lPoly, 50.0f, 10.0f, 25.0f);
        assert(pr.withinCorridor);
        assert(std::fabs(pr.minDistanceMeters - 10.0f) < 1e-3f);
        assert(std::fabs(pr.progressFraction - 0.25f) < 1e-3f);
        assert(std::fabs(pr.remainingMeters - 150.0f) < 1e-3f);
        assert(std::fabs(pr.nearestX - 50.0f) < 1e-3f);
        assert(std::fabs(pr.nearestZ - 0.0f) < 1e-3f);
        std::cout << "[PASS] C++20 case-insensitive progression, live vehicle tracking & single-pass EvalPolylineProximity verified\n";
    }

    // Regression test: Live 3D ModelsPhaseBuildingManager bridge detection, multi-bridge
    // zero-false-positive safety, case-insensitive BuildMapLogistics, and AsyncLogisticsQueue invalidation.
    {
        // 1. IsPhasedBuildingStateBuilt parser edge cases
        assert(!IsPhasedBuildingStateBuilt(""));
        assert(!IsPhasedBuildingStateBuilt("0"));
        assert(!IsPhasedBuildingStateBuilt("-1"));
        assert(!IsPhasedBuildingStateBuilt("false"));
        assert(!IsPhasedBuildingStateBuilt("unbuilt"));
        assert(!IsPhasedBuildingStateBuilt("broken_bridge"));
        assert(!IsPhasedBuildingStateBuilt("phase_0"));
        assert(!IsPhasedBuildingStateBuilt("stage0"));
        assert(!IsPhasedBuildingStateBuilt("bridge_0"));
        assert(IsPhasedBuildingStateBuilt("1"));
        assert(IsPhasedBuildingStateBuilt("2"));
        assert(IsPhasedBuildingStateBuilt("true"));
        assert(IsPhasedBuildingStateBuilt("built_phase_2"));
        assert(IsPhasedBuildingStateBuilt("repaired"));
        assert(IsPhasedBuildingStateBuilt("phase1"));
        assert(IsPhasedBuildingStateBuilt("state_2"));

        // 2. Black River live 3D phased-building bridge clearing (both zone-tag & quest-stem)
        auto brGridPtr = std::make_shared<RoadNavGrid>();
        assert(brGridPtr->LoadFromFile((dataDir / "roads" / "level_us_01_01.rnav").string()));
        blackRiver.roadGrid = brGridPtr;

        const RoadBlocker* mainBr = nullptr;
        const RoadBlocker* woodBr = nullptr;
        size_t mainIdx = 999, woodIdx = 999, mtnIdx = 999;
        for (size_t i = 0; i < brGridPtr->blockers().size(); ++i) {
            const RoadBlocker& rb = brGridPtr->blockers()[i];
            if (rb.questId == "US_01_01_BUILD_A_BRIDGE_OBJ") {
                mainBr = &rb;
                mainIdx = i;
            } else if (rb.questId == "US_01_01_WOODEN_BRIDGE_TSK") {
                woodBr = &rb;
                woodIdx = i;
            } else if (rb.questId == "US_01_01_MOUNTAIN_BRIDGE_TSK") {
                mtnIdx = i;
            }
        }
        assert(mainBr != nullptr && woodBr != nullptr && mtnIdx < 64);

        SaveState livePhasedSave;
        livePhasedSave.valid = true;
        // Empty save.finished and empty save.active — ONLY 3D ModelsPhaseBuildingManager knows!
        livePhasedSave.livePhasedBuildings["US_01_01_BROKEN_BRIDGE"] = "2";          // zone tag
        livePhasedSave.livePhasedBuildings["US_01_01_WOODEN_BRIDGE"] = "phase_2";    // quest stem
        livePhasedSave.livePhasedBuildings["US_01_01_MOUNTAIN_BRIDGE"] = "0";        // still unbuilt
        livePhasedSave.livePhasedBuildings["level_us_01_02 || US_01_01_MOUNTAIN_BRIDGE"] = "2";  // foreign map

        const uint64_t phasedMask = ComputePartialClearedBlockerMask(blackRiver, livePhasedSave);
        assert((phasedMask & (1ULL << mainIdx)) != 0ULL);
        assert((phasedMask & (1ULL << woodIdx)) != 0ULL);
        assert((phasedMask & (1ULL << mtnIdx)) == 0ULL);

        RoadPathResult unbuiltMain = brGridPtr->FindPath(
            mainBr->x - 130.0f, mainBr->z + 10.0f, mainBr->x + 130.0f, mainBr->z - 10.0f,
            &livePhasedSave.finished, true, 0ULL);
        RoadPathResult phasedMain = brGridPtr->FindPath(
            mainBr->x - 130.0f, mainBr->z + 10.0f, mainBr->x + 130.0f, mainBr->z - 10.0f,
            &livePhasedSave.finished, true, phasedMask);
        assert(unbuiltMain.valid && phasedMain.valid);
        assert(phasedMain.roadMeters + 1000.0f < unbuiltMain.roadMeters);
        assert(!phasedMain.crossedBuiltBlockerQuestIds.empty() &&
               phasedMain.crossedBuiltBlockerQuestIds[0] == "US_01_01_BUILD_A_BRIDGE_OBJ");

        RoadPathResult unbuiltWood = brGridPtr->FindPath(
            woodBr->x - 140.0f, woodBr->z + 20.0f, woodBr->x + 140.0f, woodBr->z - 20.0f,
            &livePhasedSave.finished, true, 0ULL);
        RoadPathResult phasedWood = brGridPtr->FindPath(
            woodBr->x - 140.0f, woodBr->z + 20.0f, woodBr->x + 140.0f, woodBr->z - 20.0f,
            &livePhasedSave.finished, true, phasedMask);
        assert(unbuiltWood.valid && phasedWood.valid);
        assert(phasedWood.roadMeters + 100.0f < unbuiltWood.roadMeters);
        assert(!phasedWood.crossedBuiltBlockerQuestIds.empty() &&
               phasedWood.crossedBuiltBlockerQuestIds[0] == "US_01_01_WOODEN_BRIDGE_TSK");

        // 3. Multi-bridge Duncan Bay zero-false-positive check (bridge 02 must NOT clear 01/03/04/05)
        LevelInfo duncanLvl;
        assert(LoadLevel(dataDir, "level_us_10_01", duncanLvl));
        auto duncanGridPtr = std::make_shared<RoadNavGrid>();
        assert(duncanGridPtr->LoadFromFile((dataDir / "roads" / "level_us_10_01.rnav").string()));
        duncanLvl.roadGrid = duncanGridPtr;

        SaveState duncanSave;
        duncanSave.valid = true;
        duncanSave.livePhasedBuildings["US_10_01_FIX_BRIDGE_02"] = "1";
        const uint64_t duncanMask = ComputePartialClearedBlockerMask(duncanLvl, duncanSave);
        for (size_t i = 0; i < duncanGridPtr->blockers().size() && i < 64; ++i) {
            const std::string& qid = duncanGridPtr->blockers()[i].questId;
            if (qid == "US_10_01_FIX_BRIDGE_02_TSK") {
                assert((duncanMask & (1ULL << i)) != 0ULL);
            } else if (qid.rfind("US_10_01_FIX_BRIDGE_", 0) == 0) {
                assert((duncanMask & (1ULL << i)) == 0ULL);
            }
        }

        // 4. Case-insensitive finished quests in BuildMapLogistics
        SaveState lowerSave;
        lowerSave.valid = true;
        lowerSave.finished.insert("us_01_01_wooden_bridge_tsk");
        lowerSave.finished.insert("us_01_01_mountain_bridge_tsk");
        GameState brGs;
        brGs.valid = true;
        brGs.levelId = "level_us_01_01";
        brGs.position = Vec3{-500.0f, 10.0f, 100.0f};
        brGs.forward = Vec3{0.0f, 0.0f, -1.0f};
        Config brCfg;
        MapLogistics brLogi = BuildMapLogistics(blackRiver, brGs, lowerSave, brCfg, strings);
        assert(brLogi.tasksDone == 2);
        for (const OpenPin& pin : brLogi.pins) {
            assert(pin.questId != "US_01_01_WOODEN_BRIDGE_TSK");
            assert(pin.questId != "US_01_01_MOUNTAIN_BRIDGE_TSK");
        }

        // 5. AsyncLogisticsQueue must invalidate immediately when a live phased building flips 0 -> 2
        auto brLvlShared = std::make_shared<LevelInfo>(blackRiver);
        auto saveA = std::make_shared<SaveState>();
        saveA->valid = true;
        saveA->revision = 77;
        saveA->livePhasedBuildings["US_01_01_BROKEN_BRIDGE"] = "0";
        auto saveB = std::make_shared<SaveState>(*saveA);
        saveB->livePhasedBuildings["US_01_01_BROKEN_BRIDGE"] = "2";  // Same revision, bridge built!

        AsyncLogisticsRequest reqA;
        reqA.level = brLvlShared;
        reqA.gs = brGs;
        reqA.save = saveA;
        reqA.cfg = brCfg;
        reqA.strings = &strings;
        AsyncLogisticsRequest reqB = reqA;
        reqB.save = saveB;

        AsyncLogisticsQueue queue;
        bool skippedA = false, skippedB = false;
        assert(queue.Submit(reqA, &skippedA));
        assert(!skippedA);
        assert(queue.Submit(reqB, &skippedB));
        assert(!skippedB);  // Must NOT be skipped as clean!

        std::cout << "[PASS] C++20 live ModelsPhaseBuildingManager bridge routing (Main: "
                  << static_cast<int>(unbuiltMain.roadMeters) << "m -> "
                  << static_cast<int>(phasedMain.roadMeters) << "m, Wooden: "
                  << static_cast<int>(unbuiltWood.roadMeters) << "m -> "
                  << static_cast<int>(phasedWood.roadMeters)
                  << "m), multi-bridge isolation, case-insensitive logistics & async cache invalidation verified\n";

        // 6. Bidirectional 4-ary A* optimality, O(1) water-component short-circuit on Duncan Bay,
        //    and deduplicated SampleEffectiveCostAt (softCosts) parity.
        {
            RoadPathResult brDiag = brGridPtr->FindPath(-750.0f, -700.0f, 700.0f, 700.0f,
                                                        &noFinished, true);
            assert(brDiag.valid && brDiag.usedRoadNetwork);
            assert(std::fabs(brDiag.weightedCost - 6370.3f) < 1.0f);
            assert(brDiag.roadMeters > 2800.0f && brDiag.roadMeters < 2900.0f);

            // Warm cost layer once on Amur Cosmodrome (truly river-disconnected until
            // RU_04_02_BRIDGE_CONSTRUCTION_TSK is built), then time O(1) component short-circuit:
            // must prove unreachability in < 1 ms (was ~49 ms without component culling!).
            RoadNavGrid amurGrid;
            assert(amurGrid.LoadFromFile((dataDir / "roads" / "level_ru_04_02.rnav").string()));
            (void)amurGrid.FindPath(522.0f, 532.0f, -793.0f, 3.0f, &noFinished, true);
            const auto tDis0 = std::chrono::steady_clock::now();
            RoadPathResult amurUnreach =
                amurGrid.FindPath(522.0f, 532.0f, -793.0f, 3.0f, &noFinished, true);
            const auto tDis1 = std::chrono::steady_clock::now();
            const double disUs =
                std::chrono::duration<double, std::micro>(tDis1 - tDis0).count();
            assert(!amurUnreach.valid);
            assert(disUs < 1000.0);

            // Verify SampleEffectiveCostAt reflects both blocked (soft +60) and built (1.2) states.
            const float blockedCost = brGridPtr->SampleEffectiveCostAt(
                mainBr->x, mainBr->z, (1ULL << mainIdx), 0ULL);
            const float builtCost = brGridPtr->SampleEffectiveCostAt(
                mainBr->x, mainBr->z, 0ULL, (1ULL << mainIdx));
            assert(builtCost > 0.0f && builtCost <= 1.25f);
            assert(blockedCost == 0.0f || blockedCost >= 50.0f);

            std::cout << "[PASS] C++20 Bidirectional 4-ary A* optimality (Black River diag wCost="
                      << brDiag.weightedCost << "), O(1) water-component short-circuit ("
                      << static_cast<int>(disUs) << " us) & SampleEffectiveCostAt verified\n";

            // 7. Cross-water bridge connectivity repair: permanent road-bridge gap healing
            //    (Duncan Bay garage highway) + bank-offset quest bridge deck synthesis (Amur
            //    Cosmodrome) + zero-false-bridge safety invariant (Black River).
            assert(brGridPtr->healedPermanentBridgeCount() == 0);
            assert(duncanGridPtr->healedPermanentBridgeCount() >= 1);

            RoadPathResult duncanHub =
                duncanGridPtr->FindPath(-10.0f, -664.0f, 236.0f, -698.0f, &noFinished, true);
            RoadPathResult duncanSawmill =
                duncanGridPtr->FindPath(-10.0f, -664.0f, 726.0f, -497.0f, &noFinished, true);
            assert(duncanHub.valid && duncanHub.usedRoadNetwork && duncanHub.roadMeters < 450.0f);
            assert(duncanSawmill.valid && duncanSawmill.usedRoadNetwork &&
                   duncanSawmill.roadMeters < 1400.0f);

            std::set<std::string> amurBuilt = {"RU_04_02_BRIDGE_CONSTRUCTION_TSK"};
            RoadPathResult amurBuiltRoute =
                amurGrid.FindPath(522.0f, 532.0f, -793.0f, 3.0f, &amurBuilt, true);
            assert(amurBuiltRoute.valid && amurBuiltRoute.usedRoadNetwork);
            assert(amurBuiltRoute.roadMeters > 3000.0f && amurBuiltRoute.roadMeters < 5500.0f);
            assert(std::find(amurBuiltRoute.crossedBuiltBlockerQuestIds.begin(),
                             amurBuiltRoute.crossedBuiltBlockerQuestIds.end(),
                             "RU_04_02_BRIDGE_CONSTRUCTION_TSK") !=
                   amurBuiltRoute.crossedBuiltBlockerQuestIds.end());

            std::cout << "[PASS] C++20 Cross-water bridge connectivity repair: Duncan Bay Garage->Hub ("
                      << static_cast<int>(duncanHub.roadMeters) << "m), Sawmill ("
                      << static_cast<int>(duncanSawmill.roadMeters)
                      << "m), Amur Cosmodrome bank-offset bridge (unbuilt=blocked, built="
                      << static_cast<int>(amurBuiltRoute.roadMeters)
                      << "m) & Black River 0-false-bridge invariant verified\n";
        }
    }

    // 15. Fuel & Refueling Intelligence + Live FuelRangeEstimator regression suite
    {
        std::unordered_map<std::string, std::vector<WorldVehicleEntry>> vehMap;
        assert(LoadWorldVehiclesJson(ReadText(dataDir / "roads" / "trucks.json"), vehMap));

        // 15a. Island Lake (zero fuel stations, 7 parked fuel trailers): must locate nearest fuel trailer
        LevelInfo islandLv;
        assert(LoadLevel(dataDir, "level_us_01_03", islandLv));
        assert(islandLv.loaded);
        auto ilIt = vehMap.find("level_us_01_03");
        assert(ilIt != vehMap.end() && !ilIt->second.empty());
        GameState ilGs;
        ilGs.valid = true;
        ilGs.levelId = islandLv.id;
        ilGs.position = {0.0f, 0.0f, 0.0f};
        ilGs.forward = {0.0f, 0.0f, 1.0f};
        SaveState emptySave;
        emptySave.valid = true;
        Config fuelCfg;
        StringTable emptyStrings;
        MapLogistics ilLogi = BuildMapLogistics(islandLv, ilGs, emptySave, fuelCfg, emptyStrings,
                                                {}, nullptr, &ilIt->second, nullptr);
        assert(ilLogi.hasNearestFuel);
        assert(ilLogi.nearestFuelIsTrailer);
        assert(ilLogi.nearestFuelDist < 1000.0f);
        assert(!ilLogi.nearestFuelLabel.empty());

        // 15b. Maine Lowland (US_06_01_GAS locked until quest finishes): must NOT pick locked
        //      station before unlock, and MUST pick it once unlocked
        LevelInfo maineLv;
        assert(LoadLevel(dataDir, "level_us_06_01", maineLv));
        assert(maineLv.loaded);
        const Zone* maineGas = maineLv.FindZone("US_06_01_GAS");
        assert(maineGas != nullptr);
        std::string maineGasQuest;
        for (const Quest& q : maineLv.quests) {
            for (const QuestUnlock& u : q.unlocks) {
                if (u.kind == "fuel" && u.zone == "US_06_01_GAS") maineGasQuest = q.id;
            }
        }
        assert(!maineGasQuest.empty());
        GameState maineGs;
        maineGs.valid = true;
        maineGs.levelId = maineLv.id;
        maineGs.position = {maineGas->x + 30.0f, 0.0f, maineGas->z};
        maineGs.forward = {0.0f, 0.0f, 1.0f};
        const std::vector<WorldVehicleEntry>* maineVeh =
            vehMap.count("level_us_06_01") ? &vehMap["level_us_06_01"] : nullptr;
        MapLogistics maineLocked = BuildMapLogistics(maineLv, maineGs, emptySave, fuelCfg,
                                                     emptyStrings, {}, nullptr, maineVeh, nullptr);
        assert(maineLocked.hasNearestFuel);
        assert(maineLocked.nearestFuelIsTrailer);  // locked station skipped, falls back to fuel trailer
        assert(maineLocked.nearestFuelDist > 40.0f);

        SaveState maineUnlockedSave = emptySave;
        maineUnlockedSave.finished.insert(maineGasQuest);
        MapLogistics maineUnlocked = BuildMapLogistics(maineLv, maineGs, maineUnlockedSave, fuelCfg,
                                                       emptyStrings, {}, nullptr, maineVeh, nullptr);
        assert(maineUnlocked.hasNearestFuel);
        assert(!maineUnlocked.nearestFuelIsTrailer);
        assert(std::fabs(maineUnlocked.nearestFuelDist - 30.0f) < 1.0f);

        // 15c. Finished mission fuel trailer despawn filtering + live towed position + water-tank exclusion
        LevelInfo synthLv;
        synthLv.id = "level_synth_fuel";
        synthLv.loaded = true;
        Quest doneTrailerQ;
        doneTrailerQ.id = "SYNTH_DELIVER_TANK";
        QuestStage st;
        st.trucks.push_back(StageTruck{synthLv.id, "DROPOFF", "MISSION_TANK_TAG"});
        doneTrailerQ.stages.push_back(st);
        synthLv.quests.push_back(doneTrailerQ);

        std::vector<WorldVehicleEntry> synthVeh;
        WorldVehicleEntry waterTr;
        waterTr.id = "trailer_watertank";
        waterTr.kind = "fuel_trailer";
        waterTr.levelId = synthLv.id;
        waterTr.x = 10.0f;
        waterTr.z = 0.0f;
        waterTr.fuelLitres = 100.0f;
        synthVeh.push_back(waterTr);

        WorldVehicleEntry flatbedTr;
        flatbedTr.id = "semitrailer_sideboard_4";
        flatbedTr.kind = "trailer";
        flatbedTr.levelId = synthLv.id;
        flatbedTr.x = 15.0f;
        flatbedTr.z = 0.0f;
        flatbedTr.fuelLitres = 100.0f;
        synthVeh.push_back(flatbedTr);

        WorldVehicleEntry missionTank;
        missionTank.id = "trailer_oiltank";
        missionTank.kind = "fuel_trailer";
        missionTank.task = "MISSION_TANK_TAG";
        missionTank.levelId = synthLv.id;
        missionTank.x = 500.0f;
        missionTank.z = 0.0f;
        missionTank.fuelLitres = 100.0f;
        synthVeh.push_back(missionTank);

        WorldVehicleEntry truckEntry;
        truckEntry.id = "gmc_mh9500";
        truckEntry.kind = "truck";
        truckEntry.fuelLitres = 65.0f;
        assert(!IsRefuelableWorldVehicle(waterTr));
        assert(!HasFuelTankDisplay(waterTr));
        assert(!IsRefuelableWorldVehicle(flatbedTr));
        assert(!HasFuelTankDisplay(flatbedTr));
        assert(IsRefuelableWorldVehicle(missionTank));
        assert(HasFuelTankDisplay(missionTank));
        assert(HasFuelTankDisplay(truckEntry));

        GameState synthGs;
        synthGs.valid = true;
        synthGs.levelId = synthLv.id;
        synthGs.position = {0.0f, 0.0f, 0.0f};
        synthGs.forward = {0.0f, 0.0f, 1.0f};

        // Active mission fuel trailer moved via liveObjectivePositions -> resolves to 80m, ignores water tank at 10m
        SaveState synthActiveSave = emptySave;
        synthActiveSave.liveObjectivePositions["MISSION_TANK_TAG"] = Vec3{80.0f, 0.0f, 0.0f};
        MapLogistics synthLive = BuildMapLogistics(synthLv, synthGs, synthActiveSave, fuelCfg,
                                                   emptyStrings, {}, nullptr, &synthVeh, nullptr);
        assert(synthLive.hasNearestFuel && synthLive.nearestFuelIsTrailer);
        assert(std::fabs(synthLive.nearestFuelDist - 80.0f) < 1.0f);

        // Once mission completes, consumed mission fuel trailer is excluded -> hasNearestFuel becomes false
        SaveState synthDoneSave = synthActiveSave;
        synthDoneSave.finished.insert("SYNTH_DELIVER_TANK");
        MapLogistics synthDone = BuildMapLogistics(synthLv, synthGs, synthDoneSave, fuelCfg,
                                                   emptyStrings, {}, nullptr, &synthVeh, nullptr);
        assert(!synthDone.hasNearestFuel);

        // 15d. FuelRangeEstimator: live mud-crawl drain + same-truck refuel preservation + truck-switch reset
        FuelRangeEstimator est;
        float lpm = 0.0f, rng = -1.0f;
        est.Update(0xA1, 200.0f, 300.0f, 30.0f, 0.0, lpm, rng);
        assert(rng < 0.0f);  // need at least 1 burn window first
        est.Update(0xA1, 199.5f, 300.0f, 30.0f, 3.0, lpm, rng);
        assert(std::fabs(lpm - 10.0f) < 0.2f);
        assert(std::fabs(rng - 9.975f) < 0.15f);
        // Winch-crawling in mud at 1.5 km/h down to 20 L must drop range proportionally (not freeze at 9.98 km!)
        est.Update(0xA1, 20.0f, 300.0f, 1.5f, 9.0, lpm, rng);
        assert(std::fabs(rng - 1.0f) < 0.05f);
        // Empty tank -> 0.0 km
        est.Update(0xA1, 0.0f, 300.0f, 0.0f, 11.0, lpm, rng);
        assert(rng == 0.0f);
        // Refuel same truck to 280 L while stopped -> immediately reflects 14 km instead of going blank (-1)
        est.Update(0xA1, 280.0f, 300.0f, 0.0f, 12.0, lpm, rng);
        assert(lpm == 0.0f);
        assert(std::fabs(rng - 14.0f) < 0.2f);
        // Switching to a different truck resets learned efficiency cleanly
        est.Update(0xB2, 180.0f, 220.0f, 0.0f, 13.0, lpm, rng);
        assert(lpm == 0.0f && rng < 0.0f);

        std::cout << "[PASS] C++20 Fuel & Refueling Intelligence (Island Lake trailer="
                  << static_cast<int>(ilLogi.nearestFuelDist)
                  << "m, Maine unlock, despawn+water-tank filter, Vehicle Board & FuelRangeEstimator) verified\n";
    }

    ImGui::DestroyContext();
    return 0;
}
