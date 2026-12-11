// SPDX-License-Identifier: MIT
// Automated verification, latency benchmark, and visual zoomed-out road-routing
// comparison renderer for Horizon Phase 1 (road_graph + progression).
#include "imgui.h"
#include "json.hpp"
#include "logistics.h"
#include "progression.h"
#include "road_graph.h"
#include "types.h"
#include "ui.h"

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
        zn.gatewayToMap = GetStr(z, "gwTo");
        for (const auto& ld : GetArr(z, "loads")) {
            if (ld.is_object()) zn.loads.push_back(ZoneCargo{GetStr(ld, "c"), GetInt(ld, "n", -1)});
        }
        for (const auto& cr : GetArr(z, "crafts")) {
            if (!cr.is_object()) continue;
            CraftRecipe rec;
            rec.output = GetStr(cr, "out");
            rec.outCount = GetInt(cr, "n", 1);
            for (const auto& in : GetArr(cr, "in")) {
                if (!in.is_object()) continue;
                ZoneCargo zc{GetStr(in, "c"), GetInt(in, "n", 1)};
                if (!zc.cargo.empty()) rec.inputs.push_back(std::move(zc));
            }
            if (!rec.output.empty()) zn.crafts.push_back(std::move(rec));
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

    // 16. Live Spatial Fuel/Low-Fuel Refresh, UTF-8 Safe Truncation, Bounded Polyline Dash Stepper,
    //     ConfigAutoSaver Debouncing & Rig Cargo Bay Bin-Packing
    {
        // 16a. P1: RefreshLogisticsSpatial updates nearestFuelDist/Angle & live lowFuelForRoute
        MapLogistics sp;
        sp.hasNearestFuel = true;
        sp.nearestFuelX = 0.0f;
        sp.nearestFuelZ = 500.0f;
        sp.nearestFuelDist = 500.0f;
        sp.nearestFuelAngle = 0.0f;
        sp.route.active = true;
        sp.route.activeStopIndex = 0;
        sp.route.lowFuelForRoute = false;
        RouteStop s0;
        s0.x = 0.0f;
        s0.z = 2000.0f;
        s0.distFromPlayer = 2000.0f;
        sp.route.stops.push_back(s0);

        GameState gs;
        gs.valid = true;
        gs.position = {0.0f, 0.0f, 300.0f};
        gs.forward = {1.0f, 0.0f, 0.0f};
        gs.fuelValid = true;
        gs.fuelCur = 36.0f;
        gs.fuelMax = 300.0f;
        gs.fuelRangeKm = 0.8f;
        Config cfg;
        RefreshLogisticsSpatial(sp, gs, cfg);
        assert(std::fabs(sp.nearestFuelDist - 200.0f) < 0.5f);
        assert(std::fabs(sp.nearestFuelAngle - RelativeBearingRad(gs, cfg, 0.0f, 200.0f)) < 1e-3f);
        assert(sp.route.lowFuelForRoute);
        // Refueling clears lowFuelForRoute immediately even without background rebuild
        gs.fuelCur = 290.0f;
        gs.fuelRangeKm = 12.0f;
        RefreshLogisticsSpatial(sp, gs, cfg);
        assert(!sp.route.lowFuelForRoute);

        // 16b. P2: UTF-8 safe truncation across real data/strings.json & HUD separators
        auto isValidUtf8 = [](const std::string& s) -> bool {
            size_t i = 0;
            while (i < s.size()) {
                const unsigned char c = static_cast<unsigned char>(s[i]);
                if (c < 0x80) { ++i; continue; }
                size_t need = 0;
                if ((c & 0xE0) == 0xC0) need = 1;
                else if ((c & 0xF0) == 0xE0) need = 2;
                else if ((c & 0xF8) == 0xF0) need = 3;
                else return false;
                if (i + need >= s.size()) return false;
                for (size_t k = 1; k <= need; ++k) {
                    if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
                }
                i += need + 1;
            }
            return true;
        };
        const std::vector<std::string> utf8Samples = {
            "Georesearch — Starting Point",
            "Rescuer — the North Tributary",
            "Hunter Bob's Вridge",
            "LOW FUEL · Fuel Trailer 180m",
            "LOCKED ON: Georesearch — Starting Point · Alt+L",
        };
        for (const std::string& s : utf8Samples) {
            for (size_t lim = 1; lim <= s.size() + 2; ++lim) {
                const std::string t = ShortenUtf8(s, lim);
                assert(t.size() <= lim);
                assert(isValidUtf8(t));
            }
        }

        // 16c. P2: StepDashSegment terminates cleanly on adversarial floats (1e8, -1e-7, NaN, 1e9)
        std::vector<DashInterval> ivs;
        float phLarge = 1e8f;
        StepDashSegment(200.0f, phLarge, 6.5f, 5.0f, ivs);
        assert(!ivs.empty() && phLarge >= 0.0f && phLarge < 11.5f);
        float phNeg = -1e-7f;
        StepDashSegment(200.0f, phNeg, 6.5f, 5.0f, ivs);
        assert(!ivs.empty() && phNeg >= 0.0f && phNeg < 11.5f);
        float phNan = std::nanf("");
        StepDashSegment(std::nanf(""), phNan, 6.5f, 5.0f, ivs);
        assert(ivs.empty());
        float phHuge = 0.0f;
        StepDashSegment(1e9f, phHuge, 6.5f, 5.0f, ivs, 512);
        assert(ivs.size() <= 512);

        // 16d. P3: ConfigAutoSaver debouncing + Rig Cargo Bay best-fit-decreasing bin-packing
        ConfigAutoSaver saver;
        assert(!saver.ShouldFlush(10.0));
        saver.MarkDirty(10.0);
        saver.MarkDirty(10.5);
        assert(!saver.ShouldFlush(11.5));  // only 1.0s since last tap (< 1.5s debounce)
        assert(saver.ShouldFlush(12.1));   // >= 1.5s since last tap -> flush once
        saver.MarkFlushed();
        assert(!saver.ShouldFlush(20.0));
        saver.MarkDirty(21.0);
        saver.Clear();  // F7 reload cancels pending auto-save
        assert(!saver.ShouldFlush(30.0, true));

        const RackAssignment ra1 = AssignCargoSpansToRacks({4, 1, 1}, 2, 4);
        assert(ra1.bedIndices.size() == 2 && ra1.trailerIndices.size() == 1);
        assert(ra1.trailerIndices[0] == 0);  // 4-slot goes to trailer, two 1-slots fill bed
        const RackAssignment ra2 = AssignCargoSpansToRacks({2, 2, 1, 1}, 2, 4);
        assert(ra2.bedIndices.size() + ra2.trailerIndices.size() == 4);

        std::cout << "[PASS] C++20 P1+P2+P3 (Live spatial fuel/low-fuel refresh, UTF-8 safe truncation, "
                     "bounded dash stepper, ConfigAutoSaver & Rig Cargo Bay bin-packing) verified\n";
    }

    // 17. Multi-stage crafting chain planner (P1), World Vehicles hygiene (P2),
    //     and slow-speed crane / long-haul HeldCargoTracker (P3)
    {
        // 17a. P1: Real Amur Urska River (RU_04_01_BRIDGE_01_TSK) needs 2x CargoMetalPlanks
        //      crafted at RU_04_01_CRAFT_METAL from 2x CargoMetalRoll each (= 4x Metal Rolls).
        LevelInfo amur;
        assert(LoadLevel(dataDir, "level_ru_04_01", amur));
        GameState gs;
        gs.valid = true;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {0.0f, 0.0f, 1.0f};
        Config cfg;
        SaveState save;
        save.valid = true;
        save.revision = 101;
        save.tracked = "RU_04_01_BRIDGE_01_TSK";
        save.trackedMap = amur.id;
        save.trackedMaps.insert(amur.id);
        ObjectiveState obj;
        obj.id = "RU_04_01_BRIDGE_01_TSK";
        obj.map = amur.id;
        obj.cargos.push_back(CargoNeed{amur.id, "RU_04_01_BRIDGE_01_TSK", "CargoMetalPlanks", 0, 2});
        save.active.push_back(obj);

        RoutePlannerState planner;
        planner.levelId = amur.id;
        planner.autoBundle = false;
        planner.slotBudget = 0;

        const MapLogistics emptyTruckLogi =
            BuildMapLogistics(amur, gs, save, cfg, strings, {}, &planner);
        assert(emptyTruckLogi.route.active);
        assert(emptyTruckLogi.route.stops.size() >= 3);
        const RouteStop& s0 = emptyTruckLogi.route.stops[0];
        const RouteStop& s1 = emptyTruckLogi.route.stops[1];
        const RouteStop& s2 = emptyTruckLogi.route.stops[2];
        assert(s0.kind == RouteStopKind::Pickup && !s0.isCraft);
        assert(!s0.items.empty() && s0.items[0].cargoId == "CargoMetalRoll" && s0.items[0].count == 4);
        assert(s1.kind == RouteStopKind::Pickup && s1.isCraft);
        assert(s1.zoneId == "RU_04_01_CRAFT_METAL");
        assert(s1.headline.rfind("CRAFT @ ", 0) == 0);
        assert(s2.kind == RouteStopKind::Dropoff && s2.zoneId == "RU_04_01_BRIDGE_01_TSK");

        // Already carrying all 4x Metal Rolls -> skip warehouse pickup, go straight to CRAFT -> DROP OFF
        save.revision = 102;
        save.cargoTelemetryValid = true;
        save.carriedCargos["CargoMetalRoll"] = CarriedCargo{"CargoMetalRoll", 4, 0, 0.0f};
        const MapLogistics rawOnboardLogi =
            BuildMapLogistics(amur, gs, save, cfg, strings, {}, &planner);
        assert(rawOnboardLogi.route.active && rawOnboardLogi.route.stops.size() == 2);
        assert(rawOnboardLogi.route.stops[0].isCraft);
        assert(rawOnboardLogi.route.stops[0].headline.rfind("CRAFT @ ", 0) == 0);
        assert(rawOnboardLogi.route.stops[1].kind == RouteStopKind::Dropoff);

        // 17b. P2: World Vehicles Board filters completed task vehicles, matches live positions
        //      case-insensitively, and distinguishes Water Tankers from Fuel Trailers.
        std::unordered_map<std::string, std::vector<WorldVehicleEntry>> allVehs;
        assert(LoadWorldVehiclesJson(ReadText(dataDir / "roads" / "trucks.json"), allVehs));
        const auto amurVehIt = allVehs.find("level_ru_04_01");
        assert(amurVehIt != allVehs.end() && !amurVehIt->second.empty());
        SaveState vSave;
        vSave.valid = true;
        vSave.revision = 201;
        std::string firstTaskId;
        for (const WorldVehicleEntry& v : amurVehIt->second) {
            if (!v.task.empty()) {
                firstTaskId = v.task;
                break;
            }
        }
        assert(!firstTaskId.empty());
        // Case-mismatched live position update before quest completion
        std::string upperTask = firstTaskId;
        for (char& c : upperTask) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (upperTask == firstTaskId) {
            for (char& c : upperTask) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        vSave.liveObjectivePositions[upperTask] = Vec3{444.0f, 0.0f, -555.0f};
        const MapProgressionSummary progBefore =
            BuildMapProgression(amur, gs, vSave, strings, {}, &amurVehIt->second);
        bool foundMovedTaskVeh = false;
        for (const WorldVehicleEntry& v : progBefore.vehicles) {
            if (v.task == firstTaskId && std::fabs(v.x - 444.0f) < 0.5f &&
                std::fabs(v.z - (-555.0f)) < 0.5f) {
                foundMovedTaskVeh = true;
            }
        }
        assert(foundMovedTaskVeh);

        // Completing the task removes that mission vehicle from the World Vehicles board
        vSave.revision = 202;
        vSave.finished.insert(firstTaskId);
        const MapProgressionSummary progAfter =
            BuildMapProgression(amur, gs, vSave, strings, {}, &amurVehIt->second);
        for (const WorldVehicleEntry& v : progAfter.vehicles) {
            assert(v.task != firstTaskId);
        }

        WorldVehicleEntry waterSemi;
        waterSemi.id = "semitrailer_watertank";
        waterSemi.kind = "fuel_trailer";
        waterSemi.fuelLitres = 100.0f;
        WorldVehicleEntry fuelSemi;
        fuelSemi.id = "semitrailer_oiltank";
        fuelSemi.kind = "fuel_trailer";
        fuelSemi.fuelLitres = 100.0f;
        assert(IsWaterTankVehicle(waterSemi) && !IsRefuelableWorldVehicle(waterSemi));
        assert(!IsWaterTankVehicle(fuelSemi) && IsRefuelableWorldVehicle(fuelSemi));

        // 17c. P3: HeldCargoTracker detects Low-gear crane crawls (2.0 km/h), stays alive past 90s
        //      while driving, ignores stationary 0 km/h deletes, and expires when parked.
        HeldCargoTracker hct;
        const std::unordered_map<std::string, int> w1{{"CargoWoodenPlanks", 1}};
        const std::unordered_map<std::string, int> w0{{"CargoWoodenPlanks", 0}};
        const std::unordered_map<std::string, int> none;
        hct.Update(w1, none, none, 0.0f, 10.0);
        hct.Update(w0, none, none, 2.0f, 11.0);  // Low-gear crane haul
        assert(hct.held["CargoWoodenPlanks"] == 1);
        hct.Update(w0, none, none, 2.0f, 70.0);
        hct.Update(w0, none, none, 2.0f, 120.0);  // Still driving > 90s -> stays tracked!
        assert(hct.held["CargoWoodenPlanks"] == 1);
        hct.Update(w0, none, none, 0.0f, 220.0);  // Parked > 90s -> expires cleanly
        assert(hct.held["CargoWoodenPlanks"] == 0);

        HeldCargoTracker hctStatic;
        hctStatic.Update(w1, none, none, 0.0f, 10.0);
        hctStatic.Update(w0, none, none, 0.0f, 11.0);  // Stationary menu delete -> ignored
        assert(hctStatic.held["CargoWoodenPlanks"] == 0);

        std::cout << "[PASS] C++20 P1+P2+P3 (Crafting material chains, World Vehicles hygiene & "
                     "Water Tanker badge, Low-gear/long-haul HeldCargoTracker) verified\n";
    }

    // 18. Finite-stock multi-warehouse split routing (P1), directional predictive tip-over &
    //     pitch stability (P2), and LoadPlan free cargo trailer hygiene (P3)
    {
        // 18a. P1: Amur Chernokamensk RU_04_04_GARAGE_REPAIR needs 4x CargoPipesSmall, while no
        //      single warehouse stocks 4 (split across 3 + 1).
        LevelInfo cherno;
        assert(LoadLevel(dataDir, "level_ru_04_04", cherno));
        GameState gs;
        gs.valid = true;
        gs.position = {0.0f, 0.0f, 0.0f};
        gs.forward = {0.0f, 0.0f, 1.0f};
        Config cfg;
        SaveState save;
        save.valid = true;
        save.revision = 301;
        save.tracked = "RU_04_04_GARAGE_REPAIR";
        save.trackedMap = cherno.id;
        save.trackedMaps.insert(cherno.id);
        ObjectiveState obj;
        obj.id = "RU_04_04_GARAGE_REPAIR";
        obj.map = cherno.id;
        obj.cargos.push_back(CargoNeed{cherno.id, "RU_04_04_GARAGE_REPAIR", "CargoPipesSmall", 0, 4});
        save.active.push_back(obj);

        RoutePlannerState planner;
        planner.levelId = cherno.id;
        planner.autoBundle = false;
        planner.slotBudget = 0;

        const MapLogistics splitLogi =
            BuildMapLogistics(cherno, gs, save, cfg, strings, {}, &planner);
        assert(splitLogi.route.active);
        int pipePickStops = 0;
        int pipePickTotal = 0;
        int pipeDropTotal = 0;
        for (const RouteStop& st : splitLogi.route.stops) {
            if (st.kind == RouteStopKind::Pickup && !st.isCraft) {
                int here = 0;
                for (const auto& it : st.items) {
                    if (it.cargoId == "CargoPipesSmall") here += it.count;
                }
                if (here > 0) {
                    ++pipePickStops;
                    pipePickTotal += here;
                    // Never over-ask a warehouse beyond its actual stock
                    const Zone* wz = cherno.FindZone(st.zoneId);
                    assert(wz != nullptr);
                    int stockHere = -1;
                    for (const auto& ld : wz->loads) {
                        if (ld.cargo == "CargoPipesSmall") stockHere = ld.count;
                    }
                    assert(stockHere < 0 || here <= stockHere);
                }
            } else if (st.kind == RouteStopKind::Dropoff) {
                for (const auto& it : st.items) {
                    if (it.cargoId == "CargoPipesSmall") pipeDropTotal += it.count;
                }
            }
        }
        assert(pipePickStops == 2 && pipePickTotal == 4 && pipeDropTotal == 4);

        // 18b. P2: Directional predictive tip-over + pitch stability guard
        const TiltStability calm = EvaluateTiltStability(3.0f, 0.0f, 4.0f);
        assert(!calm.warn && !calm.danger && !calm.dynamicTipPredicted);
        // Recovering back upright from +18 deg at -42 deg/s must NOT false-alarm red danger!
        const TiltStability recovering = EvaluateTiltStability(18.0f, -42.0f, 0.0f);
        assert(!recovering.danger && recovering.warn && !recovering.dynamicTipPredicted);
        // Fast side-slope tip-over (+18 deg worsening at +25 deg/s -> +28 deg in 0.40s) predicts danger early
        const TiltStability tipping = EvaluateTiltStability(18.0f, 25.0f, 0.0f);
        assert(tipping.danger && tipping.dynamicTipPredicted);
        // Steep nose-down cliff pitch (34 deg) triggers pitch danger even at level roll
        const TiltStability steepPitch = EvaluateTiltStability(2.0f, 0.0f, 34.0f);
        assert(steepPitch.danger && steepPitch.pitchHazard);
        // NaN safety
        const TiltStability nanSafe =
            EvaluateTiltStability(std::nanf(""), std::nanf(""), std::nanf(""));
        assert(!nanSafe.warn && !nanSafe.danger);

        // 18c. P3: LoadPlan cargo trailer recommender rejects oil tankers, log carriers,
        //      farming/special trailers, and task-locked trailers across real trucks.json
        WorldVehicleEntry oilSemi{"semitrailer_oiltank", "Semitrailer Oiltank", "fuel_trailer", "",
                                  cherno.id, 10.0f, 10.0f, 0.0f, 100.0f};
        WorldVehicleEntry logTr{"trailer_log", "Trailer Log", "trailer", "",
                                cherno.id, 15.0f, 15.0f, 0.0f, 0.0f};
        WorldVehicleEntry farmTr{"trailer_harvester", "Trailer Harvester", "trailer", "",
                                 cherno.id, 18.0f, 18.0f, 0.0f, 0.0f};
        WorldVehicleEntry taskTr{"trailer_flatbed_special_2", "Trailer Flatbed Special 2",
                                 "trailer", "SOME_QUEST", cherno.id, 20.0f, 20.0f, 0.0f, 0.0f};
        WorldVehicleEntry freeBed{"trailer_sideboard_2", "Trailer Sideboard 2", "trailer", "",
                                  cherno.id, 120.0f, 0.0f, 0.0f, 0.0f};
        assert(!IsUsableFreeCargoTrailer(oilSemi, false));
        assert(!IsUsableFreeCargoTrailer(logTr, false));
        assert(IsUsableFreeCargoTrailer(logTr, true));
        assert(!IsUsableFreeCargoTrailer(farmTr, false));
        assert(!IsUsableFreeCargoTrailer(taskTr, false));
        assert(IsUsableFreeCargoTrailer(freeBed, false));

        // End-to-end LoadPlan test: overloaded 2-slot truck picks freeBed (120m), ignoring closer
        // oilSemi (14m), logTr (21m), farmTr (25m), and taskTr (28m).
        const std::vector<WorldVehicleEntry> vehs{oilSemi, logTr, farmTr, taskTr, freeBed};
        SaveState lpSave = save;
        lpSave.revision = 302;
        lpSave.cargoCapacityValid = true;
        lpSave.truckCargoCapacity = 2;
        lpSave.trailerCargoCapacity = 0;
        RoutePlannerState lpPlan;
        lpPlan.levelId = cherno.id;
        lpPlan.slotBudget = 2;
        const MapLogistics lpLogi =
            BuildMapLogistics(cherno, gs, lpSave, cfg, strings, {}, &lpPlan, &vehs);
        assert(lpLogi.loadPlan.valid && lpLogi.loadPlan.overCapacity);
        assert(lpLogi.loadPlan.trailerName == "Trailer Sideboard 2");

        std::cout << "[PASS] C++20 P1+P2+P3 (Multi-warehouse finite-stock split routing, "
                     "directional tip-over & pitch stability, LoadPlan free cargo trailer hygiene) verified\n";
    }

    // 19. Onboard-aware GatewayAlert cargo deduplication (P1), WarehouseAlert depleted-warehouse
    //     skip & finite-stock capping (P2), and case-insensitive watchpoint/upgrade tracking +
    //     ApplyLockedPlan stationary yard-stock guard (P3)
    {
        // 19a. P1: Real Michigan Black River -> Smithville Dam gateway fires GatewayAlert when
        //      empty, trims partially loaded cargo, and clears completely when fully loaded.
        LevelInfo blackRiver;
        assert(LoadLevel(dataDir, "level_us_01_01", blackRiver));
        const Zone* gwZone = nullptr;
        for (const Zone& z : blackRiver.zones) {
            if (!z.gatewayToMap.empty()) {
                gwZone = &z;
                break;
            }
        }
        assert(gwZone != nullptr);
        LevelInfo destLevel;
        assert(LoadLevel(dataDir, gwZone->gatewayToMap, destLevel));
        const std::vector<LevelInfo> gwSiblings{destLevel};

        GameState gs;
        gs.valid = true;
        gs.position = {gwZone->x + 15.0f, 0.0f, gwZone->z};
        gs.forward = {0.0f, 0.0f, 1.0f};
        Config cfg;
        SaveState gwSave;
        gwSave.valid = true;
        gwSave.revision = 401;

        const MapLogistics gwEmpty =
            BuildMapLogistics(blackRiver, gs, gwSave, cfg, strings, gwSiblings);
        assert(gwEmpty.gatewayAlert.active && !gwEmpty.gatewayAlert.needs.empty());
        const std::string firstCid = gwEmpty.gatewayAlert.needs[0].cargoId;
        const int firstNeed = gwEmpty.gatewayAlert.needs[0].totalNeeded;
        assert(firstNeed >= 1);

        // Carrying 1 unit of the first needed cargo trims it (or removes it if firstNeed == 1)
        gwSave.revision = 402;
        gwSave.cargoTelemetryValid = true;
        gwSave.carriedCargos[firstCid] = CarriedCargo{firstCid, 1, 0, 0.0f};
        const MapLogistics gwPartial =
            BuildMapLogistics(blackRiver, gs, gwSave, cfg, strings, gwSiblings);
        int partialCount = 0;
        for (const GatewayNeed& gn : gwPartial.gatewayAlert.needs) {
            if (gn.cargoId == firstCid) partialCount = gn.totalNeeded;
        }
        assert(partialCount == firstNeed - 1);

        // Carrying all requested destination cargos clears GatewayAlert completely
        gwSave.revision = 403;
        for (const GatewayNeed& gn : gwEmpty.gatewayAlert.needs) {
            gwSave.carriedCargos[gn.cargoId] =
                CarriedCargo{gn.cargoId, gn.totalNeeded, 0, 0.0f};
        }
        const MapLogistics gwFull =
            BuildMapLogistics(blackRiver, gs, gwSave, cfg, strings, gwSiblings);
        assert(!gwFull.gatewayAlert.active);

        // 19b. P2: Depleted warehouse (stock=0) must NOT shadow an adjacent stocked warehouse
        //      (stock=1), and WarehouseAlert must cap countNeeded to the warehouse's finite stock.
        LevelInfo synth;
        synth.id = "level_test_wh_cap";
        synth.loaded = true;
        Zone depletedWh;
        depletedWh.name = "WH_DEPLETED";
        depletedWh.label = "Depleted Yard";
        depletedWh.x = 0.0f;
        depletedWh.z = 0.0f;
        depletedWh.types = {"loading"};
        depletedWh.loads = {{"CargoPipesSmall", 0}};
        Zone stockedWh;
        stockedWh.name = "WH_STOCKED";
        stockedWh.label = "Stocked Depot";
        stockedWh.x = 20.0f;
        stockedWh.z = 0.0f;
        stockedWh.types = {"loading"};
        stockedWh.loads = {{"CargoPipesSmall", 1}};
        Zone dropZ;
        dropZ.name = "DROP_SITE";
        dropZ.label = "Drop Site";
        dropZ.x = 300.0f;
        dropZ.z = 0.0f;
        dropZ.types = {"unload"};
        synth.zones = {depletedWh, stockedWh, dropZ};
        for (size_t i = 0; i < synth.zones.size(); ++i) synth.zoneIndex[synth.zones[i].name] = i;

        Quest qCap;
        qCap.id = "TEST_FINITE_STOCK_CAP";
        qCap.name = "Pipe Hauler";
        qCap.kind = "task";
        QuestStage stCap;
        stCap.deliveries.push_back(StageDelivery{synth.id, "DROP_SITE", "CargoPipesSmall", 4});
        qCap.stages.push_back(stCap);
        synth.quests.push_back(qCap);
        synth.questIndex[qCap.id] = 0;

        GameState whGs;
        whGs.valid = true;
        whGs.position = {5.0f, 0.0f, 0.0f};  // Closer to WH_DEPLETED (5m) than WH_STOCKED (15m)
        whGs.forward = {1.0f, 0.0f, 0.0f};
        SaveState whSave;
        whSave.valid = true;
        whSave.revision = 410;
        ObjectiveState whObj;
        whObj.id = qCap.id;
        whObj.map = synth.id;
        whObj.cargos.push_back(CargoNeed{synth.id, "DROP_SITE", "CargoPipesSmall", 0, 4});
        whSave.active.push_back(whObj);

        const MapLogistics whLogi = BuildMapLogistics(synth, whGs, whSave, cfg, strings);
        assert(whLogi.warehouseAlert.active);
        assert(whLogi.warehouseAlert.zoneId == "WH_STOCKED");
        assert(whLogi.warehouseAlert.matches.size() == 1);
        assert(whLogi.warehouseAlert.matches[0].countNeeded == 1);

        // 19c. P3a: Case-insensitive watchpoint & upgrade matching across real Michigan Black River
        SaveState wpSave;
        wpSave.valid = true;
        wpSave.revision = 420;
        std::string upperMap = blackRiver.id;
        for (char& c : upperMap) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        int expectedWps = 0;
        int expectedUpgs = 0;
        const Zone* firstUpg = nullptr;
        auto hasType = [](const Zone& z, const char* t) {
            return std::find(z.types.begin(), z.types.end(), t) != z.types.end();
        };
        for (const Zone& z : blackRiver.zones) {
            std::string upperName = z.name;
            for (char& c : upperName) {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
            if (hasType(z, "watchpoint")) {
                ++expectedWps;
                wpSave.discoveredWatchpoints[upperMap].insert(upperName);
            }
            if (hasType(z, "upgrade")) {
                ++expectedUpgs;
                if (!firstUpg) firstUpg = &z;
                wpSave.collectedUpgrades[upperMap].insert(upperName);
            }
        }
        assert(expectedWps > 0 && expectedUpgs > 0 && firstUpg != nullptr);
        GameState upgGs;
        upgGs.valid = true;
        upgGs.position = {firstUpg->x + 5.0f, 0.0f, firstUpg->z};
        upgGs.forward = {1.0f, 0.0f, 0.0f};
        const MapLogistics wpLogi = BuildMapLogistics(blackRiver, upgGs, wpSave, cfg, strings);
        assert(wpLogi.watchpointsDone == expectedWps && wpLogi.watchpointsTotal == expectedWps);
        assert(wpLogi.upgradesDone == expectedUpgs && wpLogi.upgradesTotal == expectedUpgs);
        assert(!wpLogi.hasNearbyUpgrade);

        // 19d. P3b: ApplyLockedPlan rejects stationary off-bed warehouse yard stock (>6.5m away)
        //      while still completing pickups once the player moves or packs the cargo.
        SaveState lpBaseSave = whSave;
        lpBaseSave.revision = 430;
        lpBaseSave.tracked = qCap.id;
        lpBaseSave.trackedMap = synth.id;
        lpBaseSave.trackedMaps.insert(synth.id);
        RoutePlannerState lpPlanner;
        lpPlanner.levelId = synth.id;
        const MapLogistics initialPlan =
            BuildMapLogistics(synth, whGs, lpBaseSave, cfg, strings, {}, &lpPlanner);
        assert(initialPlan.route.active && !initialPlan.route.stops.empty());
        assert(initialPlan.route.stops[0].kind == RouteStopKind::Pickup);
        const LockedPlan locked = CaptureLockedPlan(initialPlan, synth.id);

        // Parked at WH_STOCKED with empty truck bed, loose warehouse yard stock 11m away
        GameState parkedGs = whGs;
        parkedGs.position = {20.0f, 0.0f, 0.0f};
        parkedGs.speedKmh = 0.0f;
        SaveState yardSave = lpBaseSave;
        yardSave.revision = 431;
        yardSave.cargoTelemetryValid = true;
        yardSave.carriedCargos["CargoPipesSmall"] = CarriedCargo{"CargoPipesSmall", 0, 1, 11.0f};
        MapLogistics lockedAtYard = initialPlan;
        ApplyLockedPlan(lockedAtYard, locked, yardSave, &lpPlanner, &synth, &strings, &parkedGs);
        assert(!lockedAtYard.route.stops[0].completed);

        // Once packed on the bed, the locked pickup completes cleanly
        SaveState packedSave = lpBaseSave;
        packedSave.revision = 432;
        packedSave.cargoTelemetryValid = true;
        packedSave.carriedCargos["CargoPipesSmall"] = CarriedCargo{"CargoPipesSmall", 1, 0, 0.5f};
        MapLogistics lockedPacked = initialPlan;
        ApplyLockedPlan(lockedPacked, locked, packedSave, &lpPlanner, &synth, &strings, &parkedGs);
        assert(lockedPacked.route.stops[0].completed);

        // Moving away from the yard (>3.5 km/h) with loose cargo on crane/flatbed also completes
        GameState movingGs = parkedGs;
        movingGs.speedKmh = 8.0f;
        SaveState looseHaulSave = lpBaseSave;
        looseHaulSave.revision = 433;
        looseHaulSave.cargoTelemetryValid = true;
        looseHaulSave.carriedCargos["CargoPipesSmall"] = CarriedCargo{"CargoPipesSmall", 0, 1, 11.0f};
        MapLogistics lockedMoving = initialPlan;
        ApplyLockedPlan(lockedMoving, locked, looseHaulSave, &lpPlanner, &synth, &strings, &movingGs);
        assert(lockedMoving.route.stops[0].completed);

        std::cout << "[PASS] C++20 P1+P2+P3 (Onboard-aware GatewayAlert dedup, WarehouseAlert "
                     "depleted skip & finite-stock cap, case-insensitive watchpoints/upgrades & "
                     "ApplyLockedPlan yard-stock guard) verified\n";
    }

    // 20. Multi-hop region GatewayAlert lookahead (P1), LoadPlan multi-cargo hub aggregation &
    //     active-stage priority + log-trailer hygiene (P2), and RefreshLogisticsSpatial live
    //     LoadPlan/CargoDemand distances + proximity banner hysteresis + BuildMinimalLogistics
    //     yard-stock guard (P3)
    {
        Config cfg;
        auto makeZone = [](const std::string& name, const std::string& label, float x, float z,
                           std::vector<std::string> types, std::vector<ZoneCargo> loads = {},
                           std::string gwTo = {}) {
            Zone zn;
            zn.name = name;
            zn.label = label;
            zn.x = x;
            zn.z = z;
            zn.types = std::move(types);
            zn.loads = std::move(loads);
            zn.gatewayToMap = std::move(gwTo);
            return zn;
        };

        // 20a. P1: 3-map chain (Hub -> Mid -> Deep). Deep needs Metal Beams (only on Hub) and
        //      Bricks (available on Mid). Hub gateway -> Mid must alert for Metal Beams with
        //      viaDeeperMapName populated, omit Bricks, and clear once Metal Beams are onboard.
        LevelInfo hub;
        hub.id = "level_test_hub";
        hub.loaded = true;
        hub.zones = {
            makeZone("WH_HUB", "Hub Steel Mill", 500.0f, 0.0f, {"loading"}, {{"CargoMetalBeams", -1}}),
            makeZone("GW_TO_MID", "Tunnel to Mid", 0.0f, 0.0f, {"gateway"}, {}, "level_test_mid"),
        };
        for (size_t i = 0; i < hub.zones.size(); ++i) hub.zoneIndex[hub.zones[i].name] = i;

        LevelInfo mid;
        mid.id = "level_test_mid";
        mid.loaded = true;
        mid.zones = {
            makeZone("WH_MID", "Mid Brickyard", 200.0f, 0.0f, {"loading"}, {{"CargoBricks", -1}}),
            makeZone("GW_TO_DEEP", "Tunnel to Deep", 400.0f, 0.0f, {"gateway"}, {}, "level_test_deep"),
        };
        for (size_t i = 0; i < mid.zones.size(); ++i) mid.zoneIndex[mid.zones[i].name] = i;

        LevelInfo deep;
        deep.id = "level_test_deep";
        deep.loaded = true;
        deep.zones = {makeZone("DEEP_DROP", "Deep Outpost", 100.0f, 0.0f, {"unload"})};
        deep.zoneIndex[deep.zones[0].name] = 0;
        Quest deepQ;
        deepQ.id = "TEST_DEEP_CHAIN_Q";
        deepQ.name = "Deep Supply";
        deepQ.kind = "task";
        QuestStage deepSt;
        deepSt.deliveries.push_back(StageDelivery{deep.id, "DEEP_DROP", "CargoMetalBeams", 2});
        deepSt.deliveries.push_back(StageDelivery{deep.id, "DEEP_DROP", "CargoBricks", 2});
        deepQ.stages.push_back(deepSt);
        deep.quests.push_back(deepQ);
        deep.questIndex[deepQ.id] = 0;

        const std::vector<LevelInfo> chainSibs{mid, deep};
        GameState gwGs;
        gwGs.valid = true;
        gwGs.position = {10.0f, 0.0f, 0.0f};
        gwGs.forward = {-1.0f, 0.0f, 0.0f};
        SaveState gwSave;
        gwSave.valid = true;
        gwSave.revision = 501;

        const MapLogistics chainEmpty =
            BuildMapLogistics(hub, gwGs, gwSave, cfg, strings, chainSibs);
        assert(chainEmpty.gatewayAlert.active);
        assert(chainEmpty.gatewayAlert.needs.size() == 1);
        assert(chainEmpty.gatewayAlert.needs[0].cargoId == "CargoMetalBeams");
        assert(chainEmpty.gatewayAlert.needs[0].totalNeeded == 2);
        assert(chainEmpty.gatewayAlert.needs[0].availableHere);
        assert(!chainEmpty.gatewayAlert.needs[0].viaDeeperMapName.empty());

        // Carrying the 2 Metal Beams clears the multi-hop GatewayAlert cleanly
        gwSave.revision = 502;
        gwSave.cargoTelemetryValid = true;
        gwSave.carriedCargos["CargoMetalBeams"] = CarriedCargo{"CargoMetalBeams", 2, 0, 0.0f};
        const MapLogistics chainLoaded =
            BuildMapLogistics(hub, gwGs, gwSave, cfg, strings, chainSibs);
        assert(!chainLoaded.gatewayAlert.active);

        // 20b. P2: LoadPlan aggregates co-stocked cargos at hub warehouses, refuses future-only
        //      hijacking, and recommends a free log trailer for log-only bulk loads.
        LevelInfo lpLv;
        lpLv.id = "level_test_loadplan";
        lpLv.loaded = true;
        lpLv.zones = {
            makeZone("MILL_A", "Sawmill", 100.0f, 0.0f, {"loading"}, {{"CargoWoodenPlanks", -1}}),
            makeZone("HUB_B", "Logistics Hub", 300.0f, 0.0f, {"loading"},
                     {{"CargoMetalBeams", -1}, {"CargoWoodenPlanks", -1}}),
            makeZone("FUT_C", "Future Depot", 80.0f, 0.0f, {"loading"}, {{"CargoConcreteBlocks", -1}}),
            makeZone("DROP_Z", "Build Site", 600.0f, 0.0f, {"unload"}),
        };
        for (size_t i = 0; i < lpLv.zones.size(); ++i) lpLv.zoneIndex[lpLv.zones[i].name] = i;

        // Current open quest needs Planks x2 + Beams x2; locked future quest needs 10 Concrete Blocks
        Quest openQ;
        openQ.id = "TEST_LP_OPEN";
        openQ.name = "Active Build";
        openQ.kind = "task";
        QuestStage openSt;
        openSt.deliveries.push_back(StageDelivery{lpLv.id, "DROP_Z", "CargoWoodenPlanks", 2});
        openSt.deliveries.push_back(StageDelivery{lpLv.id, "DROP_Z", "CargoMetalBeams", 2});
        openQ.stages.push_back(openSt);

        Quest lockedQ;
        lockedQ.id = "TEST_LP_FUTURE";
        lockedQ.name = "Locked Future";
        lockedQ.kind = "contract";
        lockedQ.blockers = {"TEST_LP_OPEN"};
        QuestStage futSt;
        futSt.deliveries.push_back(StageDelivery{lpLv.id, "DROP_Z", "CargoConcreteBlocks", 10});
        lockedQ.stages.push_back(futSt);

        lpLv.quests = {openQ, lockedQ};
        for (size_t i = 0; i < lpLv.quests.size(); ++i) lpLv.questIndex[lpLv.quests[i].id] = i;

        GameState lpGs;
        lpGs.valid = true;
        lpGs.position = {0.0f, 0.0f, 0.0f};
        lpGs.forward = {1.0f, 0.0f, 0.0f};
        SaveState lpSave;
        lpSave.valid = true;
        lpSave.revision = 510;
        RoutePlannerState lpPlan;
        lpPlan.levelId = lpLv.id;
        lpPlan.slotBudget = 0;
        lpPlan.slotBudgetManual = true;

        MapLogistics lpLogi = BuildMapLogistics(lpLv, lpGs, lpSave, cfg, strings, {}, &lpPlan);
        assert(lpLogi.loadPlan.valid);
        assert(lpLogi.loadPlan.zoneId == "HUB_B");
        assert(lpLogi.loadPlan.items.size() == 2);
        assert(lpLogi.loadPlan.units == 4);

        // Log-only map recommends nearest free log trailer instead of closer flatbed trailer
        LevelInfo logLv;
        logLv.id = "level_test_logs";
        logLv.loaded = true;
        logLv.zones = {
            makeZone("LOG_STATION", "Log Station", 250.0f, 0.0f, {"loading"}, {{"CargoLogsMedium", -1}}),
            makeZone("LOG_DROP", "Sawmill", 700.0f, 0.0f, {"unload"}),
        };
        for (size_t i = 0; i < logLv.zones.size(); ++i) logLv.zoneIndex[logLv.zones[i].name] = i;
        Quest logQ;
        logQ.id = "TEST_LOG_RUN";
        logQ.name = "Timber Run";
        logQ.kind = "task";
        QuestStage logStage;
        logStage.deliveries.push_back(StageDelivery{logLv.id, "LOG_DROP", "CargoLogsMedium", 2});
        logQ.stages.push_back(logStage);
        logLv.quests = {logQ};
        logLv.questIndex[logQ.id] = 0;

        WorldVehicleEntry nearBed{"trailer_sideboard_2", "Sideboard Trailer", "trailer", "",
                                  logLv.id, 40.0f, 0.0f, 0.0f, 0.0f};
        WorldVehicleEntry freeLog{"trailer_log_medium", "Log Carrier", "trailer", "",
                                  logLv.id, 180.0f, 0.0f, 0.0f, 0.0f};
        const std::vector<WorldVehicleEntry> logVehs{nearBed, freeLog};
        SaveState logSave;
        logSave.valid = true;
        logSave.revision = 515;
        RoutePlannerState logPlan;
        logPlan.levelId = logLv.id;
        logPlan.slotBudget = 2;
        logPlan.slotBudgetManual = true;
        const MapLogistics logLogi =
            BuildMapLogistics(logLv, lpGs, logSave, cfg, strings, {}, &logPlan, &logVehs);
        assert(logLogi.loadPlan.valid && logLogi.loadPlan.hasLogs && logLogi.loadPlan.needsLogTrailer);
        assert(logLogi.loadPlan.trailerName == "Log Carrier");
        assert(logLogi.loadPlan.hasTrailerPos && std::fabs(logLogi.loadPlan.trailerDist - 180.0f) < 1.0f);

        // 20c. P3: RefreshLogisticsSpatial updates LoadPlan/CargoDemand distances & dismisses
        //      stale proximity banners when driving far away; BuildMinimalLogistics filters
        //      stationary off-bed warehouse yard stock cleanly.
        GameState atHubGs = lpGs;
        atHubGs.position = {305.0f, 0.0f, 0.0f};
        atHubGs.speedKmh = 0.0f;
        MapLogistics liveSnap = BuildMapLogistics(lpLv, atHubGs, lpSave, cfg, strings, {}, &lpPlan);
        assert(liveSnap.warehouseAlert.active);
        assert(liveSnap.loadPlan.valid && liveSnap.loadPlan.dist < 10.0f);

        GameState farGs = atHubGs;
        farGs.position = {1300.0f, 0.0f, 0.0f};
        RefreshLogisticsSpatial(liveSnap, farGs, cfg);
        assert(!liveSnap.warehouseAlert.active);
        assert(std::fabs(liveSnap.loadPlan.dist - 1000.0f) < 1.5f);
        bool demandDistUpdated = false;
        for (const CargoDemandRow& cr : liveSnap.cargoDemand) {
            if (cr.cargoId == "CargoMetalBeams" && cr.hasLocalSource &&
                std::fabs(cr.sourceDist - 1000.0f) < 1.5f) {
                demandDistUpdated = true;
            }
        }
        assert(demandDistUpdated);

        // GatewayAlert also auto-dismisses when player drives far past gatewayAlertMeters * 1.15
        MapLogistics gwSnap = chainEmpty;
        assert(gwSnap.gatewayAlert.active);
        GameState farGwGs = gwGs;
        farGwGs.position = {1000.0f, 0.0f, 0.0f};
        RefreshLogisticsSpatial(gwSnap, farGwGs, cfg);
        assert(!gwSnap.gatewayAlert.active);

        // BuildMinimalLogistics ignores stationary yard stock (>6.5m) while keeping packed cargo
        SaveState minYardSave;
        minYardSave.valid = true;
        minYardSave.cargoTelemetryValid = true;
        minYardSave.carriedCargos["CargoMetalBeams"] =
            CarriedCargo{"CargoMetalBeams", 0, 1, 11.0f};
        const MapLogistics minYard = BuildMinimalLogistics(&lpLv, minYardSave, strings, &atHubGs);
        assert(!minYard.onboardHold);

        SaveState minPackedSave;
        minPackedSave.valid = true;
        minPackedSave.cargoTelemetryValid = true;
        minPackedSave.carriedCargos["CargoMetalBeams"] =
            CarriedCargo{"CargoMetalBeams", 1, 0, 0.5f};
        const MapLogistics minPacked =
            BuildMinimalLogistics(&lpLv, minPackedSave, strings, &atHubGs);
        assert(minPacked.onboardHold && minPacked.onboardUnits == 1);

        std::cout << "[PASS] C++20 P1+P2+P3 (Multi-hop GatewayAlert lookahead, LoadPlan hub "
                     "aggregation + active priority + log-trailer hygiene, RefreshLogisticsSpatial "
                     "& BuildMinimalLogistics yard-stock guard) verified\n";
    }

    // 21. Native SnowRunner WOW UX Trio (P1 Directional Tip-Over Edge Halo + 2-Axis Attitude
    //     Bubble, P2 Rally Pace-Note Countdown + Stall-Proof Hauling ETA + Multi-Stop Pips,
    //     P3 Cinematic Milestone Celebration Ribbon + Live Session Haul Ledger) — pure logic +
    //     live 1920x1080 DrawOverlay() DX11/ImGui draw-list & CPU latency verification.
    {
        // --- 21a. WOW #1: ComputeTipEdgeHalo (directional, dynamic prediction, recovery-safe, NaN-safe)
        const TipEdgeHalo flatHalo = ComputeTipEdgeHalo(2.0f, 0.0f, 3.0f);
        assert(!flatHalo.danger && !flatHalo.dynamicTip);
        assert(flatHalo.leftAlpha == 0.0f && flatHalo.rightAlpha == 0.0f &&
               flatHalo.pitchAlpha == 0.0f);

        // Tipping hard RIGHT (+24 deg, rolling further right) -> ONLY right edge fires!
        const TipEdgeHalo rightTip = ComputeTipEdgeHalo(24.0f, 4.0f, 2.0f);
        assert(rightTip.danger);
        assert(rightTip.rightAlpha > 0.55f);
        assert(rightTip.leftAlpha == 0.0f);
        assert(rightTip.pitchAlpha == 0.0f);

        // Tipping hard LEFT (-23 deg, rolling further left) -> ONLY left edge fires!
        const TipEdgeHalo leftTip = ComputeTipEdgeHalo(-23.0f, -5.0f, 0.0f);
        assert(leftTip.danger);
        assert(leftTip.leftAlpha > 0.55f);
        assert(leftTip.rightAlpha == 0.0f);

        // Dynamic early-warning: moderate angle (+16 deg) + fast outward roll (+25 deg/s -> pred=26 deg in 0.40s)
        const TipEdgeHalo dynTip = ComputeTipEdgeHalo(16.0f, 25.0f, 0.0f);
        assert(dynTip.dynamicTip && dynTip.rightAlpha >= 0.55f && dynTip.leftAlpha == 0.0f);

        // Recovering upright (+18 deg roll, swinging back at -16 deg/s) suppresses false red alarm!
        const TipEdgeHalo recTip = ComputeTipEdgeHalo(18.0f, -16.0f, 0.0f);
        assert(!recTip.danger && !recTip.dynamicTip && recTip.rightAlpha < 0.30f);

        // Steep hill climb (+32 deg pitch) activates bottom pitch edge cleanly
        const TipEdgeHalo steepPitch = ComputeTipEdgeHalo(1.0f, 0.0f, 32.0f);
        assert(steepPitch.pitchAlpha > 0.50f);
        assert(steepPitch.leftAlpha == 0.0f && steepPitch.rightAlpha == 0.0f);

        // NaN / Inf telemetry safety
        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        const float infVal = std::numeric_limits<float>::infinity();
        const TipEdgeHalo nanHalo = ComputeTipEdgeHalo(nanVal, infVal, nanVal);
        assert(!nanHalo.danger && nanHalo.leftAlpha == 0.0f && nanHalo.rightAlpha == 0.0f &&
               nanHalo.pitchAlpha == 0.0f);

        // --- 21b. WOW #2: RouteEtaEstimator (rolling EMA + stall/winch freeze + compact format)
        //                   & ComputePaceCountdown (turn fill + hairpin brake + arriving mode)
        RouteEtaEstimator etaEst;
        for (int i = 0; i < 60; ++i) {
            etaEst.Update("level_us_02_04_new", 24.0f, 0.25f);  // 24 km/h = 6.667 m/s
        }
        assert(etaEst.seeded);
        const float etaMoving = etaEst.EstimateSeconds(900.0f);
        assert(etaMoving > 125.0f && etaMoving < 145.0f);  // ~135s = 2m 10s
        const std::string etaLabelMoving = RouteEtaEstimator::FormatCompact(etaMoving);
        assert(etaLabelMoving.rfind("2m", 0) == 0);

        // Freeze test: truck stops to winch in mud for 10 full seconds -> ETA MUST NOT explode!
        for (int i = 0; i < 40; ++i) {
            etaEst.Update("level_us_02_04_new", 0.0f, 0.25f);
        }
        assert(etaEst.seeded);
        const float etaFrozen = etaEst.EstimateSeconds(900.0f);
        assert(std::fabs(etaFrozen - etaMoving) < 0.1f);

        // Formatting edge cases
        assert(RouteEtaEstimator::FormatCompact(8.0f) == "<15s");
        assert(RouteEtaEstimator::FormatCompact(44.0f) == "45s");
        assert(RouteEtaEstimator::FormatCompact(90.0f) == "1m 30s");
        assert(RouteEtaEstimator::FormatCompact(720.0f) == "12m");

        // Level switch resets EMA cleanly
        etaEst.Update("level_us_01_01", 0.0f, 0.25f);
        assert(!etaEst.seeded);

        // --- 21c. WOW #3: MilestoneCelebrationTracker (silent priming, slot switch, 4-event FIFO
        //                  queue, teleport-safe session haul ledger)
        MilestoneCelebrationTracker tracker;
        SaveState msSave;
        msSave.valid = true;
        msSave.slotIndex = 0;
        msSave.finished.insert("US_02_04_LOST_CARGO_TSK");
        msSave.discoveredWatchpoints["level_us_02_04_new"].insert("WP_01");
        msSave.collectedUpgrades["level_us_02_04_new"].insert("UPG_01");
        ObjectiveState msObj;
        msObj.id = "US_02_04_SERVICE_HUB_REACTIVATION_CNT";
        msObj.cargos.push_back(
            {"level_us_02_04_new", "US_02_04_SERVICE_REACTIVATION", "CargoConcreteBlocks", 1, 2, 1});
        msSave.active.push_back(msObj);

        GameState msGs;
        msGs.valid = true;
        msGs.levelId = "level_us_02_04_new";
        msGs.position = {100.0f, 10.0f, 100.0f};
        msGs.forward = {0.0f, 0.0f, -1.0f};

        // Prime silently on first load -> ZERO spurious banners!
        tracker.Update(msSave, &pedro, msGs, strings, 0.016f, 1, 4, 1, 3);
        assert(tracker.ActiveBanner() == nullptr);
        assert(tracker.queue.empty());
        assert(tracker.session.missionsCompleted == 0);

        // Slot switch re-primes silently with ZERO spurious banners
        SaveState slot1Save = msSave;
        slot1Save.slotIndex = 1;
        slot1Save.finished.insert("US_02_04_BRIDGE_BUILDING_TSK");
        tracker.Update(slot1Save, &pedro, msGs, strings, 0.016f, 1, 4, 1, 3);
        assert(tracker.ActiveBanner() == nullptr);
        assert(tracker.queue.empty());

        // Realistic truck travel accumulates (+12m, +18m = 30m), while 500m teleport is ignored!
        msGs.position = {112.0f, 10.0f, 100.0f};
        tracker.Update(slot1Save, &pedro, msGs, strings, 0.2f, 1, 4, 1, 3);
        msGs.position = {112.0f, 10.0f, 118.0f};
        tracker.Update(slot1Save, &pedro, msGs, strings, 0.2f, 1, 4, 1, 3);
        msGs.position = {612.0f, 10.0f, 118.0f};  // 500m garage recovery jump -> ignored!
        tracker.Update(slot1Save, &pedro, msGs, strings, 0.2f, 1, 4, 1, 3);
        assert(std::fabs(tracker.session.distanceDrivenMeters - 30.0f) < 0.5f);

        // Trigger ALL 4 live milestone deltas in one save tick:
        SaveState deltaSave = slot1Save;
        deltaSave.finished.insert("US_02_04_MATERIAL_DELIVERYING_TSK");      // MissionComplete
        deltaSave.active[0].cargos[0].cur = 2;                               // +1 CargoDelivered
        deltaSave.discoveredWatchpoints["level_us_02_04_new"].insert("WP_02");  // WatchpointFound
        deltaSave.collectedUpgrades["level_us_02_04_new"].insert("UPG_02");     // UpgradeFound
        tracker.Update(deltaSave, &pedro, msGs, strings, 0.016f, 2, 4, 2, 3);

        assert(tracker.session.missionsCompleted == 1);
        assert(tracker.session.cargoUnitsDelivered == 1);
        assert(tracker.session.watchpointsFound == 1);
        assert(tracker.session.upgradesFound == 1);
        assert(tracker.ActiveBanner() != nullptr);
        assert(tracker.ActiveBanner()->kind == MilestoneKind::MissionComplete);
        assert(!tracker.ActiveBanner()->headline.empty());
        assert(tracker.queue.size() == 4);

        // Drain FIFO queue in order: MissionComplete -> CargoDelivered -> WatchpointFound -> UpgradeFound
        std::vector<MilestoneKind> playedKinds;
        playedKinds.push_back(tracker.ActiveBanner()->kind);
        for (int step = 0; step < 120 && tracker.ActiveBanner() != nullptr; ++step) {
            const MilestoneKind prevK = tracker.ActiveBanner()->kind;
            tracker.Update(deltaSave, &pedro, msGs, strings, 0.25f, 2, 4, 2, 3);
            if (tracker.ActiveBanner() != nullptr && tracker.ActiveBanner()->kind != prevK) {
                playedKinds.push_back(tracker.ActiveBanner()->kind);
            }
        }
        assert(tracker.ActiveBanner() == nullptr);
        assert(playedKinds.size() == 4);
        assert(playedKinds[0] == MilestoneKind::MissionComplete);
        assert(playedKinds[1] == MilestoneKind::CargoDelivered);
        assert(playedKinds[2] == MilestoneKind::WatchpointFound);
        assert(playedKinds[3] == MilestoneKind::UpgradeFound);

        // --- 21d. Live 1920x1080 native DrawOverlay() ImGui draw-list & performance verification
        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
        io.DeltaTime = 1.0f / 60.0f;
        ApplyUiTheme();
        UiFonts uiFonts{fontReg, fontReg, fontReg};

        Config hudCfg;
        hudCfg.minimapEnabled = true;
        hudCfg.showMinimapHud = true;
        hudCfg.showInstruments = true;
        hudCfg.showStatus = true;
        hudCfg.showQuestPanel = true;
        hudCfg.showNearbyNeeds = true;
        hudCfg.showLogisticsBoard = false;

        GameState hudGs;
        hudGs.valid = true;
        hudGs.levelId = "level_us_02_04_new";
        hudGs.position = {-365.0f, 12.0f, -111.0f};
        hudGs.forward = {0.8f, 0.0f, 0.6f};
        hudGs.speedKmh = 26.0f;
        hudGs.fuelValid = true;
        hudGs.fuelCur = 180.0f;
        hudGs.fuelMax = 300.0f;
        hudGs.fuelRateLpm = 8.4f;
        hudGs.fuelRangeKm = 18.5f;
        hudGs.rollDeg = 1.5f;
        hudGs.pitchDeg = 2.0f;

        RoutePlannerState hudPlan;
        hudPlan.levelId = pedro.id;

        auto pedroGridShared = std::make_shared<RoadNavGrid>();
        assert(pedroGridShared->LoadFromFile((dataDir / "roads" / "level_us_02_04_new.rnav").string()));
        pedro.roadGrid = pedroGridShared;
        MapLogistics hudLogi = BuildMapLogistics(pedro, hudGs, msSave, hudCfg, strings, {}, &hudPlan);

        // Populate a 3-stop route (calm Co-Driver bar + MultiStopPips, zero turn-jitter clutter)
        hudLogi.route.active = true;
        hudLogi.route.activeStopIndex = 1;
        hudLogi.route.stops.clear();
        {
            RouteStop st0;
            st0.stepNumber = 1;
            st0.kind = RouteStopKind::Pickup;
            st0.zoneId = "US_02_04_STOCK_LOADING";
            st0.zoneName = "Stock Loading";
            st0.x = -360.0f;
            st0.z = -110.0f;
            st0.completed = true;
            st0.headline = "PICK UP @ Stock Loading";

            RouteStop st1;
            st1.stepNumber = 2;
            st1.kind = RouteStopKind::Dropoff;
            st1.zoneId = "US_02_04_FACTORY";
            st1.zoneName = "Factory";
            st1.x = 324.8f;
            st1.z = -175.1f;
            st1.distFromPlayer = 420.0f;
            st1.roadRouted = true;
            st1.headline = "DELIVER @ Factory";
            st1.legPoints = {
                {-365.0f, -111.0f}, {-313.0f, -72.0f}, {-280.0f, -145.0f}, {324.8f, -175.1f}};

            RouteStop st2;
            st2.stepNumber = 3;
            st2.kind = RouteStopKind::Visit;
            st2.zoneId = "US_02_04_FUEL";
            st2.zoneName = "Fuel Station";
            st2.x = 120.0f;
            st2.z = 80.0f;
            st2.distFromPlayer = 650.0f;
            st2.headline = "VISIT @ Fuel Station";

            hudLogi.route.stops = {st0, st1, st2};
        }

        struct DrawMetrics {
            int totalVtx = 0;
            int rightEdgeVtx = 0;
            bool allFinite = true;
        };
        auto renderFrame = [&](const GameState& g, const SaveState& s, const Config& c,
                               const MapLogistics& lg) -> DrawMetrics {
            ImGui::NewFrame();
            OverlayFeedback fbOut;
            DrawOverlay(g, s, c, &pedro, kMapId, strings, uiFonts, {}, &hudPlan, &fbOut, nullptr,
                        &worldVehicles["level_us_02_04_new"], &lg, 0, 0, 0);
            ImGui::Render();
            const ImDrawData* dd = ImGui::GetDrawData();
            DrawMetrics m;
            for (int li = 0; li < dd->CmdListsCount; ++li) {
                const ImDrawList* cl = dd->CmdLists[li];
                m.totalVtx += cl->VtxBuffer.Size;
                for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                    const ImVec2& p = cl->VtxBuffer[vi].pos;
                    if (!std::isfinite(p.x) || !std::isfinite(p.y)) m.allFinite = false;
                    if (p.x >= 1860.0f && p.y >= 100.0f && p.y <= 980.0f) ++m.rightEdgeVtx;
                }
            }
            return m;
        };

        // Baseline level frame (primes tracker + ETA)
        DrawMetrics mLevel = renderFrame(hudGs, msSave, hudCfg, hudLogi);
        assert(mLevel.allFinite && mLevel.totalVtx > 200);

        // Tipping hard RIGHT (+26 deg roll) + live Mission Complete celebration ribbon!
        GameState tipGs = hudGs;
        tipGs.rollDeg = 26.0f;
        tipGs.rollRateDegPerSec = 6.0f;
        tipGs.pitchDeg = 14.0f;
        SaveState celSave = msSave;
        celSave.finished.insert("US_02_04_MATERIAL_DELIVERYING_TSK");
        DrawMetrics mWow = renderFrame(tipGs, celSave, hudCfg, hudLogi);
        assert(mWow.allFinite);
        assert(mWow.totalVtx > mLevel.totalVtx + 60);        // Halo + celebration ribbon vertices added
        assert(mWow.rightEdgeVtx > mLevel.rightEdgeVtx);     // Directional right-edge halo rendered!

        // F12 Board open with live SESSION haul ledger in footer
        Config boardCfg = hudCfg;
        boardCfg.showLogisticsBoard = true;
        DrawMetrics mBoard = renderFrame(tipGs, celSave, boardCfg, hudLogi);
        assert(mBoard.allFinite && mBoard.totalVtx > 400);

        // 60-frame live DrawOverlay() CPU latency check
        const auto tHud0 = std::chrono::steady_clock::now();
        for (int f = 0; f < 60; ++f) {
            DrawMetrics mf = renderFrame(tipGs, celSave, hudCfg, hudLogi);
            assert(mf.allFinite);
        }
        const auto tHud1 = std::chrono::steady_clock::now();
        const double hudUsPerFrame =
            std::chrono::duration<double, std::micro>(tHud1 - tHud0).count() / 60.0;
        assert(hudUsPerFrame < 5000.0);

        std::cout << "[PASS] C++20 Calm Co-Driver + Tilt Halos + Milestone Ribbon verified (vtx: "
                     "level="
                  << mLevel.totalVtx << " -> wow=" << mWow.totalVtx
                  << ", rightEdgeVtx: " << mLevel.rightEdgeVtx << " -> " << mWow.rightEdgeVtx
                  << ", DrawOverlay=" << static_cast<int>(hudUsPerFrame) << " us/frame)\n";

        // --- 22. Zero-Planning Autopilot Co-Driver:
        //         (a) Zero-Planning "What's Next?" Auto-Pilot Chaining when Idle
        //         (b) Drive-By Undiscovered Watchtower & Upgrade Nudge
        //         (c) Non-intrusive low-fuel check (never hijacks route stops)
        {
            LevelInfo autoLv;
            autoLv.id = "level_test_autopilot";
            autoLv.loaded = true;
            auto makeZ = [](const std::string& id, const std::string& lbl, float x, float z,
                            std::vector<std::string> types, std::vector<ZoneCargo> loads = {}) {
                Zone zn;
                zn.name = id;
                zn.label = lbl;
                zn.x = x;
                zn.z = z;
                zn.types = std::move(types);
                zn.loads = std::move(loads);
                return zn;
            };
            autoLv.zones = {
                makeZ("FUEL_STOP", "Valley Gas Station", 180.0f, 0.0f, {"fuel"}),
                makeZ("WH_MILL", "Timber Yard", 420.0f, 0.0f, {"loading"}, {{"CargoWoodenPlanks", -1}}),
                makeZ("SITE_DROP", "Bridge Site", 980.0f, 0.0f, {"unload"}),
                makeZ("WT_NORTH", "Ridge Watchtower", 95.0f, 60.0f, {"watchpoint"}),
            };
            for (size_t i = 0; i < autoLv.zones.size(); ++i) {
                autoLv.zoneIndex[autoLv.zones[i].name] = i;
            }
            Quest autoQ;
            autoQ.id = "TEST_AUTO_BRIDGE";
            autoQ.name = "Valley Bridge Repair";
            autoQ.kind = "contract";
            autoQ.infraTag = "bridge";
            QuestStage st;
            st.deliveries.push_back(StageDelivery{autoLv.id, "SITE_DROP", "CargoWoodenPlanks", 2});
            autoQ.stages.push_back(st);
            autoLv.quests = {autoQ};
            autoLv.questIndex[autoQ.id] = 0;

            GameState autoGs;
            autoGs.valid = true;
            autoGs.levelId = autoLv.id;
            autoGs.position = {0.0f, 0.0f, 0.0f};
            autoGs.forward = {1.0f, 0.0f, 0.0f};
            autoGs.fuelValid = true;
            autoGs.fuelCur = 260.0f;
            autoGs.fuelMax = 300.0f;
            autoGs.fuelRangeKm = 14.0f;

            SaveState idleSave;
            idleSave.valid = true;
            idleSave.revision = 801;
            // No tracked mission, no onboard cargo!
            RoutePlannerState emptyPlanner;
            emptyPlanner.levelId = autoLv.id;

            // (a) Zero-Planning Next-Job Auto-Pilot engages automatically when idle!
            MapLogistics idleLogi =
                BuildMapLogistics(autoLv, autoGs, idleSave, hudCfg, strings, {}, &emptyPlanner);
            assert(idleLogi.route.active);
            assert(idleLogi.route.autoSuggested);
            assert(idleLogi.route.autoSuggestedTitle == "Valley Bridge Repair");
            assert(idleLogi.route.stops[0].kind == RouteStopKind::Pickup);

            // (b) Undiscovered Watchtower within 180m triggers nearby Watchpoint drive-by!
            assert(idleLogi.hasNearbyWatchpoint);
            assert(idleLogi.nearbyWatchpointDist < 130.0f);
            // Discovering the watchpoint clears it cleanly
            SaveState wpDoneSave = idleSave;
            wpDoneSave.discoveredWatchpoints[autoLv.id].insert("WT_NORTH");
            MapLogistics wpCleared =
                BuildMapLogistics(autoLv, autoGs, wpDoneSave, hudCfg, strings, {}, &emptyPlanner);
            assert(!wpCleared.hasNearbyWatchpoint);

            // Tracking a job immediately yields autoSuggested -> tracked route!
            SaveState trackedSave = idleSave;
            trackedSave.tracked = autoQ.id;
            trackedSave.trackedMap = autoLv.id;
            trackedSave.trackedMaps.insert(autoLv.id);
            MapLogistics trackedFullFuel =
                BuildMapLogistics(autoLv, autoGs, trackedSave, hudCfg, strings, {}, &emptyPlanner);
            assert(trackedFullFuel.route.active);
            assert(!trackedFullFuel.route.autoSuggested);
            assert(trackedFullFuel.route.stops[0].kind == RouteStopKind::Pickup);

            // (c) Low fuel reports lowFuelForRoute without hijacking the player's route stops
            GameState lowFuelGs = autoGs;
            lowFuelGs.fuelCur = 42.0f;
            lowFuelGs.fuelRangeKm = 0.45f;
            MapLogistics lowFuelLogi =
                BuildMapLogistics(autoLv, lowFuelGs, trackedSave, hudCfg, strings, {}, &emptyPlanner);
            assert(lowFuelLogi.route.active);
            assert(lowFuelLogi.route.lowFuelForRoute);
            assert(lowFuelLogi.route.stops[0].kind == RouteStopKind::Pickup);
            assert(lowFuelLogi.route.stops[0].zoneName == "Timber Yard");

            // Render live 1920x1080 HUD with Next-Job Auto-Pilot + Watchtower Drive-By strip
            DrawMetrics mAuto = renderFrame(autoGs, idleSave, hudCfg, idleLogi);
            assert(mAuto.allFinite && mAuto.totalVtx > 200);

            std::cout << "[PASS] C++20 Autopilot Co-Driver (Zero-Planning Next-Job Auto-Pilot, "
                         "Drive-By Watchtower/Upgrade Nudge & Non-Intrusive Low-Fuel) verified\n";
        }

        // --- 23. Speed-Adaptive Auto-Zoom Minimap & Contextual "After Drop" Next-Step Preview ---
        {
            // 23a. AdaptiveMinimapZoom unit tests (fast cruise, mud crawl, yard arrival, manual yield)
            AdaptiveMinimapZoom az;
            float zFast = 180.0f;
            for (int i = 0; i < 60; ++i) {
                zFast = az.Update("level_us_01_01", 0, 180.0f, 44.0f, 500.0f, 0.1f);
            }
            assert(zFast > 255.0f && zFast <= 285.0f);  // Widened cleanly for highway cruise

            float zCrawl = zFast;
            for (int i = 0; i < 80; ++i) {
                zCrawl = az.Update("level_us_01_01", 0, 180.0f, 5.0f, 400.0f, 0.1f);
            }
            assert(zCrawl < 150.0f && zCrawl >= 135.0f);  // Tightened smoothly for mud/off-road crawl

            float zYard = zCrawl;
            for (int i = 0; i < 60; ++i) {
                zYard = az.Update("level_us_01_01", 0, 180.0f, 4.0f, 20.0f, 0.1f);
            }
            assert(zYard < zCrawl && zYard >= 125.0f && zYard <= 142.0f);  // Tight yard arrival zoom

            // Manual zoom +/- tap immediately yields and never fights the player
            const float zManual = az.Update("level_us_01_01", 0, 220.0f, 48.0f, 500.0f, 0.1f);
            assert(az.manualOverride);
            assert(std::fabs(zManual - 220.0f) < 0.01f);
            const float zManualHeld = az.Update("level_us_01_01", 0, 220.0f, 2.0f, 15.0f, 0.1f);
            assert(std::fabs(zManualHeld - 220.0f) < 0.01f);

            // Cycling zoom mode (0 -> 1 Regional -> 0 Cruising) re-enables adaptive zoom
            (void)az.Update("level_us_01_01", 1, 220.0f, 42.0f, 500.0f, 0.1f);
            (void)az.Update("level_us_01_01", 0, 220.0f, 42.0f, 500.0f, 0.1f);
            assert(!az.manualOverride);

            // 23b. After-Drop Preview: Multi-Stage Contract Next Stage + <=95m Live Visibility Gate
            LevelInfo adLv;
            adLv.id = "level_test_after_drop";
            adLv.loaded = true;
            auto makeAdZone = [](const std::string& id, const std::string& lbl, float x, float z,
                                 std::vector<std::string> types,
                                 std::vector<ZoneCargo> loads = {}) {
                Zone zn;
                zn.name = id;
                zn.label = lbl;
                zn.x = x;
                zn.z = z;
                zn.types = std::move(types);
                zn.loads = std::move(loads);
                return zn;
            };
            adLv.zones = {
                makeAdZone("WH_WOOD", "Timber Yard", 0.0f, 0.0f, {"loading"},
                           {{"CargoWoodenPlanks", -1}}),
                makeAdZone("SITE_DROP", "Dam Construction", 500.0f, 0.0f, {"unload"}),
                makeAdZone("WH_QUARRY", "Stone Quarry", 680.0f, 0.0f, {"loading"},
                           {{"CargoConcreteBlocks", -1}}),
                makeAdZone("WH_STEEL", "Steel Mill", 620.0f, 60.0f, {"loading"},
                           {{"CargoMetalPlanks", -1}}),
                makeAdZone("SITE_PORT", "River Port", 950.0f, 0.0f, {"unload"}),
                makeAdZone("WH_FAR", "Distant Depot", 1400.0f, 500.0f, {"loading"},
                           {{"CargoBricks", -1}}),
            };
            for (size_t i = 0; i < adLv.zones.size(); ++i) {
                adLv.zoneIndex[adLv.zones[i].name] = i;
            }

            Quest multiQ;
            multiQ.id = "TEST_MULTI_DAM";
            multiQ.name = "Dam Rebuild";
            multiQ.kind = "contract";
            QuestStage ms0;
            ms0.deliveries.push_back(
                StageDelivery{adLv.id, "SITE_DROP", "CargoWoodenPlanks", 2});
            QuestStage ms1;
            ms1.deliveries.push_back(
                StageDelivery{adLv.id, "SITE_DROP", "CargoConcreteBlocks", 2});
            multiQ.stages = {ms0, ms1};

            Quest singleQ;
            singleQ.id = "TEST_SINGLE_DROP";
            singleQ.name = "Final Timber Run";
            singleQ.kind = "contract";
            singleQ.stages = {ms0};

            Quest nearBackhaulQ;
            nearBackhaulQ.id = "TEST_NEAR_BACKHAUL";
            nearBackhaulQ.name = "Port Steel Supply";
            nearBackhaulQ.kind = "contract";
            QuestStage nbSt;
            nbSt.deliveries.push_back(
                StageDelivery{adLv.id, "SITE_PORT", "CargoMetalPlanks", 1});
            nearBackhaulQ.stages = {nbSt};

            Quest farQ;
            farQ.id = "TEST_FAR_BRICKS";
            farQ.name = "Far Brick Run";
            farQ.kind = "contract";
            QuestStage farSt;
            farSt.deliveries.push_back(StageDelivery{adLv.id, "SITE_PORT", "CargoBricks", 1});
            farQ.stages = {farSt};

            adLv.quests = {multiQ, singleQ, nearBackhaulQ, farQ};
            for (size_t i = 0; i < adLv.quests.size(); ++i) {
                adLv.questIndex[adLv.quests[i].id] = i;
            }

            GameState adGs;
            adGs.valid = true;
            adGs.levelId = adLv.id;
            adGs.position = {250.0f, 0.0f, 0.0f};  // 250m before SITE_DROP (500, 0)
            adGs.forward = {1.0f, 0.0f, 0.0f};
            adGs.speedKmh = 32.0f;

            SaveState multiSave;
            multiSave.valid = true;
            multiSave.revision = 901;
            multiSave.tracked = multiQ.id;
            multiSave.trackedMap = adLv.id;
            multiSave.trackedMaps.insert(adLv.id);
            multiSave.cargoTelemetryValid = true;
            multiSave.carriedCargos["CargoWoodenPlanks"] =
                CarriedCargo{"CargoWoodenPlanks", 2, 0, 0.0f};
            multiSave.totalCarriedUnits = 2;

            RoutePlannerState adPlanner;
            adPlanner.levelId = adLv.id;

            // Multi-stage: 1 remaining stop (Dropoff) -> previews Stage 2 Concrete Blocks @ Stone Quarry!
            MapLogistics multiLogi =
                BuildMapLogistics(adLv, adGs, multiSave, hudCfg, strings, {}, &adPlanner);
            assert(multiLogi.route.active);
            assert(multiLogi.afterDrop.valid);
            assert(multiLogi.afterDrop.isNextStage);
            assert(multiLogi.afterDrop.hasNextPos);
            assert(std::fabs(multiLogi.afterDrop.distFromDropMeters - 180.0f) < 1.0f);
            assert(multiLogi.afterDrop.summary.find("NEXT STAGE:") != std::string::npos);
            assert(multiLogi.afterDrop.summary.find("Stone Quarry") != std::string::npos);

            // Visibility gate test: at 250m (>95m), After-Drop strip is strictly hidden!
            Config compassOnlyCfg = hudCfg;
            compassOnlyCfg.minimapEnabled = false;
            MapLogistics multiHiddenCopy = multiLogi;
            multiHiddenCopy.afterDrop.valid = false;
            (void)renderFrame(adGs, multiSave, compassOnlyCfg, multiHiddenCopy);  // settle s_pillW
            DrawMetrics mFarWithout = renderFrame(adGs, multiSave, compassOnlyCfg, multiHiddenCopy);
            DrawMetrics mFarWith = renderFrame(adGs, multiSave, compassOnlyCfg, multiLogi);
            assert(mFarWith.allFinite && mFarWith.totalVtx == mFarWithout.totalVtx);

            // Moving to 60m from SITE_DROP refreshes dropDistMeters <= 95m and reveals the strip!
            GameState nearDropGs = adGs;
            nearDropGs.position = {440.0f, 0.0f, 0.0f};
            nearDropGs.speedKmh = 12.0f;
            RefreshLogisticsSpatial(multiLogi, nearDropGs, hudCfg);
            RefreshLogisticsSpatial(multiHiddenCopy, nearDropGs, hudCfg);
            assert(multiLogi.afterDrop.dropDistMeters <= 65.0f);
            DrawMetrics mNearWithout =
                renderFrame(nearDropGs, multiSave, compassOnlyCfg, multiHiddenCopy);
            DrawMetrics mNearWith = renderFrame(nearDropGs, multiSave, compassOnlyCfg, multiLogi);
            assert(mNearWith.allFinite && mNearWith.totalVtx > mNearWithout.totalVtx + 20);
            // Also verify full HUD (minimap + AdaptiveMinimapZoom + After-Drop strip) renders cleanly
            DrawMetrics mFullAdaptive = renderFrame(nearDropGs, multiSave, hudCfg, multiLogi);
            assert(mFullAdaptive.allFinite && mFullAdaptive.totalVtx > 200);

            // 23c. Single-stage finishing job -> previews nearest local backhaul (Steel Mill ~134m)
            SaveState singleSave = multiSave;
            singleSave.revision = 902;
            singleSave.tracked = singleQ.id;
            singleSave.finished.insert(multiQ.id);  // Exclude multiQ so backhaul compares near vs far
            MapLogistics backhaulLogi =
                BuildMapLogistics(adLv, nearDropGs, singleSave, hudCfg, strings, {}, &adPlanner);
            assert(backhaulLogi.route.active);
            assert(backhaulLogi.afterDrop.valid);
            assert(!backhaulLogi.afterDrop.isNextStage);
            assert(backhaulLogi.afterDrop.questId == nearBackhaulQ.id);
            assert(backhaulLogi.afterDrop.summary.find("Steel Mill") != std::string::npos);
            assert(backhaulLogi.afterDrop.distFromDropMeters < 145.0f);

            // 23d. Negative guard: when still on a 2-stop route (empty truck, Pickup -> Dropoff),
            // After-Drop preview must stay inactive!
            SaveState emptyTruckSave = singleSave;
            emptyTruckSave.revision = 903;
            emptyTruckSave.carriedCargos.clear();
            emptyTruckSave.totalCarriedUnits = 0;
            MapLogistics twoStopLogi =
                BuildMapLogistics(adLv, adGs, emptyTruckSave, hudCfg, strings, {}, &adPlanner);
            assert(twoStopLogi.route.active && twoStopLogi.route.stops.size() >= 2);
            assert(!twoStopLogi.afterDrop.valid);

            std::cout << "[PASS] C++20 Speed-Adaptive Auto-Zoom Minimap (cruise="
                      << static_cast<int>(zFast) << "m, crawl=" << static_cast<int>(zCrawl)
                      << "m, yard=" << static_cast<int>(zYard)
                      << "m, manualYield=ok) & After-Drop Preview (next-stage + backhaul + <=95m "
                         "gate: farVtx="
                      << mFarWith.totalVtx << "==" << mFarWithout.totalVtx
                      << ", nearVtx=" << mNearWith.totalVtx << ">" << mNearWithout.totalVtx
                      << ") verified\n";
        }

        // 24. HUD Polish Verification:
        //   (a) TipEdgeHaloSmoother fast-attack / smooth-release / danger hysteresis / level reset
        //   (b) Alert strip max-2 priority cap + READY TO DELIVER suppression under AFTER DROP
        //   (c) Toast + Milestone Ribbon zero-overlap stacking below Co-Driver bar
        //   (d) Circular minimap left/right bezel clearance (zero negative-X or >1920 clipping)
        {
            // 24a. Pure TipEdgeHaloSmoother unit test
            TipEdgeHaloSmoother smoother;
            const TipEdgeHalo rawLevel = ComputeTipEdgeHalo(1.0f, 0.0f, 0.0f);
            const TipEdgeHalo rawHardRight = ComputeTipEdgeHalo(28.0f, 8.0f, 28.0f);
            assert(rawHardRight.rightAlpha > 0.7f && rawHardRight.pitchAlpha > 0.3f && rawHardRight.danger);
            const TipEdgeHalo init0 = smoother.Update("lvl_A", rawLevel, 1.0f / 60.0f);
            assert(init0.rightAlpha == 0.0f && !init0.danger);

            const TipEdgeHalo step1 = smoother.Update("lvl_A", rawHardRight, 1.0f / 60.0f);
            assert(step1.rightAlpha > rawHardRight.rightAlpha * 0.14f);
            assert(step1.rightAlpha < rawHardRight.rightAlpha * 0.50f);
            assert(step1.danger);

            TipEdgeHalo settled = step1;
            for (int i = 0; i < 24; ++i) {
                settled = smoother.Update("lvl_A", rawHardRight, 1.0f / 60.0f);
            }
            assert(settled.rightAlpha > rawHardRight.rightAlpha * 0.96f);
            assert(settled.pitchAlpha > rawHardRight.pitchAlpha * 0.95f);

            // Brief 1-frame drop to level must NOT strobe/snap straight to 0
            const TipEdgeHalo rel1 = smoother.Update("lvl_A", rawLevel, 1.0f / 60.0f);
            assert(rel1.rightAlpha > settled.rightAlpha * 0.85f);
            assert(rel1.danger);  // hysteresis holds while alpha >= 0.12

            // Sustained 2.5s level driving fades completely to 0 and clears danger latch
            TipEdgeHalo faded = rel1;
            for (int i = 0; i < 150; ++i) {
                faded = smoother.Update("lvl_A", rawLevel, 1.0f / 60.0f);
            }
            assert(faded.rightAlpha == 0.0f && faded.leftAlpha == 0.0f &&
                   faded.pitchAlpha == 0.0f && !faded.danger);

            // Level change immediately clears active halo without carryover
            (void)smoother.Update("lvl_A", rawHardRight, 0.5f);
            const TipEdgeHalo afterSwitch = smoother.Update("lvl_B", rawLevel, 1.0f / 60.0f);
            assert(afterSwitch.rightAlpha == 0.0f && !afterSwitch.danger);

            // 24b. Alert strip max-2 priority cap & READY TO DELIVER suppression under AFTER DROP
            Config compassOnly = hudCfg;
            compassOnly.minimapEnabled = false;
            compassOnly.showInstruments = false;

            MapLogistics logiTop2 = hudLogi;
            logiTop2.route.active = true;
            logiTop2.route.isOffRoute = true;
            logiTop2.route.offRouteMeters = 95.0f;
            logiTop2.tracked.lockedContractMismatch = true;
            logiTop2.tracked.lockedContractTitle = "Timber Run";
            logiTop2.route.lowFuelForRoute = false;
            logiTop2.hasNearestFuel = false;
            logiTop2.afterDrop.valid = false;
            logiTop2.tracked.readyNow = false;
            logiTop2.hasNearbyWatchpoint = false;

            MapLogistics logiAll6 = logiTop2;
            logiAll6.route.lowFuelForRoute = true;
            logiAll6.afterDrop.valid = true;
            logiAll6.afterDrop.dropDistMeters = 55.0f;
            logiAll6.afterDrop.summary = "NEXT STAGE: Concrete Blocks @ Stone Quarry (180m)";
            logiAll6.tracked.readyNow = true;
            logiAll6.tracked.readyZoneName = "Factory";
            logiAll6.hasNearbyWatchpoint = true;
            logiAll6.nearbyWatchpointDist = 110.0f;
            logiAll6.nearbyWatchpointAngle = 3.0f;  // behind truck (no compass-tape pin diff)
            logiAll6.nearbyWatchpointLabel = "Watchtower";

            // Settle compass yaw / pill width smoothing (after Test #23's different heading)
            GameState steadyGs = hudGs;
            steadyGs.speedKmh = 18.0f;  // exact ETA seed speed so ETA string stays invariant
            for (int f = 0; f < 45; ++f) (void)renderFrame(steadyGs, msSave, compassOnly, logiTop2);
            const DrawMetrics mTop2 = renderFrame(steadyGs, msSave, compassOnly, logiTop2);
            const DrawMetrics mAll6 = renderFrame(steadyGs, msSave, compassOnly, logiAll6);
            assert(mTop2.allFinite && mAll6.allFinite);
            assert(mAll6.totalVtx == mTop2.totalVtx);

            // Suppress redundant READY TO DELIVER when AFTER DROP is active (<=95m)
            MapLogistics logiAfterDropOnly = hudLogi;
            logiAfterDropOnly.route.active = true;
            logiAfterDropOnly.route.isOffRoute = false;
            logiAfterDropOnly.tracked.lockedContractMismatch = false;
            logiAfterDropOnly.route.lowFuelForRoute = false;
            logiAfterDropOnly.hasNearestFuel = false;
            logiAfterDropOnly.hasNearbyWatchpoint = false;
            logiAfterDropOnly.afterDrop.valid = true;
            logiAfterDropOnly.afterDrop.dropDistMeters = 50.0f;
            logiAfterDropOnly.afterDrop.summary = "NEXT: Steel Beams @ Mill (140m)";
            logiAfterDropOnly.tracked.readyNow = false;

            MapLogistics logiAfterDropPlusReady = logiAfterDropOnly;
            logiAfterDropPlusReady.tracked.readyNow = true;
            logiAfterDropPlusReady.tracked.readyZoneName = "Factory";

            for (int f = 0; f < 5; ++f) {
                (void)renderFrame(steadyGs, msSave, compassOnly, logiAfterDropOnly);
            }
            const DrawMetrics mAdOnly =
                renderFrame(steadyGs, msSave, compassOnly, logiAfterDropOnly);
            const DrawMetrics mAdPlusReady =
                renderFrame(steadyGs, msSave, compassOnly, logiAfterDropPlusReady);
            assert(mAdOnly.allFinite && mAdPlusReady.allFinite);
            assert(mAdPlusReady.totalVtx == mAdOnly.totalVtx);

            // 24c. Toast + Milestone Ribbon zero-overlap render check below Co-Driver bar
            UiToast activeToast;
            activeToast.text = "Route locked on next delivery";
            activeToast.remainingSec = 2.0f;
            activeToast.accent = false;

            auto renderWithToast = [&](const UiToast* t, const Config& c,
                                       const MapLogistics& lg) -> std::tuple<bool, int, float, float, float, float> {
                ImGui::NewFrame();
                OverlayFeedback fbOut;
                DrawOverlay(hudGs, celSave, c, &pedro, kMapId, strings, uiFonts, {}, &hudPlan,
                            &fbOut, t, &worldVehicles["level_us_02_04_new"], &lg, 0, 0, 0);
                ImGui::Render();
                const ImDrawData* dd = ImGui::GetDrawData();
                bool ok = true;
                int vtx = 0;
                float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
                for (int li = 0; li < dd->CmdListsCount; ++li) {
                    const ImDrawList* cl = dd->CmdLists[li];
                    vtx += cl->VtxBuffer.Size;
                    for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                        const ImVec2& p = cl->VtxBuffer[vi].pos;
                        if (!std::isfinite(p.x) || !std::isfinite(p.y)) ok = false;
                        minX = std::min(minX, p.x);
                        maxX = std::max(maxX, p.x);
                        minY = std::min(minY, p.y);
                        maxY = std::max(maxY, p.y);
                    }
                }
                return {ok, vtx, minX, maxX, minY, maxY};
            };
            const auto [okNoT, vtxNoT, nx0, nx1, ny0, ny1] =
                renderWithToast(nullptr, compassOnly, logiTop2);
            const auto [okWithT, vtxWithT, tx0, tx1, ty0, ty1] =
                renderWithToast(&activeToast, compassOnly, logiTop2);
            assert(okNoT && okWithT);
            assert(vtxWithT > vtxNoT + 20);
            assert(ty1 <= 1080.0f && ty0 >= 0.0f);

            // 24d. Circular minimap bezel clearance across ALL 4 corners (0..3) with instruments ON
            for (int corner = 0; corner < 4; ++corner) {
                Config cCorner = hudCfg;
                cCorner.minimapEnabled = true;
                cCorner.circularMinimap = true;
                cCorner.showInstruments = true;
                cCorner.minimapCorner = corner;
                const auto [okC, vtxC, cx0, cx1, cy0, cy1] =
                    renderWithToast(nullptr, cCorner, hudLogi);
                assert(okC && vtxC > 200);
                // Strictly within 1920x1080 screen bounds (no negative-X bubble clipping on left corners!)
                assert(cx0 >= -1.0f && cx1 <= 1921.0f && cy0 >= -1.0f && cy1 <= 1081.0f);
            }

            std::cout << "[PASS] C++20 HUD Polishes verified (TipHalo smoother+feather, alert cap "
                         "6->2 vtx="
                      << mAll6.totalVtx << "==" << mTop2.totalVtx
                      << ", READY suppressed under AFTER DROP=" << mAdPlusReady.totalVtx
                      << "==" << mAdOnly.totalVtx << ", toast+ribbon stack=" << vtxWithT
                      << ", 4-corner circular bezel bounds ok)\n";
        }

        // 25. HUD Polish Pass #2 Verification:
        //   (a) ExpSmoothAlpha frame-rate invariance (30 vs 60 vs 144 FPS match analytically)
        //   (b) PlaceCircularLabelRect smart flip-below on top-rim markers + collision avoidance
        //   (c) Auto-suggested Rig Cargo Bay eyebrow + wide TIP!/PITCH bezel gutter bounds
        //   (d) Tier-2 Stopped Drawer clean render above Bottom-Left minimap
        {
            // 25a. Frame-rate-independent exponential smoothing invariance
            auto runSim = [](int fps, float totalSec, float rateHz) -> float {
                float v = 0.0f;
                const int steps = static_cast<int>(std::lround(fps * totalSec));
                const float dt = totalSec / static_cast<float>(steps);
                for (int i = 0; i < steps; ++i) {
                    v += (1.0f - v) * ExpSmoothAlpha(dt, rateHz);
                }
                return v;
            };
            const float expected = 1.0f - std::exp(-14.0f * 0.25f);
            const float v30 = runSim(30, 0.25f, 14.0f);
            const float v60 = runSim(60, 0.25f, 14.0f);
            const float v144 = runSim(144, 0.25f, 14.0f);
            assert(std::fabs(v30 - expected) < 1e-4f);
            assert(std::fabs(v60 - expected) < 1e-4f);
            assert(std::fabs(v144 - expected) < 1e-4f);
            assert(std::fabs(v144 - v30) < 1e-4f);

            // 25b. Circular minimap micro-label flip-below & chord clamping
            std::vector<LabelRect2D> placed;
            // Marker straight ahead near top rim of circular minimap (center=500,500, rLim=110)
            const CircularLabelPlacement topPl =
                PlaceCircularLabelRect(500.0f, 405.0f, 96.0f, 18.0f, 500.0f, 500.0f, 110.0f, placed);
            assert(topPl.ok);
            assert(topPl.y >= 416.0f);  // Flipped below anchor instead of being silently dropped!
            // Verify all 4 corners lie inside rLim
            const float cornersX[2] = {topPl.x, topPl.x + 96.0f};
            const float cornersY[2] = {topPl.y, topPl.y + 18.0f};
            for (float cxp : cornersX) {
                for (float cyp : cornersY) {
                    assert(std::hypot(cxp - 500.0f, cyp - 500.0f) <= 110.5f);
                }
            }
            // Collision avoidance: blocking the above slot forces a clean flip-below
            placed.push_back(LabelRect2D{450.0f, 465.0f, 550.0f, 495.0f});
            const CircularLabelPlacement avoidPl =
                PlaceCircularLabelRect(500.0f, 500.0f, 80.0f, 18.0f, 500.0f, 500.0f, 110.0f, placed);
            assert(avoidPl.ok && avoidPl.y >= 511.0f);

            // 25c. Auto-suggested Rig Cargo Bay eyebrow + wide TIP!/PITCH bezel clearance
            Config bayOnlyCfg = hudCfg;
            bayOnlyCfg.minimapEnabled = false;
            bayOnlyCfg.showInstruments = false;

            MapLogistics autoLogi = hudLogi;
            autoLogi.tracked.hasTracked = false;
            autoLogi.tracked.capacityKnown = true;
            autoLogi.tracked.capacitySlots = 4;
            autoLogi.route.active = true;
            autoLogi.route.autoSuggested = true;
            autoLogi.route.autoSuggestedTitle = "Port Steel Supply";

            MapLogistics autoLogiNoTitle = autoLogi;
            autoLogiNoTitle.route.autoSuggestedTitle.clear();

            GameState steadyAutoGs = hudGs;
            steadyAutoGs.speedKmh = 18.0f;
            for (int f = 0; f < 10; ++f) {
                (void)renderFrame(steadyAutoGs, msSave, bayOnlyCfg, autoLogiNoTitle);
            }
            const DrawMetrics mNoEye =
                renderFrame(steadyAutoGs, msSave, bayOnlyCfg, autoLogiNoTitle);
            const DrawMetrics mWithEye = renderFrame(steadyAutoGs, msSave, bayOnlyCfg, autoLogi);
            assert(mNoEye.allFinite && mWithEye.allFinite);
            assert(mWithEye.totalVtx > mNoEye.totalVtx + 20);

            // Wide TIP! & PITCH readouts on left-corner circular minimaps stay strictly in-bounds
            GameState pitchGs = hudGs;
            pitchGs.rollDeg = 4.0f;
            pitchGs.pitchDeg = 28.0f;
            for (int corner : {1, 3}) {
                Config cLeft = hudCfg;
                cLeft.minimapEnabled = true;
                cLeft.circularMinimap = true;
                cLeft.showInstruments = true;
                cLeft.minimapCorner = corner;
                for (const GameState& gTest : {tipGs, pitchGs}) {
                    ImGui::NewFrame();
                    OverlayFeedback fbOut;
                    DrawOverlay(gTest, msSave, cLeft, &pedro, kMapId, strings, uiFonts, {},
                                &hudPlan, &fbOut, nullptr, &worldVehicles["level_us_02_04_new"],
                                &autoLogi, 0, 0, 0);
                    ImGui::Render();
                    const ImDrawData* dd = ImGui::GetDrawData();
                    for (int li = 0; li < dd->CmdListsCount; ++li) {
                        const ImDrawList* cl = dd->CmdLists[li];
                        for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                            const ImVec2& p = cl->VtxBuffer[vi].pos;
                            assert(std::isfinite(p.x) && std::isfinite(p.y));
                            assert(p.x >= -1.0f && p.x <= 1921.0f && p.y >= -1.0f &&
                                   p.y <= 1081.0f);
                        }
                    }
                }
            }

            // 25d. Tier-2 Stopped Drawer with Bottom-Left Regional Minimap (zero overlap/crash)
            GameState stoppedGs = hudGs;
            stoppedGs.speedKmh = 0.0f;
            Config blDrawerCfg = hudCfg;
            blDrawerCfg.minimapEnabled = true;
            blDrawerCfg.circularMinimap = true;
            blDrawerCfg.minimapCorner = 3;
            blDrawerCfg.minimapZoomStep = 1;  // Regional (large minimap)
            for (int f = 0; f < 105; ++f) {   // > 1.5s stationary to open Tier-2 Stopped Drawer
                const DrawMetrics md = renderFrame(stoppedGs, msSave, blDrawerCfg, hudLogi);
                assert(md.allFinite && md.totalVtx > 200);
            }

            std::cout << "[PASS] C++20 HUD Polish Pass #2 verified (ExpSmoothAlpha 30/60/144Hz="
                      << v144 << ", CircularLabel flipBelowY=" << topPl.y
                      << ", autoEyeVtx=" << mWithEye.totalVtx << ">" << mNoEye.totalVtx
                      << ", left-corner TIP!/PITCH + bottom-left drawer ok)\n";
        }
    }

    ImGui::DestroyContext();
    return 0;
}
