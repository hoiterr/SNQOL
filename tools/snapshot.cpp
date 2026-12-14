// SPDX-License-Identifier: MIT
// Native Linux headless ImGui software rasterizer + Passes 4-6 test harness.
#include "imgui.h"
#include "json.hpp"
#include "logistics.h"
#include "types.h"
#include "ui.h"
#include "ui_art.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string ReadFileText(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string GetString(const json& j, const char* key, std::string fallback = {}) {
    auto it = j.find(key);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : fallback;
}

int GetInt(const json& j, const char* key, int fallback = 0) {
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return fallback;
    if (it->is_number_integer()) return it->get<int>();
    if (it->is_number_float()) return static_cast<int>(it->get<double>());
    return fallback;
}

float GetFloat(const json& j, const char* key, float fallback = 0.0f) {
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return fallback;
    if (it->is_number()) return static_cast<float>(it->get<double>());
    return fallback;
}

std::vector<std::string> Strings(const json& j) {
    std::vector<std::string> out;
    if (!j.is_array()) return out;
    for (const auto& x : j) {
        if (x.is_string()) out.push_back(x.get<std::string>());
    }
    return out;
}

const json& EmptyArray() {
    static const json arr = json::array();
    return arr;
}

const json& GetArray(const json& j, const char* key) {
    auto it = j.find(key);
    return (it != j.end() && it->is_array()) ? *it : EmptyArray();
}

void ParseLoadsCrafts(const json& j, std::vector<ZoneCargo>& loads,
                      std::vector<CraftRecipe>& crafts) {
    for (const auto& ld : GetArray(j, "loads")) {
        if (!ld.is_object()) continue;
        ZoneCargo zc{GetString(ld, "c"), GetInt(ld, "n", -1)};
        if (!zc.cargo.empty()) loads.push_back(std::move(zc));
    }
    for (const auto& cr : GetArray(j, "crafts")) {
        if (!cr.is_object()) continue;
        CraftRecipe rec;
        rec.output = GetString(cr, "out");
        rec.outCount = GetInt(cr, "n", 1);
        for (const auto& in : GetArray(cr, "in")) {
            if (!in.is_object()) continue;
            ZoneCargo zc{GetString(in, "c"), GetInt(in, "n", 1)};
            if (!zc.cargo.empty()) rec.inputs.push_back(std::move(zc));
        }
        if (!rec.output.empty()) crafts.push_back(std::move(rec));
    }
}

Quest ParseQuest(const json& j) {
    Quest q;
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
    q.blockers = Strings(GetArray(j, "blockers"));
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
        st.zones = Strings(GetArray(s, "zones"));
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
    return q;
}

struct ImageRGBA {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> pixels;
};

bool LoadLevelInfo(const fs::path& dataDir, const std::string& levelId, LevelInfo& out,
                   ImageRGBA* outMap) {
    out = LevelInfo{};
    out.id = levelId;
    json j = json::parse(ReadFileText(dataDir / "levels" / (levelId + ".json")), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    out.region = GetString(j, "region");
    out.image = GetString(j, "image");
    out.mapX = GetFloat(j, "mapX", 0.0f);
    out.mapZ = GetFloat(j, "mapZ", 0.0f);
    out.mapHeight = GetFloat(j, "mapHeight", 0.0f);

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
        zone.types = Strings(GetArray(z, "types"));
        zone.typeMask = ComputeZoneTypeMask(zone.types);
        zone.props = Strings(GetArray(z, "props"));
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
        json cj = json::parse(ReadFileText(dataDir / "contracts" / (out.region + ".json")),
                              nullptr, false);
        if (cj.is_array()) {
            for (const auto& q : cj) {
                if (q.is_object()) out.quests.push_back(ParseQuest(q));
            }
        }
    }
    for (size_t i = 0; i < out.zones.size(); ++i) out.zoneIndex.emplace(out.zones[i].name, i);
    for (size_t i = 0; i < out.quests.size(); ++i) out.questIndex.emplace(out.quests[i].id, i);

    if (outMap) {
        int w = 0, h = 0, ch = 0;
        unsigned char* px = stbi_load((dataDir / out.image).c_str(), &w, &h, &ch, 4);
        if (!px) return false;
        outMap->w = w;
        outMap->h = h;
        outMap->pixels.assign(px, px + static_cast<size_t>(w) * h * 4);
        stbi_image_free(px);
        out.texW = w;
        out.texH = h;
    }
    out.loaded = true;
    return true;
}

