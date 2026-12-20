// SPDX-License-Identifier: MIT
// Automated verification, latency benchmark, and visual zoomed-out road-routing
// comparison renderer for Horizon Phase 1 (road_graph + progression).
#include "imgui.h"
#include "json.hpp"
#include "level_loader.h"
#include "logistics.h"
#include "progression.h"
#include "road_graph.h"
#include "types.h"
#include "board_nav.h"
#include "hud_motion.h"
#include "ui.h"
#include "ui_art.h"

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
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace {

bool LoadLevel(const fs::path& dataDir, const std::string& id, LevelInfo& lv) {
    return LoadLevelJsonInfo(lv, id, dataDir.string(), false);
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
    assert(LoadWorldVehiclesFromDataDir(dataDir.string(), worldVehicles));
    assert(worldVehicles.size() >= 60);
    std::cout << "[PASS] Loaded world vehicles/trailers across " << worldVehicles.size()
              << " levels\n";

    // 3. Load strings & Alaska levels
    StringTable strings;
    assert(strings.LoadNamesJsonText(ReadFileTextUtf8((dataDir / "names.json").string())));
    assert(strings.LoadStringsJsonText(ReadFileTextUtf8((dataDir / "strings.json").string())));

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
        assert(queue.Submit(reqA));
        assert(!queue.Submit(reqA));  // Identical request must hit clean cache
        assert(queue.Submit(reqB));   // Phased building flip must NOT be skipped as clean!
        const AsyncLogisticsStats qStats = queue.GetStats();
        assert(qStats.skippedClean == 1);
        assert(qStats.submitted == 2);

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
        assert(LoadWorldVehiclesFromDataDir(dataDir.string(), vehMap));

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
        assert(LoadWorldVehiclesFromDataDir(dataDir.string(), allVehs));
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
                                  cherno.id, 10.0f, 10.0f, 0.0f, 100.0f, "", {}};
        WorldVehicleEntry logTr{"trailer_log", "Trailer Log", "trailer", "",
                                cherno.id, 15.0f, 15.0f, 0.0f, 0.0f, "", {}};
        WorldVehicleEntry farmTr{"trailer_harvester", "Trailer Harvester", "trailer", "",
                                 cherno.id, 18.0f, 18.0f, 0.0f, 0.0f, "", {}};
        WorldVehicleEntry taskTr{"trailer_flatbed_special_2", "Trailer Flatbed Special 2",
                                 "trailer", "SOME_QUEST", cherno.id, 20.0f, 20.0f, 0.0f, 0.0f, "",
                                 {}};
        WorldVehicleEntry freeBed{"trailer_sideboard_2", "Trailer Sideboard 2", "trailer", "",
                                  cherno.id, 120.0f, 0.0f, 0.0f, 0.0f, "", {}};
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

        // Moving away from the yard with off-bed loose cargo 11m away must NOT complete the
        // pickup; bed-local loose cargo (<=6.5m) still counts while moving.
        GameState movingGs = parkedGs;
        movingGs.speedKmh = 8.0f;
        SaveState looseHaulSave = lpBaseSave;
        looseHaulSave.revision = 433;
        looseHaulSave.cargoTelemetryValid = true;
        looseHaulSave.carriedCargos["CargoPipesSmall"] = CarriedCargo{"CargoPipesSmall", 0, 1, 11.0f};
        MapLogistics lockedMoving = initialPlan;
        ApplyLockedPlan(lockedMoving, locked, looseHaulSave, &lpPlanner, &synth, &strings, &movingGs);
        assert(!lockedMoving.route.stops[0].completed);
        SaveState bedLooseSave = lpBaseSave;
        bedLooseSave.revision = 434;
        bedLooseSave.cargoTelemetryValid = true;
        bedLooseSave.carriedCargos["CargoPipesSmall"] = CarriedCargo{"CargoPipesSmall", 0, 1, 3.0f};
        MapLogistics lockedBedMoving = initialPlan;
        ApplyLockedPlan(lockedBedMoving, locked, bedLooseSave, &lpPlanner, &synth, &strings, &movingGs);
        assert(lockedBedMoving.route.stops[0].completed);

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
                                  logLv.id, 40.0f, 0.0f, 0.0f, 0.0f, "", {}};
        WorldVehicleEntry freeLog{"trailer_log_medium", "Log Carrier", "trailer", "",
                                  logLv.id, 180.0f, 0.0f, 0.0f, 0.0f, "", {}};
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

        // 26. Native SnowRunner ASI Improvements:
        //   #1 Surface-Coded Road Polylines + Surface-Aware Road ETA
        //   #2 Terrain-Memory Speed & Camber-Tilt Breadcrumb Trail
        //   #3 Spilled-Cargo Minimap Radar + Live Dropped-Cargo Alert
        {
            // 26a. Surface classification + real .rnav route surface profiling + surface-aware ETA
            assert(ClassifyRoadSurfaceCost(1.0f) == RoadSurfaceKind::Tarmac);
            assert(ClassifyRoadSurfaceCost(1.2f) == RoadSurfaceKind::Tarmac);  // built bridge deck
            assert(ClassifyRoadSurfaceCost(1.45f) == RoadSurfaceKind::Dirt);
            assert(ClassifyRoadSurfaceCost(2.5f) == RoadSurfaceKind::Dirt);
            assert(ClassifyRoadSurfaceCost(10.0f) == RoadSurfaceKind::MudOffroad);
            assert(ClassifyRoadSurfaceCost(0.0f) == RoadSurfaceKind::MudOffroad);

            RouteEtaEstimator etaEst;
            etaEst.Update("level_us_02_04_new", 24.0f, 1.0f);
            for (int i = 0; i < 40; ++i) etaEst.Update("level_us_02_04_new", 24.0f, 0.2f);
            // Pure tarmac: surface-aware ETA equals flat-distance ETA
            const float flat900 = etaEst.EstimateSeconds(900.0f);
            const float tarmac900 = etaEst.EstimateSurfaceSeconds(900.0f, 0.0f, 0.0f);
            assert(std::fabs(flat900 - tarmac900) < 0.5f);
            // Mixed route (300m tarmac + 200m dirt + 400m mud): realistically longer than flat!
            const float mixed900 = etaEst.EstimateSurfaceSeconds(300.0f, 200.0f, 400.0f);
            assert(mixed900 > flat900 * 1.65f && mixed900 < flat900 * 2.40f);
            // Already bogged down at 7 km/h: no double-penalization
            RouteEtaEstimator slowEta;
            for (int i = 0; i < 60; ++i) slowEta.Update("level_us_02_04_new", 7.0f, 0.2f);
            const float slowFlat = slowEta.EstimateSeconds(600.0f);
            const float slowMud = slowEta.EstimateSurfaceSeconds(0.0f, 0.0f, 600.0f);
            assert(std::fabs(slowMud - slowFlat) < 1.0f);

            // Real Pedro Bay .rnav route surface profile + mid-route remaining-distance trimming
            assert(pedro.roadGrid && pedro.roadGrid->loaded());
            const RouteSurfaceProfile pedroFull = ComputeRouteSurfaceProfile(
                leg2.points, leg2.points.front().x, leg2.points.front().z, true, *pedro.roadGrid);
            assert(pedroFull.totalMeters > 500.0f);
            assert(std::fabs((pedroFull.tarmacMeters + pedroFull.dirtMeters + pedroFull.mudMeters) -
                             pedroFull.totalMeters) < 1.0f);
            const Vec2 midPt = leg2.points[leg2.points.size() / 2];
            const RouteSurfaceProfile pedroHalf = ComputeRouteSurfaceProfile(
                leg2.points, midPt.x, midPt.z, true, *pedro.roadGrid);
            assert(pedroHalf.totalMeters > 100.0f &&
                   pedroHalf.totalMeters < pedroFull.totalMeters * 0.75f);

            // 26b. Terrain-Memory Breadcrumb Trail (speed + mid-segment peak tilt + reset hygiene)
            TerrainBreadcrumbTrail trail;
            GameState tgs;
            tgs.valid = true;
            tgs.position = Vec3{0.0f, 0.0f, 0.0f};
            tgs.speedKmh = 24.0f;
            tgs.rollDeg = 2.0f;
            trail.Update("level_us_02_04_new", tgs);
            assert(trail.samples.size() == 1);

            // Clean 12m highway move
            tgs.position = Vec3{12.0f, 0.0f, 0.0f};
            tgs.speedKmh = 26.0f;
            tgs.rollDeg = 3.0f;
            trail.Update("level_us_02_04_new", tgs);
            assert(trail.samples.size() == 2);
            assert(trail.samples.back().hazard == BreadcrumbHazard::Clean);

            // Mid-segment 19.5 deg camber spike at 17m, then level (1.5 deg) at 24m drop!
            tgs.position = Vec3{17.0f, 0.0f, 0.0f};
            tgs.speedKmh = 18.0f;
            tgs.rollDeg = -19.5f;
            trail.Update("level_us_02_04_new", tgs);
            assert(trail.samples.size() == 2);  // still <10m since last drop
            tgs.position = Vec3{24.0f, 0.0f, 0.0f};
            tgs.speedKmh = 20.0f;
            tgs.rollDeg = 1.5f;
            trail.Update("level_us_02_04_new", tgs);
            assert(trail.samples.size() == 3);
            assert(trail.samples.back().hazard == BreadcrumbHazard::SteepTilt);
            assert(trail.samples.back().maxAbsRollDeg >= 19.4f);

            // Mud bog crawl (5.2 km/h) across next 12m -> SlowMud
            tgs.position = Vec3{36.0f, 0.0f, 0.0f};
            tgs.speedKmh = 5.2f;
            tgs.rollDeg = 4.0f;
            trail.Update("level_us_02_04_new", tgs);
            assert(trail.samples.size() == 4);
            assert(trail.samples.back().hazard == BreadcrumbHazard::SlowMud);

            // Stationary parking pause (0.0 km/h) followed by clean 22 km/h pull-out -> Clean!
            for (int p = 0; p < 5; ++p) {
                tgs.speedKmh = 0.0f;
                trail.Update("level_us_02_04_new", tgs);
            }
            tgs.position = Vec3{48.0f, 0.0f, 0.0f};
            tgs.speedKmh = 22.0f;
            tgs.rollDeg = 2.0f;
            trail.Update("level_us_02_04_new", tgs);
            assert(trail.samples.size() == 5);
            assert(trail.samples.back().hazard == BreadcrumbHazard::Clean);

            // Recovery teleport (>=120m jump) resets trail cleanly
            tgs.position = Vec3{300.0f, 0.0f, 0.0f};
            trail.Update("level_us_02_04_new", tgs);
            assert(trail.samples.size() == 1);

            // 26c. Spilled / Dropped Cargo Detector (false-positive hygiene + live tracking + repack clear)
            CargoLossDetector lossDet;
            SaveState lSave;
            lSave.valid = true;
            lSave.slotIndex = 1;
            lSave.carriedCargos["CargoMetalBeams"] = CarriedCargo{"CargoMetalBeams", 2, 0, 0.0f};
            lSave.worldCargoPositionsValid = true;

            GameState lGs;
            lGs.valid = true;
            lGs.position = Vec3{0.0f, 0.0f, 0.0f};
            lGs.forward = Vec3{0.0f, 0.0f, 1.0f};
            lGs.speedKmh = 18.0f;

            // Frame 0: silent prime
            lossDet.Update("level_us_02_04_new", lGs, lSave, strings, false, 0.016f);
            assert(!lossDet.alert.active);

            // Legitimate delivery inside a dropoff zone -> 0 false alerts
            SaveState deliverSave = lSave;
            deliverSave.carriedCargos["CargoMetalBeams"] =
                CarriedCargo{"CargoMetalBeams", 1, 0, 0.0f};
            lossDet.Update("level_us_02_04_new", lGs, deliverSave, strings, true, 0.016f);
            assert(!lossDet.alert.active);

            // Reload back to 2 beams, move out onto road
            lGs.position = Vec3{0.0f, 0.0f, 100.0f};
            lossDet.Update("level_us_02_04_new", lGs, lSave, strings, false, 0.016f);
            // Wait: 100m jump >= 80m teleport ignore, cleanly re-syncs without alerting
            assert(!lossDet.alert.active);

            // Drive 34m ahead while 1 Metal Beam tips off at (0, 0, 100)!
            lGs.position = Vec3{0.0f, 0.0f, 134.0f};
            lGs.speedKmh = 15.0f;
            lGs.rollDeg = 16.0f;
            SaveState spillSave = lSave;
            spillSave.carriedCargos["CargoMetalBeams"] =
                CarriedCargo{"CargoMetalBeams", 1, 0, 0.0f};
            spillSave.worldCargoPositions["CargoMetalBeams"].push_back(Vec3{2.0f, 0.0f, 100.0f});
            lossDet.Update("level_us_02_04_new", lGs, spillSave, strings, false, 0.016f);
            assert(lossDet.alert.active);
            assert(lossDet.alert.cargoId == "CargoMetalBeams");
            assert(lossDet.alert.lostCount == 1);
            assert(lossDet.alert.hasExactWorldPos);
            assert(lossDet.alert.distMeters > 32.0f && lossDet.alert.distMeters < 36.0f);

            // Driving another 20m updates live distance (~54m)
            lGs.position = Vec3{0.0f, 0.0f, 154.0f};
            lossDet.Update("level_us_02_04_new", lGs, spillSave, strings, false, 0.5f);
            assert(lossDet.alert.active);
            assert(lossDet.alert.distMeters > 52.0f && lossDet.alert.distMeters < 56.0f);

            // Turning back and craning/repacking the crate (1 -> 2) clears alert immediately!
            lGs.position = Vec3{2.0f, 0.0f, 104.0f};
            lossDet.Update("level_us_02_04_new", lGs, lSave, strings, false, 0.016f);
            assert(!lossDet.alert.active);

            // 26d. Full Native 1920x1080 HUD Visual Render + Bounds & Vertex Proof
            Config v2Cfg = hudCfg;
            v2Cfg.minimapEnabled = true;
            v2Cfg.circularMinimap = true;
            v2Cfg.showBreadcrumbs = true;
            v2Cfg.showInstruments = true;
            v2Cfg.showMinimapLabels = true;
            v2Cfg.minimapCorner = 0;  // top-right circular minimap
            v2Cfg.zoomMeters = 240.0f;
            v2Cfg.rotateWithPlayer = true;

            // Build a rich Pedro Bay route along real .rnav road points with tarmac+dirt+mud
            const RoadPathResult v2Leg = pedro.roadGrid->FindPath(-365.0f, -111.0f, 324.8f, -175.1f);
            assert(v2Leg.valid && v2Leg.points.size() >= 10);

            MapLogistics v2Logi = hudLogi;
            v2Logi.tracked.hasTracked = true;
            v2Logi.tracked.onCurrentMap = true;
            v2Logi.tracked.title = "Pipe Repair Supply";
            v2Logi.tracked.capacityKnown = true;
            v2Logi.tracked.capacitySlots = 4;
            v2Logi.tracked.truckCapacitySlots = 2;
            v2Logi.tracked.trailerCapacitySlots = 2;
            v2Logi.tracked.trailerAttached = true;
            v2Logi.tracked.occupiedSlots = 2;
            v2Logi.tracked.cargoRows.clear();
            {
                TrackedCargoRow r1;
                r1.kind = TrackedRowKind::Cargo;
                r1.cargoId = "CargoMetalBeams";
                r1.cargoName = "Metal Beams";
                r1.aim = 2;
                r1.cur = 0;
                r1.onTruckPacked = 1;
                v2Logi.tracked.cargoRows.push_back(r1);
            }
            v2Logi.route.active = true;
            v2Logi.route.autoSuggested = false;
            v2Logi.route.activeStopIndex = 0;
            v2Logi.route.stops.clear();
            {
                RouteStop s0;
                s0.stepNumber = 1;
                s0.kind = RouteStopKind::Dropoff;
                s0.zoneId = "US_02_04_FACTORY";
                s0.zoneName = "Service Hub";
                s0.x = 324.8f;
                s0.z = -175.1f;
                s0.roadRouted = true;
                s0.distFromPlayer = v2Leg.roadMeters;
                s0.legPoints = v2Leg.points;
                RouteStopItem it0;
                it0.cargoId = "CargoMetalBeams";
                it0.cargoName = "Metal Beams";
                it0.count = 2;
                s0.items.push_back(it0);
                v2Logi.route.stops.push_back(s0);
            }

            // Prime breadcrumb trail & cargo loss detector cleanly on Pedro Bay
            SaveState v2PrimeSave = msSave;
            v2PrimeSave.slotIndex = 77;
            v2PrimeSave.carriedCargos.clear();
            v2PrimeSave.carriedCargos["CargoMetalBeams"] =
                CarriedCargo{"CargoMetalBeams", 2, 0, 0.0f};
            v2PrimeSave.totalCarriedUnits = 2;
            v2PrimeSave.worldCargoPositionsValid = true;
            v2PrimeSave.worldCargoPositions.clear();

            // Drive a realistic 14-sample heat breadcrumb trail approaching leg point 3:
            // clean tarmac -> slow mud pit -> steep camber rut -> rolling onto road
            const Vec2 anchorPt = v2Leg.points[std::min<size_t>(4, v2Leg.points.size() - 1)];
            const Vec2 nextPt = v2Leg.points[std::min<size_t>(5, v2Leg.points.size() - 1)];
            const float fdx = nextPt.x - anchorPt.x;
            const float fdz = nextPt.z - anchorPt.z;
            const float flen = std::max(1.0f, std::hypot(fdx, fdz));
            const float fx = fdx / flen;
            const float fz = fdz / flen;

            GameState v2Gs = hudGs;
            v2Gs.valid = true;
            v2Gs.fuelValid = true;
            v2Gs.fuelCur = 210.0f;
            v2Gs.fuelMax = 300.0f;
            v2Gs.fuelRangeKm = 4.2f;
            v2Gs.forward = Vec3{fx, 0.0f, fz};

            // Reset thread_local trackers via a dummy map switch first
            LevelInfo resetLvl = pedro;
            resetLvl.id = "__reset_v2_preview__";
            ImGui::NewFrame();
            OverlayFeedback fbDummy;
            DrawOverlay(v2Gs, v2PrimeSave, v2Cfg, &resetLvl, kMapId, strings, uiFonts, {},
                        &hudPlan, &fbDummy, nullptr, &worldVehicles["level_us_02_04_new"], &v2Logi,
                        0, 0, 0);
            ImGui::Render();

            for (int step = 12; step >= 1; --step) {
                const float backM = static_cast<float>(step) * 12.0f;
                const float latM = std::sin(static_cast<float>(step) * 0.55f) * 8.0f;
                v2Gs.position = Vec3{anchorPt.x - fx * backM - fz * latM, 0.0f,
                                     anchorPt.z - fz * backM + fx * latM};
                if (step >= 9) {
                    v2Gs.speedKmh = 24.0f;
                    v2Gs.rollDeg = 2.5f;
                } else if (step >= 6) {
                    v2Gs.speedKmh = 5.4f;  // mud bog stretch -> SlowMud amber
                    v2Gs.rollDeg = 5.0f;
                } else if (step >= 3) {
                    v2Gs.speedKmh = 11.0f;
                    v2Gs.rollDeg = 18.5f;  // steep camber rut -> SteepTilt red
                } else {
                    v2Gs.speedKmh = 19.0f;
                    v2Gs.rollDeg = 4.0f;
                }
                ImGui::NewFrame();
                OverlayFeedback fbStep;
                DrawOverlay(v2Gs, v2PrimeSave, v2Cfg, &pedro, kMapId, strings, uiFonts, {},
                            &hudPlan, &fbStep, nullptr, &worldVehicles["level_us_02_04_new"],
                            &v2Logi, 0, 0, 0);
                ImGui::Render();
            }

            // Capture baseline vertex count right before spill
            v2Gs.position = Vec3{anchorPt.x, 0.0f, anchorPt.z};
            v2Gs.speedKmh = 18.0f;
            v2Gs.rollDeg = 6.0f;
            const DrawMetrics mBeforeSpill = renderFrame(v2Gs, v2PrimeSave, v2Cfg, v2Logi);

            // Now 1 Metal Beam spills 36m behind the truck + a loose world crate sits 95m ahead!
            SaveState v2SpillSave = v2PrimeSave;
            v2SpillSave.carriedCargos["CargoMetalBeams"] =
                CarriedCargo{"CargoMetalBeams", 1, 0, 0.0f};
            v2SpillSave.totalCarriedUnits = 1;
            const Vec3 spilledPos{anchorPt.x - fx * 36.0f + fz * 10.0f, 0.0f,
                                  anchorPt.z - fz * 36.0f - fx * 10.0f};
            const Vec3 aheadCratePos{anchorPt.x + fx * 95.0f - fz * 18.0f, 0.0f,
                                     anchorPt.z + fz * 95.0f + fx * 18.0f};
            v2SpillSave.worldCargoPositions["CargoMetalBeams"].push_back(spilledPos);
            v2SpillSave.worldCargoPositions["CargoMetalBeams"].push_back(aheadCratePos);

            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            ImGui::NewFrame();
            // Dark atmospheric backdrop approximating an in-game SnowRunner evening frame
            ImDrawList* bgDl = ImGui::GetBackgroundDrawList();
            bgDl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                          IM_COL32(28, 36, 46, 255), IM_COL32(24, 32, 42, 255),
                                          IM_COL32(42, 46, 44, 255), IM_COL32(36, 40, 38, 255));
            OverlayFeedback fbSpill;
            DrawOverlay(v2Gs, v2SpillSave, v2Cfg, &pedro, kMapId, strings, uiFonts, {}, &hudPlan,
                        &fbSpill, nullptr, &worldVehicles["level_us_02_04_new"], &v2Logi, 0, 0, 0);
            ImGui::Render();

            const ImDrawData* spillDd = ImGui::GetDrawData();
            int spillVtx = 0;
            for (int li = 0; li < spillDd->CmdListsCount; ++li) {
                const ImDrawList* cl = spillDd->CmdLists[li];
                spillVtx += cl->VtxBuffer.Size;
                for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                    const ImVec2& p = cl->VtxBuffer[vi].pos;
                    assert(std::isfinite(p.x) && std::isfinite(p.y));
                    assert(p.x >= -1.0f && p.x <= 1921.0f && p.y >= -1.0f && p.y <= 1081.0f);
                }
            }
            assert(spillVtx > mBeforeSpill.totalVtx + 40);

            ImageRGBA hudFb{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
            Rasterize(spillDd, hudFb, {{kFontId, &fontImg}, {kMapId, &mapImg}});
            assert(stbi_write_png("/tmp/native_hud_v2_preview.png", hudFb.w, hudFb.h, 4,
                                  hudFb.px.data(), hudFb.w * 4) != 0);

            // Also test all 4 corners with dropped cargo + breadcrumbs active
            for (int corner = 0; corner < 4; ++corner) {
                Config cTest = v2Cfg;
                cTest.minimapCorner = corner;
                cTest.circularMinimap = (corner % 2 == 0);
                const DrawMetrics mc = renderFrame(v2Gs, v2SpillSave, cTest, v2Logi);
                assert(mc.allFinite && mc.totalVtx > 500);
            }

            std::cout << "[PASS] C++20 Top-3 Native Improvements verified ("
                      << "surfaceETA: flat=" << static_cast<int>(flat900) << "s -> mudMix="
                      << static_cast<int>(mixed900) << "s, pedroSurf="
                      << static_cast<int>(pedroFull.tarmacMeters) << "m tarmac/"
                      << static_cast<int>(pedroFull.dirtMeters) << "m dirt/"
                      << static_cast<int>(pedroFull.mudMeters) << "m mud, "
                      << "heatTrail+cargoLoss+radar vtx=" << mBeforeSpill.totalVtx << "->"
                      << spillVtx << ", PNG=/tmp/native_hud_v2_preview.png)\n";
        }

        // --- 27. Iteration-1 Polish Verification:
        //         (a) TrimPolylineFromPlayer forward-only leg trimming + off-route guard
        //         (b) FPS-independent RouteEtaEstimator EMA + SurfaceProfileCache O(1) hit/miss
        //         (c) RouteSurfaceProfile nearest-mud coordinates + polish_iter1.png HUD render
        {
            // 27a. TrimPolylineFromPlayer
            const std::vector<Vec2> straightLeg = {
                {0.0f, 0.0f}, {100.0f, 0.0f}, {200.0f, 0.0f}, {300.0f, 0.0f}, {400.0f, 0.0f}};
            const std::vector<Vec2> trimmedMid =
                TrimPolylineFromPlayer(straightLeg, 160.0f, 5.0f, 85.0f);
            assert(trimmedMid.size() == 4);
            assert(std::fabs(trimmedMid.front().x - 160.0f) < 0.25f);
            assert(std::fabs(trimmedMid.front().z) < 0.25f);
            assert(std::fabs(trimmedMid.back().x - 400.0f) < 0.01f);

            // Off-route (>85m lateral) preserves the full original polyline
            const std::vector<Vec2> keptOffRoute =
                TrimPolylineFromPlayer(straightLeg, 160.0f, 120.0f, 85.0f);
            assert(keptOffRoute.size() == straightLeg.size());
            assert(std::fabs(keptOffRoute.front().x) < 0.01f);

            // End-of-leg near goal keeps >= 2 valid points
            const std::vector<Vec2> trimmedEnd =
                TrimPolylineFromPlayer(straightLeg, 398.5f, 1.0f, 85.0f);
            assert(trimmedEnd.size() >= 2);
            assert(std::fabs(trimmedEnd.back().x - 400.0f) < 0.01f);

            // 27b. FPS-independent RouteEtaEstimator (30 FPS vs 60 FPS vs 144 FPS over 5.0s)
            RouteEtaEstimator eta30, eta60, eta144;
            for (int i = 0; i < 150; ++i) eta30.Update("lvl_fps", 28.0f, 1.0f / 30.0f);
            for (int i = 0; i < 300; ++i) eta60.Update("lvl_fps", 28.0f, 1.0f / 60.0f);
            for (int i = 0; i < 720; ++i) eta144.Update("lvl_fps", 28.0f, 1.0f / 144.0f);
            assert(eta30.seeded && eta60.seeded && eta144.seeded);
            assert(std::fabs(eta144.emaKmh - eta30.emaKmh) < 0.15f);
            assert(std::fabs(eta144.emaKmh - eta60.emaKmh) < 0.08f);

            // SurfaceProfileCache hit (<8m move) & invalidation (>=8m move or blocker mask change)
            SurfaceProfileCache spCache;
            auto dummyProfile = []() {
                RouteSurfaceProfile p;
                p.totalMeters = 500.0f;
                p.tarmacMeters = 300.0f;
                p.mudMeters = 200.0f;
                return p;
            };
            (void)spCache.GetOrCompute("lvl_A", "STOP_1", 20, 0ULL, 0ULL, 100.0f, 100.0f,
                                       dummyProfile);
            assert(spCache.recomputes == 1 && spCache.hits == 0);
            (void)spCache.GetOrCompute("lvl_A", "STOP_1", 20, 0ULL, 0ULL, 103.0f, 102.0f,
                                       dummyProfile);
            assert(spCache.recomputes == 1 && spCache.hits == 1);
            (void)spCache.GetOrCompute("lvl_A", "STOP_1", 20, 0ULL, 0ULL, 110.0f, 100.0f,
                                       dummyProfile);
            assert(spCache.recomputes == 2 && spCache.hits == 1);
            (void)spCache.GetOrCompute("lvl_A", "STOP_1", 20, 1ULL, 0ULL, 110.0f, 100.0f,
                                       dummyProfile);
            assert(spCache.recomputes == 3 && spCache.hits == 1);

            // 27c. RouteSurfaceProfile nearestMud world coordinates + polish_iter1.png HUD render
            const RoadPathResult pLeg = pedro.roadGrid->FindPath(-365.0f, -111.0f, 324.8f, -175.1f);
            assert(pLeg.valid && pLeg.points.size() >= 12);
            const RouteSurfaceProfile pProf = ComputeRouteSurfaceProfile(
                pLeg.points, pLeg.points[0].x, pLeg.points[0].z, true, *pedro.roadGrid);
            assert(pProf.totalMeters > 100.0f && pProf.mudMeters > 10.0f);
            assert(pProf.hasNearestMud && pProf.nearestMudAheadMeters >= 0.0f);
            assert(std::isfinite(pProf.nearestMudX) && std::isfinite(pProf.nearestMudZ));

            // Render live 1920x1080 HUD midway along the real Pedro Bay road so the trimmed
            // forward route sits cleanly ahead while the terrain-memory trail glows unobstructed
            // behind the truck.
            Config it1Cfg = hudCfg;
            it1Cfg.minimapEnabled = true;
            it1Cfg.circularMinimap = true;
            it1Cfg.showBreadcrumbs = true;
            it1Cfg.showInstruments = true;
            it1Cfg.showMinimapLabels = true;
            it1Cfg.minimapCorner = 0;
            it1Cfg.zoomMeters = 240.0f;
            it1Cfg.rotateWithPlayer = true;

            MapLogistics it1Logi = hudLogi;
            it1Logi.tracked.hasTracked = true;
            it1Logi.tracked.onCurrentMap = true;
            it1Logi.tracked.title = "Pipe Repair Supply";
            it1Logi.tracked.capacityKnown = true;
            it1Logi.tracked.capacitySlots = 4;
            it1Logi.tracked.truckCapacitySlots = 2;
            it1Logi.tracked.trailerCapacitySlots = 2;
            it1Logi.tracked.trailerAttached = true;
            it1Logi.tracked.occupiedSlots = 2;
            it1Logi.route.active = true;
            it1Logi.route.autoSuggested = false;
            it1Logi.route.activeStopIndex = 0;
            it1Logi.route.isOffRoute = false;
            it1Logi.route.stops.clear();
            {
                RouteStop s0;
                s0.stepNumber = 1;
                s0.kind = RouteStopKind::Dropoff;
                s0.zoneId = "US_02_04_FACTORY";
                s0.zoneName = "Service Hub";
                s0.x = 324.8f;
                s0.z = -175.1f;
                s0.roadRouted = true;
                s0.distFromPlayer = pLeg.roadMeters * 0.65f;
                s0.legPoints = pLeg.points;
                RouteStopItem it0;
                it0.cargoId = "CargoMetalBeams";
                it0.cargoName = "Metal Beams";
                it0.count = 2;
                s0.items.push_back(it0);
                it1Logi.route.stops.push_back(s0);
            }

            // Pick a road vertex ~35% into pLeg and drive along the actual prior road segments
            const size_t truckIdx = pLeg.points.size() / 3;
            const Vec2 truckPt = pLeg.points[truckIdx];
            const Vec2 aheadPt = pLeg.points[std::min(truckIdx + 1, pLeg.points.size() - 1)];
            const float fdx = aheadPt.x - truckPt.x;
            const float fdz = aheadPt.z - truckPt.z;
            const float flen = std::max(1.0f, std::hypot(fdx, fdz));

            SaveState it1Save = msSave;
            it1Save.slotIndex = 88;
            it1Save.carriedCargos.clear();
            it1Save.carriedCargos["CargoMetalBeams"] =
                CarriedCargo{"CargoMetalBeams", 2, 0, 0.0f};
            it1Save.totalCarriedUnits = 2;

            GameState it1Gs = hudGs;
            it1Gs.valid = true;
            it1Gs.fuelValid = true;
            it1Gs.fuelCur = 215.0f;
            it1Gs.fuelMax = 300.0f;
            it1Gs.fuelRangeKm = 4.6f;
            it1Gs.forward = Vec3{fdx / flen, 0.0f, fdz / flen};

            // Reset thread-local trail via dummy level
            LevelInfo rst1 = pedro;
            rst1.id = "__reset_polish_iter1__";
            ImGui::NewFrame();
            OverlayFeedback fbRst;
            DrawOverlay(it1Gs, it1Save, it1Cfg, &rst1, kMapId, strings, uiFonts, {}, &hudPlan,
                        &fbRst, nullptr, &worldVehicles["level_us_02_04_new"], &it1Logi, 0, 0, 0);
            ImGui::Render();

            // Drive along actual leg points 0..truckIdx so breadcrumb trail sits right on the
            // already-driven road segments (which are now cleanly trimmed from the active route!)
            for (size_t i = 0; i <= truckIdx; ++i) {
                it1Gs.position = Vec3{pLeg.points[i].x, 0.0f, pLeg.points[i].z};
                if (i + 3 >= truckIdx && i + 1 <= truckIdx) {
                    it1Gs.speedKmh = 5.5f;  // SlowMud amber section behind truck
                    it1Gs.rollDeg = 4.0f;
                } else if (i + 5 >= truckIdx && i + 3 < truckIdx) {
                    it1Gs.speedKmh = 12.0f;
                    it1Gs.rollDeg = 18.0f;  // SteepTilt red section behind truck
                } else {
                    it1Gs.speedKmh = 23.0f;
                    it1Gs.rollDeg = 2.0f;
                }
                ImGui::NewFrame();
                OverlayFeedback fbWalk;
                DrawOverlay(it1Gs, it1Save, it1Cfg, &pedro, kMapId, strings, uiFonts, {}, &hudPlan,
                            &fbWalk, nullptr, &worldVehicles["level_us_02_04_new"], &it1Logi, 0, 0,
                            0);
                ImGui::Render();
            }

            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            ImGui::NewFrame();
            ImDrawList* bg1 = ImGui::GetBackgroundDrawList();
            bg1->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                         IM_COL32(28, 36, 46, 255), IM_COL32(24, 32, 42, 255),
                                         IM_COL32(42, 46, 44, 255), IM_COL32(36, 40, 38, 255));
            OverlayFeedback fbIt1;
            DrawOverlay(it1Gs, it1Save, it1Cfg, &pedro, kMapId, strings, uiFonts, {}, &hudPlan,
                        &fbIt1, nullptr, &worldVehicles["level_us_02_04_new"], &it1Logi, 0, 0, 0);
            ImGui::Render();

            const ImDrawData* it1Dd = ImGui::GetDrawData();
            int it1Vtx = 0;
            for (int li = 0; li < it1Dd->CmdListsCount; ++li) {
                const ImDrawList* cl = it1Dd->CmdLists[li];
                it1Vtx += cl->VtxBuffer.Size;
                for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                    const ImVec2& p = cl->VtxBuffer[vi].pos;
                    assert(std::isfinite(p.x) && std::isfinite(p.y));
                    assert(p.x >= -1.0f && p.x <= 1921.0f && p.y >= -1.0f && p.y <= 1081.0f);
                }
            }
            assert(it1Vtx > 500);

            ImageRGBA it1Fb{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
            Rasterize(it1Dd, it1Fb, {{kFontId, &fontImg}, {kMapId, &mapImg}});
            assert(stbi_write_png("/tmp/polish_iter1.png", it1Fb.w, it1Fb.h, 4, it1Fb.px.data(),
                                  it1Fb.w * 4) != 0);

            std::cout << "[PASS] C++20 Iteration-1 Polishes verified ("
                      << "trimPts=" << straightLeg.size() << "->" << trimmedMid.size()
                      << ", etaFpsDelta=" << std::fabs(eta144.emaKmh - eta30.emaKmh)
                      << " km/h, surfCacheHits=" << spCache.hits
                      << "/recomputes=" << spCache.recomputes
                      << ", nearestMud=" << static_cast<int>(pProf.nearestMudAheadMeters)
                      << "m, vtx=" << it1Vtx << ", PNG=/tmp/polish_iter1.png)\n";
        }

        // --- 28. Iteration-2 Polish Verification:
        //         (a) MinimapSizeAnimator FPS-independent smooth zoom-mode transitions + level snap
        //         (b) Live DrawOverlay zoomStep 0->1->2 bounds across all 4 corners
        //         (c) Rig Cargo Bay loose-vs-packed crate visual distinction & +N UNPACKED tag
        //             + polish_iter2.png full 1920x1080 HUD render
        {
            // 28a. MinimapSizeAnimator unit tests
            MinimapSizeAnimator sa30, sa144;
            assert(std::fabs(sa30.Update("lvl_1", 280.0f, 1.0f / 30.0f) - 280.0f) < 0.01f);
            assert(std::fabs(sa144.Update("lvl_1", 280.0f, 1.0f / 144.0f) - 280.0f) < 0.01f);

            // Glide 280 -> 432 for ~0.10s at 30 FPS vs 144 FPS
            float sz30 = 280.0f;
            float sz144 = 280.0f;
            for (int i = 0; i < 3; ++i) sz30 = sa30.Update("lvl_1", 432.0f, 1.0f / 30.0f);
            for (int i = 0; i < 14; ++i) sz144 = sa144.Update("lvl_1", 432.0f, 1.0f / 144.0f);
            assert(sz30 > 350.0f && sz30 < 425.0f);
            assert(std::fabs(sz144 - sz30) < 4.5f);  // 14/144=0.0972s vs 3/30=0.10s

            // Settles cleanly within 0.6s
            for (int i = 0; i < 36; ++i) sz30 = sa30.Update("lvl_1", 432.0f, 1.0f / 60.0f);
            assert(std::fabs(sz30 - 432.0f) < 0.01f);

            // Level switch snaps immediately; NaN input falls back safely
            assert(std::fabs(sa30.Update("lvl_2", 280.0f, 1.0f / 60.0f) - 280.0f) < 0.01f);
            const float nanSz = sa30.Update("lvl_2", std::numeric_limits<float>::quiet_NaN(), 0.016f);
            assert(std::isfinite(nanSz) && nanSz >= 140.0f && nanSz <= 560.0f);

            // 28b. Live zoomStep 0 -> 1 -> 2 animated transition across all 4 corners
            Config zCfg = hudCfg;
            zCfg.minimapEnabled = true;
            zCfg.circularMinimap = true;
            zCfg.showInstruments = true;
            for (int corner = 0; corner < 4; ++corner) {
                zCfg.minimapCorner = corner;
                for (int zs = 0; zs <= 2; ++zs) {
                    zCfg.minimapZoomStep = zs;
                    for (int step = 0; step < 3; ++step) {
                        const DrawMetrics mz = renderFrame(hudGs, msSave, zCfg, hudLogi);
                        assert(mz.allFinite && mz.totalVtx > 250);
                    }
                }
            }

            // 28c. Rig Cargo Bay loose-vs-packed distinction + polish_iter2.png visual proof
            const RoadPathResult pLeg2 = pedro.roadGrid->FindPath(-365.0f, -111.0f, 324.8f, -175.1f);
            assert(pLeg2.valid && pLeg2.points.size() >= 12);

            // Find a road index along pLeg2 where tarmac/dirt leads into mud >= 25m ahead
            size_t pickIdx = pLeg2.points.size() / 4;
            for (size_t idx = 3; idx + 6 < pLeg2.points.size(); ++idx) {
                const RouteSurfaceProfile probe = ComputeRouteSurfaceProfile(
                    pLeg2.points, pLeg2.points[idx].x, pLeg2.points[idx].z, true, *pedro.roadGrid);
                if (probe.hasNearestMud && probe.nearestMudAheadMeters >= 24.0f &&
                    probe.nearestMudAheadMeters <= 160.0f && probe.mudMeters >= 40.0f) {
                    pickIdx = idx;
                    break;
                }
            }

            Config it2Cfg = hudCfg;
            it2Cfg.minimapEnabled = true;
            it2Cfg.circularMinimap = true;
            it2Cfg.showBreadcrumbs = true;
            it2Cfg.showInstruments = true;
            it2Cfg.showMinimapLabels = true;
            it2Cfg.minimapCorner = 0;
            it2Cfg.minimapZoomStep = 0;
            it2Cfg.zoomMeters = 240.0f;
            it2Cfg.rotateWithPlayer = true;

            MapLogistics it2Logi = hudLogi;
            it2Logi.tracked.hasTracked = true;
            it2Logi.tracked.onCurrentMap = true;
            it2Logi.tracked.title = "Pipe Repair Supply";
            it2Logi.tracked.stageIndex = 0;
            it2Logi.tracked.stageCount = 2;
            it2Logi.tracked.capacityKnown = true;
            it2Logi.tracked.capacitySlots = 4;
            it2Logi.tracked.truckCapacitySlots = 2;
            it2Logi.tracked.trailerCapacitySlots = 2;
            it2Logi.tracked.trailerAttached = true;
            it2Logi.tracked.occupiedSlots = 1;
            it2Logi.tracked.overpackSlots = 0;
            it2Logi.tracked.cargoRows.clear();
            {
                TrackedCargoRow r1;
                r1.kind = TrackedRowKind::Cargo;
                r1.cargoId = "CargoMetalBeams";
                r1.cargoName = "Metal Beams";
                r1.aim = 2;
                r1.cur = 0;
                r1.onTruckPacked = 1;
                r1.onTruckLoose = 1;
                r1.hasLocalSource = true;
                r1.sourceZoneName = "Warehouse";
                r1.sourceDist = 340.0f;
                it2Logi.tracked.cargoRows.push_back(r1);
            }
            it2Logi.route.active = true;
            it2Logi.route.autoSuggested = false;
            it2Logi.route.activeStopIndex = 0;
            it2Logi.route.isOffRoute = false;
            it2Logi.route.stops.clear();
            {
                RouteStop s0;
                s0.stepNumber = 1;
                s0.kind = RouteStopKind::Dropoff;
                s0.zoneId = "US_02_04_FACTORY";
                s0.zoneName = "Service Hub";
                s0.x = 324.8f;
                s0.z = -175.1f;
                s0.roadRouted = true;
                s0.distFromPlayer = pLeg2.roadMeters * 0.72f;
                s0.legPoints = pLeg2.points;
                RouteStopItem it0;
                it0.cargoId = "CargoMetalBeams";
                it0.cargoName = "Metal Beams";
                it0.count = 2;
                s0.items.push_back(it0);
                it2Logi.route.stops.push_back(s0);
            }

            const Vec2 trkPt = pLeg2.points[pickIdx];
            const Vec2 fwdPt = pLeg2.points[std::min(pickIdx + 1, pLeg2.points.size() - 1)];
            const float fdx2 = fwdPt.x - trkPt.x;
            const float fdz2 = fwdPt.z - trkPt.z;
            const float flen2 = std::max(1.0f, std::hypot(fdx2, fdz2));

            GameState it2Gs = hudGs;
            it2Gs.valid = true;
            it2Gs.fuelValid = true;
            it2Gs.fuelCur = 220.0f;
            it2Gs.fuelMax = 300.0f;
            it2Gs.fuelRangeKm = 4.8f;
            it2Gs.position = Vec3{trkPt.x, 0.0f, trkPt.z};
            it2Gs.forward = Vec3{fdx2 / flen2, 0.0f, fdz2 / flen2};
            it2Gs.speedKmh = 22.0f;
            it2Gs.rollDeg = 2.0f;

            SaveState packedOnlySave = msSave;
            packedOnlySave.slotIndex = 99;
            packedOnlySave.carriedCargos.clear();
            packedOnlySave.carriedCargos["CargoMetalBeams"] =
                CarriedCargo{"CargoMetalBeams", 1, 0, 0.0f};
            packedOnlySave.totalCarriedUnits = 1;
            packedOnlySave.totalLooseUnits = 0;

            SaveState withLooseSave = packedOnlySave;
            withLooseSave.carriedCargos["CargoWoodenPlanks"] =
                CarriedCargo{"CargoWoodenPlanks", 0, 1, 1.2f};
            withLooseSave.totalCarriedUnits = 2;
            withLooseSave.totalLooseUnits = 1;

            // Reset thread-local trackers and build breadcrumb trail along 0..pickIdx
            LevelInfo rst2 = pedro;
            rst2.id = "__reset_polish_iter2__";
            ImGui::NewFrame();
            OverlayFeedback fbRst2;
            DrawOverlay(it2Gs, packedOnlySave, it2Cfg, &rst2, kMapId, strings, uiFonts, {},
                        &hudPlan, &fbRst2, nullptr, &worldVehicles["level_us_02_04_new"], &it2Logi,
                        0, 0, 0);
            ImGui::Render();

            for (size_t i = 0; i <= pickIdx; ++i) {
                it2Gs.position = Vec3{pLeg2.points[i].x, 0.0f, pLeg2.points[i].z};
                it2Gs.speedKmh = (i + 2 >= pickIdx) ? 5.8f : 23.0f;
                it2Gs.rollDeg = (i + 4 >= pickIdx && i + 2 < pickIdx) ? 17.5f : 2.0f;
                ImGui::NewFrame();
                OverlayFeedback fbW;
                DrawOverlay(it2Gs, packedOnlySave, it2Cfg, &pedro, kMapId, strings, uiFonts, {},
                            &hudPlan, &fbW, nullptr, &worldVehicles["level_us_02_04_new"], &it2Logi,
                            0, 0, 0);
                ImGui::Render();
            }

            // Settle heading/bay width on packedOnlySave, then compare against withLooseSave
            it2Gs.position = Vec3{trkPt.x, 0.0f, trkPt.z};
            it2Gs.speedKmh = 22.0f;
            it2Gs.rollDeg = 2.0f;
            for (int f = 0; f < 25; ++f) (void)renderFrame(it2Gs, packedOnlySave, it2Cfg, it2Logi);
            const DrawMetrics mPackedOnly = renderFrame(it2Gs, packedOnlySave, it2Cfg, it2Logi);
            const DrawMetrics mWithLoose = renderFrame(it2Gs, withLooseSave, it2Cfg, it2Logi);
            assert(mPackedOnly.allFinite && mWithLoose.allFinite);
            assert(mWithLoose.totalVtx > mPackedOnly.totalVtx + 35);

            // Render final visual proof PNG for Iteration 2
            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            ImGui::NewFrame();
            ImDrawList* bg2 = ImGui::GetBackgroundDrawList();
            bg2->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                         IM_COL32(28, 36, 46, 255), IM_COL32(24, 32, 42, 255),
                                         IM_COL32(42, 46, 44, 255), IM_COL32(36, 40, 38, 255));
            OverlayFeedback fbIt2;
            DrawOverlay(it2Gs, withLooseSave, it2Cfg, &pedro, kMapId, strings, uiFonts, {},
                        &hudPlan, &fbIt2, nullptr, &worldVehicles["level_us_02_04_new"], &it2Logi,
                        0, 0, 0);
            ImGui::Render();

            const ImDrawData* it2Dd = ImGui::GetDrawData();
            int it2Vtx = 0;
            for (int li = 0; li < it2Dd->CmdListsCount; ++li) {
                const ImDrawList* cl = it2Dd->CmdLists[li];
                it2Vtx += cl->VtxBuffer.Size;
                for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                    const ImVec2& p = cl->VtxBuffer[vi].pos;
                    assert(std::isfinite(p.x) && std::isfinite(p.y));
                    assert(p.x >= -1.0f && p.x <= 1921.0f && p.y >= -1.0f && p.y <= 1081.0f);
                }
            }

            ImageRGBA it2Fb{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
            Rasterize(it2Dd, it2Fb, {{kFontId, &fontImg}, {kMapId, &mapImg}});
            assert(stbi_write_png("/tmp/polish_iter2.png", it2Fb.w, it2Fb.h, 4, it2Fb.px.data(),
                                  it2Fb.w * 4) != 0);

            std::cout << "[PASS] C++20 Iteration-2 Polishes verified ("
                      << "sizeAnim30vs144=" << static_cast<int>(sz30) << "/"
                      << static_cast<int>(sz144) << "px, looseBayVtx=" << mPackedOnly.totalVtx
                      << "->" << mWithLoose.totalVtx << ", vtx=" << it2Vtx
                      << ", PNG=/tmp/polish_iter2.png)\n";
        }

        // 29. Structural Architecture & Allocation Hygiene Verification:
        //   (a) Explicit HudRuntimeState isolation across two independent instances + 1-line Reset()
        //   (b) Zero-allocation TrimPolylineFromPlayerInto & steady-state HudRuntimeState::FrameScratch reuse
        //   (c) Structured OverlayFrame API end-to-end visual regression render (/tmp/arch_verify.png)
        {
            // 29a. TrimPolylineFromPlayerInto capacity reuse + bit-exact parity with TrimPolylineFromPlayer
            const RoadPathResult archLeg =
                pedro.roadGrid->FindPath(-365.0f, -111.0f, 324.8f, -175.1f);
            assert(archLeg.valid && archLeg.points.size() >= 10);

            std::vector<Vec2> reusableTrim;
            const Vec2 pA = archLeg.points[2];
            const Vec2 pB = archLeg.points[archLeg.points.size() / 2];
            TrimPolylineFromPlayerInto(archLeg.points, pA.x, pA.z, reusableTrim);
            const std::vector<Vec2> refA = TrimPolylineFromPlayer(archLeg.points, pA.x, pA.z);
            assert(reusableTrim.size() == refA.size());
            for (size_t i = 0; i < refA.size(); ++i) {
                assert(std::fabs(reusableTrim[i].x - refA[i].x) < 1e-4f &&
                       std::fabs(reusableTrim[i].z - refA[i].z) < 1e-4f);
            }
            const size_t capBefore = reusableTrim.capacity();
            const Vec2* ptrBefore = reusableTrim.data();

            // Second trim on a shorter tail must reuse the exact allocation without heap churn
            TrimPolylineFromPlayerInto(archLeg.points, pB.x, pB.z, reusableTrim);
            const std::vector<Vec2> refB = TrimPolylineFromPlayer(archLeg.points, pB.x, pB.z);
            assert(reusableTrim.size() == refB.size());
            assert(reusableTrim.capacity() == capBefore);
            assert(reusableTrim.data() == ptrBefore);

            // 29b. Two isolated HudRuntimeState instances via OverlayFrame + clean 1-line Reset()
            Config archCfg = hudCfg;
            archCfg.minimapEnabled = true;
            archCfg.circularMinimap = true;
            archCfg.showBreadcrumbs = true;
            archCfg.showInstruments = true;
            archCfg.showMinimapLabels = true;
            archCfg.minimapCorner = 0;
            archCfg.zoomMeters = 230.0f;
            archCfg.rotateWithPlayer = true;

            MapLogistics archLogi = hudLogi;
            archLogi.tracked.hasTracked = true;
            archLogi.tracked.onCurrentMap = true;
            archLogi.tracked.title = "Pipe Repair Supply";
            archLogi.tracked.capacityKnown = true;
            archLogi.tracked.capacitySlots = 4;
            archLogi.tracked.truckCapacitySlots = 2;
            archLogi.tracked.trailerCapacitySlots = 2;
            archLogi.tracked.trailerAttached = true;
            archLogi.tracked.occupiedSlots = 2;
            archLogi.tracked.cargoRows.clear();
            {
                TrackedCargoRow r1;
                r1.kind = TrackedRowKind::Cargo;
                r1.cargoId = "CargoMetalBeams";
                r1.cargoName = "Metal Beams";
                r1.aim = 2;
                r1.cur = 0;
                r1.onTruckPacked = 1;
                archLogi.tracked.cargoRows.push_back(r1);
            }
            archLogi.route.active = true;
            archLogi.route.autoSuggested = false;
            archLogi.route.activeStopIndex = 0;
            archLogi.route.stops.clear();
            {
                RouteStop s0;
                s0.stepNumber = 1;
                s0.kind = RouteStopKind::Dropoff;
                s0.zoneId = "US_02_04_FACTORY";
                s0.zoneName = "Service Hub";
                s0.x = 324.8f;
                s0.z = -175.1f;
                s0.roadRouted = true;
                s0.distFromPlayer = archLeg.roadMeters;
                s0.legPoints = archLeg.points;
                RouteStopItem it0;
                it0.cargoId = "CargoMetalBeams";
                it0.cargoName = "Metal Beams";
                it0.count = 2;
                s0.items.push_back(it0);
                archLogi.route.stops.push_back(s0);
            }

            HudRuntimeState stateA;
            HudRuntimeState stateB;
            OverlayFeedback fbA, fbB;

            auto makeFrame = [&](const GameState& g, const SaveState& s, HudRuntimeState& st,
                                 OverlayFeedback& fb) -> OverlayFrame {
                OverlayFrame f;
                f.gs = &g;
                f.save = &s;
                f.cfg = &archCfg;
                f.level = &pedro;
                f.mapTex = kMapId;
                f.strings = &strings;
                f.fonts = &uiFonts;
                f.planner = &hudPlan;
                f.feedback = &fb;
                f.worldVehicles = &worldVehicles["level_us_02_04_new"];
                f.precomputedLogi = &archLogi;
                f.state = &st;
                return f;
            };

            SaveState savePrimeA = msSave;
            savePrimeA.slotIndex = 123;
            savePrimeA.carriedCargos.clear();
            savePrimeA.carriedCargos["CargoMetalBeams"] =
                CarriedCargo{"CargoMetalBeams", 2, 0, 0.0f};
            savePrimeA.totalCarriedUnits = 2;
            savePrimeA.worldCargoPositionsValid = true;
            savePrimeA.worldCargoPositions.clear();

            GameState gsA = hudGs;
            gsA.valid = true;
            gsA.fuelValid = true;
            gsA.fuelCur = 225.0f;
            gsA.fuelMax = 300.0f;
            gsA.fuelRangeKm = 5.4f;

            // Drive stateA along 6 points of the route (populates breadcrumb trail & caches)
            const size_t nSteps = std::min<size_t>(6, archLeg.points.size() - 1);
            for (size_t i = 0; i < nSteps; ++i) {
                const Vec2 cur = archLeg.points[i];
                const Vec2 nxt = archLeg.points[i + 1];
                const float dx = nxt.x - cur.x;
                const float dz = nxt.z - cur.z;
                const float len = std::max(1.0f, std::hypot(dx, dz));
                gsA.position = Vec3{cur.x, 0.0f, cur.z};
                gsA.forward = Vec3{dx / len, 0.0f, dz / len};
                gsA.speedKmh = (i == 3) ? 5.6f : 23.0f;
                gsA.rollDeg = (i == 4) ? 18.0f : 3.0f;
                ImGui::NewFrame();
                DrawOverlay(makeFrame(gsA, savePrimeA, stateA, fbA));
                ImGui::Render();
            }

            // Trigger a dropped cargo spill ONLY in stateA
            SaveState saveSpillA = savePrimeA;
            saveSpillA.carriedCargos["CargoMetalBeams"] =
                CarriedCargo{"CargoMetalBeams", 1, 0, 0.0f};
            saveSpillA.totalCarriedUnits = 1;
            const Vec2 spillPt = archLeg.points[nSteps - 2];
            saveSpillA.worldCargoPositions["CargoMetalBeams"].push_back(
                Vec3{spillPt.x, 0.0f, spillPt.z});
            ImGui::NewFrame();
            DrawOverlay(makeFrame(gsA, saveSpillA, stateA, fbA));
            ImGui::Render();

            // Render stateB once at a quiet stationary spot (zero spill, 1 breadcrumb)
            GameState gsB = gsA;
            gsB.position = Vec3{archLeg.points[0].x, 0.0f, archLeg.points[0].z};
            gsB.speedKmh = 0.0f;
            gsB.rollDeg = 0.5f;
            ImGui::NewFrame();
            DrawOverlay(makeFrame(gsB, savePrimeA, stateB, fbB));
            ImGui::Render();

            // Prove strict state isolation between stateA and stateB!
            assert(stateA.minimap.trail.samples.size() >= 3);
            assert(stateA.cargoLoss.alert.active);
            assert(stateB.minimap.trail.samples.size() == 1);
            assert(!stateB.cargoLoss.alert.active);

            // Prove steady-state FrameScratch buffer reuse (zero reallocations across frames)
            const size_t capMapA = stateA.scratch.mapPolyA.capacity();
            const size_t capClip = stateA.scratch.clippedSegs.capacity();
            const size_t capTrim = stateA.scratch.trimmedLeg.capacity();
            assert(capMapA > 0 && capClip > 0 && capTrim > 0);
            for (int f = 0; f < 4; ++f) {
                ImGui::NewFrame();
                DrawOverlay(makeFrame(gsA, saveSpillA, stateA, fbA));
                ImGui::Render();
            }
            assert(stateA.scratch.mapPolyA.capacity() == capMapA);
            assert(stateA.scratch.clippedSegs.capacity() == capClip);
            assert(stateA.scratch.trimmedLeg.capacity() == capTrim);

            // 29c. Render visual proof PNG via OverlayFrame + explicit HudRuntimeState
            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            ImGui::NewFrame();
            ImDrawList* bgArch = ImGui::GetBackgroundDrawList();
            bgArch->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                            IM_COL32(28, 36, 46, 255), IM_COL32(24, 32, 42, 255),
                                            IM_COL32(42, 46, 44, 255), IM_COL32(36, 40, 38, 255));
            DrawOverlay(makeFrame(gsA, saveSpillA, stateA, fbA));
            ImGui::Render();
            const ImDrawData* archDd = ImGui::GetDrawData();
            int archVtx = 0;
            for (int li = 0; li < archDd->CmdListsCount; ++li) {
                const ImDrawList* cl = archDd->CmdLists[li];
                archVtx += cl->VtxBuffer.Size;
                for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                    const ImVec2& p = cl->VtxBuffer[vi].pos;
                    assert(std::isfinite(p.x) && std::isfinite(p.y));
                    assert(p.x >= -1.0f && p.x <= 1921.0f && p.y >= -1.0f && p.y <= 1081.0f);
                }
            }
            ImageRGBA archFb{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
            Rasterize(archDd, archFb, {{kFontId, &fontImg}, {kMapId, &mapImg}});
            assert(stbi_write_png("/tmp/arch_verify.png", archFb.w, archFb.h, 4,
                                  archFb.px.data(), archFb.w * 4) != 0);

            // 1-line Reset() clears every HUD subsystem cleanly
            stateA.Reset();
            assert(stateA.minimap.trail.samples.empty());
            assert(!stateA.cargoLoss.alert.active);
            assert(!stateA.minimap.haveSmooth);
            assert(!stateA.surfCache.valid);
            assert(!stateA.compass.eta.seeded);
            assert(stateA.scratch.trimmedLeg.empty() && stateA.scratch.clippedSegs.empty());

            std::cout << "[PASS] C++20 Structural Refactor verified ("
                      << "HudRuntimeState isolation + 1-line Reset, "
                      << "TrimInto zero-realloc cap=" << capBefore
                      << ", scratch reuse mapPoly=" << capMapA << "/clip=" << capClip
                      << "/trim=" << capTrim << ", OverlayFrame vtx=" << archVtx
                      << ", PNG=/tmp/arch_verify.png)\n";
        }

        // 30. Visual & Ergonomic Polish Pass #3 Verification:
        //   (a) CompassLabelClearanceAlpha smoothstep ducking behind active stop badge
        //   (b) Minimap micro-label exclusion zones (player + North + Scale Bar) + zero-alloc scratch
        //   (c) Circular bezel telemetry micro-plates (+3deg / TIP! / 5.4km) strictly in-bounds across 4 corners
        //   (d) Render visual proof PNG (/tmp/polish_iter3.png) with E ducked behind [1] & 2-seg crate bar
        {
            // 30a. Pure CompassLabelClearanceAlpha unit checks
            assert(CompassLabelClearanceAlpha(960.0f, 960.0f, 14.0f, 28.0f) == 0.0f);
            assert(CompassLabelClearanceAlpha(973.5f, 960.0f, 14.0f, 28.0f) == 0.0f);
            const float midA = CompassLabelClearanceAlpha(981.0f, 960.0f, 14.0f, 28.0f);
            assert(std::fabs(midA - 0.5f) < 1e-4f);
            assert(CompassLabelClearanceAlpha(988.0f, 960.0f, 14.0f, 28.0f) == 1.0f);
            assert(CompassLabelClearanceAlpha(960.0f, std::numeric_limits<float>::quiet_NaN()) ==
                   1.0f);

            // 30b + 30c. Live HUD render with East-aligned stop (cardinal E directly behind [1])
            const RoadPathResult p3Leg =
                pedro.roadGrid->FindPath(-365.0f, -111.0f, 324.8f, -175.1f);
            assert(p3Leg.valid && p3Leg.points.size() >= 10);

            Config p3Cfg = hudCfg;
            p3Cfg.minimapEnabled = true;
            p3Cfg.circularMinimap = true;
            p3Cfg.showBreadcrumbs = true;
            p3Cfg.showInstruments = true;
            p3Cfg.showMinimapLabels = true;
            p3Cfg.minimapCorner = 0;
            p3Cfg.zoomMeters = 230.0f;
            p3Cfg.rotateWithPlayer = true;

            MapLogistics p3Logi = hudLogi;
            p3Logi.tracked.hasTracked = true;
            p3Logi.tracked.onCurrentMap = true;
            p3Logi.tracked.title = "Pipe Repair Supply";
            p3Logi.tracked.capacityKnown = true;
            p3Logi.tracked.capacitySlots = 4;
            p3Logi.tracked.truckCapacitySlots = 2;
            p3Logi.tracked.trailerCapacitySlots = 2;
            p3Logi.tracked.trailerAttached = true;
            p3Logi.tracked.occupiedSlots = 2;
            p3Logi.tracked.cargoRows.clear();
            {
                TrackedCargoRow r1;
                r1.kind = TrackedRowKind::Cargo;
                r1.cargoId = "CargoMetalBeams";
                r1.cargoName = "Metal Beams";
                r1.aim = 2;
                r1.cur = 0;
                r1.onTruckPacked = 1;
                p3Logi.tracked.cargoRows.push_back(r1);
            }
            p3Logi.route.active = true;
            p3Logi.route.autoSuggested = false;
            p3Logi.route.activeStopIndex = 0;
            p3Logi.route.stops.clear();
            {
                RouteStop s0;
                s0.stepNumber = 1;
                s0.kind = RouteStopKind::Dropoff;
                s0.zoneId = "US_02_04_FACTORY";
                s0.zoneName = "Service Hub";
                s0.x = 324.8f;
                s0.z = -175.1f;
                s0.roadRouted = true;
                s0.distFromPlayer = p3Leg.roadMeters;
                s0.relAngleFromPlayer = 0.0f;  // dead ahead -> aligns straight onto cardinal E
                s0.legPoints = p3Leg.points;
                RouteStopItem it0;
                it0.cargoId = "CargoMetalBeams";
                it0.cargoName = "Metal Beams";
                it0.count = 2;
                s0.items.push_back(it0);
                p3Logi.route.stops.push_back(s0);
            }

            SaveState p3Save = msSave;
            p3Save.slotIndex = 130;
            p3Save.carriedCargos.clear();
            p3Save.carriedCargos["CargoMetalBeams"] =
                CarriedCargo{"CargoMetalBeams", 1, 0, 0.0f};
            p3Save.totalCarriedUnits = 1;
            p3Save.worldCargoPositionsValid = true;
            p3Save.worldCargoPositions.clear();

            GameState p3Gs = hudGs;
            p3Gs.valid = true;
            p3Gs.fuelValid = true;
            p3Gs.fuelCur = 225.0f;
            p3Gs.fuelMax = 300.0f;
            p3Gs.fuelRangeKm = 5.4f;
            p3Gs.position = Vec3{p3Leg.points[5].x, 0.0f, p3Leg.points[5].z};
            p3Gs.forward = Vec3{1.0f, 0.0f, 0.0f};  // Facing exact East so E aligns dead center
            p3Gs.speedKmh = 23.0f;
            p3Gs.rollDeg = 3.0f;

            HudRuntimeState p3State;
            OverlayFeedback p3Fb;
            auto makeP3Frame = [&](const Config& c, const GameState& g) -> OverlayFrame {
                OverlayFrame f;
                f.gs = &g;
                f.save = &p3Save;
                f.cfg = &c;
                f.level = &pedro;
                f.mapTex = kMapId;
                f.strings = &strings;
                f.fonts = &uiFonts;
                f.planner = &hudPlan;
                f.feedback = &p3Fb;
                f.worldVehicles = &worldVehicles["level_us_02_04_new"];
                f.precomputedLogi = &p3Logi;
                f.state = &p3State;
                return f;
            };

            // Verify 4-corner circular bezel micro-plates (+3deg and +28deg TIP!) stay strictly in-bounds
            GameState p3TipGs = p3Gs;
            p3TipGs.rollDeg = 28.0f;
            p3TipGs.rollRateDegPerSec = 18.0f;
            for (int corner = 0; corner < 4; ++corner) {
                Config cc = p3Cfg;
                cc.minimapCorner = corner;
                for (const GameState& gg : {p3Gs, p3TipGs}) {
                    ImGui::NewFrame();
                    DrawOverlay(makeP3Frame(cc, gg));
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

            // Fresh state for visual proof render + placedLabels scratch reuse check
            p3State.Reset();
            for (size_t i = 0; i <= 5; ++i) {
                p3Gs.position = Vec3{p3Leg.points[i].x, 0.0f, p3Leg.points[i].z};
                p3Gs.speedKmh = (i == 3) ? 5.6f : 23.0f;
                p3Gs.rollDeg = (i == 4) ? 18.0f : 3.0f;
                ImGui::NewFrame();
                DrawOverlay(makeP3Frame(p3Cfg, p3Gs));
                ImGui::Render();
            }
            p3Gs.rollDeg = 3.0f;
            p3Gs.speedKmh = 23.0f;
            ImGui::NewFrame();
            DrawOverlay(makeP3Frame(p3Cfg, p3Gs));
            ImGui::Render();
            // Player + North + Scale Bar pre-seeded into placedLabels (>=3) and zero-realloc steady state
            assert(p3State.scratch.placedLabels.size() >= 3);
            const size_t capLabels = p3State.scratch.placedLabels.capacity();

            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            ImGui::NewFrame();
            ImDrawList* bgP3 = ImGui::GetBackgroundDrawList();
            bgP3->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                          IM_COL32(28, 36, 46, 255), IM_COL32(24, 32, 42, 255),
                                          IM_COL32(42, 46, 44, 255), IM_COL32(36, 40, 38, 255));
            DrawOverlay(makeP3Frame(p3Cfg, p3Gs));
            ImGui::Render();
            assert(p3State.scratch.placedLabels.capacity() == capLabels);

            const ImDrawData* p3Dd = ImGui::GetDrawData();
            int p3Vtx = 0;
            for (int li = 0; li < p3Dd->CmdListsCount; ++li) {
                p3Vtx += p3Dd->CmdLists[li]->VtxBuffer.Size;
            }
            ImageRGBA p3Img{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
            Rasterize(p3Dd, p3Img, {{kFontId, &fontImg}, {kMapId, &mapImg}});
            assert(stbi_write_png("/tmp/polish_iter3.png", p3Img.w, p3Img.h, 4, p3Img.px.data(),
                                  p3Img.w * 4) != 0);

            std::cout << "[PASS] C++20 Polish Pass #3 verified ("
                      << "CompassClearance mid=" << midA
                      << ", placedLabels=" << p3State.scratch.placedLabels.size()
                      << "/cap=" << capLabels
                      << ", 4-corner bezel plates ok, vtx=" << p3Vtx
                      << ", PNG=/tmp/polish_iter3.png)\n";
        }

        // 31. Structured 4-Tier Minimap Icon Taxonomy, Zoom-Stable Scale & Pass-By Clarity:
        //   (a) ClassifyZoneIcon priority & hybrid zone disambiguation (Service > Logistics > Ambient)
        //   (b) Zoom-stable MinimapIconRadiusPx (invariant across zoom/distance) & outer-rim edge fade
        //   (c) FormatPassByLandmarkLabel deduplication
        //   (d) Full landmark showcase render (/tmp/minimap_icons_verify.png) with all 8 pictorial badges
        {
            // 31a. Category & hybrid-zone priority tests
            auto mkZone = [](const std::string& id, const std::string& lbl, float x, float z,
                             std::vector<std::string> types, bool hasLoads = false,
                             bool hasCrafts = false) {
                Zone zn;
                zn.name = id;
                zn.label = lbl;
                zn.x = x;
                zn.z = z;
                zn.types = std::move(types);
                zn.typeMask = ComputeZoneTypeMask(zn.types);
                if (hasLoads) zn.loads.push_back(ZoneCargo{"CargoWoodenPlanks", -1});
                if (hasCrafts) {
                    CraftRecipe cr;
                    cr.output = "CargoCabin";
                    zn.crafts.push_back(cr);
                }
                return zn;
            };

            const Zone zFuelHybrid = mkZone("Z_FUEL", "North Station", 85.0f, -55.0f,
                                            {"dropoff", "fuel"});
            const Zone zGarage = mkZone("Z_GARAGE", "Pedro Garage", -95.0f, -60.0f, {"garage"});
            const Zone zTrailer = mkZone("Z_TRAILER", "Trailer Store", -115.0f, 30.0f, {"trailer"});
            const Zone zGateway = mkZone("Z_GW", "Tunnel to White Valley", 125.0f, 45.0f,
                                         {"gateway"});
            const Zone zWarehouse = mkZone("Z_WH", "Timber Depot", 70.0f, 75.0f, {"pickup"}, true);
            const Zone zCraft = mkZone("Z_CRAFT", "Cabin Factory", -45.0f, 105.0f, {"pickup"}, false,
                                       true);
            const Zone zTower = mkZone("Z_WT", "Ridge Watchtower", -15.0f, -110.0f, {"watchpoint"});
            const Zone zUpgrade = mkZone("Z_UPG", "AWD Upgrade", 35.0f, -115.0f, {"upgrade"});
            const Zone zDropAmb = mkZone("Z_AMB1", "Mud Site", 50.0f, 15.0f, {"dropoff"});
            const Zone zObjAmb = mkZone("Z_AMB2", "Check Point", -50.0f, -15.0f, {"objective"});

            Config allOnCfg = hudCfg;
            allOnCfg.showGateway = true;

            const ClassifiedZoneIcon cFuel = ClassifyZoneIcon(zFuelHybrid, allOnCfg);
            assert(cFuel.visible && cFuel.category == MinimapIconCategory::Service &&
                   cFuel.glyph == MinimapZoneGlyph::Fuel);
            const ClassifiedZoneIcon cGarage = ClassifyZoneIcon(zGarage, allOnCfg);
            assert(cGarage.visible && cGarage.category == MinimapIconCategory::Service &&
                   cGarage.glyph == MinimapZoneGlyph::Garage);
            const ClassifiedZoneIcon cTrl = ClassifyZoneIcon(zTrailer, allOnCfg);
            assert(cTrl.visible && cTrl.category == MinimapIconCategory::Service &&
                   cTrl.glyph == MinimapZoneGlyph::TrailerStore);
            const ClassifiedZoneIcon cGw = ClassifyZoneIcon(zGateway, allOnCfg);
            assert(cGw.visible && cGw.category == MinimapIconCategory::Service &&
                   cGw.glyph == MinimapZoneGlyph::Gateway);
            // Respects Config::showGateway=false toggle cleanly
            assert(!ClassifyZoneIcon(zGateway, hudCfg).visible);
            const ClassifiedZoneIcon cWh = ClassifyZoneIcon(zWarehouse, allOnCfg);
            assert(cWh.visible && cWh.category == MinimapIconCategory::Logistics &&
                   cWh.glyph == MinimapZoneGlyph::Warehouse);
            const ClassifiedZoneIcon cCraft = ClassifyZoneIcon(zCraft, allOnCfg);
            assert(cCraft.visible && cCraft.category == MinimapIconCategory::Logistics &&
                   cCraft.glyph == MinimapZoneGlyph::CraftYard);
            const ClassifiedZoneIcon cWt = ClassifyZoneIcon(zTower, allOnCfg);
            assert(cWt.visible && cWt.category == MinimapIconCategory::Logistics &&
                   cWt.glyph == MinimapZoneGlyph::Watchtower);
            const ClassifiedZoneIcon cUpg = ClassifyZoneIcon(zUpgrade, allOnCfg);
            assert(cUpg.visible && cUpg.category == MinimapIconCategory::Logistics &&
                   cUpg.glyph == MinimapZoneGlyph::Upgrade);
            const ClassifiedZoneIcon cAmb = ClassifyZoneIcon(zDropAmb, allOnCfg);
            assert(cAmb.visible && cAmb.category == MinimapIconCategory::Ambient &&
                   cAmb.glyph == MinimapZoneGlyph::Dropoff);

            // 31b. Zoom-stable radii & strict visual hierarchy
            const float rAmb0 = MinimapIconRadiusPx(MinimapIconCategory::Ambient, 0, 1.0f);
            const float rLog0 = MinimapIconRadiusPx(MinimapIconCategory::Logistics, 0, 1.0f);
            const float rSrv0 = MinimapIconRadiusPx(MinimapIconCategory::Service, 0, 1.0f);
            const float rMis0 = MinimapIconRadiusPx(MinimapIconCategory::Mission, 0, 1.0f);
            const float rAct0 = MinimapIconRadiusPx(MinimapIconCategory::ActiveNav, 0, 1.0f);
            assert(rAmb0 < rLog0 && rLog0 < rSrv0 && rSrv0 < rAct0 && rMis0 < rAct0);
            // Cruising (0) and Regional (1) keep identical pixel radii -> zero zoom wobble!
            assert(MinimapIconRadiusPx(MinimapIconCategory::Service, 1, 1.0f) == rSrv0);
            assert(MinimapIconRadiusPx(MinimapIconCategory::Logistics, 1, 1.0f) == rLog0);
            assert(MinimapIconRadiusPx(MinimapIconCategory::ActiveNav, 1, 1.0f) == rAct0);
            // Outer-rim edge fade only triggers beyond 82% of minimap radius
            assert(MinimapRimEdgeAlpha(100.0f, 200.0f, false) == 1.0f);
            assert(MinimapRimEdgeAlpha(160.0f, 200.0f, false) == 1.0f);
            assert(MinimapRimEdgeAlpha(196.0f, 200.0f, false) < 0.75f);

            // 31c. Pass-by landmark label deduplication
            assert(FormatPassByLandmarkLabel("Fuel", "North Station") == "Fuel · North Station");
            assert(FormatPassByLandmarkLabel("Fuel", "Gas Station") == "Gas Station");
            assert(FormatPassByLandmarkLabel("Warehouse", "Timber Warehouse") ==
                   "Timber Warehouse");
            assert(FormatPassByLandmarkLabel("Gateway", "Tunnel to White Valley") ==
                   "Tunnel to White Valley");
            assert(FormatPassByLandmarkLabel("Trailers", "Trailer Store") == "Trailer Store");

            // 31d. Visual Landmark Showcase Render (all 8 pictorial badges + ambient + active stop)
            LevelInfo iconShowcase = pedro;
            iconShowcase.id = "level_icon_showcase";
            iconShowcase.zones = {zDropAmb, zObjAmb, zWarehouse, zCraft, zTower,
                                  zUpgrade, zFuelHybrid, zGarage, zTrailer, zGateway};
            iconShowcase.zoneIndex.clear();
            for (size_t i = 0; i < iconShowcase.zones.size(); ++i) {
                iconShowcase.zoneIndex[iconShowcase.zones[i].name] = i;
            }

            GameState iconGs = hudGs;
            iconGs.valid = true;
            iconGs.levelId = iconShowcase.id;
            iconGs.position = Vec3{0.0f, 0.0f, 0.0f};
            iconGs.forward = Vec3{0.0f, 0.0f, -1.0f};  // Facing North so map is intuitive
            iconGs.speedKmh = 18.0f;
            iconGs.rollDeg = 2.0f;
            iconGs.fuelValid = true;
            iconGs.fuelCur = 220.0f;
            iconGs.fuelMax = 300.0f;
            iconGs.fuelRangeKm = 5.4f;

            MapLogistics iconLogi;
            iconLogi.tracked.hasTracked = true;
            iconLogi.tracked.onCurrentMap = true;
            iconLogi.tracked.title = "Landmark Clarity Check";
            iconLogi.tracked.capacityKnown = true;
            iconLogi.tracked.capacitySlots = 4;
            iconLogi.tracked.truckCapacitySlots = 2;
            iconLogi.tracked.trailerCapacitySlots = 2;
            iconLogi.tracked.trailerAttached = true;
            iconLogi.tracked.occupiedSlots = 2;
            iconLogi.route.active = true;
            iconLogi.route.activeStopIndex = 0;
            {
                RouteStop s1;
                s1.stepNumber = 1;
                s1.kind = RouteStopKind::Pickup;
                s1.zoneId = "Z_STOP1";
                s1.zoneName = "Sawmill";
                s1.x = 0.0f;
                s1.z = -145.0f;
                s1.distFromPlayer = 145.0f;
                s1.relAngleFromPlayer = 0.0f;
                iconLogi.route.stops.push_back(s1);
            }

            Config iconCfg = allOnCfg;
            iconCfg.minimapEnabled = true;
            iconCfg.circularMinimap = true;
            iconCfg.rotateWithPlayer = false;  // North-up for crystal-clear visual inspection
            iconCfg.zoomMeters = 200.0f;
            iconCfg.minimapZoomStep = 0;
            iconCfg.minimapSize = 310.0f;
            iconCfg.showMinimapLabels = true;
            iconCfg.showInstruments = true;

            HudRuntimeState iconState;
            OverlayFeedback iconFb;
            OverlayFrame iconFrame;
            iconFrame.gs = &iconGs;
            iconFrame.save = &msSave;
            iconFrame.cfg = &iconCfg;
            iconFrame.level = &iconShowcase;
            iconFrame.mapTex = kMapId;
            iconFrame.strings = &strings;
            iconFrame.fonts = &uiFonts;
            iconFrame.planner = &hudPlan;
            iconFrame.feedback = &iconFb;
            iconFrame.precomputedLogi = &iconLogi;
            iconFrame.state = &iconState;

            // Warm up and verify visibleZones scratch buffer stability (zero steady-state reallocs)
            ImGui::NewFrame();
            DrawOverlay(iconFrame);
            ImGui::Render();
            assert(iconState.scratch.visibleZones.size() == 10);
            const size_t capZones = iconState.scratch.visibleZones.capacity();

            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            ImGui::NewFrame();
            ImDrawList* bgIcon = ImGui::GetBackgroundDrawList();
            bgIcon->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                            IM_COL32(28, 36, 46, 255), IM_COL32(24, 32, 42, 255),
                                            IM_COL32(42, 46, 44, 255), IM_COL32(36, 40, 38, 255));
            DrawOverlay(iconFrame);
            ImGui::Render();
            assert(iconState.scratch.visibleZones.capacity() == capZones);

            const ImDrawData* iconDd = ImGui::GetDrawData();
            int iconVtx = 0;
            for (int li = 0; li < iconDd->CmdListsCount; ++li) {
                const ImDrawList* cl = iconDd->CmdLists[li];
                iconVtx += cl->VtxBuffer.Size;
                for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                    const ImVec2& p = cl->VtxBuffer[vi].pos;
                    assert(std::isfinite(p.x) && std::isfinite(p.y));
                    assert(p.x >= -1.0f && p.x <= 1921.0f && p.y >= -1.0f && p.y <= 1081.0f);
                }
            }
            ImageRGBA iconImg{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
            Rasterize(iconDd, iconImg, {{kFontId, &fontImg}, {kMapId, &mapImg}});
            assert(stbi_write_png("/tmp/minimap_icons_verify.png", iconImg.w, iconImg.h, 4,
                                  iconImg.px.data(), iconImg.w * 4) != 0);

            std::cout << "[PASS] C++20 Structured Minimap Icons verified ("
                      << "4-tier z-order, zoom-stable radii=" << rAmb0 << "/" << rLog0 << "/"
                      << rSrv0 << "/" << rAct0 << "px, visZones="
                      << iconState.scratch.visibleZones.size() << "/cap=" << capZones
                      << ", vtx=" << iconVtx << ", PNG=/tmp/minimap_icons_verify.png)\n";
        }

        // --- 32. General UX Polish: F12 Pagination Fix, Legend & Keys Tab, Key Formatting & Toasts ---
        {
            // 32a. Pure FormatVirtualKeyName unit tests
            assert(FormatVirtualKeyName(0x70) == "F1");
            assert(FormatVirtualKeyName(0x71) == "F2");
            assert(FormatVirtualKeyName(0x7B) == "F12");
            assert(FormatVirtualKeyName('0') == "0");
            assert(FormatVirtualKeyName('A') == "A");
            assert(FormatVirtualKeyName(0x2D) == "INS");
            assert(FormatVirtualKeyName(0x21) == "PGUP");
            assert(FormatVirtualKeyName(0x22) == "PGDN");
            assert(FormatVirtualKeyName(0x1B) == "ESC");
            assert(FormatVirtualKeyName(0xBB) == "+");
            assert(FormatVirtualKeyName(0xBD) == "-");
            assert(FormatVirtualKeyName(0xDB) == "[");
            assert(FormatVirtualKeyName(0xDD) == "]");
            assert(FormatVirtualKeyName(0xBF) == "/");
            assert(FormatVirtualKeyName(0) == "UNBOUND");
            assert(FormatVirtualKeyName(0x99) == "0x99");

            // 32b. Pure EvaluateToastVisual & ClampBoardPage unit tests
            const ToastVisual tvZero = EvaluateToastVisual(0.0f, 2.4f);
            assert(tvZero.alpha == 0.0f);
            const ToastVisual tvEnter = EvaluateToastVisual(2.35f, 2.4f);
            assert(tvEnter.alpha > 0.4f && tvEnter.alpha < 0.99f && tvEnter.offsetY < 0.0f);
            const ToastVisual tvHold = EvaluateToastVisual(1.5f, 2.4f);
            assert(tvHold.alpha == 1.0f && std::fabs(tvHold.offsetY) < 0.01f);
            const ToastVisual tvExit = EvaluateToastVisual(0.25f, 2.4f);
            assert(tvExit.alpha > 0.45f && tvExit.alpha < 0.55f && std::fabs(tvExit.offsetY) < 0.01f);
            assert(ClampBoardPage(-2, 5) == 0);
            assert(ClampBoardPage(2, 5) == 2);
            assert(ClampBoardPage(99, 5) == 4);
            assert(ClampBoardPage(3, 1) == 0);

            // 32c. Verify F12 Dispatch Board pagination populates feedback.maxBoardPage > 0 on multi-page
            //      missions AND resets to 0 when closed!
            MapLogistics multiPageLogi;
            for (int mi = 0; mi < 26; ++mi) {
                MissionBoardEntry me;
                me.questId = "TEST_M_" + std::to_string(mi);
                me.title = "Contract Haul #" + std::to_string(mi + 1);
                me.lifecycle = MissionLifecycle::ContractReady;
                me.nearestDistMeters = 150.0f + static_cast<float>(mi) * 45.0f;
                me.progressSummary = "Metal Beams x2";
                me.rewardMoney = 3500;
                multiPageLogi.progression.missions.push_back(me);
            }
            multiPageLogi.watchpointsDone = 3;
            multiPageLogi.watchpointsTotal = 5;
            multiPageLogi.upgradesDone = 2;
            multiPageLogi.upgradesTotal = 4;
            multiPageLogi.tasksDone = 7;
            multiPageLogi.tasksTotal = 18;

            Config boardCfg = hudCfg;
            boardCfg.showLogisticsBoard = true;
            boardCfg.boardTab = 1;  // Missions tab -> 26 items spans multiple pages

            HudRuntimeState boardState;
            boardState.milestones.session.missionsCompleted = 2;
            boardState.milestones.session.cargoUnitsDelivered = 6;
            boardState.milestones.session.distanceDrivenMeters = 3420.0f;

            RoutePlannerState boardPlan = hudPlan;
            boardPlan.autoBundle = true;
            boardPlan.slotBudgetManual = true;
            boardPlan.slotBudget = 6;

            OverlayFeedback boardFb;
            OverlayFrame boardFrame;
            boardFrame.gs = &hudGs;
            boardFrame.save = &msSave;
            boardFrame.cfg = &boardCfg;
            boardFrame.level = &pedro;
            boardFrame.mapTex = kMapId;
            boardFrame.strings = &strings;
            boardFrame.fonts = &uiFonts;
            boardFrame.planner = &boardPlan;
            boardFrame.feedback = &boardFb;
            boardFrame.precomputedLogi = &multiPageLogi;
            boardFrame.boardPage = 1;
            boardFrame.state = &boardState;

            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            ImGui::NewFrame();
            DrawOverlay(boardFrame);
            ImGui::Render();
            assert(boardFb.maxBoardPage >= 1);  // Pagination bug fixed!

            // Closing the board resets feedback.maxBoardPage cleanly back to 0
            boardCfg.showLogisticsBoard = false;
            ImGui::NewFrame();
            DrawOverlay(boardFrame);
            ImGui::Render();
            assert(boardFb.maxBoardPage == 0);

            // 32d. Render Tab 3 (LEGEND & KEYS) + long bounded toast pill and rasterize for visual review
            boardCfg.showLogisticsBoard = true;
            boardCfg.boardTab = 3;
            UiToast longToast;
            longToast.text =
                "Board: Legend & Keys · Live custom bindings & zoom-stable minimap badges";
            longToast.remainingSec = 1.6f;
            longToast.totalDurationSec = 2.4f;
            longToast.accent = IM_COL32(64, 198, 255, 255);
            boardFrame.toast = &longToast;

            ImGui::NewFrame();
            ImDrawList* bgLeg = ImGui::GetBackgroundDrawList();
            bgLeg->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                           IM_COL32(34, 42, 54, 255), IM_COL32(26, 34, 44, 255),
                                           IM_COL32(52, 56, 54, 255), IM_COL32(44, 48, 46, 255));
            DrawOverlay(boardFrame);
            ImGui::Render();
            assert(boardFb.maxBoardPage == 0);

            const ImDrawData* legDd = ImGui::GetDrawData();
            int legVtx = 0;
            for (int li = 0; li < legDd->CmdListsCount; ++li) {
                const ImDrawList* cl = legDd->CmdLists[li];
                legVtx += cl->VtxBuffer.Size;
                for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                    const ImVec2& p = cl->VtxBuffer[vi].pos;
                    assert(std::isfinite(p.x) && std::isfinite(p.y));
                    assert(p.x >= -1.0f && p.x <= 1921.0f && p.y >= -1.0f && p.y <= 1081.0f);
                }
            }
            assert(legVtx > 800);
            ImageRGBA legImg{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
            Rasterize(legDd, legImg, {{kFontId, &fontImg}, {kMapId, &mapImg}});
            assert(stbi_write_png("/tmp/board_legend_verify.png", legImg.w, legImg.h, 4,
                                  legImg.px.data(), legImg.w * 4) != 0);

            std::cout << "[PASS] C++20 UX Polish (F12 Pagination Fix maxPage=" << 1
                      << "+, Legend & Keys Tab vtx=" << legVtx
                      << ", FormatVirtualKeyName, EvaluateToastVisual, "
                         "PNG=/tmp/board_legend_verify.png) verified\n";
        }

        // --- 33. C++20 HUD Motion Engine & Choreographed In-Game UI Verification ---
        {
            // 33a. Pure hud_motion unit tests
            // (1) SpringScalar: FPS invariance, critical/under/overdamped regimes, StepAngle, NaN
            {
                hud_motion::SpringScalar s30, s120, s144;
                s30.Snap(0.0f);
                s120.Snap(0.0f);
                s144.Snap(0.0f);
                float maxCrit = 0.0f;
                for (int i = 0; i < 6; ++i) {
                    const float v = s30.Step(100.0f, 1.0f / 30.0f, 441.0f, 42.0f);
                    maxCrit = std::max(maxCrit, v);
                }
                for (int i = 0; i < 24; ++i) s120.Step(100.0f, 1.0f / 120.0f, 441.0f, 42.0f);
                for (int i = 0; i < 29; ++i) s144.Step(100.0f, 1.0f / 144.0f, 441.0f, 42.0f);
                assert(maxCrit <= 100.001f);  // critically damped: zero overshoot
                assert(std::fabs(s30.value - s120.value) < 0.01f);
                assert(std::fabs(s30.value - s144.value) < 0.5f);

                hud_motion::SpringScalar under;
                under.Snap(0.0f);
                float maxUnder = 0.0f;
                for (int i = 0; i < 120; ++i) {
                    maxUnder = std::max(maxUnder, under.Step(100.0f, 1.0f / 60.0f, 300.0f, 14.0f));
                }
                assert(maxUnder > 102.0f);  // slight spring overshoot before settle
                assert(under.IsSettled(100.0f));

                hud_motion::SpringScalar over;
                over.Snap(0.0f);
                float maxOver = 0.0f;
                for (int i = 0; i < 150; ++i) {
                    maxOver = std::max(maxOver, over.Step(100.0f, 1.0f / 60.0f, 200.0f, 45.0f));
                }
                assert(maxOver <= 100.001f && over.IsSettled(100.0f));

                hud_motion::SpringScalar ang;
                ang.Snap(3.05f);
                for (int i = 0; i < 4; ++i) {
                    const float a = ang.StepAngle(-3.05f, 1.0f / 60.0f, 260.0f, 32.0f);
                    assert(std::fabs(a) > 2.95f && std::fabs(a) <= 3.15f);  // crossed pi, not 0!
                }
                const float nanV =
                    s30.Step(std::numeric_limits<float>::quiet_NaN(), 1.0f / 60.0f, 260.0f, 32.0f);
                assert(std::isfinite(nanV));
                assert(std::fabs(s30.Step(55.0f, 0.0f) - 55.0f) < 1e-4f);
            }

            // (2) OlaScalar: exact C1 cubic Hermite position & velocity continuity on retarget
            {
                hud_motion::OlaScalar ola;
                ola.Snap(0.0f);
                ola.SetTarget(100.0f, 0.40f);
                for (int i = 0; i < 12; ++i) ola.Advance(1.0f / 120.0f);  // t = 0.10s
                const float posBefore = ola.Value();
                const float velBefore = ola.Velocity();
                assert(posBefore > 10.0f && posBefore < 50.0f && velBefore > 100.0f);

                ola.SetTarget(20.0f, 0.30f);
                assert(std::fabs(ola.Value() - posBefore) < 1e-5f);
                assert(std::fabs(ola.Velocity() - velBefore) < 1e-5f);
                const float dtEps = 1.0f / 600.0f;
                const float posAfter = ola.Advance(dtEps);
                const float slope = (posAfter - posBefore) / dtEps;
                assert(std::fabs(slope - velBefore) < 5.0f);  // C1 continuous derivative!
                for (int i = 0; i < 30; ++i) ola.Advance(1.0f / 60.0f);
                assert(ola.IsSettled() && std::fabs(ola.Value() - 20.0f) < 1e-3f);
            }

            // (3) OdometerState & StaggerProgress
            {
                hud_motion::OdometerState odo;
                odo.Update("9 km/h", 9.0f, 1.0f / 60.0f, 0.24f);
                assert(odo.initialized && !odo.AnyRolling());
                odo.Update("10 km/h", 10.0f, 1.0f / 60.0f, 0.24f);
                assert(odo.AnyRolling() && odo.digitCount == 2);
                assert(odo.digits[0].prevChar == '9' && odo.digits[0].curChar == '0' &&
                       odo.digits[0].dir == 1);
                assert(odo.digits[1].prevChar == ' ' && odo.digits[1].curChar == '1' &&
                       odo.digits[1].dir == 1);
                for (int i = 0; i < 20; ++i) odo.Update("10 km/h", 10.0f, 1.0f / 60.0f, 0.24f);
                assert(!odo.AnyRolling());

                odo.Update("100m", 100.0f, 0.0f, 0.24f);  // dt=0 instant snap
                assert(!odo.AnyRolling() && odo.digitCount == 3);
                odo.Update("99m", 99.0f, 1.0f / 60.0f, 0.24f);
                assert(odo.AnyRolling() && odo.digits[0].dir == -1 && odo.digits[1].dir == -1);

                const float sp0 = hud_motion::StaggerProgress(0.12f, 0, 0.05f, 0.20f);
                const float sp1 = hud_motion::StaggerProgress(0.12f, 1, 0.05f, 0.20f);
                const float sp2 = hud_motion::StaggerProgress(0.12f, 2, 0.05f, 0.20f);
                assert(sp0 > sp1 && sp1 > sp2 && sp2 >= 0.0f);
            }

            // 33b. Live multi-frame animated DrawOverlay integration & vertex bounds verification
            auto checkDrawDataBounds = [](const ImDrawData* dd) -> int {
                int vtx = 0;
                for (int li = 0; li < dd->CmdListsCount; ++li) {
                    const ImDrawList* cl = dd->CmdLists[li];
                    vtx += cl->VtxBuffer.Size;
                    for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                        const ImVec2& p = cl->VtxBuffer[vi].pos;
                        assert(std::isfinite(p.x) && std::isfinite(p.y));
                        assert(p.x >= -1.0f && p.x <= 1921.0f && p.y >= -1.0f && p.y <= 1081.0f);
                    }
                }
                return vtx;
            };

            HudRuntimeState animState;
            Config animCfg = hudCfg;
            animCfg.circularMinimap = true;
            animCfg.showInstruments = true;
            animCfg.showNearbyNeeds = true;
            animCfg.showBreadcrumbs = true;

            GameState animGs = hudGs;
            animGs.speedKmh = 9.0f;
            animGs.rollDeg = 4.0f;
            animGs.pitchDeg = 2.0f;

            SaveState animSave = msSave;
            animSave.totalCarriedUnits = 1;
            MapLogistics animLogiA = hudLogi;
            const RoadPathResult pedroLeg =
                pedro.roadGrid->FindPath(-365.0f, -111.0f, 324.8f, -175.1f);
            if (pedroLeg.valid && pedroLeg.points.size() >= 2) {
                animLogiA.route.stops[1].legPoints = pedroLeg.points;
                animLogiA.route.stops[1].x = pedroLeg.points.back().x;
                animLogiA.route.stops[1].z = pedroLeg.points.back().z;
            }
            animLogiA.route.stops[1].distFromPlayer = 100.0f;

            UiToast toastA;
            toastA.text = "Route selected: Deliver Wooden Planks -> Factory";
            toastA.remainingSec = 2.1f;
            toastA.totalDurationSec = 2.4f;
            toastA.accent = IM_COL32(236, 179, 32, 255);

            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            io.DeltaTime = 1.0f / 60.0f;

            OverlayFrame af;
            af.gs = &animGs;
            af.save = &animSave;
            af.cfg = &animCfg;
            af.level = &pedro;
            af.mapTex = kMapId;
            af.strings = &strings;
            af.fonts = &uiFonts;
            af.planner = &hudPlan;
            af.toast = &toastA;
            af.worldVehicles = &worldVehicles["level_us_02_04_new"];
            af.precomputedLogi = &animLogiA;
            af.state = &animState;

            // Prime frame 1 (sets baseline keys so frame 2 transitions trigger cleanly)
            ImGui::NewFrame();
            DrawOverlay(af);
            ImGui::Render();
            assert(checkDrawDataBounds(ImGui::GetDrawData()) > 400);

            // Switch active stop + increment cargo + change speed (9->28) + overwrite toast!
            MapLogistics animLogiB = animLogiA;
            animLogiB.route.activeStopIndex = 2;  // Stop #3 Fuel Station
            animLogiB.route.stops[2].distFromPlayer = 99.0f;
            animLogiB.route.stops[2].legPoints = animLogiA.route.stops[1].legPoints;
            animLogiB.afterDrop.valid = false;
            animGs.speedKmh = 28.0f;
            animGs.rollDeg = 16.0f;
            animGs.pitchDeg = -7.0f;
            animSave.totalCarriedUnits = 2;

            UiToast toastB;
            toastB.text = "Auto-Bundle Active · +Fuel Pit Stop · 2 slots loaded";
            toastB.remainingSec = 2.22f;
            toastB.totalDurationSec = 2.4f;
            toastB.accent = IM_COL32(52, 211, 153, 255);

            // Inject an active MilestoneBanner mid-choreography via PushBanner()
            {
                MilestoneBanner mb;
                mb.kind = MilestoneKind::MissionComplete;
                mb.kicker = "CONTRACT COMPLETE";
                mb.headline = "TIMBER MILL SUPPLY";
                mb.subline = "+$4,800  ·  Stop #3 Auto-Locked";
                mb.elapsedSec = 0.05f;
                mb.durationSec = 3.2f;
                animState.milestones.PushBanner(std::move(mb));
            }

            af.save = &animSave;
            af.precomputedLogi = &animLogiB;
            af.toast = &toastB;

            // Step 12 frames (0.20s): verify live mid-flight motion states & render visual proof
            int driveVtx = 0;
            for (int f = 0; f < 12; ++f) {
                toastB.remainingSec = std::max(0.2f, toastB.remainingSec - 1.0f / 60.0f);
                ImGui::NewFrame();
                if (f == 8) {
                    ImDrawList* bgDrv = ImGui::GetBackgroundDrawList();
                    bgDrv->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                                   IM_COL32(28, 36, 48, 255),
                                                   IM_COL32(22, 28, 38, 255),
                                                   IM_COL32(46, 52, 54, 255),
                                                   IM_COL32(38, 44, 46, 255));
                }
                DrawOverlay(af);
                ImGui::Render();
                const int fv = checkDrawDataBounds(ImGui::GetDrawData());
                if (f == 0) {
                    assert(animState.compass.stopSwapSec < 0.30f);
                    assert(animState.toastStack.ghostFadeSec > 0.0f);
                    assert(animState.minimap.speedOdo.AnyRolling());
                    assert(animState.cargoBay.loadPulseSec < 0.48f);
                }
                if (f == 8) {
                    driveVtx = fv;
                    ImageRGBA drvImg{1920, 1080,
                                     std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
                    Rasterize(ImGui::GetDrawData(), drvImg,
                              {{kFontId, &fontImg}, {kMapId, &mapImg}});
                    assert(stbi_write_png("/tmp/hud_motion_drive.png", drvImg.w, drvImg.h, 4,
                                          drvImg.px.data(), drvImg.w * 4) != 0);
                }
            }
            assert(driveVtx > 500);
            assert(animState.minimap.rollSpring.value > 6.0f &&
                   animState.minimap.rollSpring.value <= 17.5f);

            // Stopped Drawer + F12 Dispatch Board sliding tab pill & staggered tile proof
            animState.milestones.queue.clear();
            af.toast = nullptr;
            animGs.speedKmh = 0.0f;
            for (int f = 0; f < 105; ++f) {  // 1.75s stationary -> drawer opens & cascades
                ImGui::NewFrame();
                DrawOverlay(af);
                ImGui::Render();
                checkDrawDataBounds(ImGui::GetDrawData());
            }
            assert(animState.drawer.drawerAnim > 0.5f);

            // Open F12 Board on Tab 1 -> switch to Tab 0 mid-glide so tabPillX & tile stagger are visible
            animCfg.showLogisticsBoard = true;
            animCfg.boardTab = 1;
            for (int f = 0; f < 12; ++f) {
                ImGui::NewFrame();
                DrawOverlay(af);
                ImGui::Render();
                checkDrawDataBounds(ImGui::GetDrawData());
            }
            const float tab1PillX = animState.board.tabPillX.value;
            animCfg.boardTab = 0;
            int boardVtx = 0;
            for (int f = 0; f < 4; ++f) {
                ImGui::NewFrame();
                if (f == 3) {
                    ImDrawList* bgBrd = ImGui::GetBackgroundDrawList();
                    bgBrd->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                                   IM_COL32(28, 36, 48, 255),
                                                   IM_COL32(22, 28, 38, 255),
                                                   IM_COL32(46, 52, 54, 255),
                                                   IM_COL32(38, 44, 46, 255));
                }
                DrawOverlay(af);
                ImGui::Render();
                boardVtx = checkDrawDataBounds(ImGui::GetDrawData());
            }
            // Sliding pill actively moved leftward from Tab 1 toward Tab 0
            assert(animState.board.tabPillX.value < tab1PillX - 10.0f);
            assert(animState.board.tabElapsedSec < 0.25f);
            {
                ImageRGBA brdImg{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
                Rasterize(ImGui::GetDrawData(), brdImg, {{kFontId, &fontImg}, {kMapId, &mapImg}});
                assert(stbi_write_png("/tmp/hud_motion_board.png", brdImg.w, brdImg.h, 4,
                                      brdImg.px.data(), brdImg.w * 4) != 0);
            }

            // Benchmark 60 animated frames of DrawOverlay() CPU latency (< 5000 us/frame)
            animCfg.showLogisticsBoard = false;
            const auto tStart = std::chrono::steady_clock::now();
            for (int f = 0; f < 60; ++f) {
                animGs.speedKmh = 18.0f + static_cast<float>(f % 15);
                ImGui::NewFrame();
                DrawOverlay(af);
                ImGui::Render();
            }
            const auto tEnd = std::chrono::steady_clock::now();
            const double usPerFrame =
                std::chrono::duration<double, std::micro>(tEnd - tStart).count() / 60.0;
            assert(usPerFrame < 5000.0);

            // Reset() cleanly wipes all new motion fields
            animState.Reset();
            assert(!animState.board.wasOpen && !animState.board.tabPillInit);
            assert(animState.toastStack.activeText.empty() &&
                   animState.toastStack.ghostFadeSec == 0.0f);
            assert(!animState.minimap.speedOdo.initialized && !animState.compass.distOdo.initialized);
            assert(!animState.compass.pillWidthOla.initialized &&
                   !animState.cargoBay.bayWidthOla.initialized);
            assert(!animState.drawer.drawerSpring.initialized);

            std::cout << "[PASS] C++20 HUD Motion Architecture verified (driveVtx=" << driveVtx
                      << ", boardVtx=" << boardVtx << ", DrawOverlay=" << static_cast<int>(usPerFrame)
                      << " us/frame, PNG=/tmp/hud_motion_drive.png & /tmp/hud_motion_board.png)\n";
        }

        // 34. Regression Suite: Island Lake (Lumber Mill Revival) Loose World Cargo + Gateway Routing
        //     Reproduces exact user bug: tracking US_01_03_LUMBER_MILL_REACTIVATION_OBJ Stage 2/2
        //     (Concrete Blocks 0/2, Metal Planks 1/1 done) parked 22m from Broken Lumber Mill with
        //     an empty 2-slot truck. Previously routed directly to "DELIVER Broken Lumber Mill 0/2".
        {
            LevelInfo islandLake, smithvilleDam;
            assert(LoadLevel(dataDir, "level_us_01_03", islandLake));
            assert(LoadLevel(dataDir, "level_us_01_02", smithvilleDam));
            {
                auto ilGrid = std::make_shared<RoadNavGrid>();
                assert(ilGrid->LoadFromFile((dataDir / "roads" / "level_us_01_03.rnav").string()));
                islandLake.roadGrid = ilGrid;
            }

            int ilw = 0, ilh = 0, ilch = 0;
            unsigned char* ilpx = stbi_load((dataDir / islandLake.image).c_str(), &ilw, &ilh, &ilch, 4);
            assert(ilpx != nullptr);
            ImageRGBA islandMapImg{
                ilw, ilh, std::vector<uint8_t>(ilpx, ilpx + static_cast<size_t>(ilw) * ilh * 4)};
            stbi_image_free(ilpx);
            constexpr ImTextureID kIslandMapId = 3;

            const auto& ilVehicles = worldVehicles["level_us_01_03"];
            std::vector<LevelInfo> ilSibs = {smithvilleDam};

            GameState ilGs;
            ilGs.initialized = true;
            ilGs.buildOk = true;
            ilGs.valid = true;
            ilGs.levelId = "level_us_01_03";
            // Parked 22m west of Broken Lumber Mill (482.855, -353.24), facing east
            ilGs.position = {460.855f, 10.0f, -353.24f};
            ilGs.forward = {1.0f, 0.0f, 0.0f};
            ilGs.speedKmh = 0.0f;
            ilGs.fuelValid = true;
            ilGs.fuelCur = 199.0f;
            ilGs.fuelMax = 360.0f;

            SaveState baseSave;
            baseSave.valid = true;
            baseSave.fromLiveMemory = true;
            baseSave.tracked = "US_01_03_LUMBER_MILL_REACTIVATION_OBJ";
            baseSave.trackedMap = "level_us_01_03";
            baseSave.trackedMaps.insert("level_us_01_03");
            baseSave.trackedZones = {"US_01_03_LUMBER_MILL_REACTIVATION"};
            baseSave.discovered.insert("US_01_03_LUMBER_MILL_REACTIVATION_OBJ");
            // Stage 0 complete, Stage 1 active with Metal Planks 1/1 delivered, Concrete Blocks 0/2
            ObjectiveState obj;
            obj.id = "US_01_03_LUMBER_MILL_REACTIVATION_OBJ";
            obj.map = "level_us_01_03";
            obj.activeMaps.insert("level_us_01_03");
            obj.stageIndex = 1;
            obj.zones = {"US_01_03_LUMBER_MILL_REACTIVATION"};
            obj.cargos = {
                CargoNeed{"level_us_01_03", "US_01_03_LUMBER_MILL_REACTIVATION",
                          "CargoConcreteBlocks", 0, 2, 0},
                CargoNeed{"level_us_01_03", "US_01_03_LUMBER_MILL_REACTIVATION",
                          "CargoMetalPlanks", 1, 1, 0},
            };
            baseSave.active.push_back(obj);
            baseSave.totalCarriedUnits = 0;
            baseSave.truckCargoCapacity = 2;
            baseSave.cargoCapacityValid = true;
            baseSave.cargoTelemetryValid = true;
            baseSave.worldCargoPositionsValid = true;

            Config ilCfg = hudCfg;
            ilCfg.circularMinimap = false;  // Rectangular full-map tactical view like user screenshot
            ilCfg.minimapZoomStep = 2;      // Full-map tactical view
            ilCfg.showLogisticsBoard = false;

            auto renderIslandHud = [&](const MapLogistics& logi, const SaveState& sv,
                                       const Config& cfg, const RoutePlannerState& pl,
                                       const char* pngPath) {
                HudRuntimeState st;
                RoutePlannerState plMut = pl;
                io.DisplaySize = ImVec2(1920.0f, 1080.0f);
                io.DeltaTime = 1.0f / 60.0f;
                OverlayFrame f;
                f.gs = &ilGs;
                f.save = &sv;
                f.cfg = &cfg;
                f.level = &islandLake;
                f.mapTex = kIslandMapId;
                f.strings = &strings;
                f.fonts = &uiFonts;
                f.planner = &plMut;
                f.worldVehicles = &ilVehicles;
                f.precomputedLogi = &logi;
                f.state = &st;
                for (int fr = 0; fr < 4; ++fr) {
                    ImGui::NewFrame();
                    if (fr == 3) {
                        ImDrawList* bg = ImGui::GetBackgroundDrawList();
                        bg->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                                    IM_COL32(22, 28, 36, 255),
                                                    IM_COL32(18, 22, 28, 255),
                                                    IM_COL32(34, 38, 34, 255),
                                                    IM_COL32(28, 32, 30, 255));
                    }
                    DrawOverlay(f);
                    ImGui::Render();
                }
                ImageRGBA outImg{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
                Rasterize(ImGui::GetDrawData(), outImg,
                          {{kFontId, &fontImg}, {kIslandMapId, &islandMapImg}});
                assert(stbi_write_png(pngPath, outImg.w, outImg.h, 4, outImg.px.data(),
                                      outImg.w * 4) != 0);
            };

            RoutePlannerState basePl;
            basePl.levelId = "level_us_01_03";
            basePl.autoBundle = false;
            basePl.slotBudget = 2;

            // Test A: 2 loose Concrete Blocks sitting on Island Lake's sideboard semi-trailer bed
            {
                SaveState sv = baseSave;
                sv.worldCargoPositions["CargoConcreteBlocks"] = {
                    Vec3{134.53f, 1.2f, -273.65f},
                    Vec3{137.40f, 1.2f, -273.10f},
                };
                const MapLogistics logi = BuildMapLogistics(
                    islandLake, ilGs, sv, ilCfg, strings, ilSibs, &basePl, &ilVehicles);
                assert(logi.tracked.hasTracked);
                assert(logi.tracked.cargoRows.size() == 2);
                const auto* row = &logi.tracked.cargoRows[0];
                for (const auto& r : logi.tracked.cargoRows) {
                    if (r.cargoId == "CargoConcreteBlocks") row = &r;
                }
                assert(row->cargoId == "CargoConcreteBlocks");
                assert(!row->completed);
                assert(row->hasLocalSource);
                assert(row->sourceIsWorldCargo);
                assert(row->sourceStock == 2);
                assert(row->sourceZoneName.find("Loose Cargo") != std::string::npos);

                // Route must start with PICKUP @ Loose Cargo, then DELIVER @ Broken Lumber Mill
                assert(logi.route.stops.size() >= 2);
                const auto& st0 = logi.route.stops[0];
                const auto& st1 = logi.route.stops[1];
                assert(st0.kind == RouteStopKind::Pickup);
                assert(st0.isWorldCargo);
                assert(!st0.isGateway);
                assert(std::hypot(st0.x - 135.96f, st0.z - (-273.37f)) < 5.0f);
                assert(st0.items.size() == 1 && st0.items[0].cargoId == "CargoConcreteBlocks" &&
                       st0.items[0].count == 2);
                assert(st1.kind == RouteStopKind::Dropoff);
                assert(st1.zoneId == "US_01_03_LUMBER_MILL_REACTIVATION");
                assert(st1.items.size() == 1 && st1.items[0].count == 2);
                assert(logi.route.reloadNeeded.empty());

                renderIslandHud(logi, sv, ilCfg, basePl, "/tmp/island_lake_loose_cargo.png");

                // Once player picks up both blocks onto truck, Stop 1 flips immediately to DELIVER
                SaveState svLoaded = baseSave;
                svLoaded.carriedCargos["CargoConcreteBlocks"].cargoId = "CargoConcreteBlocks";
                svLoaded.carriedCargos["CargoConcreteBlocks"].packedCount = 2;
                svLoaded.totalCarriedUnits = 2;
                const MapLogistics logiLoaded = BuildMapLogistics(
                    islandLake, ilGs, svLoaded, ilCfg, strings, ilSibs, &basePl, &ilVehicles);
                assert(!logiLoaded.route.stops.empty());
                assert(logiLoaded.route.stops[0].kind == RouteStopKind::Dropoff);
                assert(logiLoaded.route.stops[0].zoneId == "US_01_03_LUMBER_MILL_REACTIVATION");
                assert(logiLoaded.route.stops[0].items.size() == 1 &&
                       logiLoaded.route.stops[0].items[0].count == 2);
            }

            std::vector<WorldVehicleEntry> ilVehiclesNoCargo = ilVehicles;
            for (WorldVehicleEntry& v : ilVehiclesNoCargo) v.cargo.clear();

            // Test B: Partial loose cargo (only 1 Concrete Block loose on map, 2 needed, no pre-loaded trailers)
            {
                SaveState sv = baseSave;
                sv.worldCargoPositions["CargoConcreteBlocks"] = {
                    Vec3{134.53f, 1.2f, -273.65f},
                };
                const MapLogistics logi = BuildMapLogistics(
                    islandLake, ilGs, sv, ilCfg, strings, ilSibs, &basePl, &ilVehiclesNoCargo);
                const TrackedCargoRow* cbRow = nullptr;
                for (const auto& r : logi.tracked.cargoRows) {
                    if (r.cargoId == "CargoConcreteBlocks") cbRow = &r;
                }
                assert(cbRow != nullptr);
                assert(cbRow->sourceIsWorldCargo);
                assert(cbRow->sourceStock == 1);
                assert(cbRow->hasGateway);
                assert(logi.route.stops.size() >= 2);
                assert(logi.route.stops[0].kind == RouteStopKind::Pickup &&
                       logi.route.stops[0].isWorldCargo && logi.route.stops[0].items[0].count == 1);
                assert(logi.route.stops[1].kind == RouteStopKind::Dropoff &&
                       logi.route.stops[1].zoneId == "US_01_03_LUMBER_MILL_REACTIVATION" &&
                       logi.route.stops[1].items[0].count == 1);
                assert(logi.route.reloadNeeded.size() == 1);
                assert(logi.route.reloadNeeded[0].cargoName.find("Concrete") != std::string::npos &&
                       logi.route.reloadNeeded[0].count == 1);
            }

            // Test C: No loose world cargo + no pre-loaded trailers + empty truck + autoBundle ON -> GATEWAY -> Smithville Dam
            {
                RoutePlannerState gwPl = basePl;
                gwPl.autoBundle = true;
                const MapLogistics logi = BuildMapLogistics(
                    islandLake, ilGs, baseSave, ilCfg, strings, ilSibs, &gwPl, &ilVehiclesNoCargo);
                const TrackedCargoRow* cbRow = nullptr;
                for (const auto& r : logi.tracked.cargoRows) {
                    if (r.cargoId == "CargoConcreteBlocks") cbRow = &r;
                }
                assert(cbRow != nullptr);
                assert(!cbRow->hasLocalSource);
                assert(cbRow->hasGateway);
                assert(cbRow->remoteMapName.find("Smithville") != std::string::npos);

                int gwIdx = -1, dropIdx = -1;
                for (int i = 0; i < static_cast<int>(logi.route.stops.size()); ++i) {
                    const auto& st = logi.route.stops[i];
                    if (st.isGateway && st.kind == RouteStopKind::Pickup &&
                        st.zoneId.find("MAP_TRANSITION_01_02A") != std::string::npos) {
                        gwIdx = i;
                    }
                    if (st.kind == RouteStopKind::Dropoff &&
                        st.zoneId == "US_01_03_LUMBER_MILL_REACTIVATION") {
                        dropIdx = i;
                    }
                }
                assert(gwIdx >= 0 && dropIdx >= 0 && gwIdx < dropIdx);
                // Active stop must NEVER be DELIVER Broken Lumber Mill when truck is empty!
                assert(!logi.route.stops.empty() && logi.route.activeStopIndex >= 0);
                const auto& activeSt = logi.route.stops[logi.route.activeStopIndex];
                assert(!(activeSt.kind == RouteStopKind::Dropoff &&
                         activeSt.zoneId == "US_01_03_LUMBER_MILL_REACTIVATION"));

                // Also render pure tracked (autoBundle=false) so GATEWAY is Stop #1 clearly visible
                const MapLogistics logiGwOnly = BuildMapLogistics(
                    islandLake, ilGs, baseSave, ilCfg, strings, ilSibs, &basePl, &ilVehiclesNoCargo);
                assert(logiGwOnly.route.stops.size() >= 2);
                assert(logiGwOnly.route.stops[0].isGateway &&
                       logiGwOnly.route.stops[0].kind == RouteStopKind::Pickup);
                assert(logiGwOnly.route.stops[1].kind == RouteStopKind::Dropoff &&
                       logiGwOnly.route.stops[1].zoneId == "US_01_03_LUMBER_MILL_REACTIVATION");
                renderIslandHud(logiGwOnly, baseSave, ilCfg, basePl, "/tmp/island_lake_gateway.png");
            }

            // Test D: Partial onboard cargo (1 packed Concrete Block) + no local source -> DELIVER x1 first
            {
                SaveState sv = baseSave;
                sv.carriedCargos["CargoConcreteBlocks"].cargoId = "CargoConcreteBlocks";
                sv.carriedCargos["CargoConcreteBlocks"].packedCount = 1;
                sv.totalCarriedUnits = 1;
                const MapLogistics logi = BuildMapLogistics(
                    islandLake, ilGs, sv, ilCfg, strings, ilSibs, &basePl, &ilVehiclesNoCargo);
                assert(!logi.route.stops.empty());
                assert(logi.route.stops[0].kind == RouteStopKind::Dropoff);
                assert(logi.route.stops[0].zoneId == "US_01_03_LUMBER_MILL_REACTIVATION");
                assert(logi.route.stops[0].items.size() == 1 &&
                       logi.route.stops[0].items[0].count == 1);
                assert(!logi.route.stops[0].isGateway);
                assert(logi.route.reloadNeeded.size() == 1 &&
                       logi.route.reloadNeeded[0].count == 1);
            }

            // Test E: Empty truck, no loose cargo, no pre-loaded trailers, no sibling maps -> suppress bogus bare DELIVER
            {
                std::vector<LevelInfo> noSibs;
                const MapLogistics logi = BuildMapLogistics(
                    islandLake, ilGs, baseSave, ilCfg, strings, noSibs, &basePl, &ilVehiclesNoCargo);
                for (const auto& st : logi.route.stops) {
                    assert(!(st.kind == RouteStopKind::Dropoff &&
                             st.zoneId == "US_01_03_LUMBER_MILL_REACTIVATION"));
                }
                assert(!logi.route.reloadNeeded.empty());
                assert(logi.route.reloadNeeded[0].cargoName.find("Concrete") != std::string::npos &&
                       logi.route.reloadNeeded[0].count == 2);
            }

            std::cout << "[PASS] Suite 34: Island Lake Lumber Mill Revival loose world cargo + gateway routing verified "
                         "(PNG=/tmp/island_lake_loose_cargo.png & /tmp/island_lake_gateway.png)\n";

            // =========================================================================
            // Suite 35: Pre-Loaded Map Trailer Cargo Routing (Real trucks.json Dataset)
            // =========================================================================
            {
                // Verify real data/roads/trucks.json loaded Island Lake's pre-loaded trailers
                int ilPreloadedCount = 0;
                for (const WorldVehicleEntry& v : ilVehicles) {
                    if (IsFreePreloadedTrailer(v)) ++ilPreloadedCount;
                }
                assert(ilPreloadedCount >= 3);

                // Test 35A: Empty truck at Broken Lumber Mill, NO loose cargo, real ilVehicles ->
                // automatically finds Island Lake's pre-loaded Sideboard Semi at (911.52, -383.52)
                // with 2x Concrete Blocks instead of sending the player to Smithville Dam!
                {
                    const MapLogistics logi = BuildMapLogistics(
                        islandLake, ilGs, baseSave, ilCfg, strings, ilSibs, &basePl, &ilVehicles);
                    const TrackedCargoRow* cbRow = nullptr;
                    for (const auto& r : logi.tracked.cargoRows) {
                        if (r.cargoId == "CargoConcreteBlocks") cbRow = &r;
                    }
                    assert(cbRow != nullptr);
                    assert(cbRow->hasLocalSource);
                    assert(cbRow->sourceIsWorldCargo);
                    assert(cbRow->sourceIsPreloadedTrailer);
                    assert(cbRow->sourceStock == 2);
                    assert(cbRow->sourceZoneName.find("Sideboard Semi") != std::string::npos);

                    assert(logi.route.stops.size() >= 2);
                    const auto& st0 = logi.route.stops[0];
                    const auto& st1 = logi.route.stops[1];
                    assert(st0.kind == RouteStopKind::Pickup);
                    assert(st0.isWorldCargo && st0.isPreloadedTrailer && !st0.isGateway);
                    assert(std::hypot(st0.x - 911.52f, st0.z - (-383.52f)) < 5.0f);
                    assert(st0.items.size() == 1 && st0.items[0].cargoId == "CargoConcreteBlocks" &&
                           st0.items[0].count == 2);
                    assert(st0.headline.find("TRAILER @ Sideboard Semi") != std::string::npos);
                    assert(st0.reason.find("packed on trailer:") != std::string::npos);
                    assert(st1.kind == RouteStopKind::Dropoff &&
                           st1.zoneId == "US_01_03_LUMBER_MILL_REACTIVATION");
                    assert(logi.route.reloadNeeded.empty());

                    renderIslandHud(logi, baseSave, ilCfg, basePl,
                                    "/tmp/island_lake_preloaded_trailer.png");

                    // Test 35F-1: Pressing Alt+N (adding trailer visitKey to visitedPickupKeys)
                    // skips the pre-loaded trailer and falls back cleanly to GATEWAY -> Smithville Dam!
                    RoutePlannerState skipPl = basePl;
                    skipPl.visitedPickupKeys.insert(st0.visitKey);
                    const MapLogistics logiSkipped = BuildMapLogistics(
                        islandLake, ilGs, baseSave, ilCfg, strings, ilSibs, &skipPl, &ilVehicles);
                    assert(logiSkipped.route.stops.size() >= 2);
                    assert(logiSkipped.route.stops[0].isGateway &&
                           logiSkipped.route.stops[0].kind == RouteStopKind::Pickup);
                    assert(logiSkipped.route.stops[0].zoneId.find("MAP_TRANSITION_01_02A") !=
                           std::string::npos);
                }

                // Test 35B: Multi-cargo synergy on ONE pre-loaded trailer!
                // Lumber Mill Revival Stage 2/2 needing BOTH 2x Concrete Blocks AND 1x Metal Beams
                // must coalesce BOTH onto the SINGLE Sideboard Semi stop at (911.52, -383.52)!
                {
                    SaveState svBoth = baseSave;
                    for (CargoNeed& cn : svBoth.active[0].cargos) {
                        if (cn.cargo == "CargoMetalPlanks") cn.cur = 0;
                    }
                    RoutePlannerState plBoth = basePl;
                    plBoth.slotBudget = 4;
                    const MapLogistics logiBoth = BuildMapLogistics(
                        islandLake, ilGs, svBoth, ilCfg, strings, ilSibs, &plBoth, &ilVehicles);
                    assert(logiBoth.route.stops.size() == 2);
                    const auto& pk = logiBoth.route.stops[0];
                    assert(pk.kind == RouteStopKind::Pickup && pk.isPreloadedTrailer);
                    assert(std::hypot(pk.x - 911.52f, pk.z - (-383.52f)) < 5.0f);
                    assert(pk.items.size() == 2);
                    bool sawBlocks = false, sawBeams = false;
                    for (const auto& it : pk.items) {
                        if (it.cargoId == "CargoConcreteBlocks" && it.count == 2) sawBlocks = true;
                        if (it.cargoId == "CargoMetalPlanks" && it.count == 1) sawBeams = true;
                    }
                    assert(sawBlocks && sawBeams);
                }

                // Test 35C: Closer sufficient pre-loaded trailer beats farther local warehouse!
                // Player near (-260, 340) delivering 2x Metal Beams to western US_01_03_ABANDONED_DS_03
                // (-329, 119): pre-loaded Sideboard Semi at (-275.8, 350.82) saves >700m round-trip
                // vs driving east to US_01_03_METAL_LOADING (76, 342) and back!
                {
                    GameState nearTrailerGs = ilGs;
                    nearTrailerGs.position = Vec3{-260.0f, 1.0f, 340.0f};
                    SaveState svBeams = baseSave;
                    svBeams.active[0].cargos = {
                        CargoNeed{"level_us_01_03", "US_01_03_ABANDONED_DS_03",
                                  "CargoMetalPlanks", 0, 2, 0},
                    };
                    RoutePlannerState plBeams = basePl;
                    plBeams.slotBudget = 4;
                    const MapLogistics logiBeams = BuildMapLogistics(
                        islandLake, nearTrailerGs, svBeams, ilCfg, strings, ilSibs, &plBeams,
                        &ilVehicles);
                    assert(!logiBeams.tracked.cargoRows.empty());
                    const auto& row = logiBeams.tracked.cargoRows[0];
                    assert(row.hasLocalSource && row.sourceIsWorldCargo &&
                           row.sourceIsPreloadedTrailer);
                    assert(std::hypot(row.sourceX - (-275.8f), row.sourceZ - 350.82f) < 5.0f);
                    assert(!logiBeams.route.stops.empty() &&
                           logiBeams.route.stops[0].isPreloadedTrailer);
                }

                // Test 35D: Insufficient pre-loaded trailer keeps local warehouse!
                // Same position & dropoff, but needing 3x Metal Beams (largest Island Lake trailer
                // only has 2x), so unlimited US_01_03_METAL_LOADING warehouse MUST win!
                {
                    GameState nearTrailerGs = ilGs;
                    nearTrailerGs.position = Vec3{-260.0f, 1.0f, 340.0f};
                    SaveState sv3Beams = baseSave;
                    sv3Beams.active[0].cargos = {
                        CargoNeed{"level_us_01_03", "US_01_03_ABANDONED_DS_03",
                                  "CargoMetalPlanks", 0, 3, 0},
                    };
                    RoutePlannerState pl3 = basePl;
                    pl3.slotBudget = 6;
                    const MapLogistics logi3 = BuildMapLogistics(
                        islandLake, nearTrailerGs, sv3Beams, ilCfg, strings, ilSibs, &pl3,
                        &ilVehicles);
                    assert(!logi3.tracked.cargoRows.empty());
                    const auto& row = logi3.tracked.cargoRows[0];
                    assert(row.hasLocalSource && !row.sourceIsWorldCargo &&
                           !row.sourceIsPreloadedTrailer);
                    assert(!logi3.route.stops.empty() &&
                           !logi3.route.stops[0].isPreloadedTrailer);
                }

                // Test 35E: Live loose cargo dedup within 40m of pre-loaded trailer ->
                // trusts live loose count (1 crate) and does NOT double-count static trailer (+2)!
                {
                    SaveState svUnpacked = baseSave;
                    svUnpacked.worldCargoPositions["CargoConcreteBlocks"] = {
                        Vec3{912.0f, 1.0f, -384.0f},
                    };
                    const MapLogistics logiDedup = BuildMapLogistics(
                        islandLake, ilGs, svUnpacked, ilCfg, strings, ilSibs, &basePl, &ilVehicles);
                    const TrackedCargoRow* cbRow = nullptr;
                    for (const auto& r : logiDedup.tracked.cargoRows) {
                        if (r.cargoId == "CargoConcreteBlocks") cbRow = &r;
                    }
                    assert(cbRow != nullptr);
                    assert(cbRow->sourceIsWorldCargo && !cbRow->sourceIsPreloadedTrailer);
                    assert(cbRow->sourceStock == 1);
                }

                // Test 35F-2: No-warehouse consumption guard -> if 2 Concrete Blocks were already
                // delivered on Island Lake (e.g. cur=2 out of aim=4), static trailer stock is
                // depleted to 0 and router falls back to GATEWAY -> Smithville Dam!
                {
                    SaveState svConsumed = baseSave;
                    svConsumed.active[0].cargos = {
                        CargoNeed{"level_us_01_03", "US_01_03_LUMBER_MILL_REACTIVATION",
                                  "CargoConcreteBlocks", 2, 4, 0},
                    };
                    const MapLogistics logiConsumed = BuildMapLogistics(
                        islandLake, ilGs, svConsumed, ilCfg, strings, ilSibs, &basePl, &ilVehicles);
                    assert(!logiConsumed.route.stops.empty());
                    assert(logiConsumed.route.stops[0].isGateway &&
                           logiConsumed.route.stops[0].kind == RouteStopKind::Pickup);
                }

                // Test 35G: Mission-linked trailer exclusion (linkedObj or task non-empty)
                {
                    WorldVehicleEntry missionTr;
                    missionTr.id = "semitrailer_sideboard_5";
                    missionTr.displayName = "Sideboard Semi-Trailer";
                    missionTr.kind = "trailer";
                    missionTr.linkedObj = "RU_04_01_HELP_TSK";
                    missionTr.cargo = {"CargoConcreteBlocks", "CargoConcreteBlocks"};
                    missionTr.x = 400.0f;
                    missionTr.z = -200.0f;
                    assert(!IsFreePreloadedTrailer(missionTr));

                    std::vector<WorldVehicleEntry> onlyMission{missionTr};
                    const MapLogistics logiNoSteal = BuildMapLogistics(
                        islandLake, ilGs, baseSave, ilCfg, strings, ilSibs, &basePl, &onlyMission);
                    assert(!logiNoSteal.route.stops.empty());
                    assert(logiNoSteal.route.stops[0].isGateway);
                }

                // Test 35H: Render F12 World Vehicles Board on Island Lake showing pre-loaded cargo
                {
                    Config boardCfg = ilCfg;
                    boardCfg.showLogisticsBoard = true;
                    boardCfg.boardTab = 2;  // World Vehicles tab
                    const MapLogistics logiBoard = BuildMapLogistics(
                        islandLake, ilGs, baseSave, boardCfg, strings, ilSibs, &basePl, &ilVehicles);
                    renderIslandHud(logiBoard, baseSave, boardCfg, basePl,
                                    "/tmp/island_lake_vehicles_board.png");
                }

                std::cout << "[PASS] Suite 35: Pre-loaded map trailer cargo routing, synergy, "
                             "sufficiency, dedup, skip/consumption & F12 board verified "
                             "(PNG=/tmp/island_lake_preloaded_trailer.png & "
                             "/tmp/island_lake_vehicles_board.png)\n";
            }
        }

        // 35. UX/UI Polish Passes 1-2: CPU odometer clipping, 4-corner circular crown, F12 Tabs 0/1/3
        {
            auto checkBounds34 = [](const ImDrawData* dd) -> int {
                int vtx = 0;
                for (int li = 0; li < dd->CmdListsCount; ++li) {
                    const ImDrawList* cl = dd->CmdLists[li];
                    vtx += cl->VtxBuffer.Size;
                    for (int vi = 0; vi < cl->VtxBuffer.Size; ++vi) {
                        const ImVec2& p = cl->VtxBuffer[vi].pos;
                        assert(std::isfinite(p.x) && std::isfinite(p.y));
                        assert(p.x >= -1.0f && p.x <= 1921.0f && p.y >= -1.0f && p.y <= 1081.0f);
                    }
                }
                return vtx;
            };

            io.DisplaySize = ImVec2(1920.0f, 1080.0f);
            io.DeltaTime = 1.0f / 60.0f;

            // 34a. Rolling odometer CPU-clipped vertex bounds at top & bottom screen edges
            {
                hud_motion::OdometerState odoEdge;
                odoEdge.Update("99 km/h", 99.0f, 1.0f / 60.0f, 0.24f);
                odoEdge.Update("100 km/h", 100.0f, 1.0f / 60.0f, 0.24f);
                assert(odoEdge.AnyRolling());
                for (int f = 0; f < 4; ++f) {
                    odoEdge.Update("100 km/h", 100.0f, 1.0f / 60.0f, 0.24f);
                    ImGui::NewFrame();
                    ImDrawList* fg = ImGui::GetForegroundDrawList();
                    ui_art::DrawOdometerText(fg, uiFonts.bold, 22.0f, ImVec2(120.0f, 60.0f),
                                             IM_COL32(244, 242, 236, 255), "100 km/h", odoEdge,
                                             true);
                    ui_art::DrawOdometerText(fg, uiFonts.bold, 22.0f, ImVec2(120.0f, 1058.0f),
                                             IM_COL32(244, 242, 236, 255), "100 km/h", odoEdge,
                                             true);
                    ImGui::Render();
                    assert(checkBounds34(ImGui::GetDrawData()) > 0);
                }
                odoEdge.Update("99 km/h", 99.0f, 1.0f / 60.0f, 0.24f);
                for (int f = 0; f < 4; ++f) {
                    odoEdge.Update("99 km/h", 99.0f, 1.0f / 60.0f, 0.24f);
                    ImGui::NewFrame();
                    ImDrawList* fg = ImGui::GetForegroundDrawList();
                    ui_art::DrawOdometerText(fg, uiFonts.bold, 22.0f, ImVec2(120.0f, 1058.0f),
                                             IM_COL32(244, 242, 236, 255), "99 km/h", odoEdge,
                                             false);
                    ImGui::Render();
                    assert(checkBounds34(ImGui::GetDrawData()) > 0);
                }
            }

            // 34b. Circular Regional crown badge across all 4 minimap corners + visual capture
            HudRuntimeState pState;
            Config pCfg = hudCfg;
            pCfg.circularMinimap = true;
            pCfg.minimapZoomStep = 1;  // REGIONAL · 0
            pCfg.showInstruments = true;
            pCfg.showNearbyNeeds = false;
            pCfg.showBreadcrumbs = true;
            pCfg.showLogisticsBoard = false;

            GameState pGs = hudGs;
            pGs.forward = {0.0f, 0.0f, 1.0f};  // heading South -> (N) badge stresses 6 o'clock gap
            pGs.speedKmh = 31.0f;
            pGs.rollDeg = 8.0f;

            SaveState pSave = msSave;
            pSave.totalCarriedUnits = 6;
            pSave.totalLooseUnits = 1;

            RoutePlannerState pPlan = hudPlan;
            pPlan.autoBundle = true;
            pPlan.locked = true;
            pPlan.allowOverpack = true;
            pPlan.slotBudget = 4;
            pPlan.slotBudgetManual = true;

            OverlayFrame pf;
            pf.gs = &pGs;
            pf.save = &pSave;
            pf.cfg = &pCfg;
            pf.level = &pedro;
            pf.mapTex = kMapId;
            pf.strings = &strings;
            pf.fonts = &uiFonts;
            pf.planner = &pPlan;
            pf.worldVehicles = &worldVehicles["level_us_02_04_new"];
            pf.precomputedLogi = &hudLogi;
            pf.state = &pState;

            int regVtx = 0;
            for (int corner = 3; corner >= 0; --corner) {
                pCfg.minimapCorner = corner;
                for (int f = 0; f < 3; ++f) {
                    ImGui::NewFrame();
                    if (corner == 0 && f == 2) {
                        ImDrawList* bg = ImGui::GetBackgroundDrawList();
                        bg->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                                    IM_COL32(28, 36, 48, 255),
                                                    IM_COL32(22, 28, 38, 255),
                                                    IM_COL32(46, 52, 54, 255),
                                                    IM_COL32(38, 44, 46, 255));
                    }
                    DrawOverlay(pf);
                    ImGui::Render();
                    regVtx = checkBounds34(ImGui::GetDrawData());
                    assert(regVtx > 400);
                }
                if (corner == 0) {
                    ImageRGBA regImg{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
                    Rasterize(ImGui::GetDrawData(), regImg, {{kFontId, &fontImg}, {kMapId, &mapImg}});
                    assert(stbi_write_png("/tmp/hud_polish_regional.png", regImg.w, regImg.h, 4,
                                          regImg.px.data(), regImg.w * 4) != 0);
                }
            }

            // 34c. F12 Board Polish: Tab 0 Frame-1, Tab 1 Missions, Tab 3 Color-Coded Status Chips
            pState.Reset();
            pCfg.minimapCorner = 0;
            pCfg.minimapZoomStep = 0;
            pCfg.showLogisticsBoard = true;
            pCfg.boardTab = 0;

            ImGui::NewFrame();
            ImGui::GetBackgroundDrawList()->AddRectFilledMultiColor(
                ImVec2(0, 0), ImVec2(1920, 1080), IM_COL32(24, 30, 40, 255),
                IM_COL32(20, 24, 32, 255), IM_COL32(38, 44, 46, 255), IM_COL32(32, 36, 40, 255));
            DrawOverlay(pf);
            ImGui::Render();
            const int t0Vtx = checkBounds34(ImGui::GetDrawData());
            assert(t0Vtx > 600);
            assert(pState.board.openSpring.value >= 0.55f);
            {
                ImageRGBA t0Img{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
                Rasterize(ImGui::GetDrawData(), t0Img, {{kFontId, &fontImg}, {kMapId, &mapImg}});
                assert(stbi_write_png("/tmp/hud_polish_board_t0.png", t0Img.w, t0Img.h, 4,
                                      t0Img.px.data(), t0Img.w * 4) != 0);
            }

            pCfg.boardTab = 1;
            for (int f = 0; f < 2; ++f) {
                ImGui::NewFrame();
                DrawOverlay(pf);
                ImGui::Render();
                assert(checkBounds34(ImGui::GetDrawData()) > 500);
            }

            pCfg.boardTab = 3;
            int t3Vtx = 0;
            for (int f = 0; f < 16; ++f) {
                ImGui::NewFrame();
                if (f == 15) {
                    ImGui::GetBackgroundDrawList()->AddRectFilledMultiColor(
                        ImVec2(0, 0), ImVec2(1920, 1080), IM_COL32(24, 30, 40, 255),
                        IM_COL32(20, 24, 32, 255), IM_COL32(38, 44, 46, 255),
                        IM_COL32(32, 36, 40, 255));
                }
                DrawOverlay(pf);
                ImGui::Render();
                t3Vtx = checkBounds34(ImGui::GetDrawData());
                assert(t3Vtx > 500);
            }
            {
                ImageRGBA t3Img{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
                Rasterize(ImGui::GetDrawData(), t3Img, {{kFontId, &fontImg}, {kMapId, &mapImg}});
                assert(stbi_write_png("/tmp/hud_polish_board_t3.png", t3Img.w, t3Img.h, 4,
                                      t3Img.px.data(), t3Img.w * 4) != 0);
            }

            // 34d. 60-frame latency check
            pCfg.showLogisticsBoard = false;
            const auto tStart34 = std::chrono::steady_clock::now();
            for (int f = 0; f < 60; ++f) {
                pGs.speedKmh = 20.0f + static_cast<float>(f % 12);
                ImGui::NewFrame();
                DrawOverlay(pf);
                ImGui::Render();
            }
            const auto tEnd34 = std::chrono::steady_clock::now();
            const double us34 =
                std::chrono::duration<double, std::micro>(tEnd34 - tStart34).count() / 60.0;
            assert(us34 < 5000.0);

            std::cout << "[PASS] C++20 UX/UI Polish Passes 1-2 verified (regVtx=" << regVtx
                      << ", t0Vtx=" << t0Vtx << ", t3Vtx=" << t3Vtx
                      << ", DrawOverlay=" << static_cast<int>(us34)
                      << " us/frame, PNG=/tmp/hud_polish_regional.png, "
                         "/tmp/hud_polish_board_t0.png, /tmp/hud_polish_board_t3.png)\n";
        }
        // 35. Unified src/level_loader.h verification (roadGrid, typeMask, indexes, safe malformed JSON)
        {
            LevelInfo fullBr;
            std::string err;
            assert(LoadLevelJsonInfo(fullBr, "level_us_01_01", dataDir.string(), true, &err));
            assert(err.empty());
            assert(fullBr.loaded);
            assert(fullBr.roadGrid && fullBr.roadGrid->loaded());
            assert(!fullBr.zones.empty() && fullBr.zoneIndex.size() <= fullBr.zones.size());
            assert(!fullBr.quests.empty() && fullBr.questIndex.size() <= fullBr.quests.size());
            bool sawMask = false;
            for (const Zone& z : fullBr.zones) {
                assert(z.typeMask == ComputeZoneTypeMask(z.types));
                if (z.typeMask != 0) sawMask = true;
            }
            assert(sawMask);

            LevelInfo missingLvl;
            std::string missErr;
            assert(!LoadLevelJsonInfo(missingLvl, "level_does_not_exist_99", dataDir.string(), true,
                                      &missErr));
            assert(!missingLvl.loaded && !missErr.empty());

            // Malformed / wrong-typed JSON must never throw nlohmann::json::type_error
            const nlohmann::json badQuest = nlohmann::json::parse(R"({
                "id": 12345,
                "name": ["not-a-string"],
                "money": "lots",
                "exp": 42.9,
                "blockers": [1, "VALID_BLOCKER", null],
                "unlocks": [42, {"m": 99, "z": "Z1", "loads": [{"c": "CargoBricks", "n": "bad"}]}],
                "stages": ["oops", {"zones": [null, "S1"], "deliveries": [{"z": "D1", "c": "CargoFuel", "n": 2}]}]
            })");
            const Quest parsed = ParseQuest(badQuest);
            assert(parsed.id.empty());
            assert(parsed.money == 0);
            assert(parsed.exp == 42);
            assert(parsed.blockers.size() == 1 && parsed.blockers[0] == "VALID_BLOCKER");
            assert(parsed.unlocks.size() == 1 && parsed.unlocks[0].zone == "Z1");
            assert(parsed.unlocks[0].loads.size() == 1 && parsed.unlocks[0].loads[0].count == -1);
            assert(parsed.stages.size() == 1 && parsed.stages[0].deliveries.size() == 1);
            assert(ParseQuest(nlohmann::json::array()).id.empty());

            std::unordered_map<std::string, std::vector<WorldVehicleEntry>> missingVehs;
            std::string vehErr;
            assert(!LoadWorldVehiclesFromDataDir((dataDir / "nonexistent_dir").string(),
                                                 missingVehs, &vehErr));
            assert(missingVehs.empty() && !vehErr.empty());

            std::cout << "[PASS] Suite 36: Unified level_loader (roadGrid, typeMask, indexes, safe JSON) verified\n";
        }
        // 37. Routing Mode Selection: Mission Completion vs Bulk Hauling (1-stop fill + future pre-staging + renders)
        {
            // 37a. Real Pedro Bay comparison (4-slot rig, tracking Service Hub Reactivation)
            Config mCfg;
            mCfg.hudPreset = 0;
            mCfg.routeSlotBudget = 4;
            mCfg.routeMode = static_cast<int>(RouteMode::Mission);

            GameState mGs;
            mGs.valid = true;
            mGs.position = {120.0f, 0.0f, -120.0f};
            mGs.forward = {0.0f, 0.0f, -1.0f};
            mGs.speedKmh = 0.0f;
            mGs.fuelValid = true;
            mGs.fuelCur = 210.0f;
            mGs.fuelMax = 300.0f;
            mGs.fuelRangeKm = 5.4f;

            SaveState mSave;
            mSave.valid = true;
            mSave.revision = 3701;
            mSave.lastLevel = pedro.id;
            mSave.tracked = "US_02_04_SERVICE_HUB_OBJ";
            mSave.trackedMap = pedro.id;
            mSave.cargoTelemetryValid = true;
            mSave.cargoCapacityValid = true;
            mSave.truckCargoCapacity = 2;
            mSave.trailerCargoCapacity = 2;
            mSave.trailerAttached = true;

            RoutePlannerState planMission;
            planMission.levelId = pedro.id;
            planMission.routeMode = RouteMode::Mission;
            planMission.slotBudget = 4;

            RoutePlannerState planHaul = planMission;
            planHaul.routeMode = RouteMode::Hauling;

            const auto& pedroVehs = worldVehicles["level_us_02_04_new"];
            const MapLogistics logiMission = BuildMapLogistics(
                pedro, mGs, mSave, mCfg, strings, sibs, &planMission, &pedroVehs);
            mCfg.routeMode = static_cast<int>(RouteMode::Hauling);
            const MapLogistics logiHaul = BuildMapLogistics(
                pedro, mGs, mSave, mCfg, strings, sibs, &planHaul, &pedroVehs);

            assert(logiMission.route.routeMode == RouteMode::Mission);
            assert(logiHaul.route.routeMode == RouteMode::Hauling);
            assert(!logiHaul.route.bulkHubName.empty());
            assert(!logiHaul.quickWins.empty());
            for (const TripSuggestion& qw : logiHaul.quickWins) {
                assert(!qw.cargoId.empty());
                assert(!qw.isVehicleRecovery);
                assert(qw.badge != TripBadgeKind::Accept);
            }
            int haulPickups = 0;
            int haulDropoffs = 0;
            for (const RouteStop& st : logiHaul.route.stops) {
                if (st.kind == RouteStopKind::Pickup) ++haulPickups;
                if (st.kind == RouteStopKind::Dropoff) ++haulDropoffs;
            }
            assert(haulPickups == 1);
            assert(haulDropoffs >= 1);
            assert(logiHaul.route.peakSlots >= 4);

            // 37b. Synthetic Future-Stage Pre-Staging verification:
            // 1 open job needs only 2 slots, while a 2nd stage & locked quest need 4 more slots
            // stocked at the same Bulk Hub. On a 6-slot rig, Bulk Hauling MUST fill empty slots
            // with future-stage pre-staging cargo from the same hub!
            LevelInfo synLvl;
            synLvl.id = "level_syn_haul";
            synLvl.loaded = true;
            Zone zHub;
            zHub.name = "SYN_MAIN_HUB";
            zHub.label = "Central Depot";
            zHub.x = 120.0f;
            zHub.z = 0.0f;
            zHub.types = {"pickup"};
            zHub.typeMask = ComputeZoneTypeMask(zHub.types);
            zHub.loads = {{"CargoWoodenPlanks", -1}, {"CargoMetalPlanks", -1}};
            Zone zDropA;
            zDropA.name = "SYN_DROP_A";
            zDropA.label = "Bridge Site";
            zDropA.x = 360.0f;
            zDropA.z = 20.0f;
            zDropA.types = {"dropoff"};
            zDropA.typeMask = ComputeZoneTypeMask(zDropA.types);
            Zone zDropB;
            zDropB.name = "SYN_DROP_B";
            zDropB.label = "Sawmill Yard";
            zDropB.x = 460.0f;
            zDropB.z = 40.0f;
            zDropB.types = {"dropoff"};
            zDropB.typeMask = ComputeZoneTypeMask(zDropB.types);
            synLvl.zones = {zHub, zDropA, zDropB};
            for (size_t zi = 0; zi < synLvl.zones.size(); ++zi) {
                synLvl.zoneIndex[synLvl.zones[zi].name] = zi;
            }

            Quest qTwoStage;
            qTwoStage.id = "SYN_Q_STAGED";
            qTwoStage.name = "Staged Rebuild";
            qTwoStage.kind = "contract";
            QuestStage st1;
            st1.zones = {zDropA.name};
            st1.deliveries = {{synLvl.id, zDropA.name, "CargoWoodenPlanks", 2}};
            QuestStage st2;
            st2.zones = {zDropB.name};
            st2.deliveries = {{synLvl.id, zDropB.name, "CargoMetalPlanks", 2}};
            qTwoStage.stages = {st1, st2};
            synLvl.quests = {qTwoStage};
            synLvl.questIndex[qTwoStage.id] = 0;

            SaveState synSave;
            synSave.valid = true;
            synSave.revision = 3702;
            synSave.lastLevel = synLvl.id;
            synSave.cargoTelemetryValid = true;
            synSave.cargoCapacityValid = true;
            synSave.truckCargoCapacity = 2;
            synSave.trailerCargoCapacity = 4;
            synSave.trailerAttached = true;

            RoutePlannerState synPlanM;
            synPlanM.levelId = synLvl.id;
            synPlanM.routeMode = RouteMode::Mission;
            synPlanM.slotBudget = 6;
            RoutePlannerState synPlanH = synPlanM;
            synPlanH.routeMode = RouteMode::Hauling;

            Config synCfg;
            synCfg.routeSlotBudget = 6;
            const MapLogistics synLogiM =
                BuildMapLogistics(synLvl, mGs, synSave, synCfg, strings, {}, &synPlanM);
            synCfg.routeMode = static_cast<int>(RouteMode::Hauling);
            const MapLogistics synLogiH =
                BuildMapLogistics(synLvl, mGs, synSave, synCfg, strings, {}, &synPlanH);

            bool sawPreStageMission = false;
            for (const TripSuggestion& qw : synLogiM.quickWins) {
                if (qw.isBulkPreStage) sawPreStageMission = true;
            }
            bool sawPreStageHaul = false;
            for (const TripSuggestion& qw : synLogiH.quickWins) {
                if (qw.isBulkPreStage) sawPreStageHaul = true;
            }
            assert(!sawPreStageMission);
            assert(sawPreStageHaul);
            assert(synLogiH.route.peakSlots == 6);  // 2s Wooden Planks (open) + 4s Metal Beams (Stage 2 pre-stage)!
            assert(synLogiH.route.stops.size() == 3);  // 1 Central Depot pickup -> Drop A -> Drop B!
            assert(synLogiH.route.stops[0].kind == RouteStopKind::Pickup);

            // Explicit Bulk Hub override must still materialize the horizon load plan + route.
            {
                RoutePlannerState synPlanO = synPlanH;
                synPlanO.slotBudgetManual = true;
                synPlanO.bulkHubOverrideZoneId = "SYN_MAIN_HUB";
                const MapLogistics synLogiO =
                    BuildMapLogistics(synLvl, mGs, synSave, synCfg, strings, {}, &synPlanO);
                assert(synLogiO.loadPlan.valid && synLogiO.loadPlan.zoneId == "SYN_MAIN_HUB");
                assert(synLogiO.route.active && synLogiO.route.stops.size() == 3);
                assert(synLogiO.route.peakSlots == 6);
            }

            // 37c. AsyncLogisticsQueue hash MUST differ between Mission & Hauling modes
            AsyncLogisticsRequest reqM;
            reqM.level = std::make_shared<LevelInfo>(synLvl);
            reqM.save = std::make_shared<SaveState>(synSave);
            reqM.strings = &strings;
            reqM.gs = mGs;
            reqM.cfg = synCfg;
            reqM.cfg.routeMode = static_cast<int>(RouteMode::Mission);
            reqM.hasPlanner = true;
            reqM.planner = synPlanM;

            AsyncLogisticsRequest reqH = reqM;
            reqH.cfg.routeMode = static_cast<int>(RouteMode::Hauling);
            reqH.planner = synPlanH;
            assert(AsyncLogisticsQueue::ComputeRequestHash(reqM) !=
                   AsyncLogisticsQueue::ComputeRequestHash(reqH));

            // 37d. Render side-by-side Stopped Drawer PNGs (Mission Mode vs Bulk Hauling Mode)
            auto renderModePng = [&](const MapLogistics& lg, RoutePlannerState& pl,
                                     RouteMode rm, const char* path) {
                Config rCfg;
                rCfg.hudPreset = 0;
                rCfg.minimapCorner = 0;
                rCfg.routeMode = static_cast<int>(rm);
                rCfg.drawerTriggerMode = 1;  // Legacy speed<3 so stopped drawer opens cleanly
                HudRuntimeState rState;
                OverlayFrame rf;
                rf.gs = &mGs;
                rf.save = &mSave;
                rf.cfg = &rCfg;
                rf.level = &pedro;
                rf.mapTex = kMapId;
                rf.strings = &strings;
                rf.precomputedLogi = &lg;
                rf.fonts = &uiFonts;
                rf.planner = &pl;
                rf.worldVehicles = &pedroVehs;
                rf.state = &rState;
                ImGuiIO& rio = ImGui::GetIO();
                rio.DisplaySize = ImVec2(1920, 1080);
                rio.DeltaTime = 1.0f / 60.0f;
                for (int f = 0; f < 30; ++f) {
                    ImGui::NewFrame();
                    if (f == 29) {
                        ImGui::GetBackgroundDrawList()->AddRectFilledMultiColor(
                            ImVec2(0, 0), ImVec2(1920, 1080), IM_COL32(28, 36, 46, 255),
                            IM_COL32(22, 28, 38, 255), IM_COL32(42, 48, 52, 255),
                            IM_COL32(34, 40, 44, 255));
                    }
                    DrawOverlay(rf);
                    ImGui::Render();
                }
                ImageRGBA outImg{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
                Rasterize(ImGui::GetDrawData(), outImg, {{kFontId, &fontImg}, {kMapId, &mapImg}});
                assert(stbi_write_png(path, outImg.w, outImg.h, 4, outImg.px.data(),
                                      outImg.w * 4) != 0);
            };
            renderModePng(logiMission, planMission, RouteMode::Mission,
                          "/tmp/audit_mode_mission.png");
            renderModePng(logiHaul, planHaul, RouteMode::Hauling, "/tmp/audit_mode_hauling.png");

            // 37e. Bulk Hauling must keep the tracked mission's off-hub cargo pickup and its
            // non-cargo objective even when a hub-sourced job is auto-bundled as filler.
            {
                LevelInfo keepLvl;
                keepLvl.id = "level_syn_bulk_keep";
                keepLvl.loaded = true;
                auto mkKeepZone = [](const std::string& id, const std::string& lbl, float x, float z,
                                     std::vector<std::string> types,
                                     std::vector<ZoneCargo> loads = {},
                                     const std::string& gwTo = {}) {
                    Zone zn;
                    zn.name = id;
                    zn.label = lbl;
                    zn.x = x;
                    zn.z = z;
                    zn.types = std::move(types);
                    zn.typeMask = ComputeZoneTypeMask(zn.types);
                    zn.loads = std::move(loads);
                    zn.gatewayToMap = gwTo;
                    return zn;
                };
                keepLvl.zones = {
                    mkKeepZone("KEEP_HUB", "Bulk Hub", 100.0f, 0.0f, {"pickup"},
                               {{"CargoWoodenPlanks", -1}}),
                    mkKeepZone("KEEP_OFFHUB", "Off Hub Depot", 800.0f, 0.0f, {"pickup"},
                               {{"CargoBricks", -1}}),
                    mkKeepZone("KEEP_DROP_A", "Tracked Drop", 1000.0f, 80.0f, {"dropoff"}),
                    mkKeepZone("KEEP_DROP_B", "Bulk Drop", 450.0f, -40.0f, {"dropoff"}),
                    mkKeepZone("KEEP_VISIT", "Tracked Visit", 700.0f, 220.0f, {"visit"}),
                };
                for (size_t i = 0; i < keepLvl.zones.size(); ++i)
                    keepLvl.zoneIndex[keepLvl.zones[i].name] = i;

                Quest qTracked;
                qTracked.id = "KEEP_Q_TRACKED";
                qTracked.name = "Tracked Off-Hub Repair";
                qTracked.kind = "contract";
                QuestStage stT;
                stT.zones = {"KEEP_DROP_A"};
                stT.deliveries.push_back(
                    StageDelivery{keepLvl.id, "KEEP_DROP_A", "CargoBricks", 2});
                stT.visits.push_back(StageZoneRef{keepLvl.id, "KEEP_VISIT"});
                qTracked.stages.push_back(stT);

                Quest qBulk;
                qBulk.id = "KEEP_Q_BULK";
                qBulk.name = "Bulk Planks";
                qBulk.kind = "task";
                QuestStage stB;
                stB.deliveries.push_back(
                    StageDelivery{keepLvl.id, "KEEP_DROP_B", "CargoWoodenPlanks", 2});
                qBulk.stages.push_back(stB);

                keepLvl.quests = {qTracked, qBulk};
                keepLvl.questIndex[qTracked.id] = 0;
                keepLvl.questIndex[qBulk.id] = 1;

                GameState kGs;
                kGs.valid = true;
                kGs.levelId = keepLvl.id;
                kGs.position = {0.0f, 0.0f, 0.0f};
                kGs.forward = {1.0f, 0.0f, 0.0f};
                kGs.speedKmh = 0.0f;

                SaveState kSave;
                kSave.valid = true;
                kSave.revision = 3799;
                kSave.lastLevel = keepLvl.id;
                kSave.cargoTelemetryValid = true;
                kSave.cargoCapacityValid = true;
                kSave.truckCargoCapacity = 4;
                kSave.trailerCargoCapacity = 0;
                kSave.tracked = qTracked.id;
                kSave.trackedMap = keepLvl.id;
                kSave.trackedMaps.insert(keepLvl.id);
                ObjectiveState kObj;
                kObj.id = qTracked.id;
                kObj.map = keepLvl.id;
                kObj.stageIndex = 0;
                kObj.zones = {"KEEP_DROP_A"};
                kObj.cargos.push_back(
                    CargoNeed{keepLvl.id, "KEEP_DROP_A", "CargoBricks", 0, 2, 1});
                kObj.visits.push_back(VisitNeed{keepLvl.id, "KEEP_VISIT", false});
                kSave.active.push_back(kObj);

                Config kCfg;
                kCfg.routeMode = static_cast<int>(RouteMode::Hauling);
                kCfg.haulScope = 1;  // Open Only
                RoutePlannerState kPlan;
                kPlan.levelId = keepLvl.id;
                kPlan.routeMode = RouteMode::Hauling;
                const MapLogistics kLogi =
                    BuildMapLogistics(keepLvl, kGs, kSave, kCfg, strings, {}, &kPlan);
      assert(kLogi.route.active);
      assert(!kLogi.route.bulkHubName.empty());
      assert(kLogi.campaign.valid);
      assert(kLogi.campaign.trips.size() >= 2);
      bool sawOffhubTrip = false, sawBulkTrip = false;
      for (const auto& ht : kLogi.campaign.trips) {
          if (ht.hubZoneId == "KEEP_OFFHUB") {
              for (const auto& hs : ht.stops)
                  if (hs.zoneId == "KEEP_DROP_A") sawOffhubTrip = true;
          }
          if (ht.hubZoneId == "KEEP_HUB") {
              for (const auto& hs : ht.stops)
                  if (hs.zoneId == "KEEP_DROP_B") sawBulkTrip = true;
          }
      }
      assert(sawOffhubTrip && sawBulkTrip);
      bool sawTrackedPickup = false, sawTrackedDrop = false, sawTrackedVisit = false;
                bool sawBulkPickup = false, sawBulkDrop = false;
                for (const RouteStop& st : kLogi.route.stops) {
                    if (st.kind == RouteStopKind::Pickup && st.zoneId == "KEEP_OFFHUB")
                        sawTrackedPickup = true;
                    if (st.kind == RouteStopKind::Dropoff && st.zoneId == "KEEP_DROP_A")
                        sawTrackedDrop = true;
                    if (st.kind == RouteStopKind::Visit && st.zoneId == "KEEP_VISIT")
                        sawTrackedVisit = true;
                    if (st.kind == RouteStopKind::Pickup && st.zoneId == "KEEP_HUB")
                        sawBulkPickup = true;
                    if (st.kind == RouteStopKind::Dropoff && st.zoneId == "KEEP_DROP_B")
                        sawBulkDrop = true;
                }
                assert(sawTrackedPickup && sawTrackedDrop && sawTrackedVisit);
                assert(sawBulkPickup && sawBulkDrop);
            }
            // 37f. Multi-hop remote source must pick the gateway leading toward the source map,
            // not the nearest gateway on the current map.
            {
                auto mkGwZone = [](const std::string& id, const std::string& lbl, float x,
                                   float z, std::vector<std::string> types,
                                   std::vector<ZoneCargo> loads = {},
                                   const std::string& gwTo = {}) {
                    Zone zn;
                    zn.name = id;
                    zn.label = lbl;
                    zn.x = x;
                    zn.z = z;
                    zn.types = std::move(types);
                    zn.typeMask = ComputeZoneTypeMask(zn.types);
                    zn.loads = std::move(loads);
                    zn.gatewayToMap = gwTo;
                    return zn;
                };
                LevelInfo gwCur;
                gwCur.id = "level_gw_cur";
                gwCur.loaded = true;
                gwCur.zones = {
                    mkGwZone("GW_TO_B", "North Passage", 300.0f, 0.0f, {"gateway"}, {},
                             "level_gw_b"),
                    mkGwZone("GW_TO_C", "South Passage", 40.0f, 0.0f, {"gateway"}, {},
                             "level_gw_c"),
                    mkGwZone("GW_DROP", "Repair Site", 10.0f, 0.0f, {"dropoff"}),
                };
                for (size_t i = 0; i < gwCur.zones.size(); ++i)
                    gwCur.zoneIndex[gwCur.zones[i].name] = i;

                LevelInfo gwB;
                gwB.id = "level_gw_b";
                gwB.loaded = true;
                gwB.zones = {mkGwZone("GW_B_TO_D", "Tunnel B-D", 10.0f, 0.0f, {"gateway"}, {},
                                      "level_gw_d")};
                gwB.zoneIndex["GW_B_TO_D"] = 0;

                LevelInfo gwC;
                gwC.id = "level_gw_c";
                gwC.loaded = true;
                gwC.zones = {mkGwZone("GW_C_BACK", "Road Back", 10.0f, 0.0f, {"gateway"}, {},
                                      "level_gw_cur")};
                gwC.zoneIndex["GW_C_BACK"] = 0;

                LevelInfo gwD;
                gwD.id = "level_gw_d";
                gwD.loaded = true;
                gwD.zones = {mkGwZone("GW_D_WAREHOUSE", "D Warehouse", 10.0f, 0.0f, {"pickup"},
                                      {{"CargoBricks", -1}})};
                gwD.zoneIndex["GW_D_WAREHOUSE"] = 0;

                Quest qGw;
                qGw.id = "GW_Q_TRACKED";
                qGw.name = "Remote Bricks";
                qGw.kind = "contract";
                QuestStage sGw;
                sGw.deliveries.push_back(
                    StageDelivery{gwCur.id, "GW_DROP", "CargoBricks", 2});
                qGw.stages.push_back(sGw);
                gwCur.quests = {qGw};
                gwCur.questIndex[qGw.id] = 0;

                GameState gwGs;
                gwGs.valid = true;
                gwGs.levelId = gwCur.id;
                gwGs.position = {0.0f, 0.0f, 0.0f};
                gwGs.forward = {1.0f, 0.0f, 0.0f};

                SaveState gwSave;
                gwSave.valid = true;
                gwSave.revision = 3797;
                gwSave.lastLevel = gwCur.id;
                gwSave.tracked = qGw.id;
                gwSave.trackedMap = gwCur.id;
                gwSave.trackedMaps.insert(gwCur.id);
                gwSave.cargoTelemetryValid = true;
                ObjectiveState gwObj;
                gwObj.id = qGw.id;
                gwObj.map = gwCur.id;
                gwObj.stageIndex = 0;
                gwObj.zones = {"GW_DROP"};
                gwObj.cargos.push_back(
                    CargoNeed{gwCur.id, "GW_DROP", "CargoBricks", 0, 2, 1});
                gwSave.active.push_back(gwObj);

                Config gwCfg;
                RoutePlannerState gwPlan;
                gwPlan.levelId = gwCur.id;
                const std::vector<LevelInfo> gwSibs = {gwB, gwC, gwD};
                const MapLogistics gwLogi = BuildMapLogistics(
                    gwCur, gwGs, gwSave, gwCfg, strings, gwSibs, &gwPlan);
                const TrackedCargoRow* gwRow = nullptr;
                for (const auto& row : gwLogi.tracked.cargoRows) {
                    if (row.kind == TrackedRowKind::Cargo && row.cargoId == "CargoBricks")
                        gwRow = &row;
                }
                assert(gwRow != nullptr);
                assert(gwRow->hasGateway);
                assert(gwRow->gatewayZoneId == "GW_TO_B");
                assert(gwRow->remoteMapName == strings.LevelName(gwD.id));
            }
            // 37g. Static pre-loaded trailer stock is consumed by cargo already delivered on a
            // map even when that map also has a warehouse (warehouse still covers later demand).
            {
                auto mkTcZone = [](const std::string& id, const std::string& lbl, float x,
                                   float z, std::vector<std::string> types,
                                   std::vector<ZoneCargo> loads = {}) {
                    Zone zn;
                    zn.name = id;
                    zn.label = lbl;
                    zn.x = x;
                    zn.z = z;
                    zn.types = std::move(types);
                    zn.typeMask = ComputeZoneTypeMask(zn.types);
                    zn.loads = std::move(loads);
                    return zn;
                };
                LevelInfo tcLvl;
                tcLvl.id = "level_trailer_consume";
                tcLvl.loaded = true;
                tcLvl.zones = {
                    mkTcZone("TRAILER_WH", "Warehouse", 500.0f, 0.0f, {"pickup"},
                             {{"CargoBricks", -1}}),
                    mkTcZone("TRAILER_DROP", "Dropoff", 10.0f, 0.0f, {"dropoff"}),
                };
                for (size_t i = 0; i < tcLvl.zones.size(); ++i)
                    tcLvl.zoneIndex[tcLvl.zones[i].name] = i;

                Quest tcQ;
                tcQ.id = "TC_Q";
                tcQ.name = "Trailer Consumption";
                tcQ.kind = "task";
                QuestStage tcSt;
                tcSt.deliveries.push_back(
                    StageDelivery{tcLvl.id, "TRAILER_DROP", "CargoBricks", 3});
                tcQ.stages.push_back(tcSt);
                tcLvl.quests = {tcQ};
                tcLvl.questIndex[tcQ.id] = 0;

                GameState tcGs;
                tcGs.valid = true;
                tcGs.levelId = tcLvl.id;
                tcGs.position = {0.0f, 0.0f, 0.0f};
                tcGs.forward = {1.0f, 0.0f, 0.0f};

                SaveState tcSave;
                tcSave.valid = true;
                tcSave.revision = 3798;
                tcSave.lastLevel = tcLvl.id;
                tcSave.tracked = tcQ.id;
                tcSave.trackedMap = tcLvl.id;
                tcSave.trackedMaps.insert(tcLvl.id);
                tcSave.cargoTelemetryValid = true;
                tcSave.cargoCapacityValid = true;
                tcSave.truckCargoCapacity = 2;
                ObjectiveState tcObj;
                tcObj.id = tcQ.id;
                tcObj.map = tcLvl.id;
                tcObj.stageIndex = 0;
                tcObj.zones = {"TRAILER_DROP"};
                tcObj.cargos.push_back(
                    CargoNeed{tcLvl.id, "TRAILER_DROP", "CargoBricks", 2, 3, 1});
                tcSave.active.push_back(tcObj);

                WorldVehicleEntry tr;
                tr.id = "trailer_flatbed_2";
                tr.displayName = "Flatbed Trailer";
                tr.kind = "trailer";
                tr.x = 5.0f;
                tr.z = 0.0f;
                tr.cargo = {"CargoBricks", "CargoBricks"};
                const std::vector<WorldVehicleEntry> tcVehs = {tr};

                Config tcCfg;
                RoutePlannerState tcPlan;
                tcPlan.levelId = tcLvl.id;
                tcPlan.slotBudget = 4;
                const MapLogistics tcLogi = BuildMapLogistics(
                    tcLvl, tcGs, tcSave, tcCfg, strings, {}, &tcPlan, &tcVehs);
                const TrackedCargoRow* tcRow = nullptr;
                for (const auto& row : tcLogi.tracked.cargoRows) {
                    if (row.kind == TrackedRowKind::Cargo && row.cargoId == "CargoBricks")
                        tcRow = &row;
                }
                assert(tcRow != nullptr);
                assert(tcRow->hasLocalSource);
                assert(!tcRow->sourceIsPreloadedTrailer);
                assert(tcRow->sourceZoneId == "TRAILER_WH");
            }
            // 37h. Six strapped medium logs on semi-trailer = 2 loads (1 packed + 1 loose).
            // Rig trunks must not leak back as a bogus "Loose Cargo" world pickup.
            {
                auto mkLogZone = [](const std::string& id, const std::string& lbl, float x,
                                    float z, std::vector<std::string> types,
                                    std::vector<ZoneCargo> loads = {}) {
                    Zone zn;
                    zn.name = id;
                    zn.label = lbl;
                    zn.x = x;
                    zn.z = z;
                    zn.types = std::move(types);
                    zn.typeMask = ComputeZoneTypeMask(zn.types);
                    zn.loads = std::move(loads);
                    return zn;
                };
                LevelInfo lgLvl;
                lgLvl.id = "level_log_trailer";
                lgLvl.loaded = true;
                lgLvl.zones = {
                    mkLogZone("WH_LOGS", "Log Station", 320.0f, 0.0f, {"pickup"},
                              {{"CargoLogsMedium", -1}}),
                    mkLogZone("DROP_LOGS", "Sawmill", 120.0f, 0.0f, {"dropoff"}),
                };
                for (size_t i = 0; i < lgLvl.zones.size(); ++i)
                    lgLvl.zoneIndex[lgLvl.zones[i].name] = i;
                Quest lq;
                lq.id = "Q_LOG_TRAILER";
                lq.name = "Timber Haul";
                lq.kind = "contract";
                QuestStage ls;
                ls.zones = {"DROP_LOGS"};
                ls.deliveries = {{lgLvl.id, "DROP_LOGS", "CargoLogsMedium", 3}};
                lq.stages = {ls};
                lgLvl.quests = {lq};
                lgLvl.questIndex[lq.id] = 0;

                GameState lgGs;
                lgGs.valid = true;
                lgGs.levelId = lgLvl.id;
                lgGs.position = {0.0f, 0.0f, 0.0f};
                lgGs.forward = {1.0f, 0.0f, 0.0f};
                lgGs.speedKmh = 10.0f;

                SaveState lgSave;
                lgSave.valid = true;
                lgSave.revision = 3810;
                lgSave.lastLevel = lgLvl.id;
                lgSave.tracked = lq.id;
                lgSave.trackedMap = lgLvl.id;
                lgSave.trackedMaps.insert(lgLvl.id);
                lgSave.cargoTelemetryValid = true;
                lgSave.trailerAttached = true;
                lgSave.attachedTrailerName = "semi_trailer";
                lgSave.carriedCargos["CargoLogsMedium"] =
                    CarriedCargo{"CargoLogsMedium", 1, 1, 3.0f};
                lgSave.totalCarriedUnits = 2;
                lgSave.totalLooseUnits = 1;
                lgSave.worldCargoPositionsValid = true;
                for (int k = 0; k < 6; ++k) {
                    lgSave.worldCargoPositions["CargoLogsMedium"].push_back(
                        Vec3{-5.0f - 2.0f * k, 1.0f, 0.0f});
                }
                ObjectiveState lgObj;
                lgObj.id = lq.id;
                lgObj.map = lgLvl.id;
                lgObj.stageIndex = 0;
                lgObj.zones = {"DROP_LOGS"};
                lgObj.cargos.push_back(
                    CargoNeed{lgLvl.id, "DROP_LOGS", "CargoLogsMedium", 0, 3, 1});
                lgSave.active.push_back(lgObj);

                RoutePlannerState lgPlan;
                lgPlan.levelId = lgLvl.id;
                lgPlan.slotBudget = 6;
                Config lgCfg;
                const MapLogistics lgLogi =
                    BuildMapLogistics(lgLvl, lgGs, lgSave, lgCfg, strings, {}, &lgPlan);
                assert(!lgLogi.tracked.cargoRows.empty());
                const TrackedCargoRow& lgRow = lgLogi.tracked.cargoRows[0];
                assert(lgRow.onTruckPacked == 1 && lgRow.onTruckLoose == 1);
                assert(!lgRow.sourceIsWorldCargo);
                bool sawWorldPickup = false, sawWhPickup = false;
                for (const RouteStop& st : lgLogi.route.stops) {
                    if (st.kind == RouteStopKind::Pickup && st.isWorldCargo)
                        sawWorldPickup = true;
                    if (st.kind == RouteStopKind::Pickup && st.zoneId == "WH_LOGS")
                        sawWhPickup = true;
                }
                assert(!sawWorldPickup);
                assert(sawWhPickup);
            }
            // 37i. Gateway gwTo/gwZone graph: reciprocal edge + lock detection, and locked
            // gateway prerequisites added even when the cargo source itself is local/unlocked.
            {
                auto mkGwZone = [](const std::string& id, const std::string& lbl, float x,
                                   float z, std::vector<std::string> types,
                                   std::vector<ZoneCargo> loads = {},
                                   const std::string& gwTo = {},
                                   const std::string& gwZone = {}) {
                    Zone zn;
                    zn.name = id;
                    zn.label = lbl;
                    zn.x = x;
                    zn.z = z;
                    zn.types = std::move(types);
                    zn.typeMask = ComputeZoneTypeMask(zn.types);
                    zn.loads = std::move(loads);
                    zn.gatewayToMap = gwTo;
                    zn.gatewayToZone = gwZone;
                    return zn;
                };
                LevelInfo mapA;
                mapA.id = "level_gw_a";
                mapA.loaded = true;
                mapA.zones = {
                    mkGwZone("A_ARRIVE", "A Arrival", 100.0f, 0.0f, {}),
                    mkGwZone("A_DROP", "A Drop", 200.0f, 0.0f, {"dropoff"}),
                    mkGwZone("A_WH", "A Warehouse", 150.0f, 0.0f, {"pickup"},
                             {{"CargoBricks", -1}}),
                };
                for (size_t i = 0; i < mapA.zones.size(); ++i)
                    mapA.zoneIndex[mapA.zones[i].name] = i;
                Quest tunnel;
                tunnel.id = "TUNNEL_Q";
                tunnel.name = "Tunnel";
                tunnel.kind = "contract";
                QuestUnlock tu;
                tu.map = mapA.id;
                tu.zone = "A_ARRIVE";
                tu.kind = "gateway";
                tunnel.unlocks.push_back(tu);
                QuestStage tst;
                tst.zones = {"A_DROP"};
                tunnel.stages.push_back(tst);
                Quest qFromA;
                qFromA.id = "Q_FROM_A";
                qFromA.name = "Deliver From A";
                qFromA.kind = "contract";
                QuestStage qaSt;
                qaSt.zones = {"B_DROP"};
                qaSt.deliveries.push_back(
                    StageDelivery{"level_gw_b", "B_DROP", "CargoBricks", 1});
                qFromA.stages.push_back(qaSt);
                mapA.quests = {tunnel, qFromA};
                mapA.questIndex[tunnel.id] = 0;
                mapA.questIndex[qFromA.id] = 1;

                LevelInfo mapB;
                mapB.id = "level_gw_b";
                mapB.loaded = true;
                mapB.zones = {
                    mkGwZone("B_GATE", "B Gate", 50.0f, 0.0f, {"gateway"}, {},
                             mapA.id, "A_ARRIVE"),
                    mkGwZone("B_SOURCE", "B Depot", 120.0f, 0.0f, {"pickup"},
                             {{"CargoBricks", -1}}),
                    mkGwZone("B_DROP", "B Drop", 220.0f, 0.0f, {"dropoff"}),
                };
                for (size_t i = 0; i < mapB.zones.size(); ++i)
                    mapB.zoneIndex[mapB.zones[i].name] = i;
                Quest qDeliver;
                qDeliver.id = "Q_GW_DELIVER";
                qDeliver.name = "Deliver Bricks";
                qDeliver.kind = "contract";
                QuestStage st;
                st.zones = {"A_DROP"};
                st.deliveries.push_back(
                    StageDelivery{mapA.id, "A_DROP", "CargoBricks", 1});
                qDeliver.stages.push_back(st);
                mapB.quests = {qDeliver};
                mapB.questIndex[qDeliver.id] = 0;

                GameState g;
                g.valid = true;
                g.levelId = mapB.id;
                g.position = {0.0f, 0.0f, 0.0f};
                g.forward = {1.0f, 0.0f, 0.0f};
                SaveState sv;
                sv.valid = true;
                sv.revision = 3901;
                sv.lastLevel = mapB.id;
                sv.tracked = qDeliver.id;
                sv.trackedMap = mapB.id;
                sv.cargoTelemetryValid = true;
                Config cfg;
                RoutePlannerState pl;
                pl.levelId = mapB.id;
                std::vector<LevelInfo> sibsA{mapA};
                const MapLogistics lB =
                    BuildMapLogistics(mapB, g, sv, cfg, strings, sibsA, &pl);
                assert(lB.campaign.valid);
                const HorizonMapForecast* mA = nullptr;
                for (const auto& mf : lB.campaign.maps) {
                    if (mf.mapId == mapA.id) mA = &mf;
                }
                assert(mA != nullptr && mA->reachable && mA->hops == 1);
                assert(std::find(mA->lockedGatewayQuestIds.begin(),
                                 mA->lockedGatewayQuestIds.end(),
                                 std::string("TUNNEL_Q")) != mA->lockedGatewayQuestIds.end());
                bool sawTunnelUnlock = false;
                for (const auto& step : lB.campaign.unlockSteps) {
                    if (step.questId == "TUNNEL_Q") {
                        sawTunnelUnlock = true;
                        assert(!step.reason.empty());
                    }
                }
                assert(sawTunnelUnlock);

                // Reciprocal direction A -> B must exist from the gwZone pair and carry the lock.
                GameState gA = g;
                gA.levelId = mapA.id;
                SaveState svA;
                svA.valid = true;
                svA.revision = 3902;
                svA.lastLevel = mapA.id;
                svA.tracked = qFromA.id;
                svA.trackedMap = mapA.id;
                svA.cargoTelemetryValid = true;
                RoutePlannerState plA;
                plA.levelId = mapA.id;
                std::vector<LevelInfo> sibsB{mapB};
                const MapLogistics lA =
                    BuildMapLogistics(mapA, gA, svA, cfg, strings, sibsB, &plA);
                const HorizonMapForecast* mB = nullptr;
                for (const auto& mf : lA.campaign.maps) {
                    if (mf.mapId == mapB.id) mB = &mf;
                }
                assert(mB != nullptr && mB->reachable && mB->hops == 1);
                assert(std::find(mB->lockedGatewayQuestIds.begin(),
                                 mB->lockedGatewayQuestIds.end(),
                                 std::string("TUNNEL_Q")) != mB->lockedGatewayQuestIds.end());
                // Finishing the quest clears the gateway lock.
                SaveState svDone = svA;
                svDone.finished.insert("TUNNEL_Q");
                const MapLogistics lADone =
                    BuildMapLogistics(mapA, gA, svDone, cfg, strings, sibsB, &plA);
                mB = nullptr;
                for (const auto& mf : lADone.campaign.maps) {
                    if (mf.mapId == mapB.id) mB = &mf;
                }
                assert(mB != nullptr && mB->reachable);
                assert(mB->lockedGatewayQuestIds.empty());
            }
            // 37j. Unlock chain lists prerequisites before dependents and records the
            // cargo unlock label for HUD quest bonuses.
            {
                LevelInfo ulLvl;
                ulLvl.id = "level_unlock_order";
                ulLvl.loaded = true;
                Zone zDrop;
                zDrop.name = "U_DROP";
                zDrop.label = "Unlock Drop";
                zDrop.x = 100.0f;
                zDrop.z = 0.0f;
                zDrop.types = {"dropoff"};
                zDrop.typeMask = ComputeZoneTypeMask(zDrop.types);
                ulLvl.zones = {zDrop};
                ulLvl.zoneIndex[zDrop.name] = 0;

                Quest qNeed;
                qNeed.id = "Q_NEED";
                qNeed.name = "Needs Locked Cargo";
                qNeed.kind = "contract";
                QuestStage ns;
                ns.zones = {"U_DROP"};
                ns.deliveries.push_back(
                    StageDelivery{ulLvl.id, "U_DROP", "CargoBricks", 1});
                qNeed.stages.push_back(ns);

                Quest qTarget;
                qTarget.id = "Q_TARGET";
                qTarget.name = "Unlocks Cargo";
                qTarget.kind = "contract";
                qTarget.blockers = {"Q_MID"};
                QuestUnlock uCargo;
                uCargo.map = ulLvl.id;
                uCargo.zone = "U_DROP";
                uCargo.kind = "supply";
                uCargo.loads.push_back(ZoneCargo{"CargoBricks", -1});
                qTarget.unlocks.push_back(uCargo);
                qTarget.stages.push_back(QuestStage{});

                Quest qMid;
                qMid.id = "Q_MID";
                qMid.name = "Mid Prereq";
                qMid.kind = "contract";
                qMid.blockers = {"Q_OPEN"};
                qMid.stages.push_back(QuestStage{});

                Quest qOpen;
                qOpen.id = "Q_OPEN";
                qOpen.name = "Open Prereq";
                qOpen.kind = "contract";
                qOpen.stages.push_back(QuestStage{});

                ulLvl.quests = {qNeed, qTarget, qMid, qOpen};
                for (size_t i = 0; i < ulLvl.quests.size(); ++i)
                    ulLvl.questIndex[ulLvl.quests[i].id] = i;

                GameState ug;
                ug.valid = true;
                ug.levelId = ulLvl.id;
                ug.position = {0.0f, 0.0f, 0.0f};
                ug.forward = {1.0f, 0.0f, 0.0f};
                SaveState usv;
                usv.valid = true;
                usv.revision = 3903;
                usv.lastLevel = ulLvl.id;
                usv.tracked = qNeed.id;
                usv.trackedMap = ulLvl.id;
                usv.cargoTelemetryValid = true;
                Config ucfg;
                RoutePlannerState upl;
                upl.levelId = ulLvl.id;
                const MapLogistics ulogi =
                    BuildMapLogistics(ulLvl, ug, usv, ucfg, strings, {}, &upl);
                assert(ulogi.campaign.valid);
                int iOpen = -1, iMid = -1, iTarget = -1;
                for (size_t i = 0; i < ulogi.campaign.unlockSteps.size(); ++i) {
                    const HorizonUnlockStep& step = ulogi.campaign.unlockSteps[i];
                    if (step.questId == "Q_OPEN") iOpen = static_cast<int>(i);
                    if (step.questId == "Q_MID") iMid = static_cast<int>(i);
                    if (step.questId == "Q_TARGET") {
                        iTarget = static_cast<int>(i);
                        assert(step.cargoId == "CargoBricks");
                    }
                }
                assert(iOpen >= 0 && iMid > iOpen && iTarget > iMid);
            }
            // 37k. A mission vehicle relocated to this map by ObjectiveTruckResolver must use
            // its live marker position even when its static trucks.json level is a sibling.
            {
                LevelInfo cur;
                cur.id = "level_veh_cur";
                cur.loaded = true;
                LevelInfo sib;
                sib.id = "level_veh_sib";
                sib.loaded = true;
                WorldVehicleEntry v;
                v.id = "truck_x";
                v.task = "TASK_VEH";
                v.kind = "truck";
                v.levelId = sib.id;
                v.x = 10.0f;
                v.z = 10.0f;
                v.displayName = "Test Truck";
                std::vector<WorldVehicleEntry> vehs{v};
                std::vector<LevelInfo> sibs{sib};
                GameState vg;
                vg.valid = true;
                vg.levelId = cur.id;
                vg.position = {0.0f, 0.0f, 0.0f};
                vg.forward = {1.0f, 0.0f, 0.0f};
                SaveState vsv;
                vsv.valid = true;
                vsv.revision = 3904;
                vsv.lastLevel = cur.id;
                vsv.liveObjectiveTruckLevels["TASK_VEH"] = cur.id;
                vsv.liveObjectivePositions["TASK_VEH"] = Vec3{123.0f, 0.0f, 456.0f};
                Config vcfg;
                RoutePlannerState vpl;
                vpl.levelId = cur.id;
                const MapLogistics vlogi =
                    BuildMapLogistics(cur, vg, vsv, vcfg, strings, sibs, &vpl, &vehs);
                const WorldVehicleEntry* found = nullptr;
                for (const WorldVehicleEntry& wv : vlogi.progression.vehicles) {
                    if (wv.task == "TASK_VEH" || wv.id == "truck_x") found = &wv;
                }
                assert(found != nullptr);
                assert(found->levelId == cur.id);
                assert(std::fabs(found->x - 123.0f) < 0.01f);
                assert(std::fabs(found->z - 456.0f) < 0.01f);
            }
            std::cout << "[PASS] Suite 37: Mission vs Bulk Hauling Mode verified (hub="
                      << logiHaul.route.bulkHubName << ", haulPeak=" << logiHaul.route.peakSlots
                      << "s, synPreStagePeak=" << synLogiH.route.peakSlots
                      << "s, PNG=/tmp/audit_mode_mission.png & /tmp/audit_mode_hauling.png)\n";
        }

        // --- 38. Live-Playtest Fixes: Oil Rig Drill Capacity/Icon, Loose Pass-By Drop Filter,
        //         Pinned-Job Survival, Bulk Hauling Scopes/Hubs/Receipts & Verification Renders ---
        {
            // 38a. CargoBigDrill ("Oil Rig Drill") must NEVER render as Fuel/Oil Barrels!
            assert(ui_art::ClassifyCargoVisual("CargoBigDrill", "Oil Rig Drill") !=
                   ui_art::CargoVisualKind::Fuel);
            assert(ui_art::ClassifyCargoVisual("CargoBigDrill", "Oil Rig Drill") ==
                   ui_art::CargoVisualKind::Parts);
            assert(ui_art::ClassifyCargoVisual("CargoFuel", "Fuel") ==
                   ui_art::CargoVisualKind::Fuel);

            // 38b. 5-slot CargoBigDrill on a 5-slot semi-trailer where HUD reported 1 merged tile:
            //      capacity floor raises to 5 (5/5, NOT 5/1) and overpackSlots == 0 (NO +16 OVERLOAD)!
            {
                LevelInfo drillLvl;
                drillLvl.id = "level_drill_cap_test";
                drillLvl.loaded = true;
                drillLvl.mapX = 1200.0f;
                drillLvl.mapZ = 1200.0f;
                Zone zSite;
                zSite.name = "DRILLING_SITE";
                zSite.x = 200.0f;
                zSite.z = 0.0f;
                zSite.types = {"dropoff"};
                zSite.typeMask = ComputeZoneTypeMask(zSite.types);
                drillLvl.zones = {zSite};
                drillLvl.zoneIndex[zSite.name] = 0;

                Quest qDrill;
                qDrill.id = "TEST_BIG_DRILL";
                qDrill.kind = "contract";
                QuestStage st;
                st.zones = {zSite.name};
                st.deliveries = {{drillLvl.id, zSite.name, "CargoBigDrill", 1},
                                 {drillLvl.id, zSite.name, "CargoWoodenPlanks", 12}};
                qDrill.stages = {st};
                drillLvl.quests = {qDrill};
                drillLvl.questIndex[qDrill.id] = 0;

                SaveState drillSave;
                drillSave.valid = true;
                drillSave.revision = 3801;
                drillSave.lastLevel = drillLvl.id;
                drillSave.tracked = qDrill.id;
                drillSave.cargoTelemetryValid = true;
                drillSave.cargoCapacityValid = true;
                drillSave.truckCargoCapacity = 0;
                drillSave.trailerCargoCapacity = 1;  // Simulates single merged 5-slot tile!
                drillSave.trailerAttached = true;
                drillSave.carriedCargos["CargoBigDrill"] =
                    CarriedCargo{"CargoBigDrill", 1, 0, 0.0f};
                drillSave.totalCarriedUnits = 1;

                GameState drillGs;
                drillGs.valid = true;
                drillGs.levelId = drillLvl.id;
                drillGs.position = {0.0f, 0.0f, 0.0f};
                drillGs.forward = {1.0f, 0.0f, 0.0f};
                drillGs.speedKmh = 37.0f;

                Config drillCfg;
                RoutePlannerState drillPlan;
                drillPlan.levelId = drillLvl.id;
                const MapLogistics drillLogi = BuildMapLogistics(
                    drillLvl, drillGs, drillSave, drillCfg, strings, {}, &drillPlan);
                assert(drillLogi.tracked.capacityKnown);
                assert(drillLogi.tracked.occupiedSlots == 5);
                assert(drillLogi.tracked.capacitySlots >= 5);
                assert(drillLogi.tracked.overpackSlots == 0);
            }

            // 38c. CargoLossDetector: driving past roadside loose Concrete Slab at 37 km/h must NOT
            //      trigger a false "CARGO DROPPED" alert, while a genuine packed spill MUST trigger!
            {
                CargoLossDetector det;
                SaveState sBase;
                sBase.valid = true;
                sBase.cargoTelemetryValid = true;
                sBase.lastLevel = "level_us_01_02";
                GameState gFast;
                gFast.valid = true;
                gFast.levelId = "level_us_01_02";
                gFast.position = {0.0f, 0.0f, 0.0f};
                gFast.speedKmh = 37.0f;

                // Approach roadside loose slab (enters 26m radius for 2.0s at 37 km/h, then leaves)
                det.Update(gFast.levelId, gFast, sBase, strings, false, 0.25f);
                SaveState sNear = sBase;
                sNear.carriedCargos["CargoConcreteSlab"] =
                    CarriedCargo{"CargoConcreteSlab", 0, 1, 14.0f};
                sNear.totalLooseUnits = 1;
                sNear.totalCarriedUnits = 1;
                for (int i = 0; i < 8; ++i) {
                    gFast.position.x += 2.5f;
                    det.Update(gFast.levelId, gFast, sNear, strings, false, 0.25f);
                }
                gFast.position.x += 30.0f;
                det.Update(gFast.levelId, gFast, sBase, strings, false, 0.25f);
                assert(!det.alert.active);  // Roadside pass-by MUST NOT fire CARGO DROPPED!

                // Now test a genuine packed cargo spill: packed CargoWoodenPlanks disappears -> fires!
                SaveState sPacked = sBase;
                sPacked.carriedCargos["CargoWoodenPlanks"] =
                    CarriedCargo{"CargoWoodenPlanks", 2, 0, 0.0f};
                sPacked.totalCarriedUnits = 2;
                det.Update(gFast.levelId, gFast, sPacked, strings, false, 0.25f);
                det.Update(gFast.levelId, gFast, sBase, strings, false, 0.25f);
                assert(det.alert.active);
                assert(det.alert.cargoId == "CargoWoodenPlanks");

                // Loose/unpacked logs on a strapped semi-trailer dropping out of proximity must
                // NOT fire CARGO DROPPED while HUD packed count is unchanged.
                det.Reset();
                SaveState sLogs;
                sLogs.valid = true;
                sLogs.cargoTelemetryValid = true;
                sLogs.lastLevel = "level_us_01_02";
                sLogs.trailerAttached = true;
                sLogs.attachedTrailerName = "semi_trailer";
                sLogs.carriedCargos["CargoLogsMedium"] =
                    CarriedCargo{"CargoLogsMedium", 1, 1, 3.0f};
                sLogs.totalCarriedUnits = 2;
                sLogs.totalLooseUnits = 1;
                GameState gLogs;
                gLogs.valid = true;
                gLogs.vehicle = 0x1000;
                gLogs.truckId = "truck_a";
                gLogs.levelId = "level_us_01_02";
                gLogs.position = {0.0f, 0.0f, 0.0f};
                gLogs.speedKmh = 12.0f;
                det.Update(gLogs.levelId, gLogs, sLogs, strings, false, 0.25f);
                SaveState sLogsNoLoose = sLogs;
                sLogsNoLoose.carriedCargos["CargoLogsMedium"] =
                    CarriedCargo{"CargoLogsMedium", 1, 0, 0.0f};
                sLogsNoLoose.totalCarriedUnits = 1;
                sLogsNoLoose.totalLooseUnits = 0;
                gLogs.position.x = 10.0f;
                det.Update(gLogs.levelId, gLogs, sLogsNoLoose, strings, false, 0.25f);
                assert(!det.alert.active);

                // Switching active vehicle must re-prime, not report the other truck's empty slots
                // as dropped cargo. Genuine packed loss on the same vehicle still alerts.
                SaveState sTruck = sLogsNoLoose;
                SaveState sEmptyRig = sTruck;
                sEmptyRig.carriedCargos.clear();
                sEmptyRig.totalCarriedUnits = 0;
                sEmptyRig.totalLooseUnits = 0;
                det.Update(gLogs.levelId, gLogs, sTruck, strings, false, 0.25f);
                gLogs.vehicle = 0x2000;
                gLogs.truckId = "truck_b";
                det.Update(gLogs.levelId, gLogs, sEmptyRig, strings, false, 0.25f);
                assert(!det.alert.active);
                det.Update(gLogs.levelId, gLogs, sTruck, strings, false, 0.25f);
                assert(!det.alert.active);
                det.Update(gLogs.levelId, gLogs, sEmptyRig, strings, false, 0.25f);
                assert(det.alert.active);
            }

            // 38d. Pinned jobs survive untracking a mission AND survive onboardHold;
            //      HaulScope (0/1/2), Hub Override, Excluded Keys, Top-3 BulkHubOptions,
            //      and LoadPlanItem::allocations ("Why This Load?") all work accurately!
            {
                LevelInfo hLvl;
                hLvl.id = "level_suite38_haul";
                hLvl.loaded = true;
                hLvl.mapX = 2000.0f;
                hLvl.mapZ = 2000.0f;

                Zone zHubA;
                zHubA.name = "HUB_NORTH";
                zHubA.label = "North Lumber Depot";
                zHubA.x = 120.0f;
                zHubA.z = 0.0f;
                zHubA.types = {"pickup"};
                zHubA.typeMask = ComputeZoneTypeMask(zHubA.types);
                zHubA.loads = {ZoneCargo{"CargoWoodenPlanks", -1}, ZoneCargo{"CargoMetalPlanks", -1}};

                Zone zHubB;
                zHubB.name = "HUB_SOUTH";
                zHubB.label = "South Yard";
                zHubB.x = 0.0f;
                zHubB.z = 240.0f;
                zHubB.types = {"pickup"};
                zHubB.typeMask = ComputeZoneTypeMask(zHubB.types);
                zHubB.loads = {ZoneCargo{"CargoWoodenPlanks", -1},
                               ZoneCargo{"CargoConcreteBlocks", -1}};

                Zone zDrop1;
                zDrop1.name = "DROP_BRIDGE";
                zDrop1.label = "River Bridge";
                zDrop1.x = 320.0f;
                zDrop1.z = 0.0f;
                zDrop1.types = {"dropoff"};
                zDrop1.typeMask = ComputeZoneTypeMask(zDrop1.types);

                Zone zDrop2;
                zDrop2.name = "DROP_MILL";
                zDrop2.label = "Old Sawmill";
                zDrop2.x = 380.0f;
                zDrop2.z = 80.0f;
                zDrop2.types = {"dropoff"};
                zDrop2.typeMask = ComputeZoneTypeMask(zDrop2.types);

                Zone zDrop3;
                zDrop3.name = "DROP_DEPOT";
                zDrop3.label = "Supply Depot";
                zDrop3.x = 460.0f;
                zDrop3.z = 160.0f;
                zDrop3.types = {"dropoff"};
                zDrop3.typeMask = ComputeZoneTypeMask(zDrop3.types);

                hLvl.zones = {zHubA, zHubB, zDrop1, zDrop2, zDrop3};
                for (size_t i = 0; i < hLvl.zones.size(); ++i) {
                    hLvl.zoneIndex[hLvl.zones[i].name] = i;
                }

                // Quest 1 (2 stages: open Planks x2, future Stage 2 Metal Beams x1)
                Quest q1;
                q1.id = "Q_BRIDGE_STAGE";
                q1.name = "Bridge Restoration";
                q1.kind = "contract";
                QuestStage q1s1;
                q1s1.zones = {zDrop1.name};
                q1s1.deliveries = {{hLvl.id, zDrop1.name, "CargoWoodenPlanks", 2}};
                QuestStage q1s2;
                q1s2.zones = {zDrop2.name};
                q1s2.deliveries = {{hLvl.id, zDrop2.name, "CargoMetalPlanks", 1}};
                q1.stages = {q1s1, q1s2};

                // Quest 2 (open Planks x2)
                Quest q2;
                q2.id = "Q_MILL_REPAIR";
                q2.name = "Mill Repairs";
                q2.kind = "task";
                QuestStage q2s1;
                q2s1.zones = {zDrop2.name};
                q2s1.deliveries = {{hLvl.id, zDrop2.name, "CargoWoodenPlanks", 2}};
                q2.stages = {q2s1};

                // Quest 3 (locked behind Q_UNFINISHED_PREREQ, needs Metal Beams x1 + Concrete Blocks x1)
                Quest q3;
                q3.id = "Q_LOCKED_DEPOT";
                q3.name = "Depot Expansion";
                q3.kind = "contract";
                q3.blockers = {"Q_UNFINISHED_PREREQ"};
                QuestStage q3s1;
                q3s1.zones = {zDrop3.name};
                q3s1.deliveries = {{hLvl.id, zDrop3.name, "CargoMetalPlanks", 1},
                                   {hLvl.id, zDrop3.name, "CargoConcreteBlocks", 1}};
                q3.stages = {q3s1};

                hLvl.quests = {q1, q2, q3};
                for (size_t i = 0; i < hLvl.quests.size(); ++i) {
                    hLvl.questIndex[hLvl.quests[i].id] = i;
                }

                GameState hGs;
                hGs.valid = true;
                hGs.levelId = hLvl.id;
                hGs.position = {0.0f, 0.0f, 0.0f};
                hGs.forward = {1.0f, 0.0f, 0.0f};
                hGs.speedKmh = 0.0f;

                SaveState hSave;
                hSave.valid = true;
                hSave.revision = 3802;
                hSave.lastLevel = hLvl.id;
                hSave.cargoTelemetryValid = true;
                hSave.cargoCapacityValid = true;
                hSave.truckCargoCapacity = 2;
                hSave.trailerCargoCapacity = 6;
                hSave.trailerAttached = true;

                Config hCfg;
                hCfg.routeMode = static_cast<int>(RouteMode::Hauling);
                hCfg.routeSlotBudget = 8;

                // Scope 0 (Open + Future): picks HUB_NORTH, includes Q1 open + Q2 open + Q1 Stage 2,
                // skips locked Q3, and populates top-2 BulkHubOptions & LoadPlanItem::allocations!
                RoutePlannerState plan0;
                plan0.levelId = hLvl.id;
                plan0.routeMode = RouteMode::Hauling;
                plan0.haulScope = 0;
                plan0.slotBudget = 8;
                const MapLogistics lg0 =
                    BuildMapLogistics(hLvl, hGs, hSave, hCfg, strings, {}, &plan0);
                assert(lg0.bulkHubOptions.size() >= 2);
                assert(lg0.loadPlan.zoneId == "HUB_NORTH");
                bool foundPlanksAlloc = false;
                bool foundFutureAlloc = false;
                bool foundLockedAlloc = false;
                for (const LoadPlanItem& it : lg0.loadPlan.items) {
                    if (it.cargoId == "CargoWoodenPlanks" && it.allocations.size() >= 2) {
                        foundPlanksAlloc = true;
                    }
                    for (const LoadPlanAllocation& al : it.allocations) {
                        if (al.isPreStage) foundFutureAlloc = true;
                        if (al.isLocked) foundLockedAlloc = true;
                    }
                }
                assert(foundPlanksAlloc);
                assert(foundFutureAlloc);
                assert(!foundLockedAlloc);

                // Scope 1 (Open Only): excludes Q1 future Stage 2!
                RoutePlannerState plan1 = plan0;
                plan1.haulScope = 1;
                const MapLogistics lg1 =
                    BuildMapLogistics(hLvl, hGs, hSave, hCfg, strings, {}, &plan1);
                bool sawFutureInScope1 = false;
                for (const LoadPlanItem& it : lg1.loadPlan.items) {
                    for (const LoadPlanAllocation& al : it.allocations) {
                        if (al.isPreStage) sawFutureInScope1 = true;
                    }
                }
                assert(!sawFutureInScope1);

                // Scope 2 (Incl. Locked): includes Q3 locked quest!
                RoutePlannerState plan2 = plan0;
                plan2.haulScope = 2;
                const MapLogistics lg2 =
                    BuildMapLogistics(hLvl, hGs, hSave, hCfg, strings, {}, &plan2);
                bool sawLockedInScope2 = false;
                for (const LoadPlanItem& it : lg2.loadPlan.items) {
                    for (const LoadPlanAllocation& al : it.allocations) {
                        if (al.isLocked) sawLockedInScope2 = true;
                    }
                }
                assert(sawLockedInScope2);

                // Hub override: forcing HUB_SOUTH makes HUB_SOUTH the active loadPlan hub!
                RoutePlannerState planHub = plan0;
                planHub.bulkHubOverrideZoneId = "HUB_SOUTH";
                const MapLogistics lgHub =
                    BuildMapLogistics(hLvl, hGs, hSave, hCfg, strings, {}, &planHub);
                assert(lgHub.loadPlan.zoneId == "HUB_SOUTH");

                // Excluding Q_MILL_REPAIR removes it from selected quickWins!
                std::string millKey;
                for (const TripSuggestion& qw : lg0.quickWins) {
                    if (qw.questId == "Q_MILL_REPAIR") {
                        millKey = qw.key;
                        break;
                    }
                }
                assert(!millKey.empty());
                RoutePlannerState planEx = plan0;
                planEx.excludedKeys.insert(millKey);
                const MapLogistics lgEx =
                    BuildMapLogistics(hLvl, hGs, hSave, hCfg, strings, {}, &planEx);
                for (const TripSuggestion& qw : lgEx.quickWins) {
                    if (qw.key == millKey) assert(!qw.selected);
                }

                // Pinned-job survival: pin Q_MILL_REPAIR while untracked -> MUST remain selected!
                RoutePlannerState planPin;
                planPin.levelId = hLvl.id;
                planPin.routeMode = RouteMode::Mission;
                planPin.slotBudget = 8;
                planPin.selectedKeys.insert(millKey);
                SaveState untrackedSave = hSave;
                untrackedSave.tracked.clear();
                Config mCfg = hCfg;
                mCfg.routeMode = static_cast<int>(RouteMode::Mission);
                const MapLogistics lgUntracked = BuildMapLogistics(
                    hLvl, hGs, untrackedSave, mCfg, strings, {}, &planPin);
                bool pinSurvived = false;
                for (const TripSuggestion& qw : lgUntracked.quickWins) {
                    if (qw.key == millKey && qw.selected) pinSurvived = true;
                }
                assert(pinSurvived);

                // 38d-pack. Multi-trip packing + leg distance: three slots, two 1-slot
                // planks and two 2-slot beams from the same hub to two destinations.
                // Expect two mixed runs (not three greedy first-fit runs), no duplicate
                // cargo or overpacking, and an estimate equal to the straight-line replay
                // of the proposed stop order including the return-to-pickup leg.
                {
                    LevelInfo mixLvl = hLvl;
                    mixLvl.quests.clear();
                    mixLvl.questIndex.clear();

                    Quest qMixPlanks;
                    qMixPlanks.id = "Q_MIX_A_PLANKS";
                    qMixPlanks.name = "Bridge Planks";
                    qMixPlanks.kind = "task";
                    QuestStage qMixPlanksStage;
                    qMixPlanksStage.zones = {zDrop1.name};
                    qMixPlanksStage.deliveries = {
                        {mixLvl.id, zDrop1.name, "CargoWoodenPlanks", 2}};
                    qMixPlanks.stages = {qMixPlanksStage};

                    Quest qMixBeams;
                    qMixBeams.id = "Q_MIX_B_BEAMS";
                    qMixBeams.name = "Mill Beams";
                    qMixBeams.kind = "task";
                    QuestStage qMixBeamsStage;
                    qMixBeamsStage.zones = {zDrop2.name};
                    qMixBeamsStage.deliveries = {
                        {mixLvl.id, zDrop2.name, "CargoMetalPlanks", 2}};
                    qMixBeams.stages = {qMixBeamsStage};

                    mixLvl.quests = {qMixPlanks, qMixBeams};
                    for (size_t i = 0; i < mixLvl.quests.size(); ++i) {
                        mixLvl.questIndex[mixLvl.quests[i].id] = i;
                    }

                    SaveState mixSave = hSave;
                    mixSave.tracked.clear();
                    mixSave.trackedMap.clear();
                    mixSave.trackedMaps.clear();
                    mixSave.active.clear();
                    mixSave.truckCargoCapacity = 3;
                    mixSave.trailerCargoCapacity = 0;
                    mixSave.trailerAttached = false;

                    Config mixCfg = hCfg;
                    mixCfg.routeMode = static_cast<int>(RouteMode::Hauling);
                    mixCfg.haulScope = 1;
                    mixCfg.routeSlotBudget = 3;

                    RoutePlannerState mixPlan;
                    mixPlan.levelId = mixLvl.id;
                    mixPlan.routeMode = RouteMode::Hauling;
                    mixPlan.haulScope = 1;
                    mixPlan.slotBudget = 3;

                    const MapLogistics mixLogi = BuildMapLogistics(
                        mixLvl, hGs, mixSave, mixCfg, strings, {}, &mixPlan);

                    assert(mixLogi.campaign.valid);
                    assert(mixLogi.campaign.trips.size() == 2);

                    std::map<std::string, int> expectedByCargo;
                    for (const Quest& q : mixLvl.quests) {
                        for (const QuestStage& st : q.stages) {
                            for (const StageDelivery& sd : st.deliveries) {
                                expectedByCargo[sd.cargo] += sd.count;
                            }
                        }
                    }
                    std::map<std::string, int> deliveredByCargo;
                    const int slotCap = mixSave.truckCargoCapacity;
                    for (const HorizonTrip& trip : mixLogi.campaign.trips) {
                        assert(trip.loadSlots <= slotCap);
                        std::set<std::string> seenInTrip;
                        int itemSlots = 0;
                        std::set<std::string> cargoKinds;
                        for (const HorizonTripItem& it : trip.load) {
                            assert(it.count > 0);
                            const std::string key =
                                it.cargoId + "|" + it.questId + "|" + it.dropoffZoneId;
                            assert(seenInTrip.insert(key).second);
                            cargoKinds.insert(it.cargoId);
                            itemSlots += it.slots;
                            deliveredByCargo[it.cargoId] += it.count;
                        }
                        assert(cargoKinds.size() >= 2);
                        assert(itemSlots == trip.loadSlots);
                    }
                    assert(deliveredByCargo == expectedByCargo);

                    // Straight-line replay of the proposed stop order across trips,
                    // including the return from each run's last dropoff to the next pickup.
                    float replayMeters = 0.0f;
                    float plannerMeters = 0.0f;
                    bool havePrev = true;
                    std::string prevMap = hGs.levelId;
                    float prevX = hGs.position.x;
                    float prevZ = hGs.position.z;
                    for (const HorizonTrip& trip : mixLogi.campaign.trips) {
                        const float before = replayMeters;
                        for (const HorizonTripStop& st : trip.stops) {
                            if (havePrev && st.mapId == prevMap) {
                                replayMeters +=
                                    std::hypot(st.x - prevX, st.z - prevZ);
                            }
                            prevMap = st.mapId;
                            prevX = st.x;
                            prevZ = st.z;
                            havePrev = true;
                        }
                        const float legReplay = replayMeters - before;
                        assert(trip.estimatedMeters > 0.0f);
                        assert(trip.estimatedMetersIsEstimate);  // synthetic fixture has no road grid
                        assert(std::fabs(trip.estimatedMeters - legReplay) < 1.0f);
                        plannerMeters += trip.estimatedMeters;
                    }

                    // Chosen first load matches loadPlan, route.stops and the active board hub.
                    const HorizonTrip& firstTrip = mixLogi.campaign.trips.front();
                    assert(mixLogi.loadPlan.valid);
                    assert(mixLogi.loadPlan.zoneId == firstTrip.hubZoneId);
                    std::map<std::string, int> firstTripByCargo;
                    for (const HorizonTripItem& it : firstTrip.load) {
                        firstTripByCargo[it.cargoId] += it.count;
                    }
                    std::map<std::string, int> loadPlanByCargo;
                    for (const LoadPlanItem& li : mixLogi.loadPlan.items) {
                        loadPlanByCargo[li.cargoId] += li.take;
                    }
                    assert(loadPlanByCargo == firstTripByCargo);
                    assert(mixLogi.loadPlan.units == firstTrip.loadUnits);
                    assert(mixLogi.loadPlan.slots == firstTrip.loadSlots);
                    std::map<std::tuple<std::string, std::string, std::string>, int>
                        firstTripByLeg;
                    for (const HorizonTripItem& it : firstTrip.load) {
                        firstTripByLeg[{it.cargoId, it.questId, it.dropoffZoneId}] += it.count;
                    }
                    std::map<std::tuple<std::string, std::string, std::string>, int>
                        loadPlanByLeg;
                    for (const LoadPlanItem& li : mixLogi.loadPlan.items) {
                        for (const LoadPlanAllocation& al : li.allocations) {
                            loadPlanByLeg[{li.cargoId, al.questId, al.dropoffZoneId}] += al.count;
                        }
                    }
                    assert(loadPlanByLeg == firstTripByLeg);

                    std::map<std::string, int> routePickupByCargo;
                    std::map<std::string, int> routeDropByCargo;
                    for (const RouteStop& st : mixLogi.route.stops) {
                        if (st.kind == RouteStopKind::Pickup &&
                            st.zoneId == firstTrip.hubZoneId) {
                            for (const RouteStopItem& it : st.items) {
                                routePickupByCargo[it.cargoId] += it.count;
                            }
                        }
                        if (st.kind == RouteStopKind::Dropoff) {
                            for (const RouteStopItem& it : st.items) {
                                if (firstTripByCargo.count(it.cargoId) != 0) {
                                    routeDropByCargo[it.cargoId] += it.count;
                                }
                            }
                        }
                    }
                    assert(routePickupByCargo == firstTripByCargo);
                    assert(routeDropByCargo == firstTripByCargo);
                    assert(mixLogi.route.stops.size() == firstTrip.stops.size());
                    for (size_t si = 0; si < firstTrip.stops.size(); ++si) {
                        const HorizonTripStop& want = firstTrip.stops[si];
                        const RouteStop& got = mixLogi.route.stops[si];
                        assert(got.kind == want.kind);
                        assert(got.zoneId == want.zoneId);
                        std::map<std::tuple<std::string, std::string, std::string>, int>
                            wantItems;
                        std::map<std::tuple<std::string, std::string, std::string>, int>
                            gotItems;
                        for (const HorizonTripItem& it : want.items) {
                            const std::string zoneKey =
                                want.kind == RouteStopKind::Pickup ? std::string{}
                                                                   : it.dropoffZoneId;
                            wantItems[{it.cargoId, it.questId, zoneKey}] += it.count;
                        }
                        for (const RouteStopItem& it : got.items) {
                            const std::string zoneKey =
                                got.kind == RouteStopKind::Pickup ? std::string{} : got.zoneId;
                            gotItems[{it.cargoId, it.questId, zoneKey}] += it.count;
                        }
                        assert(gotItems == wantItems);
                    }

                    bool activeHubMatches = false;
                    for (const BulkHubOption& hub : mixLogi.bulkHubOptions) {
                        if (hub.isActive && hub.zoneId == mixLogi.loadPlan.zoneId) {
                            activeHubMatches = true;
                        }
                    }
                    assert(activeHubMatches);

                    assert(std::fabs(plannerMeters - replayMeters) < 1.0f);
                    std::cout << "[PASS] 38d-pack: 2 mixed runs, replay="
                              << static_cast<int>(replayMeters) << "m, planner="
                              << static_cast<int>(plannerMeters) << "m\n";
                }

                // 38e. Render 3 verification PNGs:
                //  (1) /tmp/verify_driving_keepout.png: 1080p Bottom-Right Full-Map + Oil Rig Drill + simulated native top-right text
                //  (2) /tmp/verify_drawer_hauling.png: Stopped Drawer in Bulk Hauling with destination breakdown + ALT+K
                //  (3) /tmp/verify_f12_routebuilder.png: F12 Tab 0 ROUTE & CARGO with Hub selector + Why This Load? receipt
                auto renderVerifyPng = [&](const LevelInfo& lvl, const GameState& g,
                                           const SaveState& sv, Config& c, const MapLogistics& lg,
                                           RoutePlannerState& pl, const char* path,
                                           bool drawNativeTopRightMock,
                                           BoardNavState* bnav = nullptr) {
                    HudRuntimeState st;
                    OverlayFeedback fb;
                    OverlayFrame rf;
                    rf.gs = &g;
                    rf.save = &sv;
                    rf.cfg = &c;
                    rf.level = &lvl;
                    rf.mapTex = kMapId;
                    rf.strings = &strings;
                    rf.precomputedLogi = &lg;
                    rf.fonts = &uiFonts;
                    rf.planner = &pl;
                    rf.feedback = &fb;
                    rf.boardNav = bnav;
                    rf.state = &st;
                    ImGuiIO& rio = ImGui::GetIO();
                    rio.DisplaySize = ImVec2(1920, 1080);
                    rio.DeltaTime = 0.08f;
                    for (int f = 0; f < 30; ++f) {
                        ImGui::NewFrame();
                        if (f == 29) {
                            ImDrawList* bg = ImGui::GetBackgroundDrawList();
                            bg->AddRectFilledMultiColor(
                                ImVec2(0, 0), ImVec2(1920, 1080), IM_COL32(28, 36, 46, 255),
                                IM_COL32(22, 28, 38, 255), IM_COL32(42, 48, 52, 255),
                                IM_COL32(34, 40, 44, 255));
                            if (drawNativeTopRightMock) {
                                // Simulate SnowRunner's native top-right objective block (y=36..164)
                                bg->AddRectFilled(ImVec2(1500, 36), ImVec2(1896, 164),
                                                  IM_COL32(14, 18, 24, 175), 4.0f);
                                bg->AddText(uiFonts.bold, 28.0f, ImVec2(1530, 44),
                                            IM_COL32(238, 198, 62, 255),
                                            "Instruments Of Development");
                                bg->AddText(uiFonts.regular, 21.0f, ImVec2(1555, 92),
                                            IM_COL32(240, 242, 245, 255),
                                            "Deliver to the Warehouse: [Island Lake]:");
                                bg->AddText(uiFonts.regular, 21.0f, ImVec2(1660, 128),
                                            IM_COL32(240, 242, 245, 255),
                                            "Drilling Equipment x 0/3");
                            }
                        }
                        DrawOverlay(rf);
                        ImGui::Render();
                    }
                    ImageRGBA outImg{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
                    Rasterize(ImGui::GetDrawData(), outImg,
                              {{kFontId, &fontImg}, {kMapId, &mapImg}});
                    assert(stbi_write_png(path, outImg.w, outImg.h, 4, outImg.px.data(),
                                          outImg.w * 4) != 0);
                };

                // (1) Driving Full-Map Keepout + Oil Rig Drill 5/5 (no overload!)
                {
                    Config cDrive;
                    cDrive.hudScale = 1.05f;
                    cDrive.minimapCorner = 2;    // Bottom-Right
                    cDrive.minimapZoomStep = 2;  // Full-Map
                    cDrive.bottomClearance = 400.0f;
                    cDrive.showMinimapHud = true;
                    GameState gDrive = hudGs;
                    gDrive.speedKmh = 37.0f;
                    SaveState svDrive = msSave;
                    svDrive.tracked = "TEST_DRILL";
                    MapLogistics lgDrive = lg0;
                    lgDrive.tracked.hasTracked = true;
                    lgDrive.tracked.title = "Instruments Of Development";
                    lgDrive.tracked.capacityKnown = true;
                    lgDrive.tracked.capacitySlots = 5;
                    lgDrive.tracked.truckCapacitySlots = 0;
                    lgDrive.tracked.trailerCapacitySlots = 5;
                    lgDrive.tracked.trailerAttached = true;
                    lgDrive.tracked.occupiedSlots = 5;
                    lgDrive.tracked.overpackSlots = 0;
                    if (!lgDrive.route.stops.empty()) {
                        lgDrive.route.stops[0].kind = RouteStopKind::Dropoff;
                        lgDrive.route.stops[0].zoneName = "Drilling Site";
                        RouteStopItem it;
                        it.cargoId = "CargoBigDrill";
                        it.cargoName = "Oil Rig Drill";
                        it.count = 1;
                        it.slots = 5;
                        it.isTracked = true;
                        lgDrive.route.stops[0].items = {it};
                    }
                    renderVerifyPng(pedro, gDrive, svDrive, cDrive, lgDrive, plan0,
                                    "/tmp/verify_driving_keepout.png", true);
                }

                // (2) Stopped Drawer in Bulk Hauling mode with destination receipts & ALT+K
                {
                    Config cDraw;
                    cDraw.hudPreset = 0;
                    cDraw.minimapCorner = 2;
                    cDraw.routeMode = static_cast<int>(RouteMode::Hauling);
                    cDraw.drawerTriggerMode = 0;  // Handbrake / Smart Dwell
                    GameState gStop = hudGs;
                    gStop.speedKmh = 0.0f;
                    gStop.truckStateKnown = true;
                    gStop.handbrakeEngaged = true;
                    renderVerifyPng(hLvl, gStop, hSave, cDraw, lg0, plan0,
                                    "/tmp/verify_drawer_hauling.png", false);
                }

                // (3) F12 Tab 0 ROUTE & CARGO Interactive Route Builder + Why This Load?
                {
                    Config cF12;
                    cF12.showLogisticsBoard = true;
                    cF12.boardTab = 0;
                    cF12.routeMode = static_cast<int>(RouteMode::Hauling);
                    BoardNavState navF12;
                    navF12.routeAllocCursor = 0;
                    renderVerifyPng(hLvl, hGs, hSave, cF12, lg0, plan0,
                                    "/tmp/verify_f12_routebuilder.png", false, &navF12);
                }

                std::cout << "[PASS] Suite 38: Live-playtest fixes & Route Builder verified "
                             "(drill icon/5-slot cap, loose pass-by drop filter, pinned survival, "
                             "HaulScope 0/1/2, hub override, Why This Load receipts, 3 PNGs)\n";

                // --- 39. Smithville Dam 2-slot Bulk Hauling + Off-Map Gateway WHY + Stable Alt+1..4
                //         + F12 Missions Wildcard Pin + SyncHudPackedCargo Double-Count Fix ---
                {
                    LevelInfo smLvl;
                    smLvl.id = "level_us_01_02";
                    smLvl.loaded = true;
                    smLvl.mapX = 2000.0f;
                    smLvl.mapZ = 2000.0f;
                    auto mkSmZone = [](const std::string& id, const std::string& lbl, float x,
                                       float z, std::vector<std::string> types,
                                       std::vector<ZoneCargo> loads = {},
                                       const std::string& gwToMap = {}) {
                        Zone zn;
                        zn.name = id;
                        zn.label = lbl;
                        zn.x = x;
                        zn.z = z;
                        zn.types = std::move(types);
                        zn.typeMask = ComputeZoneTypeMask(zn.types);
                        zn.loads = std::move(loads);
                        zn.gatewayToMap = gwToMap;
                        return zn;
                    };
                    smLvl.zones = {
                        mkSmZone("HUB_WAREHOUSE", "Warehouse - Farm", 180.0f, 40.0f, {"pickup"},
                                 {{"CargoWoodenPlanks", -1}, {"CargoServiceSpareParts", -1}}),
                        mkSmZone("DROP_FARM", "Local Farm", 520.0f, 80.0f, {"dropoff"}),
                        mkSmZone("DROP_BRIDGE", "Dam Bridge", 690.0f, -60.0f, {"dropoff"}),
                        mkSmZone("DROP_TOWN", "Smithville Town", 840.0f, 120.0f, {"dropoff"}),
                        mkSmZone("DROP_QUARRY", "Quarry Overlook", 960.0f, -150.0f, {"dropoff"}),
                        mkSmZone("GW_ISLAND_LAKE", "Island Lake", -420.0f, -380.0f, {"gateway"},
                                 {}, "level_us_01_03"),
                    };
                    for (size_t i = 0; i < smLvl.zones.size(); ++i) {
                        smLvl.zoneIndex[smLvl.zones[i].name] = i;
                    }
                    {
                        // Multi-unit open Bulk Hub jobs (3x Wooden Planks > 2-slot flatbed!)
                        Quest q1;
                        q1.id = "Q_SM_FARM";
                        q1.name = "Farm Barn Rebuild";
                        q1.kind = "task";
                        QuestStage s1;
                        s1.deliveries.push_back(
                            StageDelivery{smLvl.id, "DROP_FARM", "CargoWoodenPlanks", 3});
                        q1.stages.push_back(s1);

                        Quest q2;
                        q2.id = "Q_SM_BRIDGE";
                        q2.name = "Dam Bridge Planks";
                        q2.kind = "task";
                        QuestStage s2;
                        s2.deliveries.push_back(
                            StageDelivery{smLvl.id, "DROP_BRIDGE", "CargoWoodenPlanks", 2});
                        q2.stages.push_back(s2);

                        Quest q3;
                        q3.id = "Q_SM_TOWN";
                        q3.name = "Town Spare Parts";
                        q3.kind = "task";
                        QuestStage s3;
                        s3.deliveries.push_back(
                            StageDelivery{smLvl.id, "DROP_TOWN", "CargoServiceSpareParts", 2});
                        q3.stages.push_back(s3);

                        Quest q4;
                        q4.id = "Q_SM_QUARRY";
                        q4.name = "Quarry Supply Run";
                        q4.kind = "task";
                        QuestStage s4;
                        s4.deliveries.push_back(
                            StageDelivery{smLvl.id, "DROP_QUARRY", "CargoServiceSpareParts", 1});
                        q4.stages.push_back(s4);

                        smLvl.quests = {q1, q2, q3, q4};
                        for (size_t i = 0; i < smLvl.quests.size(); ++i) {
                            smLvl.questIndex[smLvl.quests[i].id] = i;
                        }
                    }

                    // Off-map sibling level: Island Lake with tracked Instruments Of Development
                    LevelInfo ilLvl;
                    ilLvl.id = "level_us_01_03";
                    ilLvl.loaded = true;
                    ilLvl.zones = {
                        mkSmZone("IL_WAREHOUSE", "Warehouse", 400.0f, 200.0f, {"dropoff"}),
                    };
                    ilLvl.zoneIndex["IL_WAREHOUSE"] = 0;
                    {
                        Quest qOff;
                        qOff.id = "US_01_03_INSTRUMENTS";
                        qOff.name = "Instruments Of Development";
                        qOff.kind = "contract";
                        QuestStage sOff;
                        sOff.deliveries.push_back(
                            StageDelivery{ilLvl.id, "IL_WAREHOUSE", "CargoDrillingEquipment", 3});
                        qOff.stages.push_back(sOff);
                        ilLvl.quests = {qOff};
                        ilLvl.questIndex[qOff.id] = 0;
                    }
                    const std::vector<LevelInfo> smSiblings = {ilLvl};

                    GameState smGs;
                    smGs.valid = true;
                    smGs.levelId = smLvl.id;
                    smGs.position = {0.0f, 0.0f, 0.0f};
                    smGs.forward = {1.0f, 0.0f, 0.0f};
                    smGs.speedKmh = 28.0f;
                    smGs.fuelValid = true;
                    smGs.fuelCur = 340.0f;
                    smGs.fuelMax = 380.0f;
                    smGs.fuelRangeKm = 18.0f;

                    SaveState smSave;
                    smSave.valid = true;
                    smSave.lastLevel = smLvl.id;
                    smSave.revision = 910;
                    smSave.cargoTelemetryValid = true;
                    smSave.cargoCapacityValid = true;
                    smSave.truckCargoCapacity = 2;  // 2-slot flatbed (exact Smithville Dam setup!)
                    smSave.trailerCargoCapacity = 0;
                    smSave.tracked = "US_01_03_INSTRUMENTS";
                    smSave.trackedMap = ilLvl.id;
                    smSave.trackedMaps.insert(ilLvl.id);
                    {
                        ObjectiveState offObj;
                        offObj.id = "US_01_03_INSTRUMENTS";
                        offObj.map = ilLvl.id;
                        offObj.zones = {"IL_WAREHOUSE"};
                        offObj.cargos.push_back(
                            CargoNeed{ilLvl.id, "IL_WAREHOUSE", "CargoDrillingEquipment", 0, 3, 2});
                        smSave.active.push_back(offObj);
                    }

                    // 39a. Bulk Hauling on 2-slot flatbed with off-map tracked quest MUST route locally!
                    Config bulkCfg;
                    bulkCfg.routeMode = static_cast<int>(RouteMode::Hauling);
                    bulkCfg.haulScope = 2;  // Map-Wide
                    RoutePlannerState bulkPlan;
                    bulkPlan.levelId = smLvl.id;
                    bulkPlan.routeMode = RouteMode::Hauling;
                    bulkPlan.slotBudget = 2;
                    const MapLogistics lgBulk = BuildMapLogistics(
                        smLvl, smGs, smSave, bulkCfg, strings, smSiblings, &bulkPlan);
                    assert(lgBulk.route.active);
                    assert(lgBulk.route.activeStopIndex >= 0);
                    {
                        const RouteStop& st0 =
                            lgBulk.route.stops[static_cast<size_t>(lgBulk.route.activeStopIndex)];
                        assert(!st0.isGateway);
                        assert(st0.kind == RouteStopKind::Pickup);
                        assert(st0.zoneId == "HUB_WAREHOUSE");
                        for (const RouteStop& st : lgBulk.route.stops) {
                            assert(!st.isGateway);  // Never force gateway to Island Lake in local Bulk Haul
                        }
                        assert(lgBulk.loadPlan.valid && lgBulk.loadPlan.units == 2);
                    }

                    // 39b. Mission Mode with off-map tracked quest:
                    //      (i) No local pins -> Gateway stop MUST have isGateway=true + explicit WHY reason
                    Config misCfg;
                    misCfg.routeMode = static_cast<int>(RouteMode::Mission);
                    RoutePlannerState misPlan;
                    misPlan.levelId = smLvl.id;
                    misPlan.routeMode = RouteMode::Mission;
                    misPlan.slotBudget = 2;
                    const MapLogistics lgOffMap = BuildMapLogistics(
                        smLvl, smGs, smSave, misCfg, strings, smSiblings, &misPlan);
                    assert(lgOffMap.route.active && !lgOffMap.route.stops.empty());
                    assert(lgOffMap.route.stops[0].isGateway);
                    assert(lgOffMap.route.stops[0].headline == "GATEWAY -> Island Lake");
                    assert(lgOffMap.route.stops[0].reason.find("Drilling Equipment 0/3") !=
                           std::string::npos);

                    //      (ii) With a local pin -> routes local job WITHOUT unwanted Island Lake gateway
                    assert(lgOffMap.quickWins.size() >= 4);
                    const std::string thirdKey = lgOffMap.quickWins[2].key;
                    RoutePlannerState misPinPlan = misPlan;
                    misPinPlan.selectedKeys.insert(thirdKey);
                    const MapLogistics lgMisPinned = BuildMapLogistics(
                        smLvl, smGs, smSave, misCfg, strings, smSiblings, &misPinPlan);
                    assert(lgMisPinned.route.active && !lgMisPinned.route.stops.empty());
                    assert(!lgMisPinned.route.stops[0].isGateway);
                    for (const RouteStop& st : lgMisPinned.route.stops) {
                        assert(!st.isGateway);
                    }

                    // 39c. Stable Alt+1..4 slot ordering: selecting slot #3 keeps it at slot #3!
                    assert(lgMisPinned.quickWins.size() >= 3);
                    assert(lgMisPinned.quickWins[2].key == thirdKey);
                    assert(lgMisPinned.quickWins[2].selected);

                    // 39d. F12 MISSIONS wildcard pinning (questId + "\n*") pins mission in Bulk Mode too
                    RoutePlannerState wildPlan = bulkPlan;
                    wildPlan.selectedKeys.insert("Q_SM_TOWN\n*");
                    const MapLogistics lgWild = BuildMapLogistics(
                        smLvl, smGs, smSave, bulkCfg, strings, smSiblings, &wildPlan);
                    bool townInRoute = false;
                    for (const RouteStop& st : lgWild.route.stops) {
                        if (st.zoneId == "DROP_TOWN") townInRoute = true;
                    }
                    assert(townInRoute);

                    // 39e. SyncHudPackedCargo prevents 2.5s double-count (CargoBarrelsOil 3 -> 6 bug)
                    {
                        PackedCargoTracker trk;
                        const auto t0 = std::chrono::steady_clock::now();
                        ObservePackedCargo(trk, "level_us_01_02", {{"CargoBarrelsOil", 12}}, {},
                                           nullptr, t0);
                        // Pack 3 barrels -> world drops 12 -> 9, arming pendingDrop
                        ObservePackedCargo(trk, "level_us_01_02", {{"CargoBarrelsOil", 9}}, {},
                                           nullptr, t0 + std::chrono::milliseconds(500));
                        assert(!trk.pendingDrop.empty());
                        // Authoritative HUD read reports 3 packed barrels -> clears pendingDrop
                        SyncHudPackedCargo(trk, {{"CargoBarrelsOil", 3}});
                        assert(trk.onTruck["CargoBarrelsOil"] == 3);
                        assert(trk.pendingDrop.empty());
                        // 3 seconds later (> 2.5s confirm window): count MUST remain 3, NEVER 6!
                        ObservePackedCargo(trk, "level_us_01_02", {{"CargoBarrelsOil", 9}}, {},
                                           nullptr, t0 + std::chrono::milliseconds(3500));
                        assert(trk.onTruck["CargoBarrelsOil"] == 3);
                        // Unpacking / empty HUD clears cleanly
                        SyncHudPackedCargo(trk, {});
                        assert(trk.onTruck.empty() && trk.pendingDrop.empty());
                    }

                    // 39f. Render 3 visual verification PNGs into /tmp (clean-clone/CI-safe:
                    // never depends on a private agent artifact directory inside the repo).
                    const std::string artDir = "/tmp/";
                    {
                        Config c1 = bulkCfg;
                        c1.hudScale = 1.0f;
                        c1.minimapCorner = 2;
                        c1.minimapZoomStep = 0;
                        renderVerifyPng(smLvl, smGs, smSave, c1, lgBulk, bulkPlan,
                                        (artDir + "verify_smithville_bulk.png").c_str(), true);
                    }
                    {
                        Config c2 = misCfg;
                        c2.hudScale = 1.0f;
                        c2.minimapCorner = 2;
                        c2.drawerTriggerMode = 0;
                        GameState gStop = smGs;
                        gStop.speedKmh = 0.0f;
                        gStop.truckStateKnown = true;
                        gStop.handbrakeEngaged = true;
                        renderVerifyPng(smLvl, gStop, smSave, c2, lgOffMap, misPlan,
                                        (artDir + "verify_smithville_gateway_why.png").c_str(),
                                        true);
                    }
                    {
                        Config c3 = misCfg;
                        c3.showLogisticsBoard = true;
                        c3.boardTab = 1;  // MISSIONS tab interactive picker!
                        BoardNavState navM;
                        navM.selectedRow = 1;
                        renderVerifyPng(smLvl, smGs, smSave, c3, lgMisPinned, misPinPlan,
                                        (artDir + "verify_f12_missions_picker.png").c_str(), false,
                                        &navM);
                    }

                    std::cout << "[PASS] Suite 39: Smithville Dam 2-slot Bulk Hauling, Gateway WHY, "
                                 "stable Alt+1..4 slots, F12 Missions picker, SyncHudPackedCargo "
                                 "double-count fix & 3 verification PNGs verified\n";

                    // --- 40. Proactive Regression Suite: Full-truck Bulk cap, Onboard off-map
                    //         cargo gateway, Bulk off-map sourcing isolation + cross-map slot cap,
                    //         3-cargo wildcard pin survival, F12 Tab 1 active-route reflection ---
                    {
                        // 40a. Full-truck sentinel bug: 2/2 slots already occupied -> Bulk Hauling
                        //      MUST NOT treat rigFree == 0 as unlimited and add Bulk Hub pickups.
                        SaveState smSaveFull = smSave;
                        smSaveFull.tracked.clear();
                        smSaveFull.trackedMap.clear();
                        smSaveFull.trackedMaps.clear();
                        smSaveFull.active.clear();
                        smSaveFull.carriedCargos["CargoMetalBeams"].packedCount = 1;  // 2 slots full
                        const MapLogistics lgFull = BuildMapLogistics(
                            smLvl, smGs, smSaveFull, bulkCfg, strings, smSiblings, &bulkPlan);
                        for (const TripSuggestion& qw : lgFull.quickWins) {
                            assert(!(qw.selected && qw.fromBulkHub));
                        }
                        for (const RouteStop& st : lgFull.route.stops) {
                            assert(!(st.kind == RouteStopKind::Pickup &&
                                     st.zoneId == "HUB_WAREHOUSE"));
                        }

                        // 40b & 40c fixture: Off-map tracked quest needing CargoWoodenPlanks
                        // (which IS stocked locally at HUB_WAREHOUSE on Smithville Dam!).
                        LevelInfo ilPlanks = ilLvl;
                        ilPlanks.quests.clear();
                        ilPlanks.questIndex.clear();
                        {
                            Quest qPlanks;
                            qPlanks.id = "US_01_03_PLANKS";
                            qPlanks.name = "Island Lake Lumber";
                            qPlanks.kind = "contract";
                            QuestStage sp;
                            sp.deliveries.push_back(
                                StageDelivery{ilPlanks.id, "IL_WAREHOUSE", "CargoWoodenPlanks", 3});
                            qPlanks.stages.push_back(sp);
                            ilPlanks.quests = {qPlanks};
                            ilPlanks.questIndex[qPlanks.id] = 0;
                        }
                        const std::vector<LevelInfo> ilPlanksSiblings = {ilPlanks};

                        SaveState saveCrossPlanks = smSave;
                        saveCrossPlanks.tracked = "US_01_03_PLANKS";
                        saveCrossPlanks.trackedMap = ilPlanks.id;
                        saveCrossPlanks.trackedMaps = {ilPlanks.id};
                        saveCrossPlanks.active.clear();
                        {
                            ObjectiveState offObj;
                            offObj.id = "US_01_03_PLANKS";
                            offObj.map = ilPlanks.id;
                            offObj.zones = {"IL_WAREHOUSE"};
                            offObj.cargos.push_back(CargoNeed{ilPlanks.id, "IL_WAREHOUSE",
                                                              "CargoWoodenPlanks", 0, 3, 1});
                            saveCrossPlanks.active.push_back(offObj);
                        }

                        // 40b. Already carrying 2x Wooden Planks onboard for off-map tracked quest:
                        //      MUST emit direct Gateway stop with "Deliver 2 Wooden Planks -> Island Lake"
                        //      in BOTH Mission mode and Bulk Hauling mode (and no redundant pickup).
                        {
                            SaveState saveOnboard = saveCrossPlanks;
                            saveOnboard.carriedCargos["CargoWoodenPlanks"].packedCount = 2;
                            const MapLogistics lgMisCarry = BuildMapLogistics(
                                smLvl, smGs, saveOnboard, misCfg, strings, ilPlanksSiblings,
                                &misPlan);
                            assert(lgMisCarry.route.active && !lgMisCarry.route.stops.empty());
                            bool foundDirectGw = false;
                            bool hasRedundantPickup = false;
                            for (const RouteStop& st : lgMisCarry.route.stops) {
                                if (st.kind == RouteStopKind::Pickup &&
                                    st.zoneId == "HUB_WAREHOUSE") {
                                    hasRedundantPickup = true;
                                }
                                if (st.isGateway && st.kind == RouteStopKind::Visit) {
                                    if (st.reason.find("Deliver 2 Wooden Planks -> Island Lake") !=
                                        std::string::npos) {
                                        foundDirectGw = true;
                                    }
                                    for (const RouteStopItem& it : st.items) {
                                        if (it.note.find("Deliver 2 Wooden Planks -> Island Lake") !=
                                            std::string::npos) {
                                            foundDirectGw = true;
                                        }
                                    }
                                }
                            }
                            assert(foundDirectGw);
                            assert(!hasRedundantPickup);

                            const MapLogistics lgBulkCarry = BuildMapLogistics(
                                smLvl, smGs, saveOnboard, bulkCfg, strings, ilPlanksSiblings,
                                &bulkPlan);
                            bool bulkFoundGw = false;
                            for (const RouteStop& st : lgBulkCarry.route.stops) {
                                if (st.isGateway && st.kind == RouteStopKind::Visit) {
                                    bulkFoundGw = true;
                                }
                            }
                            assert(bulkFoundGw);
                        }

                        // 40c(i). Empty 2-slot truck + Bulk Hauling + off-map tracked quest whose
                        //         cargo is stocked locally: MUST stay on local Bulk Hub (no gateway!).
                        {
                            const MapLogistics lgBulkNoHijack = BuildMapLogistics(
                                smLvl, smGs, saveCrossPlanks, bulkCfg, strings, ilPlanksSiblings,
                                &bulkPlan);
                            assert(lgBulkNoHijack.route.active &&
                                   !lgBulkNoHijack.route.stops.empty());
                            for (const RouteStop& st : lgBulkNoHijack.route.stops) {
                                assert(!st.isGateway);
                            }
                            assert(lgBulkNoHijack.route.stops[0].kind == RouteStopKind::Pickup);
                            assert(lgBulkNoHijack.route.stops[0].zoneId == "HUB_WAREHOUSE");
                        }

                        // 40c(ii). Empty 2-slot truck + Mission mode + off-map tracked quest
                        //          needing 3x Planks locally stocked: MUST cap pickup at 2 slots
                        //          (never 3!) and then visit Island Lake gateway.
                        {
                            const MapLogistics lgMisCrossCap = BuildMapLogistics(
                                smLvl, smGs, saveCrossPlanks, misCfg, strings, ilPlanksSiblings,
                                &misPlan);
                            assert(lgMisCrossCap.route.active &&
                                   lgMisCrossCap.route.stops.size() >= 2);
                            int pickedPlanks = 0;
                            bool hasGw = false;
                            for (const RouteStop& st : lgMisCrossCap.route.stops) {
                                if (st.kind == RouteStopKind::Pickup &&
                                    st.zoneId == "HUB_WAREHOUSE") {
                                    for (const RouteStopItem& it : st.items) {
                                        if (it.cargoId == "CargoWoodenPlanks") {
                                            pickedPlanks += it.count;
                                        }
                                    }
                                }
                                if (st.isGateway) hasGw = true;
                            }
                            assert(pickedPlanks == 2);
                            assert(hasGw);
                        }

                        // 40d(i). Wildcard pin ("Q_SM_THREE\n*") preserves ALL 3 cargos of a
                        //         3-cargo quest (never truncated by perQuestCount >= 2).
                        {
                            LevelInfo smLvl3 = smLvl;
                            smLvl3.zones[0].loads.push_back({"CargoConcreteBlocks", -1});
                            Quest q3c;
                            q3c.id = "Q_SM_THREE";
                            q3c.name = "Three Cargo Mega Task";
                            q3c.kind = "task";
                            QuestStage s3c;
                            s3c.deliveries.push_back(
                                StageDelivery{smLvl3.id, "DROP_FARM", "CargoWoodenPlanks", 1});
                            s3c.deliveries.push_back(
                                StageDelivery{smLvl3.id, "DROP_FARM", "CargoServiceSpareParts", 1});
                            s3c.deliveries.push_back(
                                StageDelivery{smLvl3.id, "DROP_FARM", "CargoConcreteBlocks", 1});
                            q3c.stages.push_back(s3c);
                            smLvl3.quests.push_back(q3c);
                            smLvl3.questIndex[q3c.id] = smLvl3.quests.size() - 1;

                            SaveState sv3 = smSave;
                            sv3.tracked.clear();
                            sv3.trackedMap.clear();
                            sv3.trackedMaps.clear();
                            sv3.active.clear();
                            sv3.truckCargoCapacity = 4;
                            RoutePlannerState pl3 = misPlan;
                            pl3.slotBudget = 4;
                            pl3.selectedKeys.insert("Q_SM_THREE\n*");
                            const MapLogistics lg3 = BuildMapLogistics(
                                smLvl3, smGs, sv3, misCfg, strings, smSiblings, &pl3);
                            bool hasPlanks = false, hasParts = false, hasBlocks = false;
                            for (const RouteStop& st : lg3.route.stops) {
                                if (st.kind != RouteStopKind::Dropoff) continue;
                                for (const RouteStopItem& it : st.items) {
                                    if (it.questId != "Q_SM_THREE") continue;
                                    if (it.cargoId == "CargoWoodenPlanks") hasPlanks = true;
                                    if (it.cargoId == "CargoServiceSpareParts") hasParts = true;
                                    if (it.cargoId == "CargoConcreteBlocks") hasBlocks = true;
                                }
                            }
                            assert(hasPlanks && hasParts && hasBlocks);
                        }

                        // 40d(ii). F12 Tab 1 (MISSIONS) reflects auto-bundled Bulk Hauling missions
                        //          as pinned/active in OverlayFeedback::missionRowPinned so Enter
                        //          unpins them on the very first press.
                        {
                            Config cTab1 = bulkCfg;
                            cTab1.showLogisticsBoard = true;
                            cTab1.boardTab = 1;
                            HudRuntimeState st1;
                            OverlayFeedback fb1;
                            BoardNavState nav1;
                            nav1.selectedRow = 0;
                            OverlayFrame rf1;
                            rf1.gs = &smGs;
                            rf1.save = &smSave;
                            rf1.cfg = &cTab1;
                            rf1.level = &smLvl;
                            rf1.mapTex = kMapId;
                            rf1.strings = &strings;
                            rf1.precomputedLogi = &lgBulk;
                            rf1.fonts = &uiFonts;
                            rf1.planner = &bulkPlan;
                            rf1.feedback = &fb1;
                            rf1.boardNav = &nav1;
                            rf1.state = &st1;
                            ImGuiIO& rio = ImGui::GetIO();
                            rio.DisplaySize = ImVec2(1920, 1080);
                            rio.DeltaTime = 0.05f;
                            ImGui::NewFrame();
                            DrawOverlay(rf1);
                            ImGui::Render();
                            assert(!fb1.missionRowPinned.empty());
                            bool anyActiveMarked = false;
                            for (bool pinned : fb1.missionRowPinned) {
                                if (pinned) anyActiveMarked = true;
                            }
                            assert(anyActiveMarked);
                        }

                        std::cout << "[PASS] Suite 40: Proactive fixes verified (full-truck Bulk "
                                     "cap, onboard off-map gateway, Bulk off-map isolation + "
                                     "2-slot cross-map cap, 3-cargo wildcard pin, F12 Tab 1 "
                                     "active-route pin sync)\n";
                    }
                }
            }
        }
    }

    // --- 41. Honest Staging: haul-scope gating, stage/lock flags, arrival recheck,
    //         staged ledger reconciliation/reservation/confirmation, retrieval -> delivery,
    //         missing cargo, and mixed stops -------------------------------------------
    {
        auto mkZone = [](const std::string& id, const std::string& lbl, float x, float z,
                         std::vector<std::string> types,
                         std::vector<ZoneCargo> loads = {}) {
            Zone zn;
            zn.name = id;
            zn.label = lbl;
            zn.x = x;
            zn.z = z;
            zn.types = std::move(types);
            zn.typeMask = ComputeZoneTypeMask(zn.types);
            zn.loads = std::move(loads);
            return zn;
        };

        LevelInfo stLvl;
        stLvl.id = "level_suite41_stage";
        stLvl.loaded = true;
        stLvl.zones = {
            mkZone("S41_HUB", "S41 Warehouse", 0.0f, 0.0f, {"pickup"},
                   {{"CargoWoodenPlanks", -1}, {"CargoBricks", -1}}),
            mkZone("S41_STAGE", "S41 Staging Spot", 150.0f, 0.0f, {"dropoff"}),
            mkZone("S41_DROP", "S41 Build Site", 300.0f, 0.0f, {"dropoff"}),
        };
        for (size_t i = 0; i < stLvl.zones.size(); ++i) {
            stLvl.zoneIndex[stLvl.zones[i].name] = i;
        }

        Quest qFuture;
        qFuture.id = "S41_Q_FUTURE";
        qFuture.name = "Future Stage Planks";
        qFuture.kind = "task";
        QuestStage qf0;
        qf0.deliveries = {{stLvl.id, "S41_DROP", "CargoBricks", 1}};
        QuestStage qf1;
        qf1.deliveries = {{stLvl.id, "S41_DROP", "CargoWoodenPlanks", 2}};
        qFuture.stages = {qf0, qf1};

        Quest qLocked;
        qLocked.id = "S41_Q_LOCKED";
        qLocked.name = "Locked Stage Planks";
        qLocked.kind = "contract";
        qLocked.blockers = {"S41_Q_UNFINISHED"};
        QuestStage ql0;
        ql0.deliveries = {{stLvl.id, "S41_DROP", "CargoWoodenPlanks", 2}};
        qLocked.stages = {ql0};

        stLvl.quests = {qFuture, qLocked};
        for (size_t i = 0; i < stLvl.quests.size(); ++i) {
            stLvl.questIndex[stLvl.quests[i].id] = i;
        }

        GameState stGs;
        stGs.valid = true;
        stGs.levelId = stLvl.id;
        stGs.position = {0.0f, 0.0f, 0.0f};
        stGs.forward = {1.0f, 0.0f, 0.0f};

        // 41a. HaulScope gates onboard pre-stage suggestions too.
        {
            SaveState onSave;
            onSave.valid = true;
            onSave.revision = 4100;
            onSave.lastLevel = stLvl.id;
            onSave.cargoTelemetryValid = true;
            onSave.cargoCapacityValid = true;
            onSave.truckCargoCapacity = 4;
            onSave.carriedCargos["CargoWoodenPlanks"] =
                CarriedCargo{"CargoWoodenPlanks", 2, 0, 0.0f};
            onSave.totalCarriedUnits = 2;

            Config onCfg;
            onCfg.routeMode = static_cast<int>(RouteMode::Hauling);
            onCfg.haulScope = 0;

            auto buildScope = [&](int scope) {
                RoutePlannerState pl;
                pl.levelId = stLvl.id;
                pl.routeMode = RouteMode::Hauling;
                pl.haulScope = scope;
                pl.slotBudget = 4;
                return BuildMapLogistics(stLvl, stGs, onSave, onCfg, strings, {}, &pl);
            };
            auto findStageQW = [](const MapLogistics& lg, const std::string& qid,
                                  const std::string& cid) -> const TripSuggestion* {
                for (const TripSuggestion& qw : lg.quickWins) {
                    if (qw.questId == qid && qw.cargoId == cid) return &qw;
                }
                return nullptr;
            };

            const MapLogistics lg1 = buildScope(1);
            assert(findStageQW(lg1, qFuture.id, "CargoWoodenPlanks") == nullptr);
            assert(findStageQW(lg1, qLocked.id, "CargoWoodenPlanks") == nullptr);
            for (const TripSuggestion& qw : lg1.quickWins) {
                assert(qw.actionHint.rfind("Stage nearby", 0) != 0);
            }

            const MapLogistics lg0 = buildScope(0);
            const TripSuggestion* fut = findStageQW(lg0, qFuture.id, "CargoWoodenPlanks");
            assert(fut != nullptr);
            assert(fut->isPreStage && !fut->isLocked);
            assert(fut->actionHint.rfind("Stage nearby", 0) == 0);
            assert(findStageQW(lg0, qLocked.id, "CargoWoodenPlanks") == nullptr);

            const MapLogistics lg2 = buildScope(2);
            const TripSuggestion* lck = findStageQW(lg2, qLocked.id, "CargoWoodenPlanks");
            assert(lck != nullptr);
            assert(lck->isPreStage && lck->isLocked);
            assert(lck->actionHint.rfind("Stage nearby", 0) == 0);
            assert(findStageQW(lg2, qFuture.id, "CargoWoodenPlanks") != nullptr);
        }

        // 41b. Locked pre-stage carries flags/actions into loadPlan/router, never credits
        //      staged cargo as delivered, and rechecks unlocks on arrival.
        {
            LevelInfo lockedLvl = stLvl;
            lockedLvl.quests = {qLocked};
            lockedLvl.questIndex.clear();
            lockedLvl.questIndex[qLocked.id] = 0;

            SaveState lockedSave;
            lockedSave.valid = true;
            lockedSave.revision = 4200;
            lockedSave.lastLevel = lockedLvl.id;
            lockedSave.cargoTelemetryValid = true;
            lockedSave.cargoCapacityValid = true;
            lockedSave.truckCargoCapacity = 4;

            Config lockedCfg;
            lockedCfg.routeMode = static_cast<int>(RouteMode::Hauling);
            lockedCfg.haulScope = 2;
            lockedCfg.routeSlotBudget = 4;
            RoutePlannerState lockedPlan;
            lockedPlan.levelId = lockedLvl.id;
            lockedPlan.routeMode = RouteMode::Hauling;
            lockedPlan.haulScope = 2;
            lockedPlan.slotBudget = 4;

            const MapLogistics lockedLogi =
                BuildMapLogistics(lockedLvl, stGs, lockedSave, lockedCfg, strings, {}, &lockedPlan);
            assert(lockedLogi.campaign.valid);
            assert(lockedLogi.loadPlan.valid);
            const LoadPlanAllocation* lockedAlloc = nullptr;
            for (const LoadPlanItem& li : lockedLogi.loadPlan.items) {
                for (const LoadPlanAllocation& al : li.allocations) {
                    if (al.questId == qLocked.id) lockedAlloc = &al;
                }
            }
            assert(lockedAlloc != nullptr);
            assert(lockedAlloc->isLocked);
            assert(lockedAlloc->action == RouteItemAction::StageNearby);
            assert(lockedAlloc->stageLabel.find("Stage nearby") != std::string::npos);

            const RouteStop* stagedDrop = nullptr;
            for (const RouteStop& st : lockedLogi.route.stops) {
                if (st.kind == RouteStopKind::Dropoff && st.zoneId == "S41_DROP") {
                    stagedDrop = &st;
                }
            }
            assert(stagedDrop != nullptr);
            assert(stagedDrop->headline.find("STAGE NEARBY") != std::string::npos);
            assert(!stagedDrop->completed);
            bool sawLockedItem = false;
            for (const RouteStopItem& it : stagedDrop->items) {
                if (it.questId == qLocked.id && it.cargoId == "CargoWoodenPlanks") {
                    sawLockedItem = true;
                    assert(it.isLocked);
                    assert(it.action == RouteItemAction::StageNearby);
                }
            }
            assert(sawLockedItem);

            const LockedPlan snapshot = CaptureLockedPlan(lockedLogi, lockedLvl.id);
            SaveState unlockedSave = lockedSave;
            unlockedSave.revision = 4201;
            unlockedSave.finished.insert("S41_Q_UNFINISHED");
            unlockedSave.tracked = qLocked.id;
            unlockedSave.trackedMap = lockedLvl.id;
            unlockedSave.trackedMaps.insert(lockedLvl.id);
            ObjectiveState obj;
            obj.id = qLocked.id;
            obj.map = lockedLvl.id;
            obj.stageIndex = 0;
            obj.zones = {"S41_DROP"};
            obj.cargos.push_back(
                CargoNeed{lockedLvl.id, "S41_DROP", "CargoWoodenPlanks", 0, 2, 0});
            unlockedSave.active.push_back(obj);

            MapLogistics rechecked = lockedLogi;
            ApplyLockedPlan(rechecked, snapshot, unlockedSave, nullptr, &lockedLvl, &strings,
                            &stGs);
            const RouteStop* recheckedDrop = nullptr;
            for (const RouteStop& st : rechecked.route.stops) {
                if (st.kind == RouteStopKind::Dropoff && st.zoneId == "S41_DROP") {
                    recheckedDrop = &st;
                }
            }
            assert(recheckedDrop != nullptr);
            assert(!recheckedDrop->completed);  // unlock alone is not delivery credit
            bool sawDeliverItem = false;
            for (const RouteStopItem& it : recheckedDrop->items) {
                if (it.questId == qLocked.id && it.cargoId == "CargoWoodenPlanks") {
                    sawDeliverItem = true;
                    assert(!it.isLocked && !it.isPreStage);
                    assert(it.action == RouteItemAction::Deliver);
                }
            }
            assert(sawDeliverItem);
        }

        // 41c. Reconcile observed/user-confirmed stock by map/location/cargo/quantity,
        //      reserve once, invalidate stale evidence, and surface uncertain matches.
        {
            SaveState evSave;
            evSave.valid = true;
            evSave.revision = 4300;
            evSave.lastLevel = stLvl.id;
            StagedCargoEvidence observed;
            observed.mapId = stLvl.id;
            observed.locationId = "";
            observed.cargoId = "CargoWoodenPlanks";
            observed.quantity = 2;
            observed.x = 154.0f;
            observed.z = 2.0f;
            observed.observed = true;
            observed.userConfirmed = false;
            observed.recoverable = false;
            observed.reachable = true;
            observed.unloadReloadFeasible = false;
            observed.evidenceRevision = evSave.revision;
            evSave.stagedCargoEvidence = {observed};

            std::vector<StagedCargoRecord> recs =
                ReconcileStagedCargo(evSave, stLvl, strings);
            assert(recs.size() == 1);
            assert(recs[0].locationId == "S41_STAGE");
            assert(recs[0].uncertain);
            assert(recs[0].Available() == 0);  // loose pallet not assumed recoverable
            assert(!ReserveStagedCargo(recs, stLvl.id, "S41_STAGE", "CargoWoodenPlanks", 1));

            StagedCargoEvidence confirmed = observed;
            confirmed.userConfirmed = true;
            confirmed.recoverable = true;
            confirmed.unloadReloadFeasible = true;
            evSave.stagedCargoEvidence = {confirmed};
            recs = ReconcileStagedCargo(evSave, stLvl, strings);
            assert(recs.size() == 1);
            assert(!recs[0].uncertain);
            assert(recs[0].Available() == 2);
            assert(ReserveStagedCargo(recs, stLvl.id, "S41_STAGE", "CargoWoodenPlanks", 1));
            assert(recs[0].Available() == 1);
            assert(!ReserveStagedCargo(recs, stLvl.id, "S41_STAGE", "CargoWoodenPlanks", 2));
            assert(ReserveStagedCargo(recs, stLvl.id, "S41_STAGE", "CargoWoodenPlanks", 1));
            assert(recs[0].Available() == 0);
            assert(!ReserveStagedCargo(recs, stLvl.id, "S41_STAGE", "CargoWoodenPlanks", 1));
            ReleaseStagedReservations(recs);
            assert(recs[0].Available() == 2);

            // Unreachable spot / no feasible unload-reload method -> no usable stock.
            StagedCargoEvidence unreachable = confirmed;
            unreachable.reachable = false;
            evSave.stagedCargoEvidence = {unreachable};
            recs = ReconcileStagedCargo(evSave, stLvl, strings);
            assert(recs[0].Available() == 0);
            assert(!ReserveStagedCargo(recs, stLvl.id, "S41_STAGE", "CargoWoodenPlanks", 1));
            StagedCargoEvidence infeasible = confirmed;
            infeasible.unloadReloadFeasible = false;
            evSave.stagedCargoEvidence = {infeasible};
            recs = ReconcileStagedCargo(evSave, stLvl, strings);
            assert(recs[0].Available() == 0);
            assert(!ReserveStagedCargo(recs, stLvl.id, "S41_STAGE", "CargoWoodenPlanks", 1));

            // Missing cargo: insufficient confirmed stock never satisfies a larger demand.
            StagedCargoEvidence shortEv = confirmed;
            shortEv.quantity = 1;
            evSave.stagedCargoEvidence = {shortEv};
            recs = ReconcileStagedCargo(evSave, stLvl, strings);
            assert(recs[0].Available() == 1);
            assert(!ReserveStagedCargo(recs, stLvl.id, "S41_STAGE", "CargoWoodenPlanks", 2));

            // User-confirmed evidence survives unrelated save revisions; explicit clear
            // invalidates it instead.
            evSave.stagedCargoEvidence = {confirmed};
            evSave.revision = 4301;
            recs = ReconcileStagedCargo(evSave, stLvl, strings);
            assert(!recs[0].stale);
            assert(recs[0].Usable());
            assert(recs[0].Available() == 2);
            StagedCargoEvidence clearedConfirmed = confirmed;
            clearedConfirmed.cleared = true;
            clearedConfirmed.evidenceRevision = evSave.revision;
            evSave.stagedCargoEvidence = {clearedConfirmed};
            recs = ReconcileStagedCargo(evSave, stLvl, strings);
            assert(recs[0].stale);
            assert(recs[0].Available() == 0);
            assert(!ReserveStagedCargo(recs, stLvl.id, "S41_STAGE", "CargoWoodenPlanks", 1));

            // Observed loose world cargo near a zone is surfaced as an uncertain match only.
            SaveState worldSave;
            worldSave.valid = true;
            worldSave.revision = 4310;
            worldSave.lastLevel = stLvl.id;
            worldSave.worldCargoPositionsValid = true;
            worldSave.worldCargoPositions["CargoWoodenPlanks"] = {
                Vec3{152.0f, 1.0f, 2.0f}};
            recs = ReconcileStagedCargo(worldSave, stLvl, strings);
            assert(recs.size() == 1);
            assert(recs[0].locationId == "S41_STAGE");
            assert(recs[0].uncertain);
            assert(recs[0].Available() == 0);
        }

        // 41d. Locked/staged -> unlocked -> Retrieve & pack -> Deliver lifecycle, plus
        //      missing cargo and uncertain-match confirmation on the real planner output.
        {
            LevelInfo retLvl = stLvl;
            retLvl.quests.clear();
            retLvl.questIndex.clear();
            Zone* hub = nullptr;
            for (Zone& z : retLvl.zones) {
                if (z.name == "S41_HUB") hub = &z;
            }
            assert(hub != nullptr);
            hub->loads.clear();

            Quest qActive;
            qActive.id = "S41_Q_ACTIVE";
            qActive.name = "Active Planks";
            qActive.kind = "task";
            QuestStage qa0;
            qa0.deliveries = {{retLvl.id, "S41_DROP", "CargoWoodenPlanks", 2}};
            qActive.stages = {qa0};
            retLvl.quests = {qActive};
            retLvl.questIndex[qActive.id] = 0;

            SaveState retSave;
            retSave.valid = true;
            retSave.revision = 4400;
            retSave.lastLevel = retLvl.id;
            retSave.cargoTelemetryValid = true;
            retSave.cargoCapacityValid = true;
            retSave.truckCargoCapacity = 4;
            retSave.tracked = qActive.id;
            retSave.trackedMap = retLvl.id;
            retSave.trackedMaps.insert(retLvl.id);
            ObjectiveState obj;
            obj.id = qActive.id;
            obj.map = retLvl.id;
            obj.stageIndex = 0;
            obj.zones = {"S41_DROP"};
            obj.cargos.push_back(
                CargoNeed{retLvl.id, "S41_DROP", "CargoWoodenPlanks", 0, 2, 0});
            retSave.active.push_back(obj);

            StagedCargoEvidence staged;
            staged.mapId = retLvl.id;
            staged.locationId = "S41_STAGE";
            staged.cargoId = "CargoWoodenPlanks";
            staged.quantity = 2;
            staged.observed = true;
            staged.userConfirmed = true;
            staged.recoverable = true;
            staged.reachable = true;
            staged.unloadReloadFeasible = true;
            staged.evidenceRevision = retSave.revision;

            Config retCfg;
            retCfg.routeMode = static_cast<int>(RouteMode::Mission);
            RoutePlannerState retPlan;
            retPlan.levelId = retLvl.id;
            retPlan.routeMode = RouteMode::Mission;
            retPlan.slotBudget = 4;

            // Uncertain observed-only match: shown, not used.
            StagedCargoEvidence uncertain = staged;
            uncertain.userConfirmed = false;
            uncertain.recoverable = false;
            uncertain.unloadReloadFeasible = false;
            retSave.stagedCargoEvidence = {uncertain};
            MapLogistics uncertainLogi =
                BuildMapLogistics(retLvl, stGs, retSave, retCfg, strings, {}, &retPlan);
            assert(uncertainLogi.stagedCargo.size() == 1);
            assert(uncertainLogi.stagedCargo[0].uncertain);
            assert(uncertainLogi.stagedCargo[0].Available() == 0);
            for (const RouteStop& st : uncertainLogi.route.stops) {
                assert(st.zoneId != "S41_STAGE");
            }

            // Confirmed staged stock: Retrieve & pack -> Deliver, reserved once, no credit yet.
            retSave.stagedCargoEvidence = {staged};
            const MapLogistics retrieveLogi =
                BuildMapLogistics(retLvl, stGs, retSave, retCfg, strings, {}, &retPlan);
            assert(retrieveLogi.stagedCargo.size() == 1);
            assert(retrieveLogi.stagedCargo[0].reserved == 2);
            assert(retrieveLogi.stagedCargo[0].Available() == 0);
            const RouteStop* retrievePk = nullptr;
            const RouteStop* deliverDrop = nullptr;
            for (const RouteStop& st : retrieveLogi.route.stops) {
                if (st.kind == RouteStopKind::Pickup && st.zoneId == "S41_STAGE") {
                    retrievePk = &st;
                }
                if (st.kind == RouteStopKind::Dropoff && st.zoneId == "S41_DROP") {
                    deliverDrop = &st;
                }
            }
            assert(retrievePk != nullptr && deliverDrop != nullptr);
            assert(retrievePk->headline.find("RETRIEVE & PACK") != std::string::npos);
            bool sawRetrieve = false;
            for (const RouteStopItem& it : retrievePk->items) {
                if (it.cargoId == "CargoWoodenPlanks") {
                    sawRetrieve = true;
                    assert(it.action == RouteItemAction::RetrieveAndPack);
                    assert(!it.isPreStage && !it.isLocked);
                }
            }
            assert(sawRetrieve);
            bool sawDeliver = false;
            for (const RouteStopItem& it : deliverDrop->items) {
                if (it.cargoId == "CargoWoodenPlanks") {
                    sawDeliver = true;
                    assert(it.action == RouteItemAction::Deliver);
                }
            }
            assert(sawDeliver);
            assert(!deliverDrop->completed);
            assert(!retrieveLogi.tracked.cargoRows.empty());
            assert(retrieveLogi.tracked.cargoRows.front().cur == 0);

            // Missing staged cargo: confirmed 1 < needed 2 -> never promise a 2-unit pickup;
            // the available 1 may be retrieved as an explicit partial with a shortfall.
            StagedCargoEvidence shortStaged = staged;
            shortStaged.quantity = 1;
            retSave.stagedCargoEvidence = {shortStaged};
            const MapLogistics missingLogi =
                BuildMapLogistics(retLvl, stGs, retSave, retCfg, strings, {}, &retPlan);
            assert(missingLogi.stagedCargo.size() == 1);
            assert(missingLogi.stagedCargo[0].reserved <= 1);
            assert(missingLogi.stagedCargo[0].Available() ==
                   1 - missingLogi.stagedCargo[0].reserved);
            int promisedStagedPickup = 0;
            for (const RouteStop& st : missingLogi.route.stops) {
                if (st.kind == RouteStopKind::Pickup && st.zoneId == "S41_STAGE") {
                    for (const RouteStopItem& it : st.items) {
                        if (it.cargoId == "CargoWoodenPlanks") promisedStagedPickup += it.count;
                    }
                }
            }
            assert(promisedStagedPickup <= 1);
            assert(!missingLogi.campaign.coverageComplete);
            bool sawMissingShortfall = false;
            for (const CampaignShortfall& sf : missingLogi.campaign.shortfalls) {
                if (sf.questId == qActive.id && sf.cargoId == "CargoWoodenPlanks" &&
                    sf.missingUnits == 1) {
                    sawMissingShortfall = true;
                }
            }
            assert(sawMissingShortfall);

            // Delivered: objective fulfilled, evidence consumed/cleared -> no retrieval, no
            // staging credit; stale record stays unavailable.
            SaveState doneSave = retSave;
            doneSave.revision = 4401;
            doneSave.active[0].cargos[0].cur = 2;
            StagedCargoEvidence cleared = staged;
            cleared.cleared = true;
            cleared.evidenceRevision = doneSave.revision;
            doneSave.stagedCargoEvidence = {cleared};
            const MapLogistics doneLogi =
                BuildMapLogistics(retLvl, stGs, doneSave, retCfg, strings, {}, &retPlan);
            assert(doneLogi.stagedCargo.size() == 1);
            assert(doneLogi.stagedCargo[0].stale);
            assert(doneLogi.stagedCargo[0].Available() == 0);
            for (const RouteStop& st : doneLogi.route.stops) {
                assert(!(st.kind == RouteStopKind::Pickup && st.zoneId == "S41_STAGE"));
            }
        }

        // 41e. Mixed stop keeps per-item flags/actions through campaign + route merge.
        {
            LevelInfo mixLvl = stLvl;
            mixLvl.quests.clear();
            mixLvl.questIndex.clear();
            Quest qOpenMix;
            qOpenMix.id = "S41_Q_OPEN_MIX";
            qOpenMix.name = "Open Planks";
            qOpenMix.kind = "task";
            QuestStage qom;
            qom.deliveries = {{mixLvl.id, "S41_DROP", "CargoWoodenPlanks", 2}};
            qOpenMix.stages = {qom};
            Quest qFutureMix;
            qFutureMix.id = "S41_Q_FUTURE_MIX";
            qFutureMix.name = "Future Bricks";
            qFutureMix.kind = "task";
            QuestStage qfm0;
            qfm0.zones = {"S41_DROP"};
            QuestStage qfm1;
            qfm1.deliveries = {{mixLvl.id, "S41_DROP", "CargoBricks", 1}};
            qFutureMix.stages = {qfm0, qfm1};
            mixLvl.quests = {qOpenMix, qFutureMix};
            mixLvl.questIndex[qOpenMix.id] = 0;
            mixLvl.questIndex[qFutureMix.id] = 1;

            SaveState mixSave;
            mixSave.valid = true;
            mixSave.revision = 4500;
            mixSave.lastLevel = mixLvl.id;
            mixSave.cargoTelemetryValid = true;
            mixSave.cargoCapacityValid = true;
            mixSave.truckCargoCapacity = 4;
            Config mixCfg;
            mixCfg.routeMode = static_cast<int>(RouteMode::Hauling);
            mixCfg.haulScope = 0;
            mixCfg.routeSlotBudget = 4;
            RoutePlannerState mixPlan;
            mixPlan.levelId = mixLvl.id;
            mixPlan.routeMode = RouteMode::Hauling;
            mixPlan.haulScope = 0;
            mixPlan.slotBudget = 4;

            const MapLogistics mixLogi =
                BuildMapLogistics(mixLvl, stGs, mixSave, mixCfg, strings, {}, &mixPlan);
            const RouteStop* mixDrop = nullptr;
            for (const RouteStop& st : mixLogi.route.stops) {
                if (st.kind == RouteStopKind::Dropoff && st.zoneId == "S41_DROP") {
                    mixDrop = &st;
                }
            }
            assert(mixDrop != nullptr);
            bool openDeliver = false, futureStage = false;
            for (const RouteStopItem& it : mixDrop->items) {
                if (it.questId == qOpenMix.id) {
                    openDeliver = true;
                    assert(it.action == RouteItemAction::Deliver);
                    assert(!it.isPreStage && !it.isLocked);
                } else if (it.questId == qFutureMix.id) {
                    futureStage = true;
                    assert(it.action == RouteItemAction::StageNearby);
                    assert(it.isPreStage && !it.isLocked);
                }
            }
            assert(openDeliver && futureStage);
            // Same flags/actions survive into loadPlan allocations.
            bool allocOpen = false, allocFuture = false;
            for (const LoadPlanItem& li : mixLogi.loadPlan.items) {
                for (const LoadPlanAllocation& al : li.allocations) {
                    if (al.questId == qOpenMix.id) {
                        allocOpen = true;
                        assert(al.action == RouteItemAction::Deliver);
                        assert(!al.isPreStage && !al.isLocked);
                    } else if (al.questId == qFutureMix.id) {
                        allocFuture = true;
                        assert(al.action == RouteItemAction::StageNearby);
                        assert(al.isPreStage && !al.isLocked);
                    }
                }
            }
            assert(allocOpen && allocFuture);
        }

        std::cout << "[PASS] Suite 41: Honest staging verified (HaulScope gating, stage/lock "
                     "flags + labels, arrival unlock recheck, staged reconciliation/reservation/"
                     "stale/uncertain confirmation, Retrieve & pack -> Deliver lifecycle, "
                     "missing cargo, mixed stops)\n";
    }

    // --- 42. Extended itinerary: en-route second pickup (6 slots / one run / ~420m) with
    //         per-leg capacity/stock validation, tentative replanning, and Mission chains
    //         from campaign.unlockSteps with acceptance, visits, crafting and gateways. ----
    {
        auto mkZ = [](const std::string& id, const std::string& lbl, float x, float z,
                      std::vector<std::string> types,
                      std::vector<ZoneCargo> loads = {},
                      const std::string& gwTo = {}, const std::string& gwZone = {}) {
            Zone zn;
            zn.name = id;
            zn.label = lbl;
            zn.x = x;
            zn.z = z;
            zn.types = std::move(types);
            zn.typeMask = ComputeZoneTypeMask(zn.types);
            zn.loads = std::move(loads);
            zn.gatewayToMap = gwTo;
            zn.gatewayToZone = gwZone;
            return zn;
        };

        // 42a. North planks -> South beams -> Bridge -> Mill, 6 slots, one run.
        LevelInfo h3Lvl;
        h3Lvl.id = "level_suite42_haul_second";
        h3Lvl.loaded = true;
        h3Lvl.zones = {
            mkZ("H3_NORTH", "North Lumber", 0.0f, 0.0f, {"pickup"},
                {{"CargoWoodenPlanks", 2}}),
            mkZ("H3_SOUTH", "South Yard", 150.0f, 0.0f, {"pickup"},
                {{"CargoMetalPlanks", 2}}),
            mkZ("H3_BRIDGE", "River Bridge", 150.0f, 150.0f, {"dropoff"}),
            mkZ("H3_MILL", "Old Sawmill", 270.0f, 150.0f, {"dropoff"}),
        };
        for (size_t i = 0; i < h3Lvl.zones.size(); ++i) {
            h3Lvl.zoneIndex[h3Lvl.zones[i].name] = i;
        }
        Quest h3Planks;
        h3Planks.id = "H3_Q_PLANKS";
        h3Planks.name = "Bridge Planks";
        h3Planks.kind = "task";
        QuestStage h3P0;
        h3P0.deliveries = {{h3Lvl.id, "H3_BRIDGE", "CargoWoodenPlanks", 2}};
        h3Planks.stages = {h3P0};
        Quest h3Beams;
        h3Beams.id = "H3_Q_BEAMS";
        h3Beams.name = "Mill Beams";
        h3Beams.kind = "task";
        QuestStage h3B0;
        h3B0.deliveries = {{h3Lvl.id, "H3_MILL", "CargoMetalPlanks", 2}};
        h3Beams.stages = {h3B0};
        h3Lvl.quests = {h3Planks, h3Beams};
        h3Lvl.questIndex[h3Planks.id] = 0;
        h3Lvl.questIndex[h3Beams.id] = 1;

        GameState h3Gs;
        h3Gs.valid = true;
        h3Gs.levelId = h3Lvl.id;
        h3Gs.position = {0.0f, 0.0f, 0.0f};
        h3Gs.forward = {1.0f, 0.0f, 0.0f};

        SaveState h3Save;
        h3Save.valid = true;
        h3Save.revision = 5100;
        h3Save.lastLevel = h3Lvl.id;
        h3Save.cargoTelemetryValid = true;
        h3Save.cargoCapacityValid = true;
        h3Save.truckCargoCapacity = 6;
        h3Save.trailerCargoCapacity = 0;
        h3Save.trailerAttached = false;

        Config h3Cfg;
        h3Cfg.routeMode = static_cast<int>(RouteMode::Hauling);
        h3Cfg.haulScope = 1;
        h3Cfg.routeSlotBudget = 6;
        RoutePlannerState h3Plan;
        h3Plan.levelId = h3Lvl.id;
        h3Plan.routeMode = RouteMode::Hauling;
        h3Plan.haulScope = 1;
        h3Plan.slotBudget = 6;

        const MapLogistics h3Logi =
            BuildMapLogistics(h3Lvl, h3Gs, h3Save, h3Cfg, strings, {}, &h3Plan);
        assert(h3Logi.campaign.valid);
        assert(h3Logi.campaign.trips.size() == 1);
        const HorizonTrip& h3Trip = h3Logi.campaign.trips.front();
        assert(h3Trip.hasSecondPickup);
        assert(h3Trip.hubZoneId == "H3_NORTH");
        assert(h3Trip.secondHubZoneId == "H3_SOUTH");
        assert(h3Trip.loadSlots == 6);
        assert(h3Trip.loadUnits == 4);
        int h3PlanksUnits = 0, h3BeamsUnits = 0;
        for (const HorizonTripItem& it : h3Trip.load) {
            if (it.cargoId == "CargoWoodenPlanks") h3PlanksUnits += it.count;
            if (it.cargoId == "CargoMetalPlanks") h3BeamsUnits += it.count;
        }
        assert(h3PlanksUnits == 2 && h3BeamsUnits == 2);  // finite stock not over-claimed
        // Capacity and rig/log compatibility at every leg, with no overpacking.
        int carriedSlots = 0;
        int pickupCount = 0;
        int dropCount = 0;
        std::vector<std::string> stopZones;
        for (const HorizonTripStop& st : h3Trip.stops) {
            stopZones.push_back(st.zoneId);
            if (st.kind == RouteStopKind::Pickup) {
                ++pickupCount;
                for (const HorizonTripItem& it : st.items) {
                    assert(!it.isLog);
                    assert(it.slotsPerUnit == strings.CargoSlots(it.cargoId));
                    carriedSlots += it.slots;
                    if (st.zoneId == "H3_NORTH") assert(it.cargoId == "CargoWoodenPlanks");
                    if (st.zoneId == "H3_SOUTH") assert(it.cargoId == "CargoMetalPlanks");
                }
            } else if (st.kind == RouteStopKind::Dropoff) {
                ++dropCount;
                int dropSlots = 0;
                for (const HorizonTripItem& it : st.items) dropSlots += it.slots;
                carriedSlots -= dropSlots;
            }
            assert(carriedSlots >= 0 && carriedSlots <= 6);
        }
        assert(pickupCount == 2 && dropCount == 2);
        assert(stopZones.size() == 4);
        assert(stopZones[0] == "H3_NORTH");
        assert(stopZones[1] == "H3_SOUTH");
        assert(stopZones[2] == "H3_BRIDGE");
        assert(stopZones[3] == "H3_MILL");
        assert(carriedSlots == 0);

        // Connected straight-line replay of the proposed stop order (~420 m).
        float h3Replay = 0.0f;
        float px = h3Gs.position.x, pz = h3Gs.position.z;
        for (const HorizonTripStop& st : h3Trip.stops) {
            h3Replay += std::hypot(st.x - px, st.z - pz);
            px = st.x;
            pz = st.z;
        }
        assert(std::fabs(h3Trip.estimatedMeters - h3Replay) < 1.0f);
        assert(h3Replay > 400.0f && h3Replay < 440.0f);
        const RouteStop* h3PickupNorth = nullptr;
        const RouteStop* h3PickupSouth = nullptr;
        for (const RouteStop& st : h3Logi.route.stops) {
            if (st.kind == RouteStopKind::Pickup && st.zoneId == "H3_NORTH") {
                h3PickupNorth = &st;
            }
            if (st.kind == RouteStopKind::Pickup && st.zoneId == "H3_SOUTH") {
                h3PickupSouth = &st;
            }
        }
        assert(h3PickupNorth != nullptr && h3PickupSouth != nullptr);
        assert(h3Logi.route.peakSlots == 6);
        assert(h3Logi.loadPlan.valid && h3Logi.loadPlan.units == 4);

        // One-hub default: when a single hub can cover all demand, no second pickup is added.
        {
            LevelInfo oneLvl = h3Lvl;
            for (Zone& z : oneLvl.zones) {
                if (z.name == "H3_NORTH") z.loads.push_back({"CargoMetalPlanks", 2});
            }
            const MapLogistics oneLogi =
                BuildMapLogistics(oneLvl, h3Gs, h3Save, h3Cfg, strings, {}, &h3Plan);
            assert(oneLogi.campaign.trips.size() == 1);
            assert(!oneLogi.campaign.trips.front().hasSecondPickup);
            int picks = 0;
            for (const HorizonTripStop& st : oneLogi.campaign.trips.front().stops) {
                if (st.kind == RouteStopKind::Pickup) ++picks;
            }
            assert(picks == 1);
        }

        // Tight capacity (5 slots): every leg stays within budget, and the later trip is
        // tentative; changing actual job state replans the itinerary.
        {
            SaveState capSave = h3Save;
            capSave.truckCargoCapacity = 5;
            Config capCfg = h3Cfg;
            capCfg.routeSlotBudget = 5;
            RoutePlannerState capPlan = h3Plan;
            capPlan.slotBudget = 5;
            const MapLogistics capLogi =
                BuildMapLogistics(h3Lvl, h3Gs, capSave, capCfg, strings, {}, &capPlan);
            assert(capLogi.campaign.trips.size() == 2);
            assert(!capLogi.campaign.trips[0].tentative);
            assert(capLogi.campaign.trips[1].tentative);
            for (const HorizonTrip& trip : capLogi.campaign.trips) {
                int used = 0;
                for (const HorizonTripStop& st : trip.stops) {
                    if (st.kind == RouteStopKind::Pickup) {
                        for (const HorizonTripItem& it : st.items) used += it.slots;
                    } else if (st.kind == RouteStopKind::Dropoff) {
                        for (const HorizonTripItem& it : st.items) used -= it.slots;
                    }
                    assert(used >= 0 && used <= 5);
                }
            }

            SaveState replanSave = h3Save;
            replanSave.finished.insert(h3Planks.id);  // planks already done -> replan tail
            const MapLogistics replanLogi =
                BuildMapLogistics(h3Lvl, h3Gs, replanSave, h3Cfg, strings, {}, &h3Plan);
            assert(!replanLogi.campaign.trips.empty());
            for (const HorizonTrip& trip : replanLogi.campaign.trips) {
                for (const HorizonTripStop& st : trip.stops) {
                    for (const HorizonTripItem& it : st.items) {
                        assert(it.cargoId != "CargoWoodenPlanks");
                    }
                }
            }
        }

        // Benchmark: repeat the two-pickup fixture build and print the average plan time.
        {
            const auto t0 = std::chrono::steady_clock::now();
            const int kRuns = 20;
            for (int i = 0; i < kRuns; ++i) {
                const MapLogistics bench =
                    BuildMapLogistics(h3Lvl, h3Gs, h3Save, h3Cfg, strings, {}, &h3Plan);
                assert(bench.campaign.trips.size() == 1);
                assert(bench.campaign.trips.front().hasSecondPickup);
            }
            const auto t1 = std::chrono::steady_clock::now();
            const double avgMs =
                std::chrono::duration<double, std::milli>(t1 - t0).count() / kRuns;
            std::cout << "[BENCH] Suite 42 second-pickup build avg=" << avgMs << " ms\n";
            assert(avgMs < 250.0);
        }

        // 42b. Mission itinerary: tracked target is blocked behind an unlock quest that
        //      unlocks a gateway and a new source. Simulate completion in unlockSteps order;
        //      include acceptance, visits/actions, crafting, gateways, and tentative tail.
        LevelInfo m3Lvl;
        m3Lvl.id = "level_suite42_mission";
        m3Lvl.loaded = true;
        m3Lvl.mapX = 2000.0f;
        m3Lvl.mapZ = 2000.0f;
        Zone m3Factory;
        m3Factory = mkZ("M3_FACTORY", "M3 Factory", 80.0f, 0.0f, {"pickup"});
        CraftRecipe craftBeams;
        craftBeams.output = "CargoMetalPlanks";
        craftBeams.outCount = 1;
        craftBeams.inputs = {{"CargoWoodenPlanks", 2}};
        m3Factory.crafts.push_back(craftBeams);
        m3Lvl.zones = {
            mkZ("M3_GIVER", "M3 Giver", 0.0f, 0.0f, {"objective"}),
            mkZ("M3_SOURCE", "M3 Concrete Yard", 20.0f, 0.0f, {"pickup"},
                {{"CargoConcreteBlocks", -1}}),
            mkZ("M3_RAW", "M3 Raw Wood", 30.0f, 0.0f, {"pickup"},
                {{"CargoWoodenPlanks", -1}}),
            m3Factory,
            mkZ("M3_UNLOCK_SOURCE", "M3 Bricks Yard", 60.0f, 0.0f, {"pickup"}),
            mkZ("M3_DROP", "M3 Build Site", 200.0f, 0.0f, {"dropoff"}),
            mkZ("M3_VISIT", "M3 Lookout", 150.0f, 60.0f, {"visit"}),
            mkZ("M3_ACTION", "M3 Survey Point", 170.0f, -60.0f, {"visit"}),
            mkZ("M3_GW", "M3 Gateway", 250.0f, 0.0f, {"gateway"}, {},
                "level_suite42_mission_sib", "S3_GW"),
        };
        for (size_t i = 0; i < m3Lvl.zones.size(); ++i) {
            m3Lvl.zoneIndex[m3Lvl.zones[i].name] = i;
        }

        LevelInfo m3Sib;
        m3Sib.id = "level_suite42_mission_sib";
        m3Sib.loaded = true;
        m3Sib.mapX = 2000.0f;
        m3Sib.mapZ = 2000.0f;
        m3Sib.zones = {
            mkZ("S3_GW", "S3 Gateway", 0.0f, 0.0f, {"gateway"}, {},
                m3Lvl.id, "M3_GW"),
            mkZ("S3_DROP", "S3 Remote Drop", 200.0f, 0.0f, {"dropoff"}),
        };
        for (size_t i = 0; i < m3Sib.zones.size(); ++i) {
            m3Sib.zoneIndex[m3Sib.zones[i].name] = i;
        }

        Quest m3Unlock;
        m3Unlock.id = "M3_Q_UNLOCK";
        m3Unlock.name = "Unlock Bricks & Gateway";
        m3Unlock.kind = "task";
        m3Unlock.giver = "M3_GIVER";
        QuestStage m3U0;
        m3U0.zones = {"M3_DROP"};
        m3U0.deliveries = {
            {m3Lvl.id, "M3_DROP", "CargoConcreteBlocks", 1}};
        m3Unlock.stages = {m3U0};
        QuestUnlock m3UGw;
        m3UGw.map = m3Lvl.id;
        m3UGw.zone = "M3_GW";
        m3UGw.kind = "gateway";
        m3Unlock.unlocks.push_back(m3UGw);
        QuestUnlock m3USupply;
        m3USupply.map = m3Lvl.id;
        m3USupply.zone = "M3_UNLOCK_SOURCE";
        m3USupply.kind = "supply";
        m3USupply.loads = {{"CargoBricks", -1}};
        m3Unlock.unlocks.push_back(m3USupply);

        Quest m3Target;
        m3Target.id = "M3_Q_TARGET";
        m3Target.name = "M3 Main Build";
        m3Target.kind = "task";
        m3Target.giver = "M3_GIVER";
        m3Target.blockers = {"M3_Q_UNLOCK"};
        QuestStage m3T0;
        m3T0.zones = {"S3_DROP"};
        m3T0.deliveries = {
            {m3Sib.id, "S3_DROP", "CargoBricks", 1}};
        QuestStage m3T1;
        m3T1.zones = {"M3_DROP"};
        m3T1.deliveries = {
            {m3Lvl.id, "M3_DROP", "CargoMetalPlanks", 1}};
        m3T1.visits = {StageZoneRef{m3Lvl.id, "M3_VISIT"}};
        m3T1.actions = {StageZoneRef{m3Lvl.id, "M3_ACTION"}};
        m3Target.stages = {m3T0, m3T1};

        m3Lvl.quests = {m3Unlock, m3Target};
        m3Lvl.questIndex[m3Unlock.id] = 0;
        m3Lvl.questIndex[m3Target.id] = 1;
        std::vector<LevelInfo> m3Sibs{m3Sib};

        GameState m3Gs;
        m3Gs.valid = true;
        m3Gs.levelId = m3Lvl.id;
        m3Gs.position = {0.0f, 0.0f, 0.0f};
        m3Gs.forward = {1.0f, 0.0f, 0.0f};

        SaveState m3Save;
        m3Save.valid = true;
        m3Save.revision = 5200;
        m3Save.lastLevel = m3Lvl.id;
        m3Save.cargoTelemetryValid = true;
        m3Save.cargoCapacityValid = true;
        m3Save.truckCargoCapacity = 4;
        m3Save.tracked = m3Target.id;
        m3Save.trackedMap = m3Lvl.id;
        m3Save.trackedMaps.insert(m3Lvl.id);

        Config m3Cfg;
        m3Cfg.routeMode = static_cast<int>(RouteMode::Mission);
        m3Cfg.haulScope = 1;
        RoutePlannerState m3Plan;
        m3Plan.levelId = m3Lvl.id;
        m3Plan.routeMode = RouteMode::Mission;
        m3Plan.slotBudget = 4;

        const MapLogistics m3Logi =
            BuildMapLogistics(m3Lvl, m3Gs, m3Save, m3Cfg, strings, m3Sibs, &m3Plan);
        assert(m3Logi.campaign.valid);
        const HorizonUnlockStep* unlockStep = nullptr;
        for (const HorizonUnlockStep& step : m3Logi.campaign.unlockSteps) {
            if (step.questId == m3Unlock.id) unlockStep = &step;
        }
        assert(unlockStep != nullptr);
        assert(m3Logi.campaign.trips.size() >= 3);
        assert(!m3Logi.campaign.trips.front().tentative);
        for (size_t ti = 1; ti < m3Logi.campaign.trips.size(); ++ti) {
            assert(m3Logi.campaign.trips[ti].tentative);
            for (const HorizonTripStop& st : m3Logi.campaign.trips[ti].stops) {
                assert(st.tentative);
            }
        }

        auto tripHasStop = [](const HorizonTrip& trip, RouteStopKind kind,
                              const std::string& zoneId, const std::string& cargoId = {},
                              bool* isCraftOut = nullptr) {
            for (const HorizonTripStop& st : trip.stops) {
                if (st.kind != kind || st.zoneId != zoneId) continue;
                if (!cargoId.empty()) {
                    bool cargoMatch = false;
                    for (const HorizonTripItem& it : st.items) {
                        if (it.cargoId == cargoId) cargoMatch = true;
                    }
                    if (!cargoMatch) continue;
                }
                if (isCraftOut != nullptr) *isCraftOut = st.isCraft;
                return true;
            }
            return false;
        };
        auto findTripWithStop = [&](RouteStopKind kind, const std::string& zoneId,
                                    const std::string& cargoId = {}) -> int {
            for (size_t ti = 0; ti < m3Logi.campaign.trips.size(); ++ti) {
                if (tripHasStop(m3Logi.campaign.trips[ti], kind, zoneId, cargoId)) {
                    return static_cast<int>(ti);
                }
            }
            return -1;
        };
        const int unlockTripIdx = findTripWithStop(RouteStopKind::Accept, "M3_GIVER");
        const int remoteBrickPickupIdx =
            findTripWithStop(RouteStopKind::Pickup, "M3_UNLOCK_SOURCE", "CargoBricks");
        const int remoteBrickDropIdx =
            findTripWithStop(RouteStopKind::Dropoff, "S3_DROP", "CargoBricks");
        const int rawPickupIdx =
            findTripWithStop(RouteStopKind::Pickup, "M3_RAW", "CargoWoodenPlanks");
        const int craftIdx =
            findTripWithStop(RouteStopKind::Pickup, "M3_FACTORY", "CargoMetalPlanks");
        const int planksDropIdx =
            findTripWithStop(RouteStopKind::Dropoff, "M3_DROP", "CargoMetalPlanks");
        const int visitIdx = findTripWithStop(RouteStopKind::Visit, "M3_VISIT");
        const int actionIdx = findTripWithStop(RouteStopKind::Visit, "M3_ACTION");
        assert(unlockTripIdx >= 0);
        assert(remoteBrickPickupIdx >= 0);
        assert(remoteBrickDropIdx >= 0 && remoteBrickDropIdx >= remoteBrickPickupIdx);
        assert(rawPickupIdx >= 0);
        assert(craftIdx >= 0);
        assert(planksDropIdx >= 0 && planksDropIdx >= craftIdx);
        assert(visitIdx >= 0);
        assert(actionIdx >= 0);
        bool craftFlag = false;
        assert(tripHasStop(m3Logi.campaign.trips[static_cast<size_t>(craftIdx)],
                           RouteStopKind::Pickup, "M3_FACTORY", "CargoMetalPlanks",
                           &craftFlag));
        assert(craftFlag);
        // Prerequisite unlock trip precedes the target work; target remote leg has a gateway.
        assert(unlockTripIdx < remoteBrickPickupIdx || unlockTripIdx < remoteBrickDropIdx);
        bool sawGateway = false;
        for (const HorizonTripStop& st : m3Logi.campaign.trips[static_cast<size_t>(remoteBrickDropIdx)].stops) {
            if (st.isGateway) sawGateway = true;
        }
        assert(sawGateway);
        // Raw wood pickup count matches craft recipe input (2 Wooden Planks for 1 Beams).
        bool sawRawTwo = false;
        for (const HorizonTripStop& st :
             m3Logi.campaign.trips[static_cast<size_t>(rawPickupIdx)].stops) {
            if (st.kind == RouteStopKind::Pickup && st.zoneId == "M3_RAW") {
                for (const HorizonTripItem& it : st.items) {
                    if (it.cargoId == "CargoWoodenPlanks" && it.count == 2) sawRawTwo = true;
                }
            }
        }
        assert(sawRawTwo);

        // Replan on actual stage completion: finishing the unlock quest removes its trips,
        // keeps the tracked target active from stage 0, and replans the tentative tail.
        SaveState m3After = m3Save;
        m3After.revision = 5201;
        m3After.finished.insert(m3Unlock.id);
        ObjectiveState m3Obj;
        m3Obj.id = m3Target.id;
        m3Obj.map = m3Lvl.id;
        m3Obj.stageIndex = 0;
        m3Obj.zones = {"S3_DROP"};
        m3Obj.cargos.push_back(
            CargoNeed{m3Sib.id, "S3_DROP", "CargoBricks", 0, 1, 0});
        m3After.active.push_back(m3Obj);
        const MapLogistics m3Replan =
            BuildMapLogistics(m3Lvl, m3Gs, m3After, m3Cfg, strings, m3Sibs, &m3Plan);
        bool sawUnlockTripAfter = false;
        for (const HorizonTrip& trip : m3Replan.campaign.trips) {
            for (const HorizonTripStop& st : trip.stops) {
                for (const HorizonTripItem& it : st.items) {
                    if (it.questId == m3Unlock.id) sawUnlockTripAfter = true;
                }
            }
        }
        assert(!sawUnlockTripAfter);
        assert(!m3Replan.campaign.trips.empty());
        assert(!m3Replan.campaign.trips.front().tentative);

        std::cout << "[PASS] Suite 42: Extended itinerary verified (6 slots North->South->"
                     "Bridge->Mill 1 run, replay="
                  << static_cast<int>(h3Replay) << "m; per-leg capacity/stock; 2-trip tight "
                     "capacity tentative replan; Mission unlock chain -> acceptance/visit/"
                     "action/craft/gateway/new source simulation)\n";
    }

    ImGui::DestroyContext();
    return 0;
}