inline void SampleBilinear(const ImageRGBA& tex, float u, float v, float out[4]) {
    const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(tex.w - 1);
    const float fy = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(tex.h - 1);
    const int x0 = static_cast<int>(fx);
    const int y0 = static_cast<int>(fy);
    const int x1 = std::min(tex.w - 1, x0 + 1);
    const int y1 = std::min(tex.h - 1, y0 + 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const uint8_t* p00 = &tex.pixels[(static_cast<size_t>(y0) * tex.w + x0) * 4];
    const uint8_t* p10 = &tex.pixels[(static_cast<size_t>(y0) * tex.w + x1) * 4];
    const uint8_t* p01 = &tex.pixels[(static_cast<size_t>(y1) * tex.w + x0) * 4];
    const uint8_t* p11 = &tex.pixels[(static_cast<size_t>(y1) * tex.w + x1) * 4];

    for (int c = 0; c < 4; ++c) {
        const float top = p00[c] * (1.0f - tx) + p10[c] * tx;
        const float bot = p01[c] * (1.0f - tx) + p11[c] * tx;
        out[c] = (top * (1.0f - ty) + bot * ty) * (1.0f / 255.0f);
    }
}

void RasterizeImDrawData(const ImDrawData* dd, ImageRGBA& fb,
                         const std::unordered_map<ImTextureID, const ImageRGBA*>& textures) {
    auto edge = [](float ax, float ay, float bx, float by, float cx, float cy) {
        return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
    };

    for (int listIdx = 0; listIdx < dd->CmdListsCount; ++listIdx) {
        const ImDrawList* cl = dd->CmdLists[listIdx];
        const ImDrawVert* vtx = cl->VtxBuffer.Data;
        const ImDrawIdx* idx = cl->IdxBuffer.Data;

        for (int cmdIdx = 0; cmdIdx < cl->CmdBuffer.Size; ++cmdIdx) {
            const ImDrawCmd& cmd = cl->CmdBuffer[cmdIdx];
            if (cmd.UserCallback) continue;
            const int clipX0 = std::max(0, static_cast<int>(std::floor(cmd.ClipRect.x)));
            const int clipY0 = std::max(0, static_cast<int>(std::floor(cmd.ClipRect.y)));
            const int clipX1 = std::min(fb.w, static_cast<int>(std::ceil(cmd.ClipRect.z)));
            const int clipY1 = std::min(fb.h, static_cast<int>(std::ceil(cmd.ClipRect.w)));
            if (clipX0 >= clipX1 || clipY0 >= clipY1) continue;

            const ImageRGBA* tex = nullptr;
            if (auto it = textures.find(cmd.GetTexID()); it != textures.end()) {
                tex = it->second;
            }

            for (unsigned int i = 0; i + 2 < cmd.ElemCount; i += 3) {
                const ImDrawVert& v0 = vtx[idx[cmd.IdxOffset + i + 0]];
                const ImDrawVert& v1 = vtx[idx[cmd.IdxOffset + i + 1]];
                const ImDrawVert& v2 = vtx[idx[cmd.IdxOffset + i + 2]];

                float area = edge(v0.pos.x, v0.pos.y, v1.pos.x, v1.pos.y, v2.pos.x, v2.pos.y);
                if (std::fabs(area) < 1e-5f) continue;

                const int bx0 = std::max(clipX0, static_cast<int>(std::floor(std::min({v0.pos.x, v1.pos.x, v2.pos.x}))));
                const int by0 = std::max(clipY0, static_cast<int>(std::floor(std::min({v0.pos.y, v1.pos.y, v2.pos.y}))));
                const int bx1 = std::min(clipX1 - 1, static_cast<int>(std::ceil(std::max({v0.pos.x, v1.pos.x, v2.pos.x}))));
                const int by1 = std::min(clipY1 - 1, static_cast<int>(std::ceil(std::max({v0.pos.y, v1.pos.y, v2.pos.y}))));
                if (bx0 > bx1 || by0 > by1) continue;

                const float invArea = 1.0f / area;
                const float sign = area > 0.0f ? 1.0f : -1.0f;

                auto unpack = [](ImU32 col, float out[4]) {
                    out[0] = ((col >> IM_COL32_R_SHIFT) & 0xFF) * (1.0f / 255.0f);
                    out[1] = ((col >> IM_COL32_G_SHIFT) & 0xFF) * (1.0f / 255.0f);
                    out[2] = ((col >> IM_COL32_B_SHIFT) & 0xFF) * (1.0f / 255.0f);
                    out[3] = ((col >> IM_COL32_A_SHIFT) & 0xFF) * (1.0f / 255.0f);
                };
                float c0[4], c1[4], c2[4];
                unpack(v0.col, c0);
                unpack(v1.col, c1);
                unpack(v2.col, c2);

                for (int y = by0; y <= by1; ++y) {
                    const float py = static_cast<float>(y) + 0.5f;
                    for (int x = bx0; x <= bx1; ++x) {
                        const float px = static_cast<float>(x) + 0.5f;
                        const float w0 = edge(v1.pos.x, v1.pos.y, v2.pos.x, v2.pos.y, px, py) * sign;
                        const float w1 = edge(v2.pos.x, v2.pos.y, v0.pos.x, v0.pos.y, px, py) * sign;
                        const float w2 = edge(v0.pos.x, v0.pos.y, v1.pos.x, v1.pos.y, px, py) * sign;
                        if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;

                        const float l0 = w0 * std::fabs(invArea);
                        const float l1 = w1 * std::fabs(invArea);
                        const float l2 = w2 * std::fabs(invArea);

                        float r = l0 * c0[0] + l1 * c1[0] + l2 * c2[0];
                        float g = l0 * c0[1] + l1 * c1[1] + l2 * c2[1];
                        float b = l0 * c0[2] + l1 * c1[2] + l2 * c2[2];
                        float a = l0 * c0[3] + l1 * c1[3] + l2 * c2[3];

                        if (tex && tex->w > 0 && tex->h > 0) {
                            const float u = l0 * v0.uv.x + l1 * v1.uv.x + l2 * v2.uv.x;
                            const float v = l0 * v0.uv.y + l1 * v1.uv.y + l2 * v2.uv.y;
                            float t[4];
                            SampleBilinear(*tex, u, v, t);
                            r *= t[0];
                            g *= t[1];
                            b *= t[2];
                            a *= t[3];
                        }

                        if (a <= 0.001f) continue;
                        uint8_t* dst = &fb.pixels[(static_cast<size_t>(y) * fb.w + x) * 4];
                        const float invA = 1.0f - a;
                        dst[0] = static_cast<uint8_t>(std::clamp((r * a + (dst[0] / 255.0f) * invA) * 255.0f, 0.0f, 255.0f));
                        dst[1] = static_cast<uint8_t>(std::clamp((g * a + (dst[1] / 255.0f) * invA) * 255.0f, 0.0f, 255.0f));
                        dst[2] = static_cast<uint8_t>(std::clamp((b * a + (dst[2] / 255.0f) * invA) * 255.0f, 0.0f, 255.0f));
                        dst[3] = 255;
                    }
                }
            }
        }
    }
}

ImageRGBA MakeSnowBackdrop(const fs::path& srcFrame) {
    ImageRGBA bg{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
    int w = 0, h = 0, ch = 0;
    unsigned char* px = stbi_load(srcFrame.c_str(), &w, &h, &ch, 4);
    if (px && w == 1920 && h == 1080) {
        bg.pixels.assign(px, px + static_cast<size_t>(w) * h * 4);
        stbi_image_free(px);
        for (int y = 0; y < 220; ++y) {
            for (int x = 0; x < 340; ++x) {
                const int sx = 350 + (x % 140);
                const int sy = std::min(1079, 230 + (y % 90));
                for (int c = 0; c < 4; ++c) {
                    bg.pixels[(static_cast<size_t>(y) * 1920 + x) * 4 + c] =
                        bg.pixels[(static_cast<size_t>(sy) * 1920 + sx) * 4 + c];
                }
            }
        }
        for (int y = 0; y < 380; ++y) {
            for (int x = 1560; x < 1920; ++x) {
                const int sx = 1350 + ((x - 1560) % 180);
                const int sy = 400 + (y % 120);
                for (int c = 0; c < 4; ++c) {
                    bg.pixels[(static_cast<size_t>(y) * 1920 + x) * 4 + c] =
                        bg.pixels[(static_cast<size_t>(sy) * 1920 + sx) * 4 + c];
                }
            }
        }
        return bg;
    }
    if (px) stbi_image_free(px);
    return bg;
}

ImageRGBA MakeNightBackdrop() {
    ImageRGBA bg{1920, 1080, std::vector<uint8_t>(1920ULL * 1080ULL * 4, 255)};
    for (int y = 0; y < 1080; ++y) {
        const float ty = static_cast<float>(y) / 1080.0f;
        for (int x = 0; x < 1920; ++x) {
            const float tx = static_cast<float>(x) / 1920.0f;
            size_t idx = (static_cast<size_t>(y) * 1920 + x) * 4;
            bg.pixels[idx + 0] = static_cast<uint8_t>(22 + 24 * ty + 10 * std::sin(tx * 4.0f));
            bg.pixels[idx + 1] = static_cast<uint8_t>(30 + 20 * (1.0f - ty));
            bg.pixels[idx + 2] = static_cast<uint8_t>(42 + 16 * (1.0f - ty));
            bg.pixels[idx + 3] = 255;
        }
    }
    return bg;
}

void CropSave(const ImageRGBA& fb, int x0, int y0, int x1, int y1, const fs::path& outPath) {
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    x1 = std::min(fb.w, x1);
    y1 = std::min(fb.h, y1);
    const int cw = x1 - x0;
    const int ch = y1 - y0;
    std::vector<uint8_t> buf(static_cast<size_t>(cw) * ch * 4);
    for (int y = 0; y < ch; ++y) {
        std::copy_n(&fb.pixels[(static_cast<size_t>(y0 + y) * fb.w + x0) * 4], cw * 4,
                     &buf[static_cast<size_t>(y) * cw * 4]);
    }
    stbi_write_png(outPath.c_str(), cw, ch, 4, buf.data(), cw * 4);
}

SaveState MakePedroBaySave() {
    SaveState s;
    s.valid = true;
    s.metricSystem = true;
    s.lastLevel = "level_us_02_04_new";
    s.tracked = "US_02_04_SERVICE_HUB_REACTIVATION_CNT";
    s.trackedMap = "level_us_02_04_new";
    s.trackedZones = {"US_02_04_SERVICE_REACTIVATION"};
    s.trackedProgress = "Concrete Blocks 0/2, Consumables 0/2";
    s.discovered = {"US_02_04_LOST_CARGO_TSK", "US_02_04_MATERIAL_DELIVERYING_TSK",
                    "US_02_04_BRIDGE_BUILDING_TSK", "US_02_04_FARMER_HOME_TSK"};
    s.discoveredWatchpoints["level_us_02_04_new"] = {"US_02_04_W1", "US_02_04_W2", "US_02_04_W3",
                                                     "US_02_04_W4"};
    s.collectedUpgrades["level_us_02_04_new"] = {"US_02_04_UPG_2", "US_02_04_UPG_3",
                                                 "US_02_04_UPG_5"};

    ObjectiveState o1;
    o1.id = "US_02_04_SERVICE_HUB_REACTIVATION_CNT";
    o1.map = "level_us_02_04_new";
    o1.zones = {"US_02_04_SERVICE_REACTIVATION"};
    o1.cargos = {
        {"level_us_02_04_new", "US_02_04_SERVICE_REACTIVATION", "CargoConcreteBlocks", 0, 2, 1},
        {"level_us_02_04_new", "US_02_04_SERVICE_REACTIVATION", "CargoCrateLarge", 0, 2, 2},
    };
    s.active.push_back(o1);

    ObjectiveState o2;
    o2.id = "US_02_04_MATERIAL_DELIVERYING_TSK";
    o2.map = "level_us_02_04_new";
    o2.zones = {"US_02_04_FACTORY"};
    o2.cargos = {
        {"level_us_02_04_new", "US_02_04_FACTORY", "CargoBarrelsOil", 0, 1, 1},
        {"level_us_02_04_new", "US_02_04_FACTORY", "CargoWoodenPlanks", 0, 2, 2},
    };
    s.active.push_back(o2);

    ObjectiveState o3;
    o3.id = "US_02_04_LOST_CARGO_TSK";
    o3.map = "level_us_02_04_new";
    o3.zones = {"US_02_04_LOST_CARGO_DELIVERY"};
    o3.cargos = {
        {"level_us_02_04_new", "US_02_04_LOST_CARGO_DELIVERY", "CargoVehiclesSpareParts", 0, 1, 1},
    };
    s.active.push_back(o3);

    ObjectiveState o4;
    o4.id = "US_02_04_BRIDGE_BUILDING_TSK";
    o4.map = "level_us_02_04_new";
    o4.zones = {"US_02_04_BRIDGE_BUILDING"};
    o4.cargos = {
        {"level_us_02_04_new", "US_02_04_BRIDGE_BUILDING", "CargoWoodenPlanks", 0, 4, 1},
    };
    s.active.push_back(o4);
    return s;
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path root = fs::current_path();
    const fs::path dataDir = root / "data";
    const fs::path artDir =
        (argc > 1) ? fs::path(argv[1]) : fs::path("/tmp/sr/snapshots");
    fs::create_directories(artDir);

    StringTable strings;
    assert(strings.LoadNamesJsonText(ReadFileText(dataDir / "names.json")));
    assert(strings.LoadStringsJsonText(ReadFileText(dataDir / "strings.json")));
    assert(strings.CargoSlots("CargoMetalPlanks") == 2);
    assert(strings.CargoSlots("CargoConcreteBlocks") == 1);
    assert(strings.CargoSlots("CargoContainerLarge") == 4);
    assert(strings.CargoSlots("CargoLogsMedium") == -1);
    std::cout << "[PASS] StringTable + CargoSlots checks\n";

    LevelInfo pedro, mountain, northPort, whiteValley;
    ImageRGBA pedroMap, mountainMap, whiteValleyMap;
    assert(LoadLevelInfo(dataDir, "level_us_02_04_new", pedro, &pedroMap));
    assert(LoadLevelInfo(dataDir, "level_us_02_02_new", mountain, &mountainMap));
    assert(LoadLevelInfo(dataDir, "level_us_02_01", northPort, nullptr));
    assert(LoadLevelInfo(dataDir, "level_us_02_03_new", whiteValley, &whiteValleyMap));
    std::vector<LevelInfo> alaskaSiblings = {mountain, northPort, whiteValley};

    Config cfg;
    cfg.showStatus = true;
    cfg.showQuestPanel = true;
    cfg.showNearbyNeeds = true;
    cfg.showMinimapLabels = true;
    cfg.showInstruments = true;
    cfg.showBreadcrumbs = true;

    // 1. Pass 4 + Pass 5 assertions on Pedro Bay
    SaveState pedroSave = MakePedroBaySave();
    GameState gs;
    gs.valid = true;
    gs.levelId = "level_us_02_04_new";
    gs.position = {-365.0f, 10.0f, -111.0f};
    gs.forward = {0.0f, 0.0f, -1.0f};
    gs.speedKmh = 24.0f;
    gs.rollDeg = 19.5f;
    gs.pitchDeg = 7.2f;
    gs.gradePct = 12.6f;
    gs.fuelValid = true;
    gs.fuelCur = 76.5f;
    gs.fuelMax = 280.0f;
    gs.fuelRateLpm = 5.4f;
    gs.fuelRangeKm = 5.7f;

    MapLogistics logi1 = BuildMapLogistics(pedro, gs, pedroSave, cfg, strings, alaskaSiblings);
    assert(logi1.tracked.hasTracked && logi1.tracked.onCurrentMap);
    assert(logi1.tracked.totalRemainingSlots == 4 && !logi1.tracked.hasLogs);
    assert(logi1.tracked.infraTag == "UNLOCKS HUB");
    assert(logi1.tracked.cargoRows.size() == 2);
    // Consumables has both local unlock quest ("Moving The Stock") AND cross-map gateway source ("Mountain River")
    assert(logi1.tracked.cargoRows[1].cargoId == "CargoCrateLarge");
    assert(logi1.tracked.cargoRows[1].unlockQuestTitle == "Moving The Stock");
    assert(logi1.tracked.cargoRows[1].remoteMapName == "Mountain River");
    assert(logi1.tracked.cargoRows[1].hasGateway);
    assert(logi1.watchpointsDone == 4 && logi1.watchpointsTotal == 4);
    assert(logi1.upgradesDone == 3 && logi1.upgradesTotal == 4);
    std::cout << "[PASS] Pedro Bay Pass 4-5 assertions (slots=" << logi1.tracked.totalRemainingSlots
              << ", unlock=" << logi1.tracked.cargoRows[1].unlockQuestTitle
              << ", remote=" << logi1.tracked.cargoRows[1].remoteMapName << ")\n";

    // 1b. Onboard cargo lock: live packed/loose units must remove the pickup and pause
    // unrelated recommendations until the load is delivered.
    {
        SaveState halfLoaded = pedroSave;
        halfLoaded.cargoTelemetryValid = true;
        halfLoaded.carriedCargos["CargoConcreteBlocks"] =
            CarriedCargo{"CargoConcreteBlocks", 1, 0, 2.0f};
        halfLoaded.totalCarriedUnits = 1;
        MapLogistics logiHalf =
            BuildMapLogistics(pedro, gs, halfLoaded, cfg, strings, alaskaSiblings);
        assert(logiHalf.onboardHold && logiHalf.onboardUnits == 1);
        assert(logiHalf.tracked.totalRemainingSlots == 3);  // 1 of 2 blocks already aboard
        int pickupBlocks = 0;
        for (const RouteStop& st : logiHalf.route.stops) {
            if (st.kind != RouteStopKind::Pickup) continue;
            for (const RouteStopItem& it : st.items) {
                if (it.cargoId == "CargoConcreteBlocks") pickupBlocks += it.count;
            }
        }
        assert(pickupBlocks == 1);  // top up the missing unit only

        SaveState fullLoaded = pedroSave;
        fullLoaded.cargoTelemetryValid = true;
        fullLoaded.carriedCargos["CargoConcreteBlocks"] =
            CarriedCargo{"CargoConcreteBlocks", 1, 1, 2.0f};  // 1 in bed + 1 loose on top
        fullLoaded.totalCarriedUnits = 2;
        fullLoaded.totalLooseUnits = 1;
        MapLogistics logiFull =
            BuildMapLogistics(pedro, gs, fullLoaded, cfg, strings, alaskaSiblings);
        assert(logiFull.onboardHold);
        assert(logiFull.tracked.totalRemainingSlots == 2);  // only Consumables left
        for (const RouteStop& st : logiFull.route.stops) {
            for (const RouteStopItem& it : st.items) {
                assert(!(st.kind == RouteStopKind::Pickup &&
                         it.cargoId == "CargoConcreteBlocks"));
            }
        }

        // Carrying planks (used by non-tracked jobs) must produce delivery-only quick wins
        // and suppress every unrelated pickup/accept suggestion.
        SaveState planksLoaded = pedroSave;
        planksLoaded.cargoTelemetryValid = true;
        planksLoaded.carriedCargos["CargoWoodenPlanks"] =
            CarriedCargo{"CargoWoodenPlanks", 2, 0, 3.0f};
        planksLoaded.totalCarriedUnits = 2;
        MapLogistics logiPlanks =
            BuildMapLogistics(pedro, gs, planksLoaded, cfg, strings, alaskaSiblings);
        assert(logiPlanks.onboardHold);
        assert(!logiPlanks.quickWins.empty());
        for (const TripSuggestion& qw : logiPlanks.quickWins) {
            assert(!qw.hasPickup);
            assert(qw.cargoId == "CargoWoodenPlanks");
            assert(qw.badge == TripBadgeKind::Onboard);
        }
        std::cout << "[PASS] Onboard cargo lock (partial top-up, 5+1 packed/loose, "
                     "delivery-only quick wins)\n";
    }

    // 1d. Cargo ledger + load plan: demand subtracts what is already on the truck, and the
    // plan collapses every shortfall into one loading stop.
    {
        auto rowFor = [](const MapLogistics& l, const std::string& cid) -> const CargoDemandRow* {
            for (const CargoDemandRow& r : l.cargoDemand) {
                if (r.cargoId == cid) return &r;
            }
            return nullptr;
        };
        const MapLogistics base = BuildMapLogistics(pedro, gs, pedroSave, cfg, strings, alaskaSiblings);
        SaveState halfSave = pedroSave;
        halfSave.cargoTelemetryValid = true;
        halfSave.carriedCargos["CargoConcreteBlocks"] =
            CarriedCargo{"CargoConcreteBlocks", 1, 0, 2.0f};
        halfSave.totalCarriedUnits = 1;
        const MapLogistics half =
            BuildMapLogistics(pedro, gs, halfSave, cfg, strings, alaskaSiblings);
        SaveState fullSave = halfSave;
        fullSave.carriedCargos["CargoConcreteBlocks"] =
            CarriedCargo{"CargoConcreteBlocks", 2, 0, 2.0f};
        fullSave.totalCarriedUnits = 2;
        const MapLogistics full =
            BuildMapLogistics(pedro, gs, fullSave, cfg, strings, alaskaSiblings);

        const CargoDemandRow* baseBlocks = rowFor(base, "CargoConcreteBlocks");
        const CargoDemandRow* halfBlocks = rowFor(half, "CargoConcreteBlocks");
        const CargoDemandRow* fullBlocks = rowFor(full, "CargoConcreteBlocks");
        assert(baseBlocks && halfBlocks && fullBlocks);
        assert(baseBlocks->onTruck == 0);
        assert(halfBlocks->onTruck == 1);
        assert(fullBlocks->onTruck == 2);
        assert(halfBlocks->shortfall == std::max(0, baseBlocks->shortfall - 1));
        assert(fullBlocks->shortfall == std::max(0, baseBlocks->shortfall - 2));
        assert(half.loadPlan.units <= base.loadPlan.units);

        bool anyLoadable = false;
        for (const CargoDemandRow& r : base.cargoDemand) {
            if (r.shortfall > 0 && r.hasLocalSource && !r.sourceIsCraft) anyLoadable = true;
        }
        assert(anyLoadable == base.loadPlan.valid);
        for (const LoadPlanItem& it : base.loadPlan.items) {
            const CargoDemandRow* r = rowFor(base, it.cargoId);
            assert(r != nullptr);
            assert(it.take > 0);
            assert(it.take <= r->shortfall);
        }
        // Future-stage preview: a named destination always carries its stage number.
        for (const CargoDemandRow& r : base.cargoDemand) {
            if (!r.futureStageZoneName.empty()) assert(r.futureStageNumber > 0);
        }
        // Ready to deliver: carrying exactly the tracked stage's remaining units flips the
        // card from "pick up" to "drop off".
        {
            int blockAim = 0, crateAim = 0;
            for (const TrackedCargoRow& r : base.tracked.cargoRows) {
                if (r.cargoId == "CargoConcreteBlocks") blockAim = r.aim - r.cur;
                if (r.cargoId == "CargoCrateLarge") crateAim = r.aim - r.cur;
            }
            assert(blockAim > 0 && crateAim > 0);
            SaveState readySave = pedroSave;
            readySave.cargoTelemetryValid = true;
            readySave.carriedCargos["CargoConcreteBlocks"] =
                CarriedCargo{"CargoConcreteBlocks", blockAim, 0, 2.0f};
            readySave.carriedCargos["CargoCrateLarge"] =
                CarriedCargo{"CargoCrateLarge", crateAim, 0, 2.0f};
            readySave.totalCarriedUnits = blockAim + crateAim;
            const MapLogistics ready =
                BuildMapLogistics(pedro, gs, readySave, cfg, strings, alaskaSiblings);
            assert(!base.tracked.readyNow);
            assert(ready.tracked.readyNow);
            assert(!ready.tracked.readyZoneName.empty());
        }

        // The load plan must respect the route planner's slot budget (Alt+S).
        RoutePlannerState tight;
        tight.slotBudget = 1;
        const MapLogistics capped =
            BuildMapLogistics(pedro, gs, pedroSave, cfg, strings, alaskaSiblings, &tight);
        assert(capped.loadPlan.slotBudget == 1);
        if (capped.loadPlan.valid) {
            assert(capped.loadPlan.slots <= 1);
            assert(capped.loadPlan.units <= 1);
            // The uncapped demand needs more than one slot, so the plan must say so and point
            // at a trailer instead of silently truncating.
            assert(capped.loadPlan.requiredSlots > 1);
            assert(capped.loadPlan.overCapacity);
            assert(!capped.loadPlan.trailerName.empty());
        }
        // Overpack (Alt+O): the planner bundles past the budget and the excess rides loose,
        // instead of deferring the job to a separate trip.
        RoutePlannerState op = tight;
        op.allowOverpack = true;
        const MapLogistics over =
            BuildMapLogistics(pedro, gs, pedroSave, cfg, strings, alaskaSiblings, &op);
        assert(over.loadPlan.overpack);
        assert(over.loadPlan.valid);
        assert(over.loadPlan.slots > 1);  // the cap now includes the loose excess
        assert(over.route.peakSlots > 1);
        bool anyOverpack = false;
        for (const RouteStop& st : over.route.stops) {
            if (st.overpackSlots > 0) anyOverpack = true;
        }
        assert(anyOverpack);

        // Alt+L plan lock: snapshot freezes route/quick wins/load plan and suppresses world
        // scanning; distances/bearings still refresh afterwards.
        const LockedPlan lp = CaptureLockedPlan(over, gs.levelId);
        assert(lp.valid && !lp.route.stops.empty());
        MapLogistics mutated = over;
        mutated.route.stops.clear();
        mutated.quickWins.clear();
        mutated.nearbyItems.resize(3);
        mutated.warehouseAlert.active = true;
        mutated.gatewayAlert.active = true;
        ApplyLockedPlan(mutated, lp, pedroSave, nullptr);
        assert(mutated.route.locked);
        assert(mutated.route.stops.size() == lp.route.stops.size());
        assert(mutated.quickWins.size() == lp.quickWins.size());
        assert(mutated.loadPlan.units == lp.loadPlan.units);
        assert(!mutated.warehouseAlert.active && !mutated.gatewayAlert.active);
        assert(mutated.nearbyItems.empty());
        assert(mutated.route.activeStopIndex == 0);

        // Progress stays live inside the lock: marking a pickup loaded or carrying its cargo
        // completes the stop and advances the active step.
        int firstPickup = -1;
        for (size_t i = 0; i < lp.route.stops.size(); ++i) {
            if (!lp.route.stops[i].visitKey.empty()) {
                firstPickup = static_cast<int>(i);
                break;
            }
        }
        if (firstPickup >= 0) {
            RoutePlannerState visited;
            visited.visitedPickupKeys.insert(lp.route.stops[firstPickup].visitKey);
            MapLogistics marked = over;
            ApplyLockedPlan(marked, lp, pedroSave, &visited);
            assert(marked.route.stops[firstPickup].completed);
            if (lp.route.stops.size() > 1) {
                assert(marked.route.activeStopIndex != firstPickup);
            }

            SaveState carrying = pedroSave;
            carrying.cargoTelemetryValid = true;
            for (const RouteStopItem& it : lp.route.stops[firstPickup].items) {
                if (it.cargoId.empty() || it.count <= 0) continue;
                carrying.carriedCargos[it.cargoId] = CarriedCargo{it.cargoId, it.count, 0, 1.0f};
            }
            MapLogistics carried = over;
            ApplyLockedPlan(carried, lp, carrying, nullptr);
            assert(carried.route.stops[firstPickup].completed);
        }
        std::cout << "[PASS] Plan lock freezes route, suppresses scanning, tracks step progress\n";

        // Ledger capacity: a tight truck warns about overpack without reordering the plan;
        // when overpack is disallowed the remaining demand is counted in runs. An attached
        // trailer suppresses the warning until its own capacity is measured.
        {
            SaveState capSave = pedroSave;
            capSave.cargoCapacityValid = true;
            capSave.truckCargoCapacity = 1;
            RoutePlannerState strict;
            strict.allowOverpack = false;
            const MapLogistics strictPlan =
                BuildMapLogistics(pedro, gs, capSave, cfg, strings, alaskaSiblings, &strict);
            assert(strictPlan.tracked.capacityKnown);
            assert(strictPlan.tracked.capacitySlots == 1);
            assert(strictPlan.tracked.totalRemainingSlots > 1);
            assert(strictPlan.tracked.overpackSlots ==
                   strictPlan.tracked.totalRemainingSlots - 1);
            assert(strictPlan.tracked.runCount == strictPlan.tracked.totalRemainingSlots);

            RoutePlannerState overOk;
            overOk.allowOverpack = true;
            const MapLogistics overPlan =
                BuildMapLogistics(pedro, gs, capSave, cfg, strings, alaskaSiblings, &overOk);
            assert(overPlan.tracked.runCount == 1);
            assert(overPlan.tracked.overpackSlots > 0);

            SaveState trailerSave = capSave;
            trailerSave.trailerAttached = true;
            const MapLogistics trailerPlan = BuildMapLogistics(
                pedro, gs, trailerSave, cfg, strings, alaskaSiblings, &strict);
            assert(trailerPlan.tracked.trailerAttached);
            assert(!trailerPlan.tracked.capacityKnown);
            assert(trailerPlan.tracked.overpackSlots == 0);

            SaveState unknownSave = pedroSave;
            unknownSave.cargoTelemetryRead = true;
            unknownSave.cargoTelemetryValid = false;
            unknownSave.packedSlotWidth = 2;
            const MapLogistics unknownPlan =
                BuildMapLogistics(pedro, gs, unknownSave, cfg, strings, alaskaSiblings);
            assert(unknownPlan.tracked.cargoUnknown);
        }

        assert(base.loadPlan.requiredSlots >= base.loadPlan.slots);
        std::cout << "[PASS] Cargo ledger + load plan (on-truck shortfall, single load stop)\n";
    }

    // 1e. Cross-map mission trailer: Winter Stores needs SERVICE_OIL_TRAILER, which sits on
    // Black River (level_us_01_01). The plan must route to the gateway first, then the
    // dropoff, instead of pretending the trailer is already at the dropoff.
    {
        LevelInfo winter;
        assert(LoadLevelInfo(dataDir, "level_us_01_02", winter, nullptr));
        SaveState winterSave;
        winterSave.valid = true;
        winterSave.tracked = "US_01_02_RESOURCES_FOR_WINTER_OBJ";
        ObjectiveState need;
        need.id = winterSave.tracked;
        need.map = winter.id;
        need.zones = {"US_01_02_LOGISTICS_BASE"};
        need.cargos.push_back(
            CargoNeed{winter.id, "US_01_02_LOGISTICS_BASE", "CargoVehiclesSpareParts", 2, 2, 0});
        need.trucks.push_back(
            TruckNeed{winter.id, "US_01_02_LOGISTICS_BASE", "SERVICE_OIL_TRAILER", false});
        winterSave.active.push_back(need);

        GameState wgs;
        wgs.valid = true;
        wgs.levelId = winter.id;
        wgs.position = {0.0f, 10.0f, 0.0f};
        wgs.forward = {0.0f, 0.0f, -1.0f};

        std::vector<WorldVehicleEntry> region;
        WorldVehicleEntry oil;
        oil.id = "trailer_addon_maintainer";
        oil.displayName = "Service Oil Trailer";
        oil.kind = "service_trailer";
        oil.task = "SERVICE_OIL_TRAILER";
        oil.levelId = "level_us_01_01";
        oil.x = -223.5f;
        oil.z = 157.7f;
        region.push_back(oil);

        RoutePlannerState wp;
        const MapLogistics cross = BuildMapLogistics(winter, wgs, winterSave, cfg, strings, {},
                                                     &wp, nullptr, &region);
        assert(cross.tracked.hasTracked && cross.tracked.onCurrentMap);
        int pickupIdx = -1, dropIdx = -1;
        for (size_t i = 0; i < cross.route.stops.size(); ++i) {
            const RouteStop& st = cross.route.stops[i];
            if (st.kind == RouteStopKind::Pickup && pickupIdx < 0) pickupIdx = static_cast<int>(i);
            if (st.kind == RouteStopKind::Dropoff && dropIdx < 0) dropIdx = static_cast<int>(i);
        }
        assert(pickupIdx >= 0);
        assert(dropIdx > pickupIdx);
        const RouteStop& pk = cross.route.stops[static_cast<size_t>(pickupIdx)];
        assert(pk.isGateway);
        assert(pk.zoneId.rfind("__gw_", 0) == 0);
        const Zone* gw = winter.FindZone(pk.zoneId.substr(5));
        assert(gw != nullptr);
        assert(gw->gatewayToMap == "level_us_01_01");
        assert(pk.headline.find("GATEWAY") != std::string::npos);

        // Same trailer on the current map: the pickup is the trailer itself.
        region[0].levelId = winter.id;
        const MapLogistics local = BuildMapLogistics(winter, wgs, winterSave, cfg, strings, {},
                                                     &wp, nullptr, &region);
        int localPickup = -1;
        for (size_t i = 0; i < local.route.stops.size(); ++i) {
            if (local.route.stops[i].kind == RouteStopKind::Pickup) {
                localPickup = static_cast<int>(i);
                break;
            }
        }
        assert(localPickup >= 0);
        assert(local.route.stops[static_cast<size_t>(localPickup)].zoneId.rfind("__veh_", 0) == 0);
        std::cout << "[PASS] Cross-map trailer task routes to gateway before dropoff\n";
    }

    // 1d. Carried units are spent once: two jobs that each need 2 spare parts cannot both be
    // delivered from a single load of 2 (live: plan listed both dropoffs with 2 carried, so the
    // second was impossible without a reload).
    {
        using Cargo = std::unordered_map<std::string, int>;
        Cargo carried{{"CargoServiceSpareParts", 2}};
        std::vector<RouteStopItem> first(1);
        first[0].cargoId = "CargoServiceSpareParts";
        first[0].count = 2;
        first[0].slots = 2;
        std::unordered_map<std::string, int> short1;
        assert(ClampDropoffToCarried(first, carried, &short1));
        assert(first[0].count == 2 && first[0].note.empty() && short1.empty());
        assert(carried["CargoServiceSpareParts"] == 0);

        std::vector<RouteStopItem> second = first;
        std::unordered_map<std::string, int> short2;
        assert(!ClampDropoffToCarried(second, carried, &short2));
        assert(second[0].count == 0 && short2["CargoServiceSpareParts"] == 2);

        // Partial load: 3 carried, the first dropoff takes 2, the next can only deliver 1 and
        // must report the missing unit.
        Cargo three{{"CargoServiceSpareParts", 3}};
        std::vector<RouteStopItem> a(1), b(1);
        a[0].cargoId = b[0].cargoId = "CargoServiceSpareParts";
        a[0].count = b[0].count = 2;
        a[0].slots = b[0].slots = 2;
        std::unordered_map<std::string, int> shortA, shortB;
        assert(ClampDropoffToCarried(a, three, &shortA));
        assert(three["CargoServiceSpareParts"] == 1);
        assert(ClampDropoffToCarried(b, three, &shortB));
        assert(b[0].count == 1 && b[0].slots == 1);
        assert(shortB["CargoServiceSpareParts"] == 1);
        assert(three["CargoServiceSpareParts"] == 0);
        std::cout << "[PASS] Carried units consumed once across dropoffs\n";
    }

    // 1e. Crane-held cargo: a world-count drop that is neither packed nor delivered while the
    // truck moves is cargo attached outside the bed (crane hook, winch).
    {
        using M = std::unordered_map<std::string, int>;
        const std::string id = "CargoServiceSpareParts";
        const M w5{{id, 5}};
        const M none;
        HeldCargoTracker h;
        h.Update(w5, none, none, 0.0f, 0.0, nullptr);              // prime
        h.Update({{id, 4}}, none, none, 15.0f, 1.0, nullptr);      // grabbed while driving
        assert(h.Held().at(id) == 1);
        h.Update({{id, 4}}, none, none, 15.0f, 2.0, nullptr);      // stays held
        assert(h.Held().at(id) == 1);
        h.Update({{id, 4}}, {{id, 1}}, none, 15.0f, 3.0, nullptr); // lowered into the bed
        assert(h.Held().at(id) == 0);

        HeldCargoTracker h2;
        h2.Update(w5, none, none, 0.0f, 0.0, nullptr);
        h2.Update({{id, 4}}, {{id, 1}}, none, 15.0f, 1.0, nullptr);  // packed directly
        assert(h2.Held().at(id) == 0);

        HeldCargoTracker h3;
        h3.Update(w5, none, none, 0.0f, 0.0, nullptr);
        h3.Update({{id, 4}}, none, {{id, 1}}, 15.0f, 1.0, nullptr);  // delivered
        assert(h3.Held().at(id) == 0);

        HeldCargoTracker h4;
        h4.Update(w5, none, none, 0.0f, 0.0, nullptr);
        h4.Update({{id, 4}}, none, none, 0.0f, 1.0, nullptr);  // stopped: not a hold
        assert(h4.Held().at(id) == 0);

        HeldCargoTracker h5;
        h5.Update(w5, none, none, 0.0f, 0.0, nullptr);
        h5.Update({{id, 4}}, none, none, 15.0f, 1.0, nullptr);
        h5.Update({{id, 5}}, none, none, 15.0f, 2.0, nullptr);  // released back
        assert(h5.Held().at(id) == 0);

        HeldCargoTracker h6;
        h6.Update(w5, none, none, 0.0f, 0.0, nullptr);
        h6.Update({{id, 4}}, none, none, 15.0f, 1.0, nullptr);
        h6.Update({{id, 4}}, none, none, 15.0f, 92.0, nullptr);  // expires
        assert(h6.Held().at(id) == 0);
        std::cout << "[PASS] Crane-held cargo inferred from world drops\n";
    }

    // 1c. Packed-cargo inference: a drop only counts after it persists, delivering consumes,
    // unpacking returns. Regression for "onboard cargo keeps plussing" (live: 13 <-> 8 every
    // 0.6 s accumulated on-truck=30).
    {
        using Clock = std::chrono::steady_clock;
        const auto t0 = Clock::now();
        const auto at = [&](int ms) { return t0 + std::chrono::milliseconds(ms); };
        PackedCargoTracker tracker;
        PackedCargoUpdate upd;
        const std::string lvl = "level_us_01_01";
        std::unordered_map<std::string, int> world{{"CargoLogsLong", 9}};
        std::unordered_map<std::string, int> delivered;
        ObservePackedCargo(tracker, lvl, world, delivered, &upd, t0);
        assert(tracker.onTruck.empty());  // first sight of a level only primes the baseline

        world["CargoLogsLong"] = 6;  // three units packed onto the truck
        ObservePackedCargo(tracker, lvl, world, delivered, &upd, at(500));
        assert(tracker.onTruck.empty());  // not confirmed yet
        ObservePackedCargo(tracker, lvl, world, delivered, &upd, at(3200));
        assert(upd.changed);
        assert(tracker.onTruck.at("CargoLogsLong") == 3);

        ObservePackedCargo(tracker, lvl, world, delivered, &upd, at(4000));  // steady state
        assert(!upd.changed);
        assert(tracker.onTruck.at("CargoLogsLong") == 3);

        delivered["CargoLogsLong"] = 1;  // one delivered from the bed
        ObservePackedCargo(tracker, lvl, world, delivered, &upd, at(5000));
        assert(tracker.onTruck.at("CargoLogsLong") == 2);

        world["CargoLogsLong"] = 8;  // two unpacked back onto the level
        ObservePackedCargo(tracker, lvl, world, delivered, &upd, at(6000));
        assert(tracker.onTruck.find("CargoLogsLong") == tracker.onTruck.end());

        world["CargoLogsLong"] = 7;
        ObservePackedCargo(tracker, lvl, world, delivered, &upd, at(7000));
        assert(tracker.onTruck.empty());  // drop is pending, not counted

        // A loading place spawning its pile (world above the level's opening stock) must not
        // clear cargo the truck still carries.
        world["CargoLogsLong"] = 10;
        ObservePackedCargo(tracker, lvl, world, delivered, &upd, at(8000));
        assert(tracker.onTruck.empty());

        ObservePackedCargo(tracker, "level_us_02_01", world, delivered, &upd, at(9000));
        assert(tracker.onTruck.empty());
        std::cout << "[PASS] Packed cargo inference (sustained drop, deliver, unpack, reset)\n";
    }

    // 1e. The live level dict oscillates by the number of crates on the truck every ~0.6 s;
    // that must never accumulate into phantom onboard units.
    {
        using Clock = std::chrono::steady_clock;
        const auto t0 = Clock::now();
        PackedCargoTracker osc;
        PackedCargoUpdate upd;
        std::unordered_map<std::string, int> world{{"CargoCrateLarge", 13}};
        const std::unordered_map<std::string, int> delivered;
        ObservePackedCargo(osc, "level_us_01_04_new", world, delivered, &upd, t0);
        for (int i = 0; i < 6; ++i) {
            world["CargoCrateLarge"] = 8;
            ObservePackedCargo(osc, "level_us_01_04_new", world, delivered, &upd,
                               t0 + std::chrono::milliseconds(600 * i + 600));
            world["CargoCrateLarge"] = 13;
            ObservePackedCargo(osc, "level_us_01_04_new", world, delivered, &upd,
                               t0 + std::chrono::milliseconds(600 * i + 1200));
        }
        assert(osc.onTruck.empty());
        std::cout << "[PASS] Packed cargo oscillation does not accumulate (13<->8)\n";
    }

    // 2. Dynamic unlock assertion: finishing Moving The Stock unlocks Factory Loading Consumables
    SaveState pedroAfterUnlock = pedroSave;
    pedroAfterUnlock.finished.insert("US_02_04_MATERIAL_DELIVERYING_TSK");
    MapLogistics logiUnlocked =
        BuildMapLogistics(pedro, gs, pedroAfterUnlock, cfg, strings, alaskaSiblings);
    assert(logiUnlocked.tracked.cargoRows[1].hasLocalSource);
    assert(logiUnlocked.tracked.cargoRows[1].sourceZoneId == "US_02_04_FACTORY_LOADING");
    std::cout << "[PASS] Dynamic unlock assertion (Factory Loading unlocked for Consumables)\n";

    // 3. Gateway "Don't Go Empty-Handed" alert assertion on Mountain River approaching Pedro Bay gateway
    GameState gsGw;
    gsGw.valid = true;
    gsGw.levelId = "level_us_02_02_new";
    gsGw.position = {-310.0f, 10.0f, 310.0f};  // near US_02_02_TRANSIT_02 (-333.8, 377.1)
    gsGw.forward = {-0.3f, 0.0f, 0.95f};
    gsGw.speedKmh = 31.0f;
    gsGw.rollDeg = -6.0f;
    gsGw.pitchDeg = -3.0f;
    gsGw.gradePct = -5.2f;
    gsGw.fuelValid = true;
    gsGw.fuelCur = 195.0f;
    gsGw.fuelMax = 300.0f;
    gsGw.fuelRateLpm = 7.1f;
    gsGw.fuelRangeKm = 14.2f;

    std::vector<LevelInfo> mountainSibs = {pedro, northPort, whiteValley};
    MapLogistics logiGw =
        BuildMapLogistics(mountain, gsGw, pedroSave, cfg, strings, mountainSibs);
    assert(logiGw.gatewayAlert.active);
    assert(logiGw.gatewayAlert.destMapId == "level_us_02_04_new");
    bool hasHereConsumables = false;
    for (const auto& gn : logiGw.gatewayAlert.needs) {
        if (gn.cargoId == "CargoCrateLarge" && gn.availableHere) hasHereConsumables = true;
    }
    assert(hasHereConsumables);
    std::cout << "[PASS] Gateway alert assertion (-> " << logiGw.gatewayAlert.destMapName
              << ", needs=" << logiGw.gatewayAlert.needs.size() << ")\n";

    // Verify Infra tags on Pedro Bay quests
    bool sawBridge = false;
    bool sawSupply = false;
    for (const auto& oq : logi1.allOpenQuests) {
        if (oq.questId == "US_02_04_BRIDGE_BUILDING_TSK" && oq.infraTag == "BRIDGE") sawBridge = true;
        if (oq.questId == "US_02_04_MATERIAL_DELIVERYING_TSK" && oq.infraTag == "UNLOCKS SUPPLY")
            sawSupply = true;
    }
    assert(sawBridge && sawSupply);
    std::cout << "[PASS] Infrastructure tags verified (BRIDGE, UNLOCKS SUPPLY, UNLOCKS HUB)\n";

    // 4. P0 #3: Onboard cargo + planned pickup must credit picked-up units before dropoff clamping.
    auto indexLevel = [](LevelInfo& lv) {
        lv.zoneIndex.clear();
        for (size_t i = 0; i < lv.zones.size(); ++i) lv.zoneIndex[lv.zones[i].name] = i;
        lv.questIndex.clear();
        for (size_t i = 0; i < lv.quests.size(); ++i) lv.questIndex[lv.quests[i].id] = i;
    };
    {
        LevelInfo lv;
        lv.loaded = true;
        lv.id = "level_test_carry_pickup";
        lv.mapX = 1000.0f;
        lv.mapZ = 1000.0f;
        Zone wh;
        wh.name = "WH_BEAMS";
        wh.x = 120.0f;
        wh.z = 0.0f;
        wh.typeMask = kZoneBitPickup;
        wh.types = {"pickup"};
        wh.loads.push_back(ZoneCargo{"CargoMetalPlanks", -1});
        Zone dp;
        dp.name = "DROP_BEAMS";
        dp.x = 420.0f;
        dp.z = 0.0f;
        dp.typeMask = kZoneBitDropoff;
        dp.types = {"dropoff"};
        lv.zones = {wh, dp};

        Quest q;
        q.id = "Q_BEAMS";
        q.name = "Six Beams";
        q.kind = "contract";
        QuestStage st;
        st.deliveries.push_back(StageDelivery{lv.id, "DROP_BEAMS", "CargoMetalPlanks", 6});
        q.stages.push_back(st);
        lv.quests.push_back(q);
        indexLevel(lv);

        SaveState sv;
        sv.valid = true;
        sv.tracked = "Q_BEAMS";
        sv.trackedMap = lv.id;
        sv.trackedMaps.insert(lv.id);
        ObjectiveState os;
        os.id = "Q_BEAMS";
        os.cargos.push_back(CargoNeed{lv.id, "DROP_BEAMS", "CargoMetalPlanks", 0, 6, 1});
        sv.active.push_back(os);
        sv.cargoTelemetryValid = true;
        sv.carriedCargos["CargoMetalPlanks"] = CarriedCargo{"CargoMetalPlanks", 2, 0, 2.0f};
        sv.totalCarriedUnits = 2;

        GameState tgs;
        tgs.valid = true;
        tgs.levelId = lv.id;
        tgs.position = {0.0f, 0.0f, 0.0f};
        tgs.forward = {1.0f, 0.0f, 0.0f};
        tgs.speedKmh = 20.0f;

        MapLogistics lcp = BuildMapLogistics(lv, tgs, sv, cfg, strings, {});
        assert(lcp.onboardHold);
        assert(lcp.route.reloadNeeded.empty());
        int pickIdx = -1, dropIdx = -1, pickCnt = 0, dropCnt = 0;
        for (int i = 0; i < static_cast<int>(lcp.route.stops.size()); ++i) {
            const RouteStop& s = lcp.route.stops[static_cast<size_t>(i)];
            if (s.kind == RouteStopKind::Pickup && !s.completed && s.zoneId == "WH_BEAMS") {
                pickIdx = i;
                for (const auto& it : s.items)
                    if (it.cargoId == "CargoMetalPlanks") pickCnt += it.count;
            }
            if (s.kind == RouteStopKind::Dropoff && s.zoneId == "DROP_BEAMS") {
                dropIdx = i;
                for (const auto& it : s.items)
                    if (it.cargoId == "CargoMetalPlanks") dropCnt += it.count;
            }
        }
        assert(pickIdx >= 0 && dropIdx > pickIdx);
        assert(pickCnt == 4 && dropCnt == 6);
        std::cout << "[PASS] Onboard + planned pickup credits dropoff (carry 2 + pickup 4 -> drop 6)\n";

        // 5. P0 #2: Stationary truck at warehouse ignores loose yard stock (>6.5m away) while
        // keeping loose bed-stacked crates (<=6.5m) and moving trailer cargo.
        GameState parked = tgs;
        parked.position = {110.0f, 0.0f, 0.0f};  // 10m from WH_BEAMS
        parked.speedKmh = 0.0f;

        SaveState yardSv = sv;
        yardSv.carriedCargos["CargoMetalPlanks"] = CarriedCargo{"CargoMetalPlanks", 0, 2, 11.5f};
        yardSv.totalCarriedUnits = 2;
        yardSv.totalLooseUnits = 2;
        MapLogistics lYard = BuildMapLogistics(lv, parked, yardSv, cfg, strings, {});
        assert(!lYard.onboardHold && lYard.onboardUnits == 0);

        SaveState bedSv = yardSv;
        bedSv.carriedCargos["CargoMetalPlanks"] = CarriedCargo{"CargoMetalPlanks", 0, 2, 3.0f};
        MapLogistics lBed = BuildMapLogistics(lv, parked, bedSv, cfg, strings, {});
        assert(lBed.onboardHold && lBed.onboardUnits == 2);

        GameState moving = parked;
        moving.speedKmh = 12.0f;
        MapLogistics lMov = BuildMapLogistics(lv, moving, yardSv, cfg, strings, {});
        assert(lMov.onboardHold && lMov.onboardUnits == 2);
        std::cout << "[PASS] Warehouse yard loose stock filtered when parked; bed & moving kept\n";
    }

    // 6. P2 #10: Log cargo (slots == -1) does not consume flatbed slots in LoadPlan.
    {
        LevelInfo lv;
        lv.loaded = true;
        lv.id = "level_test_logs";
        lv.mapX = 1000.0f;
        lv.mapZ = 1000.0f;
        Zone ls;
        ls.name = "LOG_STATION";
        ls.x = 100.0f;
        ls.z = 0.0f;
        ls.typeMask = kZoneBitPickup;
        ls.types = {"pickup"};
        ls.loads.push_back(ZoneCargo{"CargoLogsMedium", -1});
        Zone dp;
        dp.name = "SAWMILL";
        dp.x = 400.0f;
        dp.z = 0.0f;
        dp.typeMask = kZoneBitDropoff;
        dp.types = {"dropoff"};
        lv.zones = {ls, dp};

        Quest q;
        q.id = "Q_LOGS";
        q.name = "Timber Run";
        q.kind = "contract";
        QuestStage st;
        st.deliveries.push_back(StageDelivery{lv.id, "SAWMILL", "CargoLogsMedium", 2});
        q.stages.push_back(st);
        lv.quests.push_back(q);
        indexLevel(lv);

        SaveState sv;
        sv.valid = true;
        sv.tracked = "Q_LOGS";
        sv.trackedMap = lv.id;
        sv.trackedMaps.insert(lv.id);
        ObjectiveState os;
        os.id = "Q_LOGS";
        os.cargos.push_back(CargoNeed{lv.id, "SAWMILL", "CargoLogsMedium", 0, 2, 1});
        sv.active.push_back(os);

        GameState tgs;
        tgs.valid = true;
        tgs.levelId = lv.id;
        tgs.position = {0.0f, 0.0f, 0.0f};
        tgs.forward = {1.0f, 0.0f, 0.0f};

        RoutePlannerState pl;
        pl.slotBudget = 2;
        pl.allowOverpack = false;
        MapLogistics lLog = BuildMapLogistics(lv, tgs, sv, cfg, strings, {}, &pl);
        assert(lLog.loadPlan.valid);
        assert(lLog.loadPlan.hasLogs);
        assert(lLog.loadPlan.slots == 0 && lLog.loadPlan.requiredSlots == 0);
        assert(!lLog.loadPlan.overCapacity);
        assert(lLog.loadPlan.units == 2 && lLog.loadPlan.items.size() == 1);
        assert(lLog.loadPlan.items[0].slotsPerUnit < 0);
        std::cout << "[PASS] Log cargo in LoadPlan tracked separately from flatbed slot budget\n";
    }

    // 7. P0 #4: Locked plan suppresses spatial recomputes in AsyncLogisticsQueue.
    {
        AsyncLogisticsQueue aq;
        auto lvPtr = std::make_shared<const LevelInfo>(pedro);
        auto sibPtr = std::make_shared<const std::vector<LevelInfo>>(alaskaSiblings);
        SaveState svCopy = pedroSave;
        svCopy.revision = 100;
        auto svPtr = std::make_shared<const SaveState>(svCopy);

        AsyncLogisticsRequest req;
        req.level = lvPtr;
        req.siblings = sibPtr;
        req.save = svPtr;
        req.gs = gs;
        req.cfg = cfg;
        req.strings = &strings;
        req.hasPlanner = true;
        req.planner.locked = true;
        req.planner.revision = 1;

        assert(aq.Submit(req));
        for (int i = 1; i <= 5; ++i) {
            req.gs.position.x = gs.position.x + static_cast<float>(i * 30);
            assert(!aq.Submit(req));
        }
        const auto stLocked = aq.GetStats();
        assert(stLocked.submitted == 1 && stLocked.skippedClean == 5);

        req.planner.locked = false;
        assert(aq.Submit(req));
        assert(aq.GetStats().submitted == 2);
        aq.Stop();
        std::cout << "[PASS] Locked plan suppresses spatial AsyncLogisticsQueue recomputes\n";
    }

    // 8. P1 #5: K > 30 stops still enforce every Pickup -> Dropoff precedence constraint.
    {
        LevelInfo lv;
        lv.loaded = true;
        lv.id = "level_test_many_stops";
        lv.mapX = 4000.0f;
        lv.mapZ = 4000.0f;
        Quest q;
        q.id = "Q_MANY";
        q.name = "Big Haul";
        q.kind = "contract";
        QuestStage st;
        ObjectiveState os;
        os.id = "Q_MANY";
        constexpr int kPairs = 18;  // 36 pending stops > 30 bitmask limit
        for (int i = 0; i < kPairs; ++i) {
            const std::string cid = "CargoSynth_" + std::to_string(i);
            Zone wh;
            wh.name = "WH_" + std::to_string(i);
            wh.x = 1200.0f + static_cast<float>(i * 25);
            wh.z = static_cast<float>((i % 3) * 20);
            wh.typeMask = kZoneBitPickup;
            wh.types = {"pickup"};
            wh.loads.push_back(ZoneCargo{cid, -1});
            Zone dp;
            dp.name = "DROP_" + std::to_string(i);
            dp.x = 40.0f + static_cast<float>(i * 15);  // much closer to player than WH
            dp.z = static_cast<float>((i % 3) * 15);
            dp.typeMask = kZoneBitDropoff;
            dp.types = {"dropoff"};
            lv.zones.push_back(wh);
            lv.zones.push_back(dp);
            st.deliveries.push_back(StageDelivery{lv.id, dp.name, cid, 1});
            os.cargos.push_back(CargoNeed{lv.id, dp.name, cid, 0, 1, i + 1});
        }
        q.stages.push_back(st);
        lv.quests.push_back(q);
        indexLevel(lv);

        SaveState sv;
        sv.valid = true;
        sv.tracked = "Q_MANY";
        sv.trackedMap = lv.id;
        sv.trackedMaps.insert(lv.id);
        sv.active.push_back(os);

        GameState tgs;
        tgs.valid = true;
        tgs.levelId = lv.id;
        tgs.position = {0.0f, 0.0f, 0.0f};
        tgs.forward = {1.0f, 0.0f, 0.0f};

        MapLogistics lMany = BuildMapLogistics(lv, tgs, sv, cfg, strings, {});
        assert(static_cast<int>(lMany.route.stops.size()) == kPairs * 2);
        std::unordered_map<std::string, int> pickPos, dropPos;
        for (int i = 0; i < static_cast<int>(lMany.route.stops.size()); ++i) {
            const RouteStop& rs = lMany.route.stops[static_cast<size_t>(i)];
            for (const auto& it : rs.items) {
                if (rs.kind == RouteStopKind::Pickup) pickPos[it.cargoId] = i;
                if (rs.kind == RouteStopKind::Dropoff) dropPos[it.cargoId] = i;
            }
        }
        assert(static_cast<int>(pickPos.size()) == kPairs &&
               static_cast<int>(dropPos.size()) == kPairs);
        for (int i = 0; i < kPairs; ++i) {
            const std::string cid = "CargoSynth_" + std::to_string(i);
            assert(pickPos[cid] < dropPos[cid]);
        }
        std::cout << "[PASS] K=36 greedy TSP preserves all pickup-before-dropoff precedences\n";
    }

    // 9. P2 #11 & #12: Remote source selection is deterministic regardless of sibling order and
    // regional memo invalidates safely across distinct sibling vectors sharing save.revision.
    {
        LevelInfo cur;
        cur.loaded = true;
        cur.id = "level_cur";
        cur.mapX = 1000.0f;
        cur.mapZ = 1000.0f;
        Zone dp;
        dp.name = "DROP_REMOTE";
        dp.x = 200.0f;
        dp.z = 0.0f;
        dp.typeMask = kZoneBitDropoff;
        dp.types = {"dropoff"};
        cur.zones = {dp};
        Quest q;
        q.id = "Q_REM";
        q.name = "Remote Haul";
        q.kind = "contract";
        QuestStage st;
        st.deliveries.push_back(StageDelivery{cur.id, "DROP_REMOTE", "CargoWoodenPlanks", 1});
        q.stages.push_back(st);
        cur.quests = {q};
        indexLevel(cur);

        auto makeSib = [&](const std::string& id) {
            LevelInfo s;
            s.loaded = true;
            s.id = id;
            Zone z;
            z.name = "WH_" + id;
            z.typeMask = kZoneBitPickup;
            z.types = {"pickup"};
            z.loads.push_back(ZoneCargo{"CargoWoodenPlanks", -1});
            s.zones = {z};
            indexLevel(s);
            return s;
        };
        std::vector<LevelInfo> sibBA = {makeSib("level_sib_b"), makeSib("level_sib_a")};
        std::vector<LevelInfo> sibAB = {makeSib("level_sib_a"), makeSib("level_sib_b")};

        SaveState sv;
        sv.valid = true;
        sv.revision = 42;
        sv.tracked = "Q_REM";
        sv.trackedMap = cur.id;
        sv.trackedMaps.insert(cur.id);
        ObjectiveState os;
        os.id = "Q_REM";
        os.cargos.push_back(CargoNeed{cur.id, "DROP_REMOTE", "CargoWoodenPlanks", 0, 1, 1});
        sv.active = {os};

        GameState tgs;
        tgs.valid = true;
        tgs.levelId = cur.id;
        tgs.position = {0.0f, 0.0f, 0.0f};
        tgs.forward = {1.0f, 0.0f, 0.0f};

        MapLogistics r1 = BuildMapLogistics(cur, tgs, sv, cfg, strings, sibBA);
        MapLogistics r2 = BuildMapLogistics(cur, tgs, sv, cfg, strings, sibAB);
        assert(!r1.tracked.cargoRows.empty() && !r2.tracked.cargoRows.empty());
        assert(!r1.tracked.cargoRows[0].remoteMapName.empty());
        assert(r1.tracked.cargoRows[0].remoteMapName == r2.tracked.cargoRows[0].remoteMapName);
        assert(r1.tracked.cargoRows[0].remoteMapName == strings.LevelName("level_sib_a"));
        std::cout << "[PASS] Deterministic remote source & safe regional memo invalidation\n";
    }

    // 7. Regression tests for Smart HUD v2 & logistics bug fixes:
    // 7a. Partial-carry pickup must NOT auto-complete until full requirement is carried,
    //     and remains LOADED monotonically after downstream dropoff clears truck bed.
    {
        LevelInfo lv;
        lv.id = "level_partial";
        lv.loaded = true;
        lv.mapX = 1000.0f;
        lv.mapZ = 1000.0f;
        Zone wh;
        wh.name = "Z_WH";
        wh.x = 200.0f;
        wh.z = 0.0f;
        wh.typeMask = kZoneBitPickup;
        wh.types = {"pickup"};
        wh.loads.push_back(ZoneCargo{"CargoBricks", -1});
        Zone dp;
        dp.name = "Z_DP";
        dp.x = 500.0f;
        dp.z = 0.0f;
        dp.typeMask = kZoneBitDropoff;
        dp.types = {"dropoff"};
        lv.zones = {wh, dp};
        Quest q;
        q.id = "Q_PARTIAL";
        q.name = "Partial Carry Test";
        q.kind = "task";
        QuestStage st;
        st.zones = {"Z_DP"};
        st.deliveries.push_back(StageDelivery{lv.id, "Z_DP", "CargoBricks", 6});
        q.stages.push_back(st);
        lv.quests.push_back(q);
        indexLevel(lv);

        SaveState sv;
        sv.valid = true;
        sv.tracked = "Q_PARTIAL";
        sv.trackedMap = lv.id;
        sv.trackedMaps.insert(lv.id);
        ObjectiveState os;
        os.id = "Q_PARTIAL";
        os.cargos.push_back(CargoNeed{lv.id, "Z_DP", "CargoBricks", 0, 6, 1});
        sv.active.push_back(os);
        sv.cargoTelemetryValid = true;
        sv.carriedCargos["CargoBricks"] = CarriedCargo{"CargoBricks", 4, 0, 1.0f};
        sv.totalCarriedUnits = 4;

        GameState pGs;
        pGs.valid = true;
        pGs.levelId = lv.id;
        pGs.position = {0.0f, 0.0f, 0.0f};
        pGs.forward = {1.0f, 0.0f, 0.0f};
        pGs.speedKmh = 20.0f;

        const MapLogistics partialLogi = BuildMapLogistics(lv, pGs, sv, cfg, strings, {});
        assert(partialLogi.route.active && partialLogi.route.stops.size() >= 2);
        assert(partialLogi.route.stops[0].kind == RouteStopKind::Pickup);
        assert(!partialLogi.route.stops[0].completed);
        assert(partialLogi.route.stops[0].items[0].baselineCarried == 4);
        assert(partialLogi.route.stops[0].items[0].count == 2);

        const LockedPlan lp = CaptureLockedPlan(partialLogi, lv.id);
        MapLogistics l4 = partialLogi;
        ApplyLockedPlan(l4, lp, sv, nullptr, &lv, &strings);
        assert(!l4.route.stops[0].completed);  // still carrying 4/6 -> must NOT auto-complete!

        SaveState sv6 = sv;
        sv6.carriedCargos["CargoBricks"].packedCount = 6;
        sv6.totalCarriedUnits = 6;
        MapLogistics l6 = l4;
        ApplyLockedPlan(l6, lp, sv6, nullptr, &lv, &strings);
        assert(l6.route.stops[0].completed);
        assert(l6.route.stops[0].headline.rfind("LOADED @ ", 0) == 0);

        SaveState svDelivered = sv6;
        svDelivered.carriedCargos.clear();
        svDelivered.totalCarriedUnits = 0;
        svDelivered.active[0].cargos[0].cur = 6;
        svDelivered.finished.insert("Q_PARTIAL");
        MapLogistics lDone = l6;
        ApplyLockedPlan(lDone, lp, svDelivered, nullptr, &lv, &strings);
        assert(lDone.route.stops[0].completed);  // stays monotonically completed after delivery!
        assert(lDone.route.stops[1].completed);
        std::cout << "[PASS] Partial-carry pickup & monotonic locked stop completion\n";
    }

    // 7b. Mixed cargo + trailer stage, hitched trailer skips pickup, cross-map return gateway
    {
        LevelInfo home, sib;
        home.id = "level_home";
        home.loaded = true;
        home.mapX = 1000.0f;
        home.mapZ = 1000.0f;
        Zone wh{"Z_WH", "wh", "WH", 100.0f, 0.0f, 10.0f, 10.0f, 1, kZoneBitPickup, {"pickup"}, {}, "", "", "", "", {ZoneCargo{"CargoBricks", -1}}, {}};
        Zone dp{"Z_DP", "dp", "DP", 400.0f, 0.0f, 10.0f, 10.0f, 1, kZoneBitDropoff, {"dropoff"}, {}, "", "", "", "", {}, {}};
        Zone gwHome{"GW_TO_SIB", "gw", "To Sib", -200.0f, 0.0f, 10.0f, 10.0f, 1, kZoneBitGateway, {"gateway"}, {}, "", "", "level_sib", "GW_TO_HOME", {}, {}};
        home.zones = {wh, dp, gwHome};

        sib.id = "level_sib";
        sib.loaded = true;
        sib.mapX = 1000.0f;
        sib.mapZ = 1000.0f;
        Zone gwSib{"GW_TO_HOME", "gw", "To Home", 200.0f, 0.0f, 10.0f, 10.0f, 1, kZoneBitGateway, {"gateway"}, {}, "", "", "level_home", "GW_TO_SIB", {}, {}};
        sib.zones = {gwSib};

        Quest q;
        q.id = "Q_MIXED";
        q.name = "Mixed Stage";
        q.kind = "contract";
        QuestStage st;
        st.zones = {"Z_DP"};
        st.deliveries.push_back(StageDelivery{home.id, "Z_DP", "CargoBricks", 1});
        st.trucks.push_back(StageTruck{home.id, "Z_DP", "SERV_OIL_TRL"});
        q.stages.push_back(st);
        home.quests = {q};
        sib.quests = {q};
        indexLevel(home);
        indexLevel(sib);

        std::vector<WorldVehicleEntry> regionVehs = {
            WorldVehicleEntry{"trailer_oil_maint", "Service Oil Trailer", "trailer", "SERV_OIL_TRL", home.id, -50.0f, 80.0f, 0.0f, 0.0f},
        };
        SaveState sv;
        sv.valid = true;
        sv.tracked = "Q_MIXED";
        sv.trackedMap = home.id;
        sv.trackedMaps.insert(home.id);
        ObjectiveState os;
        os.id = "Q_MIXED";
        os.map = home.id;
        os.cargos.push_back(CargoNeed{home.id, "Z_DP", "CargoBricks", 0, 1, 1});
        os.trucks.push_back(TruckNeed{home.id, "Z_DP", "SERV_OIL_TRL", false});
        sv.active = {os};

        GameState tGs;
        tGs.valid = true;
        tGs.levelId = home.id;
        tGs.position = {0.0f, 0.0f, 0.0f};
        tGs.forward = {1.0f, 0.0f, 0.0f};

        const MapLogistics mixedLogi =
            BuildMapLogistics(home, tGs, sv, cfg, strings, {home, sib}, nullptr, &regionVehs, &regionVehs);
        bool hasCargoPk = false, hasVehPk = false;
        for (const RouteStop& s : mixedLogi.route.stops) {
            if (s.kind == RouteStopKind::Pickup && s.zoneId == "Z_WH") hasCargoPk = true;
            if (s.kind == RouteStopKind::Pickup && s.zoneId == "__veh_SERV_OIL_TRL") hasVehPk = true;
        }
        assert(hasCargoPk && hasVehPk);  // mixed stage emits BOTH cargo + trailer pickup!

        SaveState hitchedSv = sv;
        hitchedSv.attachedTrailerName = "trailer_oil_maint";
        const MapLogistics hitchedLogi =
            BuildMapLogistics(home, tGs, hitchedSv, cfg, strings, {home, sib}, nullptr, &regionVehs, &regionVehs);
        for (const RouteStop& s : hitchedLogi.route.stops) {
            assert(!(s.kind == RouteStopKind::Pickup && s.zoneId == "__veh_SERV_OIL_TRL" && !s.completed));
        }

        // Cross-map: trailer lives on sibling map, player is on sibling map -> routes to trailer then return gateway!
        std::vector<WorldVehicleEntry> sibVehs = {
            WorldVehicleEntry{"trailer_oil_maint", "Service Oil Trailer", "trailer", "SERV_OIL_TRL", sib.id, -50.0f, 80.0f, 0.0f, 0.0f},
        };
        GameState sibGs = tGs;
        sibGs.levelId = sib.id;
        const MapLogistics crossLogi =
            BuildMapLogistics(sib, sibGs, sv, cfg, strings, {home, sib}, nullptr, &sibVehs, &sibVehs);
        assert(crossLogi.route.active && crossLogi.route.stops.size() >= 2);
        assert(crossLogi.route.stops[0].zoneId == "__veh_SERV_OIL_TRL");
        assert(crossLogi.route.stops[1].zoneId == "GW_TO_HOME");
        std::cout << "[PASS] Mixed cargo+trailer stage, hitched trailer skip, & cross-map return gateway\n";
    }

    // 7c. Lock mismatch, trailer detach shrink warning, delivery-only QuickWins, off-route spatial refresh
    {
        LockedPlan lp;
        lp.valid = true;
        lp.levelId = pedro.id;
        lp.trackedQuestId = "Q_ORIG";
        lp.trackedTitle = "Original Contract";
        lp.lockCapacitySlots = 6;
        lp.lockTrailerAttached = true;
        lp.tracked.hasTracked = true;
        lp.tracked.questId = "Q_ORIG";
        lp.tracked.title = "Original Contract";
        TrackedCargoRow cr;
        cr.cargoId = "CargoBricks";
        cr.cargoName = "Bricks";
        cr.cur = 0;
        cr.aim = 4;
        cr.slots = 1;
        lp.tracked.cargoRows.push_back(cr);
        RouteStop dp;
        dp.kind = RouteStopKind::Dropoff;
        dp.zoneId = "Z_DROP";
        dp.zoneName = "Factory";
        dp.x = 300.0f;
        dp.z = 0.0f;
        dp.legPoints = {{0.0f, 0.0f}, {300.0f, 0.0f}};
        dp.items.push_back(RouteStopItem{"CargoBricks", "Bricks", 4, 0, 4, false, "Q_ORIG", "Original Contract", true, ""});
        lp.route.active = true;
        lp.route.stops.push_back(dp);

        SaveState detachSv;
        detachSv.valid = true;
        detachSv.tracked = "Q_OTHER";
        detachSv.cargoCapacityValid = true;
        detachSv.truckCargoCapacity = 2;
        detachSv.trailerCargoCapacity = 0;
        detachSv.trailerAttached = false;

        MapLogistics lDet;
        ApplyLockedPlan(lDet, lp, detachSv, nullptr, &pedro, &strings);
        assert(lDet.tracked.lockedContractMismatch);
        assert(lDet.route.capacityShrankWhileLocked);
        assert(!lDet.route.capacityNotice.empty());

        GameState offGs;
        offGs.valid = true;
        offGs.position = {100.0f, 0.0f, 150.0f};  // 150m perpendicular off the road polyline
        offGs.forward = {1.0f, 0.0f, 0.0f};
        RefreshLogisticsSpatial(lDet, offGs, cfg);
        assert(lDet.route.isOffRoute);
        assert(std::fabs(lDet.route.offRouteMeters - 150.0f) < 1.0f);
        assert(std::fabs(lDet.route.backToRouteX - 100.0f) < 1.0f);
        assert(std::fabs(lDet.route.backToRouteZ - 0.0f) < 1.0f);
        std::cout << "[PASS] Lock contract mismatch, trailer detach warning, & off-route proximity\n";
    }

    // 7d. ObservePackedCargo (last-unit pendingDrop, dGain, base==0 unpack) & stationary HeldCargoTracker
    {
        PackedCargoTracker pt;
        auto t0 = std::chrono::steady_clock::now();
        ObservePackedCargo(pt, "lvl", {}, {}, nullptr, t0);  // base == 0 for Bricks
        ObservePackedCargo(pt, "lvl", {{"CargoBricks", 1}}, {}, nullptr, t0 + std::chrono::seconds(1));
        ObservePackedCargo(pt, "lvl", {}, {}, nullptr, t0 + std::chrono::seconds(2));
        // Confirm after kPackedDropConfirmSeconds + 0.2s even though world & tracker.world are both 0!
        ObservePackedCargo(pt, "lvl", {}, {}, nullptr, t0 + std::chrono::seconds(5));
        assert(pt.onTruck.count("CargoBricks") && pt.onTruck["CargoBricks"] == 1);
        // Unpack when base == 0 must clear onTruck back to 0:
        ObservePackedCargo(pt, "lvl", {{"CargoBricks", 1}}, {}, nullptr, t0 + std::chrono::seconds(6));
        assert(pt.onTruck.count("CargoBricks") == 0);

        HeldCargoTracker ht;
        ht.Update({{"CargoBeams", 2}}, {}, {}, 0.0f, 1.0);
        std::string hDet;
        ht.Update({{"CargoBeams", 1}}, {}, {}, 0.0f, 2.0, &hDet);  // stationary despawn: ignored
        assert(!ht.Held().count("CargoBeams") || ht.Held().at("CargoBeams") == 0);
        ht.Update({{"CargoBeams", 2}}, {}, {}, 0.0f, 3.0);
        ht.Update({{"CargoBeams", 1}}, {}, {}, 12.0f, 4.0, &hDet);  // moving lift: inferred hold
        assert(ht.Held().count("CargoBeams") && ht.Held().at("CargoBeams") == 1);
        std::cout << "[PASS] PackedCargoTracker (pendingDrop + base=0 unpack) & HeldCargoTracker\n";
    }

    // 7e. Smithville Dam Lost Bags (spawn-on-accept), multi-pallet splitting, case-insensitive
    //     quest names (The Essentials / Materials Order / Fuel Order), & 5-slot semi-trailer.
    {
        assert(strings.QuestName("US_01_02_FARM_ORDER_OBJ", "") == "The Essentials");
        assert(strings.QuestName("US_01_02_MATERIALS_ORDER_OBJ", "") == "Materials Order");
        assert(strings.QuestName("US_01_02_FUEL_ORDER_OBJ", "") == "Fuel Order");

        LevelInfo smith;
        assert(LoadLevelInfo(dataDir, "level_us_01_02", smith, nullptr));
        const Quest* lostBagsQ = smith.FindQuest("US_01_02_LOST_BAGS_TSK");
        assert(lostBagsQ != nullptr && !lostBagsQ->stages.empty());
        assert(lostBagsQ->stages[0].spawns.size() == 4);

        // Live 5-slot semi-trailer (attached trailer shares pool -> trlCap=0, cargoTelemetryRead=true)
        SaveState smSave;
        smSave.valid = true;
        smSave.lastLevel = smith.id;
        smSave.tracked = "US_01_02_FARM_ORDER_OBJ";
        smSave.trackedMap = smith.id;
        smSave.trackedMaps.insert(smith.id);
        ObjectiveState farmObj;
        farmObj.id = "US_01_02_FARM_ORDER_OBJ";
        farmObj.map = smith.id;
        farmObj.cargos.push_back(CargoNeed{smith.id, "US_01_02_FARM", "CargoWoodenPlanks", 0, 2, 1});
        smSave.active.push_back(farmObj);
        smSave.cargoTelemetryRead = true;
        smSave.cargoTelemetryValid = true;
        smSave.cargoCapacityValid = true;
        smSave.truckCargoCapacity = 5;
        smSave.trailerCargoCapacity = 0;
        smSave.trailerAttached = true;

        GameState smGs;
        smGs.valid = true;
        smGs.levelId = smith.id;
        smGs.position = {790.0f, 50.0f, -410.0f};  // right next to Lost Bags giver & spots
        smGs.forward = {0.0f, 0.0f, 1.0f};

        RoutePlannerState autoPlanner;
        const MapLogistics initLogi =
            BuildMapLogistics(smith, smGs, smSave, cfg, strings, {}, &autoPlanner);
        assert(initLogi.tracked.capacityKnown);
        assert(initLogi.tracked.capacitySlots == 5);
        assert(initLogi.route.slotBudget == 5);

        std::string lostBagsKey;
        for (const TripSuggestion& qw : initLogi.quickWins) {
            if (qw.questId == "US_01_02_LOST_BAGS_TSK") {
                lostBagsKey = qw.key;
                assert(qw.pickupSpawnsOnAccept);
                assert(qw.extraPickupSpots.size() == 3);
                break;
            }
        }
        assert(!lostBagsKey.empty());

        autoPlanner.selectedKeys.insert(lostBagsKey);
        const MapLogistics bundledLogi =
            BuildMapLogistics(smith, smGs, smSave, cfg, strings, {}, &autoPlanner);
        int acceptIdx = -1;
        int cementPickups = 0;
        int timDropoffs = 0;
        for (size_t i = 0; i < bundledLogi.route.stops.size(); ++i) {
            const RouteStop& st = bundledLogi.route.stops[i];
            if (st.kind == RouteStopKind::Accept && st.zoneId == "US_01_02_LOST_BAGS_TSK") {
                acceptIdx = static_cast<int>(i);
            } else if (st.kind == RouteStopKind::Pickup &&
                       st.zoneId.rfind("US_01_02_DROPPED_BUG_", 0) == 0) {
                ++cementPickups;
                assert(acceptIdx >= 0 && static_cast<int>(i) > acceptIdx);
                assert(!st.items.empty() && st.items[0].count == 1);
                assert(st.detail == "Cement x1 [1s]");
            } else if (st.kind == RouteStopKind::Dropoff && st.zoneId == "US_01_02_TIM_HOUSE") {
                ++timDropoffs;
                assert(!st.items.empty() && st.items[0].count == 4);
                assert(st.detail.find("Cement x4 [4s]") != std::string::npos);
            }
        }
        assert(acceptIdx >= 0 && cementPickups == 4 && timDropoffs == 1);

        // Accepted & tracked Lost Bags resolves the 4 spawned Cement spots cleanly
        SaveState trackedLost = smSave;
        trackedLost.tracked = "US_01_02_LOST_BAGS_TSK";
        ObjectiveState lbObj;
        lbObj.id = "US_01_02_LOST_BAGS_TSK";
        lbObj.map = smith.id;
        lbObj.zones = {"US_01_02_TIM_HOUSE"};
        lbObj.cargos.push_back(CargoNeed{smith.id, "US_01_02_TIM_HOUSE", "CargoBags", 0, 4, 1});
        trackedLost.active = {lbObj};
        const MapLogistics trackedLostLogi =
            BuildMapLogistics(smith, smGs, trackedLost, cfg, strings, {});
        assert(trackedLostLogi.tracked.cargoRows.size() == 1);
        assert(trackedLostLogi.tracked.cargoRows[0].hasLocalSource);
        int trCementPickups = 0;
        for (const RouteStop& st : trackedLostLogi.route.stops) {
            if (st.kind == RouteStopKind::Pickup &&
                st.zoneId.rfind("US_01_02_DROPPED_BUG_", 0) == 0) {
                ++trCementPickups;
                assert(!st.items.empty() && st.items[0].count == 1);
            }
        }
        assert(trCementPickups == 4);
        std::cout << "[PASS] Lost Bags spawn-on-accept routing, 4x1 Cement splits, localized names, & 5s rig\n";
    }

    // 7f. F12 Cargo Manifest regional totals, otherMapsSummary, best bulk source, & spawn/unlock sources
    {
        LevelInfo blackRiver, smith, islandLake, drummond;
        assert(LoadLevelInfo(dataDir, "level_us_01_01", blackRiver, nullptr));
        assert(LoadLevelInfo(dataDir, "level_us_01_02", smith, nullptr));
        assert(LoadLevelInfo(dataDir, "level_us_01_03", islandLake, nullptr));
        assert(LoadLevelInfo(dataDir, "level_us_01_04_new", drummond, nullptr));

        SaveState miSave;
        miSave.valid = true;
        miSave.lastLevel = smith.id;
        miSave.tracked = "US_01_02_FARM_ORDER_OBJ";
        miSave.trackedMap = smith.id;
        miSave.trackedMaps.insert(smith.id);

        GameState miGs;
        miGs.valid = true;
        miGs.levelId = smith.id;
        miGs.position = {330.0f, 50.0f, 350.0f};
        miGs.forward = {1.0f, 0.0f, 0.0f};

        const MapLogistics miLogi = BuildMapLogistics(
            smith, miGs, miSave, cfg, strings, {blackRiver, islandLake, drummond});
        auto findRow = [&](const std::string& cid) -> const CargoDemandRow* {
            for (const CargoDemandRow& r : miLogi.cargoDemand) {
                if (r.cargoId == cid) return &r;
            }
            return nullptr;
        };
        const CargoDemandRow* rOil = findRow("CargoBarrelsOil");
        assert(rOil != nullptr);
        assert(rOil->localSpawnUnits >= 4 && !rOil->localSpawnSummary.empty());

        const CargoDemandRow* rBags = findRow("CargoBags");
        assert(rBags != nullptr);
        assert(rBags->localSpawnUnits == 4 && !rBags->localSpawnSummary.empty());
        assert(rBags->unlockQuestTitle == "Out With The Old");
        assert(!rBags->unlockZoneName.empty());

        const CargoDemandRow* rLarge = findRow("CargoContainerLarge");
        assert(rLarge != nullptr);
        assert(rLarge->unlockQuestTitle == "Out With The Old");
        assert(rLarge->unlockZoneName.find("Drummond Island") != std::string::npos);

        const CargoDemandRow* rPlanks = findRow("CargoWoodenPlanks");
        assert(rPlanks != nullptr);
        assert(rPlanks->hasLocalSource && rPlanks->sourceStock < 0);
        assert(rPlanks->regionFutureNeeded > 0 && !rPlanks->otherMapsSummary.empty());
        std::cout << "[PASS] Manifest regional breakdown (here/other/total), Best Bulk [UNLIM], & spawn/unlock sources\n";
    }

    // Initialize ImGui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
    io.DeltaTime = 1.0f / 60.0f;
    UiFonts fonts;
    std::string medFontPath;
    std::string boldFontPath;
    const char* homeEnv = std::getenv("HOME");
    const std::string steamBin =
        homeEnv ? (std::string(homeEnv) + "/.steam/steam/steamapps/common/SnowRunner/Sources/Bin")
                : std::string{};
    const std::pair<std::string, std::string> fontCandidates[] = {
        {"/tmp/sr/fonts/TTLakesCompressed-Medium.ttf",
         "/tmp/sr/fonts/TTLakesCompressed-DemiBold.ttf"},
        {steamBin.empty() ? std::string{} : (steamBin + "/TTLakesCompressed-Medium.ttf"),
         steamBin.empty() ? std::string{} : (steamBin + "/TTLakesCompressed-DemiBold.ttf")},
        {"/usr/share/fonts/TTF/DejaVuSansCondensed.ttf",
         "/usr/share/fonts/TTF/DejaVuSansCondensed-Bold.ttf"},
    };
    for (const auto& [m, b] : fontCandidates) {
        if (!m.empty() && !b.empty() && fs::exists(m) && fs::exists(b)) {
            medFontPath = m;
            boldFontPath = b;
            break;
        }
    }
    if (!medFontPath.empty() && !boldFontPath.empty()) {
        fonts.regular = io.Fonts->AddFontFromFileTTF(medFontPath.c_str(), 22.0f);
        fonts.small = io.Fonts->AddFontFromFileTTF(medFontPath.c_str(), 19.0f);
        fonts.bold = io.Fonts->AddFontFromFileTTF(boldFontPath.c_str(), 26.0f);
    } else {
        ImFont* def = io.Fonts->AddFontDefault();
        fonts.regular = def;
        fonts.small = def;
        fonts.bold = def;
    }
    assert(fonts.regular && fonts.small && fonts.bold);

    unsigned char* atlasPx = nullptr;
    int atlasW = 0, atlasH = 0;
    io.Fonts->GetTexDataAsRGBA32(&atlasPx, &atlasW, &atlasH);
    ImageRGBA fontTex{atlasW, atlasH,
                       std::vector<uint8_t>(atlasPx, atlasPx + static_cast<size_t>(atlasW) * atlasH * 4)};
    constexpr ImTextureID kFontTexId = 1;
    constexpr ImTextureID kMapTexId = 2;
    constexpr ImTextureID kAtlasTexId = 3;
    io.Fonts->SetTexID(kFontTexId);
    ApplyUiTheme();

    ImageRGBA hudAtlasImg;
    {
        int aw = 0, ah = 0, ach = 0;
        const fs::path atlasPath = dataDir / "hud_atlas.png";
        unsigned char* apx = stbi_load(atlasPath.c_str(), &aw, &ah, &ach, 4);
        assert(apx && aw == 1024 && ah == 1024);
        hudAtlasImg.w = aw;
        hudAtlasImg.h = ah;
        hudAtlasImg.pixels.assign(apx, apx + static_cast<size_t>(aw) * ah * 4);
        stbi_image_free(apx);
    }

    const ImageRGBA snowBg = MakeSnowBackdrop("/tmp/sr/frames2/full_12.png");
    const ImageRGBA nightBg = MakeNightBackdrop();

    // Verifies the minimap disc's projection without pinning the runtime zoom: every map-textured
    // vertex must share one affine screen->UV transform (fit residual ~0), that transform must put
    // the player at the layout centre (bezel pads included), rotate like the camera, and scale to a
    // zoom the runtime may legally pick (adaptive band in Cruising, exact in Regional/Full-Map).
    auto verifyMapUVs = [&](ImDrawData* dd, const LevelInfo& lv, const GameState& sceneGs,
                            const Config& sceneCfg) {
        const int zoomStep = std::clamp(sceneCfg.minimapZoomStep, 0, 2);
        const bool isRegional = (zoomStep == 1);
        const bool isFullMap = (zoomStep == 2);
        const bool useCircle = isFullMap ? false : sceneCfg.circularMinimap;
        const bool effRotate = isFullMap ? false : sceneCfg.rotateWithPlayer;
        const float baseSize = static_cast<float>(sceneCfg.minimapSize);
        const float size = isFullMap ? std::clamp(baseSize * 1.44f, 420.0f, 520.0f)
                                     : (isRegional ? std::min(baseSize * 1.10f, 380.0f)
                                                   : baseSize);
        const float half = size * 0.5f;
        const bool onLeft = sceneCfg.minimapCorner == 1 || sceneCfg.minimapCorner == 3;
        const bool onBottom = sceneCfg.minimapCorner >= 2;
        const float uiScaleY = io.DisplaySize.y > 100.0f ? (io.DisplaySize.y / 1080.0f) : 1.0f;
        const float topMargin = std::max(sceneCfg.minimapMargin, sceneCfg.topClearance * uiScaleY);
        const float bottomMargin =
            std::max(sceneCfg.minimapMargin, sceneCfg.bottomClearance * uiScaleY);
        const float rawCy = onBottom ? (io.DisplaySize.y - half - bottomMargin)
                                     : (half + topMargin);
        const float minCy = half + topMargin + (onBottom ? 62.0f : 0.0f);
        const float maxCy = std::max(minCy, io.DisplaySize.y - half - 22.0f);
        const float leftBezelPad = (useCircle && sceneCfg.showInstruments)
                                       ? std::max(sceneCfg.minimapMargin, 96.0f * uiScaleY)
                                       : sceneCfg.minimapMargin;
        const float rightBezelPad = (useCircle && sceneCfg.showInstruments)
                                        ? std::max(sceneCfg.minimapMargin, 44.0f * uiScaleY)
                                        : sceneCfg.minimapMargin;
        const ImVec2 expCenter(onLeft ? leftBezelPad + half
                                      : io.DisplaySize.x - half - rightBezelPad,
                               std::clamp(rawCy, minCy, maxCy));

        std::vector<ImVec2> vpos, vuv;
        for (int n = 0; n < dd->CmdListsCount; ++n) {
            const ImDrawList* cmdList = dd->CmdLists[n];
            for (const ImDrawCmd& cmd : cmdList->CmdBuffer) {
                if (cmd.GetTexID() != kMapTexId) continue;
                for (unsigned int k = 0; k < cmd.ElemCount; ++k) {
                    const ImDrawIdx idx = cmdList->IdxBuffer[cmd.IdxOffset + k];
                    const ImDrawVert& vtx = cmdList->VtxBuffer[cmd.VtxOffset + idx];
                    vpos.push_back(vtx.pos);
                    vuv.push_back(vtx.uv);
                }
            }
        }
        assert(vpos.size() >= 12);

        // Least-squares fit uv = A * pos + b over every disc vertex.
        double sxx = 0, sxy = 0, sx = 0, syy = 0, sy = 0;
        double sxu = 0, syu = 0, su = 0, sxv = 0, syv = 0, sv = 0;
        for (size_t i = 0; i < vpos.size(); ++i) {
            const double x = vpos[i].x, y = vpos[i].y, u = vuv[i].x, v = vuv[i].y;
            sxx += x * x;
            sxy += x * y;
            sx += x;
            syy += y * y;
            sy += y;
            sxu += x * u;
            syu += y * u;
            su += u;
            sxv += x * v;
            syv += y * v;
            sv += v;
        }
        const double cnt = static_cast<double>(vpos.size());
        const double m[3][3] = {{sxx, sxy, sx}, {sxy, syy, sy}, {sx, sy, cnt}};
        auto det3 = [](const double a[3][3]) {
            return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                   a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                   a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
        };
        const double detM = det3(m);
        assert(std::fabs(detM) > 1e-6);
        auto solve3 = [&](double r0, double r1, double r2, double out[3]) {
            for (int j = 0; j < 3; ++j) {
                double a[3][3];
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) a[r][c] = m[r][c];
                }
                a[0][j] = r0;
                a[1][j] = r1;
                a[2][j] = r2;
                out[j] = det3(a) / detM;
            }
        };
        double ju[3], jv[3];
        solve3(sxu, syu, su, ju);
        solve3(sxv, syv, sv, jv);

        double maxResidual = 0.0;
        for (size_t i = 0; i < vpos.size(); ++i) {
            const double x = vpos[i].x, y = vpos[i].y;
            maxResidual = std::max(maxResidual,
                                   std::fabs(vuv[i].x - (ju[0] * x + ju[1] * y + ju[2])));
            maxResidual = std::max(maxResidual,
                                   std::fabs(vuv[i].y - (jv[0] * x + jv[1] * y + jv[2])));
        }
        assert(maxResidual < 2e-5);

        // Both axes must express the same metres-per-pixel scale for their own map dimension.
        const double mppU = std::hypot(ju[0], ju[1]) * lv.mapX;
        const double mppV = std::hypot(jv[0], jv[1]) * lv.mapZ;
        assert(std::fabs(mppU - mppV) < 0.01 * std::max(mppU, mppV));
        const double mpp = 0.5 * (mppU + mppV);

        // The disc centre must project to the player (switch-map keeps the map origin centred).
        const double detA = ju[0] * jv[1] - ju[1] * jv[0];
        assert(std::fabs(detA) > 1e-12);
        const double camX = isFullMap ? 0.0 : sceneGs.position.x;
        const double camZ = isFullMap ? 0.0 : sceneGs.position.z;
        const double tgtU = (camX + sceneCfg.mapOffsetX + lv.mapX * 0.5) / lv.mapX;
        const double tgtV = (camZ + sceneCfg.mapOffsetZ + lv.mapZ * 0.5) / lv.mapZ;
        const double du = tgtU - ju[2];
        const double dv = tgtV - jv[2];
        const double fitCx = (jv[1] * du - ju[1] * dv) / detA;
        const double fitCy = (ju[0] * dv - jv[0] * du) / detA;
        assert(std::fabs(fitCx - expCenter.x) < 1.5);
        assert(std::fabs(fitCy - expCenter.y) < 1.5);

        // Camera rotation and mirror must survive the projection.
        const float ang = effRotate ? std::atan2(sceneGs.forward.x, -sceneGs.forward.z) +
                                          sceneCfg.headingOffsetDeg * 0.01745329252f
                                    : 3.14159265358979f;
        const double cc = std::cos(ang), ss = std::sin(ang);
        const double mir = sceneCfg.mirrorMapX ? -1.0 : 1.0;
        const double uDot = (ju[0] * (cc / mir) + ju[1] * (-ss)) / std::hypot(ju[0], ju[1]);
        const double vDot = (jv[0] * (ss / mir) + jv[1] * cc) / std::hypot(jv[0], jv[1]);
        assert(uDot > 0.999 && vDot > 0.999);

        // Effective zoom must be one the runtime may legally choose for this mode.
        const double effZoom = mpp * half;
        if (zoomStep == 0) {
            const double base = sceneCfg.zoomMeters;
            const double lo = std::clamp(base * 0.72, 95.0, base);
            const double hi = std::clamp(base * 1.55, base, 340.0);
            assert(effZoom >= lo - 0.5 && effZoom <= hi + 0.5);
        } else if (isRegional) {
            assert(std::fabs(effZoom - std::max<double>(sceneCfg.zoomMeters, 520.0)) < 0.5);
        } else {
            assert(std::fabs(effZoom - 0.52 * std::max(lv.mapX, lv.mapZ)) < 0.5);
        }
    };

    auto renderScene = [&](const GameState& sceneGs, const SaveState& sceneSave,
                           const Config& sceneCfg, const LevelInfo& lv, const ImageRGBA& mapImg,
                           const std::vector<LevelInfo>& sibs, const ImageRGBA& bgImg,
                           const fs::path& outPng, bool saveCrops,
                           bool checkUvs = false,
                           const std::vector<WorldVehicleEntry>* vehicles = nullptr) -> ImageRGBA {
        ImGui::NewFrame();
        DrawOverlay(sceneGs, sceneSave, sceneCfg, &lv, kMapTexId, strings, fonts, sibs, nullptr,
                    nullptr, nullptr, vehicles, nullptr, 0, 0, kAtlasTexId);
        ImGui::Render();
        ImDrawData* dd = ImGui::GetDrawData();
        if (checkUvs) verifyMapUVs(dd, lv, sceneGs, sceneCfg);

        ImageRGBA fb = bgImg;
        std::unordered_map<ImTextureID, const ImageRGBA*> texMap{{kFontTexId, &fontTex},
                                                                 {kMapTexId, &mapImg},
                                                                 {kAtlasTexId, &hudAtlasImg}};
        RasterizeImDrawData(dd, fb, texMap);
        if (!outPng.empty()) {
            stbi_write_png(outPng.c_str(), fb.w, fb.h, 4, fb.pixels.data(), fb.w * 4);
            std::cout << "Rendered: " << outPng << "\n";
        }
        if (saveCrops) {
            CropSave(fb, 0, 0, 440, 760, artDir / "pass456_tl.png");
            if (sceneCfg.minimapCorner >= 2) {
                CropSave(fb, 1520, 240, 1920, 720, artDir / "pass456_tr.png");
            } else {
                CropSave(fb, 1520, 0, 1920, 470, artDir / "pass456_tr.png");
            }
        }
        return fb;
    };

    // Feed a short breadcrumb trail on Pedro Bay before final snapshot
    for (int step = 6; step >= 1; --step) {
        GameState stepGs = gs;
        stepGs.position.x = gs.position.x - static_cast<float>(step) * 14.0f;
        stepGs.position.z = gs.position.z + static_cast<float>(step) * 20.0f;
            ImGui::NewFrame();
            DrawOverlay(stepGs, pedroSave, cfg, &pedro, kMapTexId, strings, fonts, alaskaSiblings,
                        nullptr, nullptr, nullptr, nullptr, nullptr, 0, 0, kAtlasTexId);
            ImGui::Render();
    }

    // 1. Pedro Bay driving with Instruments, Breadcrumbs, Slots, Unlock + Gateway sourcing
    renderScene(gs, pedroSave, cfg, pedro, pedroMap, alaskaSiblings, snowBg,
                artDir / "pass456_pedro_bay.png", true, true);

    // 2. Mountain River Gateway Alert ("Don't Go Empty-Handed")
    renderScene(gsGw, pedroSave, cfg, mountain, mountainMap, mountainSibs, nightBg,
                artDir / "pass456_gateway_alert.png", false);

    // 3. F12 Cargo Manifest & Open Jobs Board with completion stats & regional sources
    Config cfgBoard = cfg;
    cfgBoard.showLogisticsBoard = true;
    renderScene(gs, pedroSave, cfgBoard, pedro, pedroMap, alaskaSiblings, snowBg,
                artDir / "pass456_board.png", false);

    // 3b. Mission progression lifecycle tab + World Vehicles tab
    std::unordered_map<std::string, std::vector<WorldVehicleEntry>> vehicleMap;
    assert(LoadWorldVehiclesJson(ReadFileText(dataDir / "roads" / "trucks.json"), vehicleMap));
    const auto& pedroVehicles = vehicleMap["level_us_02_04_new"];
    assert(!pedroVehicles.empty());

    const MapProgressionSummary& prog = logi1.progression;
    assert(prog.trackedOrPickedUpCount >= 1);
    assert(prog.readyContractsCount >= 1);
    assert(prog.availableTasksCount >= 1);
    assert(prog.lockedCount >= 1);
    assert(!prog.missions.empty());
    bool sawLockedEntry = false;
    for (const MissionBoardEntry& m : prog.missions) {
        if (m.lifecycle == MissionLifecycle::Locked) {
            sawLockedEntry = true;
            assert(!m.missingBlockers.empty());
        }
    }
    assert(sawLockedEntry);

    MapLogistics logiVehicles =
        BuildMapLogistics(pedro, gs, pedroSave, cfg, strings, alaskaSiblings, nullptr,
                          &pedroVehicles);
    assert(logiVehicles.progression.vehicles.size() == pedroVehicles.size());

    Config cfgMissions = cfgBoard;
    cfgMissions.boardTab = 1;
    renderScene(gs, pedroSave, cfgMissions, pedro, pedroMap, alaskaSiblings, snowBg,
                artDir / "pass456_missions.png", false);
    Config cfgVehicles = cfgBoard;
    cfgVehicles.boardTab = 2;
    renderScene(gs, pedroSave, cfgVehicles, pedro, pedroMap, alaskaSiblings, snowBg,
                artDir / "pass456_vehicles.png", false, false, &pedroVehicles);
    assert(fs::file_size(artDir / "pass456_missions.png") > 4096);
    assert(fs::file_size(artDir / "pass456_vehicles.png") > 4096);
    std::cout << "[PASS] Mission progression tab (Tracked/PickedUp="
              << prog.trackedOrPickedUpCount << ", Ready=" << prog.readyContractsCount
              << ", AtGiver=" << prog.availableTasksCount << ", Locked=" << prog.lockedCount
              << ") and World Vehicles tab (" << pedroVehicles.size() << ")\n";

    // 3c. 3-level minimap zoom: Regional and Full-Map Tactical snapshots
    Config cfgRegional = cfg;
    cfgRegional.minimapZoomStep = 1;
    renderScene(gs, pedroSave, cfgRegional, pedro, pedroMap, alaskaSiblings, snowBg,
                artDir / "zoom_regional.png", false);
    Config cfgFullMap = cfg;
    cfgFullMap.minimapZoomStep = 2;
    renderScene(gs, pedroSave, cfgFullMap, pedro, pedroMap, alaskaSiblings, snowBg,
                artDir / "zoom_full_map.png", false);
    assert(fs::file_size(artDir / "zoom_regional.png") > 4096);
    assert(fs::file_size(artDir / "zoom_full_map.png") > 4096);
    std::cout << "[PASS] 3-level zoom snapshots (Cruising/Regional/Full-Map Tactical)\n";

    // 3d. Onboard cargo HUD: tracked card shows +N on truck and quick wins become delivery-only
    SaveState onboardShot = pedroSave;
    onboardShot.cargoTelemetryValid = true;
    onboardShot.carriedCargos["CargoWoodenPlanks"] =
        CarriedCargo{"CargoWoodenPlanks", 5, 1, 3.0f};
    onboardShot.totalCarriedUnits = 6;
    onboardShot.totalLooseUnits = 1;
    renderScene(gs, onboardShot, cfg, pedro, pedroMap, alaskaSiblings, snowBg,
                artDir / "onboard_lock.png", false);
    assert(fs::file_size(artDir / "onboard_lock.png") > 4096);
    std::cout << "[PASS] Onboard cargo HUD snapshot (5 packed + 1 loose)\n";

    // 4. White Valley minimap verification (matching user's live screenshot at Garage)
    GameState gsWv;
    gsWv.valid = true;
    gsWv.levelId = "level_us_02_03_new";
    gsWv.position = {169.0f, 10.0f, -646.0f};
    gsWv.forward = {-0.545f, 0.0f, 0.839f};
    gsWv.speedKmh = 0.0f;
    gsWv.rollDeg = 0.0f;
    gsWv.pitchDeg = 0.0f;
    gsWv.gradePct = 0.0f;
    gsWv.fuelValid = true;
    gsWv.fuelCur = 185.0f;
    gsWv.fuelMax = 200.0f;
    gsWv.fuelRateLpm = 0.0f;
    gsWv.fuelRangeKm = -1.0f;

    std::vector<LevelInfo> wvSibs = {pedro, mountain, northPort};
    Config cfgWvRot = cfg;
    cfgWvRot.minimapCorner = 0;
    cfgWvRot.rotateWithPlayer = true;
    cfgWvRot.zoomMeters = 180.0f;
    ImageRGBA fbWvRot = renderScene(gsWv, pedroSave, cfgWvRot, whiteValley, whiteValleyMap, wvSibs,
                                    snowBg, "", false, true);
    CropSave(fbWvRot, 1540, 0, 1920, 440, artDir / "wv_fixed_rotating.png");

    Config cfgWvNorth = cfg;
    cfgWvNorth.minimapCorner = 0;
    cfgWvNorth.rotateWithPlayer = false;
    cfgWvNorth.zoomMeters = 260.0f;
    ImageRGBA fbWvNorth = renderScene(gsWv, pedroSave, cfgWvNorth, whiteValley, whiteValleyMap,
                                      wvSibs, snowBg, "", false, true);
    CropSave(fbWvNorth, 1540, 0, 1920, 440, artDir / "wv_fixed_northup.png");

    // Framebuffer pixel sanity checks on White Valley North-up:
    // center = (1742, 188), half = 160, mpp = 260/160 = 1.625 m/px.
    auto fbPixel = [&](const ImageRGBA& im, int px, int py) {
        const size_t idx = (static_cast<size_t>(py) * im.w + px) * 4;
        return std::tuple<int, int, int>{im.pixels[idx], im.pixels[idx + 1], im.pixels[idx + 2]};
    };
    const int lakeX = 1742;
    const int lakeY = 188 - static_cast<int>(210.0f / (260.0f / 160.0f));  // y=59, north in lake
    auto [lr, lg, lb] = fbPixel(fbWvNorth, lakeX, lakeY);
    assert(lr < 45 && lg < 60 && lb < 70);

    const int runwayX = 1742 - 50;  // west of centered scale-bar pill
    const int runwayY = 188 + static_cast<int>(220.0f / (260.0f / 160.0f));  // y=323, south runway
    auto [rr, rg, rb] = fbPixel(fbWvNorth, runwayX, runwayY);
    assert(rr < 110 && rg < 110 && rb < 110);
    std::cout << "[PASS] White Valley rotating & north-up UV + landmark pixel checks\n";

    // 5. White Valley Cement Works (308, 387): Supply deduplication, Quick Wins, Right Middle-Bottom Minimap
    assert(cfg.minimapCorner == 2);
    assert(std::fabs(cfg.bottomClearance - 400.0f) < 1e-3f);
    SaveState wvSave = pedroSave;
    wvSave.lastLevel = "level_us_02_03_new";
    ObjectiveState opPipe;
    opPipe.id = "US_02_03_PIPELINE_OBJ";
    opPipe.map = "level_us_02_03_new";
    opPipe.zones = {"US_02_03_PIPELINE", "US_02_03_PIPELINE_01"};
    opPipe.cargos = {
        {"level_us_02_03_new", "US_02_03_PIPELINE", "CargoMetalPlanks", 0, 1, 1},
        {"level_us_02_03_new", "US_02_03_PIPELINE_01", "CargoMetalPlanks", 0, 1, 1},
        {"level_us_02_03_new", "US_02_03_PIPELINE", "CargoServiceSpareParts", 0, 1, 2},
        {"level_us_02_03_new", "US_02_03_PIPELINE", "CargoPipesMedium", 0, 1, 3},
    };
    wvSave.active.push_back(opPipe);

    GameState gsCement;
    gsCement.valid = true;
    gsCement.levelId = "level_us_02_03_new";
    gsCement.position = {308.0f, 10.0f, 387.0f};
    gsCement.forward = {0.0f, 0.0f, 1.0f};
    gsCement.speedKmh = 0.0f;
    gsCement.rollDeg = -1.0f;
    gsCement.pitchDeg = -6.0f;
    gsCement.gradePct = -11.0f;
    gsCement.fuelValid = true;
    gsCement.fuelCur = 126.0f;
    gsCement.fuelMax = 200.0f;

    MapLogistics logiWv =
        BuildMapLogistics(whiteValley, gsCement, wvSave, cfg, strings, wvSibs);
    assert(logiWv.warehouseAlert.active);
    int pipeMetalMatches = 0;
    for (const auto& m : logiWv.warehouseAlert.matches) {
        if (m.questId == "US_02_03_PIPELINE_OBJ" && m.cargoId == "CargoMetalPlanks") {
            ++pipeMetalMatches;
        }
    }
    assert(pipeMetalMatches == 1);  // deduplicated across alternative zones!
    assert(!logiWv.quickWins.empty());
    assert(logiWv.quickWins[0].rank == 1);
    assert(logiWv.quickWins[0].hasPickup);
    assert(logiWv.quickWins[0].pickupDist < 200.0f);

    Config cfgWvBottom = cfg;
    cfgWvBottom.zoomMeters = 260.0f;
    ImageRGBA fbWvBottom = renderScene(gsCement, wvSave, cfgWvBottom, whiteValley, whiteValleyMap,
                                       wvSibs, snowBg, artDir / "wv_v2_full.png", false, true);
    CropSave(fbWvBottom, 0, 0, 420, 780, artDir / "wv_v2_tl.png");
    CropSave(fbWvBottom, 1520, 440, 1920, 1080, artDir / "wv_v2_br.png");
    std::cout << "[PASS] Supply dedup, Quick Wins (#1=" << logiWv.quickWins[0].questTitle
              << "), and bottom-right minimap checks\n";

    // 6. Tier 1 (Driving), Tier 2 (Stopped), & 1440p DPI captures
    {
        GameState gsDrive = gs;
        gsDrive.speedKmh = 28.0f;
        Config cfgTier = cfg;
        cfgTier.minimapCorner = 0;  // standard top-right minimap for clear bottom-left HUD check
        ImageRGBA fbDrive = renderScene(gsDrive, onboardShot, cfgTier, pedro, pedroMap,
                                        alaskaSiblings, snowBg,
                                        artDir / "hud_v2_driving_1080.png", false, false,
                                        &pedroVehicles);
        assert(fs::file_size(artDir / "hud_v2_driving_1080.png") > 4096);

        // Stopped at 0 km/h: exercise 1.5s dwell to auto-open Tier 2 planning drawer
        io.DeltaTime = 0.25f;
        GameState gsStop = gs;
        gsStop.speedKmh = 0.0f;
        for (int f = 0; f < 7; ++f) {
            ImGui::NewFrame();
            DrawOverlay(gsStop, pedroSave, cfgTier, &pedro, kMapTexId, strings, fonts,
                        alaskaSiblings, nullptr, nullptr, nullptr, &pedroVehicles, nullptr, 0, 0,
                        kAtlasTexId);
            ImGui::Render();
        }
        renderScene(gsStop, pedroSave, cfgTier, pedro, pedroMap, alaskaSiblings, snowBg,
                    artDir / "hud_v2_stopped_1080.png", false, false, &pedroVehicles);
        io.DeltaTime = 1.0f / 60.0f;
        assert(fs::file_size(artDir / "hud_v2_stopped_1080.png") > 4096);

        // 1440p render verification
        ImageRGBA bg1440{2560, 1440, std::vector<uint8_t>(2560u * 1440u * 4u, 24u)};
        io.DisplaySize = ImVec2(2560.0f, 1440.0f);
        renderScene(gsDrive, onboardShot, cfgTier, pedro, pedroMap, alaskaSiblings, bg1440,
                    artDir / "hud_v2_1440.png", false, false, &pedroVehicles);
        assert(fs::file_size(artDir / "hud_v2_1440.png") > 4096);
        io.DisplaySize = ImVec2(1920.0f, 1080.0f);
        io.DeltaTime = 1.0f / 60.0f;
        std::cout << "[PASS] Tier 1 driving (1080p), Tier 2 stopped (1080p), & 1440p PNG captures\n";
    }

    // 7g. Regression tests for deep audit Blockers + Should-Fix fixes
    {
        // (1) Untracked rig capacity still populates capacitySlots & capacityKnown
        {
            SaveState untrackedSave = pedroSave;
            untrackedSave.tracked.clear();
            untrackedSave.truckCargoCapacity = 2;
            untrackedSave.trailerCargoCapacity = 4;
            untrackedSave.cargoCapacityValid = true;
            untrackedSave.trailerAttached = true;
            MapLogistics uLogi = BuildMapLogistics(pedro, gs, untrackedSave, cfg, strings,
                                                   alaskaSiblings, nullptr, &pedroVehicles);
            assert(uLogi.tracked.capacityKnown);
            assert(uLogi.tracked.capacitySlots == 6);
            assert(uLogi.tracked.trailerAttached);
        }

        // (2) QuestStage::repairs + foreign Stage 0 filtering in progression & logistics
        {
            LevelInfo modLevel = whiteValley;
            Quest qRep;
            qRep.id = "TEST_REPAIR_ONLY";
            qRep.name = "Repair Test Scout";
            qRep.kind = "task";
            QuestStage st0;
            st0.repairs.push_back(StageTruck{"level_us_02_03_new", "", "OUT_SCOUT"});
            qRep.stages.push_back(std::move(st0));

            Quest qForeign;
            qForeign.id = "TEST_FOREIGN_STAGE0";
            qForeign.name = "Foreign Stage 0 Task";
            qForeign.kind = "task";
            QuestStage fst0;
            fst0.trucks.push_back(StageTruck{"level_us_02_01", "FOREIGN_DROP", "FOREIGN_TRK"});
            qForeign.stages.push_back(std::move(fst0));
            modLevel.quests.push_back(qRep);
            modLevel.questIndex[qRep.id] = modLevel.quests.size() - 1;
            modLevel.quests.push_back(qForeign);
            modLevel.questIndex[qForeign.id] = modLevel.quests.size() - 1;

            SaveState repSave = wvSave;
            repSave.revision = 9001;
            repSave.tracked = "TEST_REPAIR_ONLY";
            MapProgressionSummary progRep = BuildMapProgression(
                modLevel, gsCement, repSave, strings, wvSibs, nullptr);
            bool sawRep = false, sawForeign = false;
            for (const auto& m : progRep.missions) {
                if (m.questId == "TEST_REPAIR_ONLY") {
                    sawRep = true;
                    assert(m.progressSummary.rfind("Repair/Refuel", 0) == 0);
                }
                if (m.questId == "TEST_FOREIGN_STAGE0") {
                    sawForeign = true;
                    assert(m.progressSummary.empty());
                    assert(m.unitsRequired == 0);
                }
            }
            assert(sawRep && sawForeign);

            MapLogistics rLogi = BuildMapLogistics(modLevel, gsCement, repSave, cfg, strings,
                                                   wvSibs);
            bool hasRepairRow = false;
            for (const auto& r : rLogi.tracked.cargoRows) {
                if (r.kind == TrackedRowKind::Repair && r.truckId == "OUT_SCOUT") {
                    hasRepairRow = true;
                }
            }
            assert(hasRepairRow);
        }

        // (3) Multi-zone distinct-action deliveries preserve both destinations while wv_v2_full
        // shared actionId alternative-zone dedup remains 1.
        {
            SaveState multiZoneSave = wvSave;
            multiZoneSave.tracked.clear();
            ObjectiveState opMulti;
            opMulti.id = "US_02_03_PIPELINE_OBJ";
            opMulti.map = "level_us_02_03_new";
            opMulti.zones = {"US_02_03_PIPELINE", "US_02_03_PIPELINE_01"};
            opMulti.cargos = {
                {"level_us_02_03_new", "US_02_03_PIPELINE", "CargoMetalPlanks", 0, 1, 10},
                {"level_us_02_03_new", "US_02_03_PIPELINE_01", "CargoMetalPlanks", 0, 1, 11},
            };
            multiZoneSave.active.clear();
            multiZoneSave.active.push_back(opMulti);
            MapLogistics mLogi = BuildMapLogistics(whiteValley, gsCement, multiZoneSave, cfg,
                                                   strings, wvSibs);
            int distinctMatches = 0;
            for (const auto& m : mLogi.warehouseAlert.matches) {
                if (m.questId == "US_02_03_PIPELINE_OBJ" && m.cargoId == "CargoMetalPlanks") {
                    ++distinctMatches;
                }
            }
            assert(distinctMatches == 2);
        }

        // (4) ClampDropoffToCarried erases zeroed cargo items while keeping non-cargo drops
        {
            std::vector<RouteStopItem> items;
            RouteStopItem a;
            a.cargoId = "CargoBricks";
            a.cargoName = "Bricks";
            a.count = 2;
            a.slots = 2;
            RouteStopItem b;
            b.cargoId = "CargoWoodenPlanks";
            b.cargoName = "Planks";
            b.count = 1;
            b.slots = 1;
            RouteStopItem veh;
            veh.questId = "TOW_TASK";
            veh.note = "Tow Trailer";
            items = {a, b, veh};
            std::unordered_map<std::string, int> carried{{"CargoWoodenPlanks", 1}};
            std::unordered_map<std::string, int> shortfall;
            const bool any = ClampDropoffToCarried(items, carried, &shortfall);
            assert(any);
            assert(shortfall["CargoBricks"] == 2);
            assert(items.size() == 2);
            assert(items[0].cargoId == "CargoWoodenPlanks" && items[0].count == 1);
            assert(items[1].cargoId.empty() && items[1].note == "Tow Trailer");
        }

        // (5) ApplyLockedPlan: baselineCarried reservation + Alt+R manual pickup undo
        {
            LockedPlan lp;
            lp.valid = true;
            lp.levelId = pedro.id;
            lp.trackedQuestId = pedroSave.tracked;
            RouteStop p1;
            p1.stepNumber = 1;
            p1.kind = RouteStopKind::Pickup;
            p1.visitKey = "vk_p1";
            RouteStopItem i1;
            i1.cargoId = "CargoBricks";
            i1.count = 1;
            i1.baselineCarried = 1;
            i1.questId = pedroSave.tracked;
            p1.items.push_back(i1);
            RouteStop p2;
            p2.stepNumber = 2;
            p2.kind = RouteStopKind::Pickup;
            p2.visitKey = "vk_p2";
            RouteStopItem i2;
            i2.cargoId = "CargoBricks";
            i2.count = 1;
            i2.questId = pedroSave.tracked;
            p2.items.push_back(i2);
            lp.route.active = true;
            lp.route.stops = {p1, p2};

            SaveState lockSave = pedroSave;
            lockSave.cargoTelemetryValid = true;
            lockSave.carriedCargos["CargoBricks"] = CarriedCargo{"CargoBricks", 1, 0, 0.0f};
            RoutePlannerState rp;
            rp.locked = true;
            MapLogistics outL;
            // With 1 Brick carried and P1 reserving baselineCarried=1, P2 must NOT auto-complete!
            ApplyLockedPlan(outL, lp, lockSave, &rp, &pedro, &strings);
            assert(!outL.route.stops[0].completed);
            assert(!outL.route.stops[1].completed);

            // Manually mark P1 loaded, verify it completes, then Alt+R clears it -> reverts!
            rp.visitedPickupKeys.insert("vk_p1");
            ApplyLockedPlan(outL, lp, lockSave, &rp, &pedro, &strings);
            assert(outL.route.stops[0].completed && outL.route.stops[0].completedByManual);
            rp.visitedPickupKeys.clear();
            ApplyLockedPlan(outL, lp, lockSave, &rp, &pedro, &strings);
            assert(!outL.route.stops[0].completed && !outL.route.stops[0].completedByManual);
        }

        // (6) RoadNavGrid NaN rejection + soft-fallback Pass 2 skips detouredAroundBlocker
        {
            std::vector<uint8_t> rnav;
            auto appendPod = [&](const void* p, size_t n) {
                const auto* b = static_cast<const uint8_t*>(p);
                rnav.insert(rnav.end(), b, b + n);
            };
            const char magic[4] = {'R', 'N', 'A', 'V'};
            appendPod(magic, 4);
            uint32_t ver = 1;
            uint16_t gw = 16, gh = 16, bc = 1;
            float cellM = 10.0f, mx = 160.0f, mz = 160.0f;
            std::string qid = "BLK_1";
            uint16_t qlen = static_cast<uint16_t>(qid.size());
            std::vector<uint8_t> rle;
            // 256 cells of terrain cost 10 (road), encoded as 2 runs of 128
            rle.push_back(128);
            rle.push_back(10);
            rle.push_back(128);
            rle.push_back(10);
            uint32_t rleLen = static_cast<uint32_t>(rle.size());
            appendPod(&ver, 4);
            appendPod(&gw, 2);
            appendPod(&gh, 2);
            appendPod(&cellM, 4);
            appendPod(&mx, 4);
            appendPod(&mz, 4);
            appendPod(&bc, 2);
            appendPod(&rleLen, 4);
            // Make a vertical wall blocker across x=0 with huge radius=95m so hard Pass 1 fails
            float bx = 0.0f, bz = 0.0f, brad = 95.0f;
            appendPod(&bx, 4);
            appendPod(&bz, 4);
            appendPod(&brad, 4);
            appendPod(&qlen, 2);
            appendPod(qid.data(), qlen);
            rnav.insert(rnav.end(), rle.begin(), rle.end());

            RoadNavGrid gTest;
            assert(gTest.LoadFromMemory(rnav.data(), rnav.size()));
            std::set<std::string> fin;
            const RoadPathResult rr =
                gTest.FindPath(-60.0f, 0.0f, 60.0f, 0.0f, &fin, true);
            assert(rr.valid);
            assert(!rr.detouredAroundBlocker);

            // Corrupt blocker radius -> NaN/out-of-bounds must be rejected cleanly
            float badRad = 99999.0f;
            std::vector<uint8_t> badRnav = rnav;
            // Blockers start at byte 30: bx@30, bz@34, radius@38. The old offset (36)
            // corrupted bz, which is legitimately any finite value, so the loader accepted it.
            std::memcpy(badRnav.data() + 30 + 8, &badRad, 4);
            assert(!gTest.LoadFromMemory(badRnav.data(), badRnav.size()));
        }

        // (7) AsyncLogisticsQueue Reset() epoch discards stale completion
        {
            AsyncLogisticsQueue q;
            AsyncLogisticsRequest req;
            req.level = std::make_shared<LevelInfo>(pedro);
            req.gs = gs;
            req.save = std::make_shared<SaveState>(pedroSave);
            req.cfg = cfg;
            req.strings = &strings;
            q.Start();
            assert(q.Submit(req, true));
            q.Reset();
            q.WaitIdle();
            assert(!q.GetLatest(pedro.id));
            q.Stop();
        }
        std::cout << "[PASS] 7g audit regression checks (capacity/repairs/zones/clamp/locked/rnav/async)\n";
    }

    // 7h. Next-Gen HUD v2 visual classifier & rally turn geometry checks
    {
        using ui_art::CargoVisualKind;
        using ui_art::ClassifyCargoVisual;
        using ui_art::ComputeUpcomingTurn;
        using ui_art::RallyTurnKind;
        using ui_art::UpcomingTurn;

        assert(ClassifyCargoVisual("CargoMetalPlanks", "Metal Beams") == CargoVisualKind::Beams);
        assert(ClassifyCargoVisual("CargoWoodenPlanks", "Wooden Planks") == CargoVisualKind::Planks);
        assert(ClassifyCargoVisual("CargoPipesMedium", "Medium Pipes") == CargoVisualKind::Pipes);
        assert(ClassifyCargoVisual("CargoConsumableRepairs", "Service Spare Parts") == CargoVisualKind::Parts);
        assert(ClassifyCargoVisual("CargoBarrels", "Fuel") == CargoVisualKind::Fuel);
        assert(ClassifyCargoVisual("CargoLogsMedium", "Medium Logs") == CargoVisualKind::Logs);
        assert(ClassifyCargoVisual("CargoConcreteSlab", "Concrete Slab") == CargoVisualKind::Concrete);
        assert(ClassifyCargoVisual("CargoBricks", "Bricks") == CargoVisualKind::Bricks);
        assert(ClassifyCargoVisual("CargoBags", "Cement") == CargoVisualKind::Bags);

        GameState turnGs;
        turnGs.valid = true;
        turnGs.position = {0.0f, 0.0f, 0.0f};
        turnGs.forward = {0.0f, 0.0f, 1.0f};  // heading North (+Z)
        Config turnCfg;
        turnCfg.mirrorMapX = true;

        // Straight road North
        RouteStop straightStop;
        straightStop.distFromPlayer = 180.0f;
        straightStop.legPoints = {{0.0f, 0.0f}, {0.0f, 90.0f}, {0.0f, 180.0f}};
        UpcomingTurn tStraight = ComputeUpcomingTurn(turnGs, turnCfg, straightStop);
        assert(tStraight.valid && tStraight.kind == RallyTurnKind::Straight);

        // Right turn East (+X with mirrorMapX=true, let's check both mirrorMapX=true and false!)
        // When heading North (+Z) with mirrorMapX=true:
        // WorldToMap(ang=PI): sx = -1 * (-dx) = +dx, sy = +dz? Wait: RelativeBearingRad(dx=+100, dz=0) with forward=(0,0,1):
        // ang = atan2(0, -1) = PI, c = -1, s = 0 -> sx = -1*(-100) = +100, sy = 0 -> atan2(+100, 0) = +PI/2 (Right!).
        RouteStop rightStop;
        rightStop.distFromPlayer = 200.0f;
        rightStop.legPoints = {{0.0f, 0.0f}, {0.0f, 80.0f}, {100.0f, 80.0f}};
        UpcomingTurn tRight = ComputeUpcomingTurn(turnGs, turnCfg, rightStop);
        assert(tRight.valid &&
               (tRight.kind == RallyTurnKind::Right || tRight.kind == RallyTurnKind::SharpRight));

        RouteStop leftStop;
        leftStop.distFromPlayer = 200.0f;
        leftStop.legPoints = {{0.0f, 0.0f}, {0.0f, 80.0f}, {-100.0f, 80.0f}};
        UpcomingTurn tLeft = ComputeUpcomingTurn(turnGs, turnCfg, leftStop);
        assert(tLeft.valid &&
               (tLeft.kind == RallyTurnKind::Left || tLeft.kind == RallyTurnKind::SharpLeft));
        std::cout << "[PASS] 7h Next-Gen HUD v2 cargo classifier & rally turn geometry\n";
    }

    // 7i. Capacity- and overpack-aware multi-item pickup batching (Lost Bags):
    // carrying 1 of 4 scattered bags must finish remaining pickups up to capacity/overpack
    // BEFORE routing to dropoff, using live worldCargoPositions (or near-player fallback).
    {
        LevelInfo smith;
        assert(LoadLevelInfo(dataDir, "level_us_01_02", smith, nullptr));
        const Zone* spotA = smith.FindZone("US_01_02_DROPPED_BUG_A");
        const Zone* spotB = smith.FindZone("US_01_02_DROPPED_BUG_B");
        const Zone* spotC = smith.FindZone("US_01_02_DROPPED_BUG_C");
        const Zone* spotD = smith.FindZone("US_01_02_DROPPED_BUG_D");
        assert(spotA && spotB && spotC && spotD);

        auto makeLostBagsSave = [&](int truckCap, bool trackedLost, int carriedBags,
                                    const std::vector<const Zone*>& remainingSpots) {
            SaveState sv;
            sv.valid = true;
            sv.lastLevel = smith.id;
            ObjectiveState lbObj;
            lbObj.id = "US_01_02_LOST_BAGS_TSK";
            lbObj.map = smith.id;
            lbObj.zones = {"US_01_02_TIM_HOUSE"};
            lbObj.cargos.push_back(
                CargoNeed{smith.id, "US_01_02_TIM_HOUSE", "CargoBags", 0, 4, 1});
            if (trackedLost) {
                sv.tracked = "US_01_02_LOST_BAGS_TSK";
                sv.trackedMap = smith.id;
                sv.trackedMaps.insert(smith.id);
                sv.active = {lbObj};
            } else {
                // No tracked quest: Lost Bags is active and auto-bundled via onboard cargo.
                sv.active = {lbObj};
            }
            sv.cargoTelemetryRead = true;
            sv.cargoTelemetryValid = true;
            sv.cargoCapacityValid = true;
            sv.truckCargoCapacity = truckCap;
            sv.trailerCargoCapacity = 0;
            sv.trailerAttached = (truckCap >= 5);
            if (carriedBags > 0) {
                sv.carriedCargos["CargoBags"] = CarriedCargo{"CargoBags", carriedBags, 0, 1.0f};
                sv.totalCarriedUnits = carriedBags;
            }
            if (!remainingSpots.empty()) {
                sv.worldCargoPositionsValid = true;
                for (const Zone* z : remainingSpots) {
                    sv.worldCargoPositions["CargoBags"].push_back(Vec3{z->x, 0.0f, z->z});
                }
            }
            return sv;
        };

        GameState gsAtA;
        gsAtA.valid = true;
        gsAtA.levelId = smith.id;
        gsAtA.position = {spotA->x, 50.0f, spotA->z};
        gsAtA.forward = {0.0f, 0.0f, 1.0f};
        gsAtA.speedKmh = 12.0f;

        auto collectRouteStopIds = [](const MapLogistics& logi) {
            std::vector<std::string> pkZones;
            int dropIdx = -1;
            int dropCount = 0;
            int maxPkIdx = -1;
            for (int i = 0; i < static_cast<int>(logi.route.stops.size()); ++i) {
                const RouteStop& st = logi.route.stops[static_cast<size_t>(i)];
                if (st.kind == RouteStopKind::Pickup && !st.completed) {
                    pkZones.push_back(st.zoneId);
                    maxPkIdx = i;
                } else if (st.kind == RouteStopKind::Dropoff &&
                           st.zoneId == "US_01_02_TIM_HOUSE") {
                    dropIdx = i;
                    for (const RouteStopItem& it : st.items) {
                        if (it.cargoId == "CargoBags") dropCount += it.count;
                    }
                }
            }
            return std::tuple{pkZones, maxPkIdx, dropIdx, dropCount};
        };

        // 7i-1: Auto-bundled Lost Bags, 5-slot semi, carrying 1/4 (B, C, D left)
        {
            RoutePlannerState pl;
            pl.autoBundle = true;
            pl.allowOverpack = false;
            const SaveState sv = makeLostBagsSave(5, false, 1, {spotB, spotC, spotD});
            const MapLogistics l = BuildMapLogistics(smith, gsAtA, sv, cfg, strings, {}, &pl);
            auto [pks, maxPk, dpIdx, dpCnt] = collectRouteStopIds(l);
            assert(pks.size() == 3);
            assert(std::find(pks.begin(), pks.end(), spotA->name) == pks.end());
            assert(dpIdx >= 0 && maxPk < dpIdx);
            assert(dpCnt == 4);
            assert(l.route.activeStopIndex >= 0 &&
                   l.route.stops[static_cast<size_t>(l.route.activeStopIndex)].kind ==
                       RouteStopKind::Pickup);
        }

        // 7i-2: Auto-bundled Lost Bags, 2-slot flatbed, !allowOverpack
        {
            RoutePlannerState pl;
            pl.autoBundle = true;
            pl.allowOverpack = false;
            // Carrying 1/4: pick up 1 more first (not A), then drop 2, and hint overpack!
            const SaveState sv1 = makeLostBagsSave(2, false, 1, {spotB, spotC, spotD});
            const MapLogistics l1 = BuildMapLogistics(smith, gsAtA, sv1, cfg, strings, {}, &pl);
            auto [pks1, maxPk1, dpIdx1, dpCnt1] = collectRouteStopIds(l1);
            assert(pks1.size() == 1 && pks1[0] != spotA->name);
            assert(dpIdx1 >= 0 && maxPk1 < dpIdx1);
            assert(dpCnt1 == 2);
            assert(l1.route.overpackCandidates > 0);

            // Carrying 2/4: bed full -> 0 pickups, drop 2 now, still hint overpack!
            const SaveState sv2 = makeLostBagsSave(2, false, 2, {spotC, spotD});
            const MapLogistics l2 = BuildMapLogistics(smith, gsAtA, sv2, cfg, strings, {}, &pl);
            auto [pks2, maxPk2, dpIdx2, dpCnt2] = collectRouteStopIds(l2);
            (void)maxPk2;
            assert(pks2.empty());
            assert(dpIdx2 >= 0 && dpCnt2 == 2);
            assert(l2.route.overpackCandidates > 0);
        }

        // 7i-3: Auto-bundled Lost Bags, 2-slot flatbed, allowOverpack = true
        {
            RoutePlannerState pl;
            pl.autoBundle = true;
            pl.allowOverpack = true;
            const SaveState sv1 = makeLostBagsSave(2, false, 1, {spotB, spotC, spotD});
            const MapLogistics l1 = BuildMapLogistics(smith, gsAtA, sv1, cfg, strings, {}, &pl);
            auto [pks1, maxPk1, dpIdx1, dpCnt1] = collectRouteStopIds(l1);
            assert(pks1.size() == 3);
            assert(std::find(pks1.begin(), pks1.end(), spotA->name) == pks1.end());
            assert(dpIdx1 >= 0 && maxPk1 < dpIdx1 && dpCnt1 == 4);
            assert(l1.route.peakSlots == 4);
            bool anyOver = false;
            for (const RouteStop& rs : l1.route.stops) {
                if (rs.overpackSlots > 0) anyOver = true;
            }
            assert(anyOver);

            const SaveState sv2 = makeLostBagsSave(2, false, 2, {spotC, spotD});
            const MapLogistics l2 = BuildMapLogistics(smith, gsAtA, sv2, cfg, strings, {}, &pl);
            auto [pks2, maxPk2, dpIdx2, dpCnt2] = collectRouteStopIds(l2);
            assert(pks2.size() == 2);
            assert(dpIdx2 >= 0 && maxPk2 < dpIdx2 && dpCnt2 == 4);
            assert(l2.route.peakSlots == 4);
        }

        // 7i-4: Tracked Lost Bags, 2-slot flatbed (!allowOverpack vs allowOverpack)
        {
            RoutePlannerState plStrict;
            plStrict.allowOverpack = false;
            const SaveState sv0 = makeLostBagsSave(2, true, 0, {spotA, spotB, spotC, spotD});
            const MapLogistics l0 = BuildMapLogistics(smith, gsAtA, sv0, cfg, strings, {}, &plStrict);
            auto [pks0, maxPk0, dpIdx0, dpCnt0] = collectRouteStopIds(l0);
            assert(pks0.size() == 2 && dpIdx0 >= 0 && maxPk0 < dpIdx0 && dpCnt0 == 2);

            const SaveState sv1 = makeLostBagsSave(2, true, 1, {spotB, spotC, spotD});
            const MapLogistics l1 = BuildMapLogistics(smith, gsAtA, sv1, cfg, strings, {}, &plStrict);
            auto [pks1, maxPk1, dpIdx1, dpCnt1] = collectRouteStopIds(l1);
            assert(pks1.size() == 1 && pks1[0] != spotA->name);
            assert(dpIdx1 >= 0 && maxPk1 < dpIdx1 && dpCnt1 == 2);

            const SaveState sv2 = makeLostBagsSave(2, true, 2, {spotC, spotD});
            const MapLogistics l2 = BuildMapLogistics(smith, gsAtA, sv2, cfg, strings, {}, &plStrict);
            auto [pks2, maxPk2, dpIdx2, dpCnt2] = collectRouteStopIds(l2);
            (void)maxPk2;
            assert(pks2.empty() && dpIdx2 >= 0 && dpCnt2 == 2);

            RoutePlannerState plOver;
            plOver.allowOverpack = true;
            const MapLogistics lo = BuildMapLogistics(smith, gsAtA, sv1, cfg, strings, {}, &plOver);
            auto [pko, maxPko, dpIdxo, dpCnto] = collectRouteStopIds(lo);
            assert(pko.size() == 3);
            assert(std::find(pko.begin(), pko.end(), spotA->name) == pko.end());
            assert(dpIdxo >= 0 && maxPko < dpIdxo && dpCnto == 4);
        }

        // 7i-5: Fallback without worldCargoPositionsValid: standing at spotA carrying 1/4
        // on 5-slot rig skips spotA and routes to remaining B, C, D before dropoff.
        {
            RoutePlannerState pl;
            pl.autoBundle = true;
            pl.allowOverpack = false;
            const SaveState svFb = makeLostBagsSave(5, false, 1, {});  // worldCargoPositionsValid=false
            const MapLogistics lFb = BuildMapLogistics(smith, gsAtA, svFb, cfg, strings, {}, &pl);
            auto [pks, maxPk, dpIdx, dpCnt] = collectRouteStopIds(lFb);
            assert(pks.size() == 3);
            assert(std::find(pks.begin(), pks.end(), spotA->name) == pks.end());
            assert(dpIdx >= 0 && maxPk < dpIdx && dpCnt == 4);
        }
        std::cout << "[PASS] 7i Multi-item pickup batching (capacity, overpack, live world filter, & fallback)\n";
    }

    ImGui::DestroyContext();
    return 0;
}
