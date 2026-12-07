// SPDX-License-Identifier: MIT
#include "game.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "json.hpp"

using json = nlohmann::json;

namespace {

// Build 26218478, Steam, SnowRunner.exe SHA-256.
constexpr const char* kExpectedHash =
    "D46623B23808D19A40F7EBEEC15332D11F97317637EC4D4E072A501BC78A77C8";

constexpr uintptr_t kTruckControlRva = 0x2A93BF8;
constexpr uintptr_t kTruckControlVtableRva = 0x2230400;
constexpr uintptr_t kRigidBodyVtableRva = 0x23CC6A8;

constexpr int kVehicleRigidBody = 0x5D0;
constexpr int kVehicleAddon = 0x60;
constexpr int kRigidBodyPosition = 0x1A0;
constexpr int kRigidBodyRotation = 0x1D0;
constexpr int kRigidBodyForward = 0x170;
constexpr int kRigidBodyUp = 0x180;
constexpr int kRigidBodyRight = 0x190;
constexpr int kRigidBodyLinearVelocity = 0x230;
constexpr int kRigidBodyAngularVelocity = 0x240;
constexpr int kAddonFuelCur = 0x5E8;
constexpr int kAddonFuelMax = 0x5F0;

// combine::GAME_LOGIC is a runtime singleton (static slot, null until a level
// is up). The current level id is stored as {size_t length, const char*} at
// +0x698/+0x6A0. Verified live on build 26218478: the slot resolved to
// 0x18e5fbd0, length 18, and the pointer to "level_us_02_04_new" while Pedro
// Bay was loaded. Its +0x6B8 holds the map points (393, 323), which matches
// the dataset for that level.
constexpr uintptr_t kGameLogicRva = 0x2A62730;
constexpr int kGameLogicLevelLen = 0x698;
constexpr int kGameLogicLevelPtr = 0x6A0;

std::wstring ToWindowsPath(std::string p) {
    if (p.empty()) return {};
    std::replace(p.begin(), p.end(), '/', '\\');
    std::wstring w = Widen(p);
    if (w.size() >= 2 && w[1] == L':') return w;
    return L"Z:" + w;
}

bool DirectoryExists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring SteamPath() {
    wchar_t buf[4096]{};
    DWORD len = sizeof(buf);
    std::wstring registry;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ,
                     nullptr, buf, &len) == ERROR_SUCCESS &&
        buf[0]) {
        registry = buf;
        if (DirectoryExists(PathJoin(registry, L"userdata"))) return registry;
    }
    if (const char* env = std::getenv("STEAM_COMPAT_CLIENT_INSTALL_PATH"); env && *env) {
        const std::wstring path = ToWindowsPath(env);
        if (DirectoryExists(PathJoin(path, L"userdata"))) return path;
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        const std::wstring path = ToWindowsPath(std::string(home) + "/.steam/steam");
        if (DirectoryExists(PathJoin(path, L"userdata"))) return path;
    }
    if (!registry.empty()) return registry;
    return L"C:\\Program Files (x86)\\Steam";
}

// Save keys can be present with a null or a different type. json::value()
// throws on that, and an exception on the worker thread terminates the game,
// so every save read goes through these type-checked getters.
std::string JsonString(const json& j, const char* key, std::string fallback = {}) {
    const auto it = j.find(key);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : std::move(fallback);
}

bool JsonBool(const json& j, const char* key, bool fallback = false) {
    const auto it = j.find(key);
    return (it != j.end() && it->is_boolean()) ? it->get<bool>() : fallback;
}

const json& JsonArray(const json& j, const char* key) {
    static const json empty = json::array();
    const auto it = j.find(key);
    return (it != j.end() && it->is_array()) ? *it : empty;
}

uint64_t FileTimeOf(const WIN32_FIND_DATAW& fd) {
    return (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
           fd.ftLastWriteTime.dwLowDateTime;
}

// Every Steam userdata/<id>/1465360/remote that exists.
void RemoteDirs(std::vector<std::wstring>& out) {
    out.clear();
    const std::wstring steam = SteamPath();
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(PathJoin(steam, L"userdata\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const std::wstring remote =
            PathJoin(PathJoin(PathJoin(steam, L"userdata"), fd.cFileName), L"1465360\\remote");
        if (DirectoryExists(remote)) out.push_back(remote);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

float JsonFloat(const json& j, const char* key, float fallback = 0.0f) {
    const auto it = j.find(key);
    return (it != j.end() && it->is_number()) ? static_cast<float>(it->get<double>()) : fallback;
}

int JsonInt(const json& j, const char* key, int fallback = 0) {
    const auto it = j.find(key);
    return (it != j.end() && it->is_number_integer()) ? it->get<int>() : fallback;
}

std::string SplitGlobalZone(const std::string& raw, std::string* mapOut = nullptr) {
    if (mapOut) mapOut->clear();
    const size_t sep = raw.find("||");
    if (sep == std::string::npos) return Trim(raw);
    if (mapOut) *mapOut = Trim(raw.substr(0, sep));
    return Trim(raw.substr(sep + 2));
}

void AddStrings(const json& arr, std::vector<std::string>& out, std::set<std::string>& seen) {
    if (!arr.is_array()) return;
    for (const auto& x : arr) {
        if (!x.is_string()) continue;
        std::string s = SplitGlobalZone(x.get<std::string>());
        if (!s.empty() && seen.insert(s).second) out.push_back(std::move(s));
    }
}

bool AddStage(const json& stage, ObjectiveState& o, std::set<std::string>& seen,
              const StringTable* strings) {
    if (!stage.is_object()) return false;
    bool hasUnfinished = false;
    std::vector<std::string> fallbackZones;
    std::set<std::string> fallbackSeen;
    std::string fallbackMap;
    std::set<std::string> neededCargos;

    auto recordMap = [&](const std::string& m, bool unfinished) {
        if (m.empty()) return;
        if (fallbackMap.empty()) fallbackMap = m;
        if (unfinished) {
            o.activeMaps.insert(m);
            if (o.map.empty()) o.map = m;
        }
    };

    int nextActionId = static_cast<int>(o.cargos.size()) + 1;
    for (const auto& a : JsonArray(stage, "cargoDeliveryActions")) {
        if (!a.is_object()) continue;
        const int actionId = nextActionId++;
        const json& zonesArr = JsonArray(a, "zones");
        AddStrings(zonesArr, fallbackZones, fallbackSeen);
        const std::string actionMap = JsonString(a, "map");
        const auto c = a.find("cargoState");
        if (c != a.end() && c->is_object()) {
            const std::string type = JsonString(*c, "type");
            const int curVal = JsonInt(*c, "curValue");
            const int aimVal = JsonInt(*c, "aimValue");
            const bool actionDone = (aimVal > 0 && curVal >= aimVal);
            if (!actionDone) {
                hasUnfinished = true;
                AddStrings(zonesArr, o.zones, seen);
                if (!type.empty()) neededCargos.insert(type);
            }
            recordMap(actionMap, !actionDone);
            if (!type.empty()) {
                if (!o.progress.empty()) o.progress += ", ";
                const std::string cname = strings ? strings->CargoName(type) : PrettifyName(type);
                o.progress += cname + " " + std::to_string(curVal) + "/" + std::to_string(aimVal);
                for (const auto& z : zonesArr) {
                    if (!z.is_string()) continue;
                    std::string zMap;
                    std::string zname = SplitGlobalZone(z.get<std::string>(), &zMap);
                    if (zname.empty()) continue;
                    CargoNeed cn;
                    cn.map = !actionMap.empty() ? actionMap : zMap;
                    cn.zone = std::move(zname);
                    cn.cargo = type;
                    cn.cur = curVal;
                    cn.aim = aimVal;
                    cn.actionId = actionId;
                    o.cargos.push_back(std::move(cn));
                }
            }
        } else {
            recordMap(actionMap, true);
        }
    }
    for (const auto& a : JsonArray(stage, "truckDeliveryStates")) {
        if (!a.is_object()) continue;
        const json& zonesArr = JsonArray(a, "deliveryZones");
        AddStrings(zonesArr, fallbackZones, fallbackSeen);
        const std::string deliveryMap = JsonString(a, "mapDelivery");
        const std::string truck = JsonString(a, "truckId");
        const bool delivered = JsonBool(a, "isDelivered");
        if (!delivered) {
            hasUnfinished = true;
            AddStrings(zonesArr, o.zones, seen);
        }
        recordMap(deliveryMap, !delivered);
        if (!truck.empty()) {
            if (!o.progress.empty()) o.progress += ", ";
            o.progress += PrettifyName(truck);
            o.progress += delivered ? " delivered" : " not delivered";
            for (const auto& z : zonesArr) {
                if (!z.is_string()) continue;
                std::string zMap;
                std::string zname = SplitGlobalZone(z.get<std::string>(), &zMap);
                if (zname.empty()) continue;
                TruckNeed tn;
                tn.map = !deliveryMap.empty() ? deliveryMap : zMap;
                tn.zone = std::move(zname);
                tn.truckId = truck;
                tn.delivered = delivered;
                o.trucks.push_back(std::move(tn));
            }
        }
    }
    for (const auto& r : JsonArray(stage, "truckRepairStates")) {
        if (!r.is_object()) continue;
        const std::string truck = JsonString(r, "truckId");
        const bool repaired = JsonBool(r, "isRepaired");
        const bool refueled = JsonBool(r, "isRefueled");
        o.hasRepair = true;
        if (!repaired || !refueled) {
            hasUnfinished = true;
            if (!o.progress.empty()) o.progress += ", ";
            const std::string label = truck.empty() ? std::string("Vehicle") : PrettifyName(truck);
            if (!repaired && !refueled) o.progress += label + " needs repair & refuel";
            else if (!repaired) o.progress += label + " needs repair";
            else o.progress += label + " needs refuel";
        }
    }
    for (const auto& sp : JsonArray(stage, "cargoSpawnState")) {
        if (!sp.is_object()) continue;
        if (!sp.contains("zone") || !sp["zone"].is_object()) continue;
        const json& zobj = sp["zone"];
        std::string gMap;
        std::string zLocal = JsonString(zobj, "zoneLocal");
        const std::string gId = JsonString(zobj, "globalZoneId");
        if (zLocal.empty() && !gId.empty()) zLocal = SplitGlobalZone(gId, &gMap);
        else if (!gId.empty()) SplitGlobalZone(gId, &gMap);
        std::string spMap = JsonString(zobj, "map");
        if (spMap.empty()) spMap = gMap;
        if (zLocal.empty()) continue;

        bool spawnNeeded = neededCargos.empty() && o.cargos.empty();
        for (const auto& cg : JsonArray(sp, "cargos")) {
            if (!cg.is_object()) continue;
            const std::string cname = JsonString(cg, "name");
            if (!cname.empty() && neededCargos.count(cname)) {
                spawnNeeded = true;
                break;
            }
        }
        if (fallbackSeen.insert(zLocal).second) fallbackZones.push_back(zLocal);
        if (spawnNeeded) {
            recordMap(spMap, true);
            if (seen.insert(zLocal).second) o.zones.push_back(std::move(zLocal));
        }
    }
    if (stage.contains("visitAllZonesState") && stage["visitAllZonesState"].is_object()) {
        const auto& v = stage["visitAllZonesState"];
        const std::string visitMap = JsonString(v, "map");
        if (fallbackMap.empty() && !visitMap.empty()) fallbackMap = visitMap;
        for (const auto& z : JsonArray(v, "zoneStates")) {
            if (!z.is_object()) continue;
            const bool visited = JsonBool(z, "isVisited");
            if (JsonBool(z, "hideZone")) continue;
            std::string zMap;
            std::string s = SplitGlobalZone(JsonString(z, "zone"), &zMap);
            if (s.empty()) continue;
            const std::string effMap = !visitMap.empty() ? visitMap : zMap;
            VisitNeed vn;
            vn.map = effMap;
            vn.zone = s;
            vn.visited = visited;
            o.visits.push_back(std::move(vn));
            if (fallbackSeen.insert(s).second) fallbackZones.push_back(s);
            if (!visited) {
                hasUnfinished = true;
                recordMap(effMap, true);
                if (seen.insert(s).second) o.zones.push_back(std::move(s));
            }
        }
    }
    if (stage.contains("makeActionInZone") && stage["makeActionInZone"].is_object()) {
        for (const auto& z : JsonArray(stage["makeActionInZone"], "zones")) {
            if (z.is_string()) {
                std::string m;
                std::string s = SplitGlobalZone(z.get<std::string>(), &m);
                if (!s.empty()) {
                    hasUnfinished = true;
                    recordMap(m, true);
                    if (seen.insert(s).second) o.zones.push_back(std::move(s));
                }
            } else if (z.is_object()) {
                if (JsonBool(z, "hideZone")) continue;
                std::string m;
                std::string s = SplitGlobalZone(JsonString(z, "globalZoneId"), &m);
                if (!s.empty()) {
                    hasUnfinished = true;
                    recordMap(m, true);
                    VisitNeed vn;
                    vn.map = m;
                    vn.zone = s;
                    vn.visited = false;
                    o.visits.push_back(std::move(vn));
                    if (seen.insert(s).second) o.zones.push_back(std::move(s));
                }
            }
        }
    }
    if (o.zones.empty() && !fallbackZones.empty()) o.zones = std::move(fallbackZones);
    if (o.map.empty() && !fallbackMap.empty()) o.map = std::move(fallbackMap);
    return hasUnfinished;
}

}  // namespace

bool InitGame(std::string& hashOut) {
    hashOut.clear();
    wchar_t path[MAX_PATH * 2]{};
    if (GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path))) == 0) return false;
    if (!Sha256File(path, hashOut)) return false;
    return hashOut == kExpectedHash;
}

void RefreshGame(GameState& gs) {
    gs.initialized = true;
    gs.base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    gs.valid = false;
    if (!gs.buildOk) {
        gs.error = "build hash mismatch";
        return;
    }

    uintptr_t tc = 0;
    if (!ReadAt(gs.base + kTruckControlRva, tc) || tc == 0) {
        gs.error = "TRUCK_CONTROL not resolvable";
        return;
    }
    uintptr_t vt = 0;
    if (!ReadAt(tc, vt) || vt != gs.base + kTruckControlVtableRva) {
        gs.error = "TRUCK_CONTROL vtable mismatch";
        return;
    }
    uintptr_t veh = 0;
    if (!ReadAt(tc + 8, veh) || veh == 0) {
        gs.error = "active vehicle not resolvable";
        return;
    }
    uintptr_t rb = 0;
    if (!ReadAt(veh + kVehicleRigidBody, rb) || rb == 0) {
        gs.error = "rigid body not resolvable";
        return;
    }
    uintptr_t rbvt = 0;
    if (!ReadAt(rb, rbvt) || rbvt != gs.base + kRigidBodyVtableRva) {
        gs.error = "rigid body vtable mismatch";
        return;
    }

    Vec3 pos{};
    Quat q{};
    if (!ReadAt(rb + kRigidBodyPosition, pos) || !ReadAt(rb + kRigidBodyRotation, q)) {
        gs.error = "transform unreadable";
        return;
    }
    const float qlen = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!std::isfinite(qlen) || qlen < 0.5f || qlen > 1.5f) {
        gs.error = "rotation is not a unit quaternion";
        return;
    }
    q.x /= qlen;
    q.y /= qlen;
    q.z /= qlen;
    q.w /= qlen;

    Vec3 fwd{};
    const bool haveMatrixForward = ReadAt(rb + kRigidBodyForward, fwd) &&
                                   std::isfinite(fwd.x) && std::isfinite(fwd.y) &&
                                   std::isfinite(fwd.z);
    const float flen = std::sqrt(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
    if (!haveMatrixForward || flen < 0.5f || flen > 1.5f) {
        // rb+0x170 is hkRotation column 0: local (1,0,0) rotated by the quaternion.
        fwd.x = 1.0f - 2.0f * (q.y * q.y + q.z * q.z);
        fwd.y = 2.0f * (q.x * q.y + q.w * q.z);
        fwd.z = 2.0f * (q.x * q.z - q.w * q.y);
        const float n = std::sqrt(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
        if (n > 1e-4f) {
            fwd.x /= n;
            fwd.y /= n;
            fwd.z /= n;
        }
    } else {
        fwd.x /= flen;
        fwd.y /= flen;
        fwd.z /= flen;
    }

    Vec3 upVec{};
    const bool haveMatrixUp = ReadAt(rb + kRigidBodyUp, upVec) && std::isfinite(upVec.x) &&
                              std::isfinite(upVec.y) && std::isfinite(upVec.z);
    const float ulen = std::sqrt(upVec.x * upVec.x + upVec.y * upVec.y + upVec.z * upVec.z);
    if (!haveMatrixUp || ulen < 0.5f || ulen > 1.5f) {
        // rb+0x180 is hkRotation column 1: local (0,1,0) rotated by the quaternion.
        upVec.x = 2.0f * (q.x * q.y - q.w * q.z);
        upVec.y = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
        upVec.z = 2.0f * (q.y * q.z + q.w * q.x);
    }

    Vec3 rightVec{};
    const bool haveMatrixRight = ReadAt(rb + kRigidBodyRight, rightVec) &&
                                 std::isfinite(rightVec.x) && std::isfinite(rightVec.y) &&
                                 std::isfinite(rightVec.z);
    const float rlen =
        std::sqrt(rightVec.x * rightVec.x + rightVec.y * rightVec.y + rightVec.z * rightVec.z);
    if (!haveMatrixRight || rlen < 0.5f || rlen > 1.5f) {
        // rb+0x190 is hkRotation column 2: local (0,0,1) rotated by the quaternion.
        rightVec.x = 2.0f * (q.x * q.z + q.w * q.y);
        rightVec.y = 2.0f * (q.y * q.z - q.w * q.x);
        rightVec.z = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
    }

    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z) ||
        std::fabs(pos.x) > 20000.0f || std::fabs(pos.y) > 5000.0f ||
        std::fabs(pos.z) > 20000.0f) {
        gs.error = "position outside plausible world bounds";
        return;
    }

    Vec3 vel{};
    if (!ReadAt(rb + kRigidBodyLinearVelocity, vel) || !std::isfinite(vel.x) ||
        !std::isfinite(vel.y) || !std::isfinite(vel.z) ||
        (vel.x * vel.x + vel.y * vel.y + vel.z * vel.z) > 200.0f * 200.0f) {
        vel = {};
    }

    Vec3 angVel{};
    if (!ReadAt(rb + kRigidBodyAngularVelocity, angVel) || !std::isfinite(angVel.x) ||
        !std::isfinite(angVel.y) || !std::isfinite(angVel.z) ||
        (angVel.x * angVel.x + angVel.y * angVel.y + angVel.z * angVel.z) > 400.0f) {
        angVel = {};
    }

    constexpr float kRadToDeg = 57.2957795f;
    const float pitchRad = std::asin(std::clamp(fwd.y, -1.0f, 1.0f));
    gs.pitchDeg = pitchRad * kRadToDeg;
    gs.gradePct = std::clamp(std::tan(std::asin(std::clamp(fwd.y, -0.95f, 0.95f))) * 100.0f,
                             -99.0f, 99.0f);
    gs.rollDeg = std::atan2(rightVec.y, upVec.y) * kRadToDeg;
    // Project world-space Havok angular velocity onto the truck's longitudinal axis.
    gs.rollRateDegPerSec =
        (angVel.x * fwd.x + angVel.y * fwd.y + angVel.z * fwd.z) * kRadToDeg;
    const float curSpeedKmh = std::sqrt(vel.x * vel.x + vel.z * vel.z) * 3.6f;

    uintptr_t addon = 0;
    ReadAt(veh + kVehicleAddon, addon);

    gs.fuelValid = false;
    gs.fuelCur = 0.0f;
    gs.fuelMax = 0.0f;
    gs.fuelRateLpm = 0.0f;
    gs.fuelRangeKm = -1.0f;
    if (addon) {
        float fCur = 0.0f;
        float fMax = 0.0f;
        if (ReadAt(addon + kAddonFuelCur, fCur) && ReadAt(addon + kAddonFuelMax, fMax) &&
            std::isfinite(fCur) && std::isfinite(fMax) && fMax >= 20.0f && fMax <= 2000.0f &&
            fCur >= 0.0f && fCur <= fMax * 1.05f) {
            gs.fuelValid = true;
            gs.fuelCur = std::min(fCur, fMax);
            gs.fuelMax = fMax;

            static uintptr_t lastFuelVeh = 0;
            static float winStartFuel = 0.0f;
            static float prevFuel = 0.0f;
            static auto winStartTime = std::chrono::steady_clock::now();
            static float smoothedLpm = 0.0f;
            const auto now = std::chrono::steady_clock::now();
            const float dtSec =
                std::chrono::duration_cast<std::chrono::duration<float>>(now - winStartTime)
                    .count();

            if (veh != lastFuelVeh || fCur > prevFuel + 0.05f || dtSec > 15.0f) {
                const bool resetRate = (veh != lastFuelVeh || fCur > prevFuel + 0.05f);
                lastFuelVeh = veh;
                winStartFuel = fCur;
                prevFuel = fCur;
                winStartTime = now;
                if (resetRate) smoothedLpm = 0.0f;
            } else {
                prevFuel = fCur;
                if (dtSec >= 3.0f) {
                    const float burned = std::max(0.0f, winStartFuel - fCur);
                    const float instLpm = (burned / dtSec) * 60.0f;
                    smoothedLpm =
                        smoothedLpm <= 0.01f ? instLpm : (smoothedLpm * 0.65f + instLpm * 0.35f);
                    winStartFuel = fCur;
                    winStartTime = now;
                }
            }
            gs.fuelRateLpm = smoothedLpm;
            if (curSpeedKmh > 2.0f && smoothedLpm > 0.05f) {
                gs.fuelRangeKm = (gs.fuelCur / smoothedLpm) * (curSpeedKmh / 60.0f);
            }
        }
    }

    const bool changed = gs.truckControl != tc || gs.vehicle != veh || gs.rigidBody != rb;
    gs.truckControl = tc;
    gs.vehicle = veh;
    gs.rigidBody = rb;
    gs.addon = addon;
    gs.position = pos;
    gs.rotation = q;
    gs.forward = fwd;
    gs.velocity = vel;
    gs.speedKmh = curSpeedKmh;
    gs.valid = true;
    gs.error.clear();
    if (changed) {
        Log("game: TRUCK_CONTROL=%p vehicle=%p rigid=%p addon=%p", reinterpret_cast<void*>(tc),
            reinterpret_cast<void*>(veh), reinterpret_cast<void*>(rb),
            reinterpret_cast<void*>(addon));
    }
}

namespace {

struct SaveCandidate {
    std::wstring path;
    uint64_t mtime = 0;
    int slot = 0;
};

void CollectSaveCandidates(std::vector<SaveCandidate>& out, uint64_t& digest) {
    out.clear();
    digest = 1469598103934665603ULL;
    std::vector<std::wstring> remotes;
    RemoteDirs(remotes);
    static constexpr struct {
        const wchar_t* name;
        int slot;
    } kSlots[4] = {
        {L"CompleteSave.cfg", 0},
        {L"CompleteSave1.cfg", 1},
        {L"CompleteSave2.cfg", 2},
        {L"CompleteSave3.cfg", 3},
    };
    for (const std::wstring& remote : remotes) {
        for (const auto& entry : kSlots) {
            const std::wstring path = PathJoin(remote, entry.name);
            if (!FileExists(path)) continue;
            const uint64_t t = FileWriteTime(path);
            if (t == 0) continue;
            out.push_back(SaveCandidate{path, t, entry.slot});
            digest ^= t + 0x9e3779b97f4a7c15ULL + (digest << 6) + (digest >> 2);
            digest ^= static_cast<uint64_t>(entry.slot + 1);
        }
    }
}

uint64_t ParseSaveTimestampMs(const json& sslValue) {
    const auto it = sslValue.find("saveTime");
    if (it == sslValue.end() || !it->is_object()) return 0;
    const auto ts = it->find("timestamp");
    if (ts == it->end()) return 0;
    if (ts->is_number_unsigned() || ts->is_number_integer()) {
        return ts->get<uint64_t>();
    }
    if (ts->is_string()) {
        const std::string str = Trim(ts->get<std::string>());
        if (!str.empty()) {
            try {
                return std::stoull(str, nullptr, 0);
            } catch (...) {
            }
        }
    }
    return 0;
}

bool ParseSaveFile(const std::wstring& best, uint64_t bestTime, int slotIndex,
                   const StringTable* strings, SaveState& out) {
    out = SaveState{};
    out.slotIndex = slotIndex;

    std::ifstream in(Narrow(best).c_str(), std::ios::binary);
    if (!in.is_open()) return false;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (const size_t nul = text.find('\0'); nul != std::string::npos) text.resize(nul);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();

    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        Log("save: parse failed for %s", Narrow(best).c_str());
        return false;
    }
    const json* root = nullptr;
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (it.key().rfind("CompleteSave", 0) == 0 && it.value().is_object() &&
            it.value().contains("SslValue")) {
            root = &it.value();
            break;
        }
    }
    if (!root) {
        Log("save: no CompleteSave root in %s", Narrow(best).c_str());
        return false;
    }
    const json& s = (*root)["SslValue"];
    out.saveTimestampMs = ParseSaveTimestampMs(s);
    out.lastLevel = JsonString(s, "lastLoadedLevel");
    out.tracked = JsonString(s, "trackedObjective");
    out.gameTime = JsonFloat(s, "gameTime", -1.0f);
    if (const auto mit = s.find("metricSystem"); mit != s.end()) {
        if (mit->is_boolean()) out.metricSystem = mit->get<bool>();
        else if (mit->is_number_integer()) out.metricSystem = (mit->get<int>() == 0);
        else out.metricSystem = true;
    } else {
        out.metricSystem = true;
    }
    if (s.contains("waypoints") && s["waypoints"].is_object()) {
        for (auto it = s["waypoints"].begin(); it != s["waypoints"].end(); ++it) {
            if (!it.value().is_array()) continue;
            for (const auto& w : it.value()) {
                if (!w.is_object() || !w.contains("point") || !w["point"].is_object()) continue;
                const json& p = w["point"];
                Waypoint wp;
                wp.map = it.key();
                wp.x = JsonFloat(p, "x", 0.0f);
                wp.y = JsonFloat(p, "y", 0.0f);
                wp.z = JsonFloat(p, "z", 0.0f);
                wp.type = JsonInt(w, "type", 0);
                if (std::isfinite(wp.x) && std::isfinite(wp.y) && std::isfinite(wp.z)) {
                    out.waypoints.push_back(std::move(wp));
                }
            }
        }
    }
    if (s.contains("finishedObjs") && s["finishedObjs"].is_array()) {
        for (const auto& x : s["finishedObjs"]) {
            if (x.is_string()) out.finished.insert(x.get<std::string>());
        }
    }
    if (s.contains("discoveredObjectives") && s["discoveredObjectives"].is_array()) {
        for (const auto& x : s["discoveredObjectives"]) {
            if (x.is_string()) out.discovered.insert(x.get<std::string>());
        }
    }
    if (s.contains("cargoLoadingCounts") && s["cargoLoadingCounts"].is_object()) {
        for (auto it = s["cargoLoadingCounts"].begin(); it != s["cargoLoadingCounts"].end(); ++it) {
            if (!it.value().is_object()) continue;
            auto& bucket = out.cargoStock[it.key()];
            for (auto cit = it.value().begin(); cit != it.value().end(); ++cit) {
                if (cit.value().is_number_integer()) {
                    bucket[cit.key()] = cit.value().get<int>();
                }
            }
        }
    }
    if (s.contains("watchPointsData") && s["watchPointsData"].is_object()) {
        const json& wpd = s["watchPointsData"];
        if (wpd.contains("data") && wpd["data"].is_object()) {
            for (auto it = wpd["data"].begin(); it != wpd["data"].end(); ++it) {
                if (!it.value().is_object()) continue;
                auto& wpSet = out.discoveredWatchpoints[it.key()];
                for (auto wit = it.value().begin(); wit != it.value().end(); ++wit) {
                    if (wit.value().is_boolean() && wit.value().get<bool>()) {
                        wpSet.insert(wit.key());
                    }
                }
            }
        }
    }
    if (s.contains("upgradesGiverData") && s["upgradesGiverData"].is_object()) {
        for (auto it = s["upgradesGiverData"].begin(); it != s["upgradesGiverData"].end(); ++it) {
            if (!it.value().is_object()) continue;
            auto& upgSet = out.collectedUpgrades[it.key()];
            for (auto uit = it.value().begin(); uit != it.value().end(); ++uit) {
                // 0 = undiscovered, 1 = revealed on map (e.g. watchpoint), 2 = collected.
                if (uit.value().is_number_integer() && uit.value().get<int>() >= 2) {
                    upgSet.insert(uit.key());
                }
            }
        }
    }

    if (s.contains("objectiveStates") && s["objectiveStates"].is_object()) {
        for (auto it = s["objectiveStates"].begin(); it != s["objectiveStates"].end(); ++it) {
            const std::string id = it.key();
            const json& st = it.value();
            if (!st.is_object()) continue;
            const bool finished = JsonBool(st, "isFinished");
            if (finished && id != out.tracked) continue;
            ObjectiveState o;
            o.id = id;
            o.finished = finished;
            if (st.contains("stagesState") && st["stagesState"].is_array()) {
                const auto& stages = st["stagesState"];
                if (stages.size() <= 1) {
                    std::set<std::string> seen;
                    for (const auto& stage : stages) AddStage(stage, o, seen, strings);
                } else {
                    // Multi-stage save entries: pick the first stage that still has
                    // unfinished actions so earlier completed stages do not pollute
                    // the active stage's zones, cargo rows, or map.
                    ObjectiveState fallbackStage;
                    bool foundActiveStage = false;
                    for (const auto& stage : stages) {
                        ObjectiveState cand;
                        cand.id = id;
                        cand.finished = finished;
                        std::set<std::string> seen;
                        const bool hasUnfinished = AddStage(stage, cand, seen, strings);
                        if (hasUnfinished) {
                            o = std::move(cand);
                            foundActiveStage = true;
                            break;
                        }
                        if (!cand.zones.empty() || !cand.cargos.empty() || !cand.trucks.empty() ||
                            !cand.visits.empty() || cand.hasRepair) {
                            fallbackStage = std::move(cand);
                        }
                    }
                    if (!foundActiveStage) o = std::move(fallbackStage);
                }
            }
            if (o.zones.empty() && o.cargos.empty() && o.trucks.empty() && o.visits.empty() &&
                !o.hasRepair && !finished) {
                continue;
            }
            out.active.push_back(std::move(o));
        }
    }

    for (const auto& o : out.active) {
        if (o.id == out.tracked) {
            out.trackedMaps = o.activeMaps;
            out.trackedMap = (!out.lastLevel.empty() && o.activeMaps.count(out.lastLevel))
                                 ? out.lastLevel
                                 : o.map;
            out.trackedZones = o.zones;
            out.trackedProgress = o.progress;
            break;
        }
    }

    out.path = Narrow(best);
    out.mtime = bestTime;
    out.valid = true;
    return true;
}

}  // namespace

bool ReadSaveIfChanged(SaveState& out, uint64_t& lastMtime, const StringTable* strings) {
    try {
        static uint64_t s_lastDigest = 0;
        std::vector<SaveCandidate> cands;
        uint64_t digest = 0;
        CollectSaveCandidates(cands, digest);
        if (cands.empty()) return false;
        if (lastMtime != 0 && digest == s_lastDigest) return false;

        SaveState bestParsed;
        bool haveBest = false;
        for (const SaveCandidate& c : cands) {
            SaveState parsed;
            if (!ParseSaveFile(c.path, c.mtime, c.slot, strings, parsed)) continue;
            if (!haveBest) {
                bestParsed = std::move(parsed);
                haveBest = true;
                continue;
            }
            const bool bothHaveTs =
                bestParsed.saveTimestampMs > 0 && parsed.saveTimestampMs > 0;
            const bool newer = bothHaveTs
                                   ? (parsed.saveTimestampMs > bestParsed.saveTimestampMs ||
                                      (parsed.saveTimestampMs == bestParsed.saveTimestampMs &&
                                       parsed.mtime > bestParsed.mtime))
                                   : (parsed.mtime > bestParsed.mtime);
            if (newer) bestParsed = std::move(parsed);
        }
        if (!haveBest) return false;
        s_lastDigest = digest;
        const bool changed =
            (lastMtime == 0 || bestParsed.mtime != lastMtime || bestParsed.path != out.path);
        lastMtime = bestParsed.mtime;
        if (!changed) return false;
        out = std::move(bestParsed);
        return true;
    } catch (const std::exception& e) {
        Log("save: read exception: %s", e.what());
    } catch (...) {
        Log("save: read unknown exception");
    }
    return false;
}

bool ReadSave(SaveState& out, const StringTable* strings) {
    uint64_t ignored = 0;
    return ReadSaveIfChanged(out, ignored, strings);
}

namespace {

// ============================================================================
// Live SSL VM Mission / Save Reader (Steam Build 26218478)
// See docs/MEMORY_MAPPINGS.md for full verification notes.
// 100% read-only (ReadProcessMemory via ReadAt/ReadBytes), strictly bounds-
// checked, cycle-guarded, and resilient to concurrent SSL VM mutations.
// ============================================================================

constexpr uintptr_t kSslStringPoolRva = 0x2B38E58;
constexpr uint64_t kSslPtrMask = 0xFF00FFFFFFFFFFFFULL;

constexpr uint8_t kSslTagVoid = 0x00;
constexpr uint8_t kSslTagInt = 0x01;
constexpr uint8_t kSslTagBool = 0x02;
constexpr uint8_t kSslTagFloat = 0x03;
constexpr uint8_t kSslTagString = 0x10;
constexpr uint8_t kSslTagObject = 0x20;

constexpr int kSaveSystemNumFields = 33;
constexpr int kSaveObjectNumFields = 44;
constexpr int kTrackedCtrlNumFields = 4;
constexpr int kObjStatusStorageNumFields = 70;

bool IsUserPtr(uintptr_t p) {
    return p >= 0x100000ULL && p <= 0x7FFFFFFFFFFFULL && (p & 7ULL) == 0;
}

bool IsUserAddr(uintptr_t p) {
    return p >= 0x100000ULL && p <= 0x7FFFFFFFFFFFULL;
}

bool ReadBytes(uintptr_t addr, void* buf, size_t len) {
    if (!IsUserAddr(addr) || len == 0) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), buf, len,
                             &got) == TRUE &&
           got == len;
}

std::string ReadPoolString(uintptr_t poolBase, uint32_t off) {
    if (!IsUserPtr(poolBase) || off == 0 || off > 0x2000000U) return {};
    char tmp[96]{};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(poolBase + off), tmp,
                           sizeof(tmp) - 1, &got) ||
        got == 0) {
        return {};
    }
    tmp[got] = '\0';
    for (size_t i = 0; tmp[i]; ++i) {
        const unsigned char c = static_cast<unsigned char>(tmp[i]);
        if (c < 32 || c >= 127) return {};
    }
    return std::string(tmp);
}

// Read an embedded 24-byte s3d::string at addr:
//   +0x00 uint32 length
//   +0x04 uint32 isInline (nonzero -> char[16] at +0x08; zero -> const char* at +0x08)
bool ReadS3dString(uintptr_t addr, std::string& out) {
    out.clear();
    if (!IsUserAddr(addr)) return false;
    uint8_t raw[24]{};
    if (!ReadBytes(addr, raw, sizeof(raw))) return false;
    uint32_t len = 0;
    uint32_t isInline = 0;
    std::memcpy(&len, raw + 0, 4);
    std::memcpy(&isInline, raw + 4, 4);
    if (len > 4096) return false;
    if (len == 0) return true;
    if (isInline != 0) {
        if (len > 15) return false;
        out.assign(reinterpret_cast<const char*>(raw + 8), len);
        return true;
    }
    uintptr_t heapPtr = 0;
    std::memcpy(&heapPtr, raw + 8, 8);
    if (!IsUserAddr(heapPtr)) return false;
    std::string buf(len, '\0');
    if (!ReadBytes(heapPtr, buf.data(), len)) return false;
    out = std::move(buf);
    return true;
}

// Read an sslSTRING* (tag 0x10): embedded s3d::string starts at +0x08.
bool ReadSslStringObj(uintptr_t strObj, std::string& out) {
    if (!IsUserPtr(strObj)) return false;
    return ReadS3dString(strObj + 0x08, out);
}

struct SslVal {
    uint64_t raw = 0;
    uint8_t tag() const { return static_cast<uint8_t>((raw >> 48) & 0xFF); }
    uintptr_t ptr() const { return static_cast<uintptr_t>(raw & kSslPtrMask); }
    int32_t asInt() const {
        int32_t v = 0;
        std::memcpy(&v, &raw, 4);
        return v;
    }
    bool asBool() const { return (raw & 0xFF) != 0; }
    float asFloat() const {
        float v = 0.0f;
        std::memcpy(&v, &raw, 4);
        return v;
    }
};

struct SslObjHeader {
    int32_t refCount = 0;
    uint16_t flags = 0;
    uintptr_t classInfo = 0;
    int32_t numFields = 0;
    uint64_t nativeSizeFn = 0;
    std::string className;
};

bool ReadSslObjHeader(uintptr_t poolBase, uintptr_t obj, SslObjHeader& out) {
    out = SslObjHeader{};
    if (!IsUserPtr(obj)) return false;
    uint8_t hdr[0x20]{};
    if (!ReadBytes(obj, hdr, sizeof(hdr))) return false;
    std::memcpy(&out.refCount, hdr + 0x00, 4);
    std::memcpy(&out.flags, hdr + 0x10, 2);
    std::memcpy(&out.classInfo, hdr + 0x18, 8);
    if (out.refCount < 1 || out.refCount > 10'000'000) return false;
    if ((out.flags & 0x04) != 0) return false;  // destroyed
    if (!IsUserPtr(out.classInfo)) return false;

    uint32_t nameOff = 0;
    if (!ReadAt(out.classInfo + 0x18, nameOff)) return false;
    if (!ReadAt(out.classInfo + 0x90, out.numFields)) return false;
    if (!ReadAt(out.classInfo + 0x160, out.nativeSizeFn)) return false;
    if (out.numFields < 0 || out.numFields > 256) return false;
    out.className = ReadPoolString(poolBase, nameOff);
    return !out.className.empty();
}

bool ReadSslField(uintptr_t obj, int fieldIdx, SslVal& out) {
    if (!IsUserPtr(obj) || fieldIdx < 0 || fieldIdx >= 256) return false;
    return ReadAt(obj + 0x30 + static_cast<size_t>(fieldIdx) * 8, out.raw);
}

bool ReadFieldString(uintptr_t obj, int fieldIdx, std::string& out) {
    out.clear();
    SslVal v;
    if (!ReadSslField(obj, fieldIdx, v)) return false;
    if (v.tag() == kSslTagVoid) return true;
    if (v.tag() != kSslTagString) return false;
    if (v.ptr() == 0) return true;
    return ReadSslStringObj(v.ptr(), out);
}

bool ReadFieldInt(uintptr_t obj, int fieldIdx, int& out, int fallback = 0) {
    out = fallback;
    SslVal v;
    if (!ReadSslField(obj, fieldIdx, v)) return false;
    if (v.tag() != kSslTagInt) return false;
    out = v.asInt();
    return true;
}

bool ReadFieldBool(uintptr_t obj, int fieldIdx, bool& out, bool fallback = false) {
    out = fallback;
    SslVal v;
    if (!ReadSslField(obj, fieldIdx, v)) return false;
    if (v.tag() != kSslTagBool) return false;
    out = v.asBool();
    return true;
}

bool ReadFieldFloat(uintptr_t obj, int fieldIdx, float& out, float fallback = 0.0f) {
    out = fallback;
    SslVal v;
    if (!ReadSslField(obj, fieldIdx, v)) return false;
    if (v.tag() != kSslTagFloat) return false;
    const float f = v.asFloat();
    if (!std::isfinite(f)) return false;
    out = f;
    return true;
}

bool ReadFieldObj(uintptr_t obj, int fieldIdx, uintptr_t& outPtr) {
    outPtr = 0;
    SslVal v;
    if (!ReadSslField(obj, fieldIdx, v)) return false;
    if (v.tag() != kSslTagObject) return false;
    outPtr = v.ptr();
    return IsUserPtr(outPtr);
}

// Read sslARRAY<T> elements (verified: +0x40 = sslVAL* data, +0x48 = uint32 count).
bool ReadSslArray(uintptr_t poolBase, uintptr_t arrObj, std::vector<SslVal>& out,
                  uint32_t maxCount = 8192) {
    out.clear();
    SslObjHeader h;
    if (!ReadSslObjHeader(poolBase, arrObj, h) || h.className != "array") return false;
    uintptr_t dataPtr = 0;
    uint32_t count = 0;
    if (!ReadAt(arrObj + 0x40, dataPtr) || !ReadAt(arrObj + 0x48, count)) return false;
    if (count > maxCount) return false;
    if (count == 0) return true;
    if (!IsUserPtr(dataPtr)) return false;

    std::vector<uint64_t> raw(count);
    if (!ReadBytes(dataPtr, raw.data(), static_cast<size_t>(count) * sizeof(uint64_t))) {
        return false;
    }
    out.resize(count);
    for (uint32_t i = 0; i < count; ++i) out[i].raw = raw[i];
    return true;
}

// Read sslDICT<string, V> entries (verified: +0x40 = uint32 count, +0x48 = DictNode** buckets,
// +0x50 = uint32 bucketCount; DictNode: +0x00 next, +0x08 s3d::string key, +0x20 sslVAL value).
bool ReadSslDict(uintptr_t poolBase, uintptr_t dictObj,
                 std::vector<std::pair<std::string, SslVal>>& out, uint32_t maxEntries = 16384) {
    out.clear();
    SslObjHeader h;
    if (!ReadSslObjHeader(poolBase, dictObj, h) || h.className != "dict") return false;
    uint32_t count = 0;
    uintptr_t bucketsPtr = 0;
    uint32_t bucketCount = 0;
    if (!ReadAt(dictObj + 0x40, count) || !ReadAt(dictObj + 0x48, bucketsPtr) ||
        !ReadAt(dictObj + 0x50, bucketCount)) {
        return false;
    }
    if (count > maxEntries || bucketCount > 65536) return false;
    if (count == 0 || bucketCount == 0) return true;
    if (!IsUserPtr(bucketsPtr)) return false;

    std::vector<uintptr_t> buckets(bucketCount);
    if (!ReadBytes(bucketsPtr, buckets.data(),
                   static_cast<size_t>(bucketCount) * sizeof(uintptr_t))) {
        return false;
    }

    out.reserve(count);
    const uint32_t totalBudget = std::min<uint32_t>(count + 64, maxEntries);
    uint32_t visited = 0;
    for (uint32_t b = 0; b < bucketCount; ++b) {
        uintptr_t node = buckets[b];
        uint32_t chainSteps = 0;
        while (node != 0) {
            if (!IsUserPtr(node)) return false;
            if (++chainSteps > 256 || ++visited > totalBudget) return false;
            uint8_t raw[0x28]{};
            if (!ReadBytes(node, raw, sizeof(raw))) return false;
            uintptr_t next = 0;
            uint64_t valRaw = 0;
            std::memcpy(&next, raw + 0x00, 8);
            std::memcpy(&valRaw, raw + 0x20, 8);

            // Decode embedded s3d::string at node + 0x08
            std::string key;
            uint32_t klen = 0, kInline = 0;
            std::memcpy(&klen, raw + 0x08, 4);
            std::memcpy(&kInline, raw + 0x0C, 4);
            if (klen > 4096) return false;
            if (klen > 0) {
                if (kInline != 0) {
                    if (klen > 15) return false;
                    key.assign(reinterpret_cast<const char*>(raw + 0x10), klen);
                } else {
                    uintptr_t kptr = 0;
                    std::memcpy(&kptr, raw + 0x10, 8);
                    if (!IsUserAddr(kptr)) return false;
                    key.resize(klen);
                    if (!ReadBytes(kptr, key.data(), klen)) return false;
                }
            }
            out.emplace_back(std::move(key), SslVal{valRaw});
            node = next;
        }
    }
    return true;
}

void AddSslZoneStrings(uintptr_t poolBase, uintptr_t arrObj, std::vector<std::string>& out,
                       std::set<std::string>& seen) {
    std::vector<SslVal> elems;
    if (!ReadSslArray(poolBase, arrObj, elems, 256)) return;
    for (const SslVal& v : elems) {
        if (v.tag() != kSslTagString) continue;
        std::string rawStr;
        if (!ReadSslStringObj(v.ptr(), rawStr)) continue;
        std::string s = SplitGlobalZone(rawStr);
        if (!s.empty() && seen.insert(s).second) out.push_back(std::move(s));
    }
}

bool AddSslStage(uintptr_t poolBase, uintptr_t stageObj, ObjectiveState& o,
                 std::set<std::string>& seen, const StringTable* strings) {
    SslObjHeader sh;
    if (!ReadSslObjHeader(poolBase, stageObj, sh) || sh.className != "ObjectiveStageState" ||
        sh.numFields < 6 || sh.nativeSizeFn != 0) {
        return false;
    }

    bool hasUnfinished = false;
    std::vector<std::string> fallbackZones;
    std::set<std::string> fallbackSeen;
    std::string fallbackMap;
    std::set<std::string> neededCargos;

    auto recordMap = [&](const std::string& m, bool unfinished) {
        if (m.empty()) return;
        if (fallbackMap.empty()) fallbackMap = m;
        if (unfinished) {
            o.activeMaps.insert(m);
            if (o.map.empty()) o.map = m;
        }
    };

    // [0] cargoDeliveryActions: array<CargoAction>
    int nextActionId = static_cast<int>(o.cargos.size()) + 1;
    uintptr_t arrPtr = 0;
    if (ReadFieldObj(stageObj, 0, arrPtr)) {
        std::vector<SslVal> actions;
        if (ReadSslArray(poolBase, arrPtr, actions, 256)) {
            for (const SslVal& av : actions) {
                if (av.tag() != kSslTagObject) continue;
                SslObjHeader ah;
                if (!ReadSslObjHeader(poolBase, av.ptr(), ah) || ah.className != "CargoAction" ||
                    ah.numFields < 3 || ah.nativeSizeFn != 0) {
                    continue;
                }
                const int actionId = nextActionId++;
                std::string actionMap;
                ReadFieldString(av.ptr(), 1, actionMap);
                uintptr_t zonesArr = 0;
                const bool haveZones = ReadFieldObj(av.ptr(), 2, zonesArr);
                if (haveZones) AddSslZoneStrings(poolBase, zonesArr, fallbackZones, fallbackSeen);

                uintptr_t cargoStateObj = 0;
                if (ReadFieldObj(av.ptr(), 0, cargoStateObj)) {
                    SslObjHeader ch;
                    if (ReadSslObjHeader(poolBase, cargoStateObj, ch) &&
                        ch.className == "CargoPackState" && ch.numFields >= 3 &&
                        ch.nativeSizeFn == 0) {
                        std::string type;
                        int curVal = 0, aimVal = 0;
                        ReadFieldString(cargoStateObj, 0, type);
                        ReadFieldInt(cargoStateObj, 1, curVal, 0);
                        ReadFieldInt(cargoStateObj, 2, aimVal, 0);
                        const bool actionDone = (aimVal > 0 && curVal >= aimVal);
                        if (!actionDone) {
                            hasUnfinished = true;
                            if (haveZones) AddSslZoneStrings(poolBase, zonesArr, o.zones, seen);
                            if (!type.empty()) neededCargos.insert(type);
                        }
                        recordMap(actionMap, !actionDone);
                        if (!type.empty()) {
                            if (!o.progress.empty()) o.progress += ", ";
                            const std::string cname =
                                strings ? strings->CargoName(type) : PrettifyName(type);
                            o.progress +=
                                cname + " " + std::to_string(curVal) + "/" + std::to_string(aimVal);
                            if (haveZones) {
                                std::vector<SslVal> zVals;
                                if (ReadSslArray(poolBase, zonesArr, zVals, 256)) {
                                    for (const SslVal& zv : zVals) {
                                        if (zv.tag() != kSslTagString) continue;
                                        std::string rawZ;
                                        if (!ReadSslStringObj(zv.ptr(), rawZ)) continue;
                                        std::string zMap;
                                        std::string zname = SplitGlobalZone(rawZ, &zMap);
                                        if (zname.empty()) continue;
                                        CargoNeed cn;
                                        cn.map = !actionMap.empty() ? actionMap : zMap;
                                        cn.zone = std::move(zname);
                                        cn.cargo = type;
                                        cn.cur = curVal;
                                        cn.aim = aimVal;
                                        cn.actionId = actionId;
                                        o.cargos.push_back(std::move(cn));
                                    }
                                }
                            }
                        }
                    } else {
                        recordMap(actionMap, true);
                    }
                } else {
                    recordMap(actionMap, true);
                }
            }
        }
    }

    // [1] truckDeliveryStates: array<TruckDeliveryState>
    // TruckDeliveryState (inherits TruckObjectiveStateBase):
    //   [0] truckId, [1] deliveryZones, [2] mapDelivery, [3] isDelivered
    if (ReadFieldObj(stageObj, 1, arrPtr)) {
        std::vector<SslVal> deliveries;
        if (ReadSslArray(poolBase, arrPtr, deliveries, 256)) {
            for (const SslVal& dv : deliveries) {
                if (dv.tag() != kSslTagObject) continue;
                SslObjHeader dh;
                if (!ReadSslObjHeader(poolBase, dv.ptr(), dh) ||
                    dh.className != "TruckDeliveryState" || dh.numFields < 4 ||
                    dh.nativeSizeFn != 0) {
                    continue;
                }
                std::string truck, deliveryMap;
                bool delivered = false;
                ReadFieldString(dv.ptr(), 0, truck);
                ReadFieldString(dv.ptr(), 2, deliveryMap);
                ReadFieldBool(dv.ptr(), 3, delivered, false);
                uintptr_t zonesArr = 0;
                const bool haveZones = ReadFieldObj(dv.ptr(), 1, zonesArr);
                if (haveZones) AddSslZoneStrings(poolBase, zonesArr, fallbackZones, fallbackSeen);
                if (!delivered) {
                    hasUnfinished = true;
                    if (haveZones) AddSslZoneStrings(poolBase, zonesArr, o.zones, seen);
                }
                recordMap(deliveryMap, !delivered);
                if (!truck.empty()) {
                    if (!o.progress.empty()) o.progress += ", ";
                    o.progress += PrettifyName(truck);
                    o.progress += delivered ? " delivered" : " not delivered";
                    if (haveZones) {
                        std::vector<SslVal> zVals;
                        if (ReadSslArray(poolBase, zonesArr, zVals, 256)) {
                            for (const SslVal& zv : zVals) {
                                if (zv.tag() != kSslTagString) continue;
                                std::string rawZ;
                                if (!ReadSslStringObj(zv.ptr(), rawZ)) continue;
                                std::string zMap;
                                std::string zname = SplitGlobalZone(rawZ, &zMap);
                                if (zname.empty()) continue;
                                TruckNeed tn;
                                tn.map = !deliveryMap.empty() ? deliveryMap : zMap;
                                tn.zone = std::move(zname);
                                tn.truckId = truck;
                                tn.delivered = delivered;
                                o.trucks.push_back(std::move(tn));
                            }
                        }
                    }
                }
            }
        }
    }

    // [2] truckRepairStates: array<TruckRepairState>
    // TruckRepairState (inherits TruckObjectiveStateBase):
    //   [0] truckId, [1] isRepaired, [2] isRefueled
    if (ReadFieldObj(stageObj, 2, arrPtr)) {
        std::vector<SslVal> repairs;
        if (ReadSslArray(poolBase, arrPtr, repairs, 256)) {
            for (const SslVal& rv : repairs) {
                if (rv.tag() != kSslTagObject) continue;
                SslObjHeader rh;
                if (!ReadSslObjHeader(poolBase, rv.ptr(), rh) ||
                    rh.className != "TruckRepairState" || rh.numFields < 3 ||
                    rh.nativeSizeFn != 0) {
                    continue;
                }
                std::string truck;
                bool repaired = false, refueled = false;
                ReadFieldString(rv.ptr(), 0, truck);
                ReadFieldBool(rv.ptr(), 1, repaired, false);
                ReadFieldBool(rv.ptr(), 2, refueled, false);
                o.hasRepair = true;
                if (!repaired || !refueled) {
                    hasUnfinished = true;
                    if (!o.progress.empty()) o.progress += ", ";
                    const std::string label =
                        truck.empty() ? std::string("Vehicle") : PrettifyName(truck);
                    if (!repaired && !refueled) o.progress += label + " needs repair & refuel";
                    else if (!repaired) o.progress += label + " needs repair";
                    else o.progress += label + " needs refuel";
                }
            }
        }
    }

    // [3] cargoSpawnState: array<SpawnPhysicalCargoSettings>
    // SpawnPhysicalCargoSettings: [2] zone (ZoneGlobalIdentificator), [3] cargos (array<CargoPack>)
    if (ReadFieldObj(stageObj, 3, arrPtr)) {
        std::vector<SslVal> spawns;
        if (ReadSslArray(poolBase, arrPtr, spawns, 256)) {
            for (const SslVal& sv : spawns) {
                if (sv.tag() != kSslTagObject) continue;
                SslObjHeader sph;
                if (!ReadSslObjHeader(poolBase, sv.ptr(), sph) ||
                    sph.className != "SpawnPhysicalCargoSettings" || sph.numFields < 5 ||
                    sph.nativeSizeFn != 0) {
                    continue;
                }
                uintptr_t zobj = 0;
                if (!ReadFieldObj(sv.ptr(), 2, zobj)) continue;
                SslObjHeader zh;
                if (!ReadSslObjHeader(poolBase, zobj, zh) ||
                    zh.className != "ZoneGlobalIdentificator" || zh.numFields < 3 ||
                    zh.nativeSizeFn != 0) {
                    continue;
                }
                std::string gId, spMap, zLocal, gMap;
                ReadFieldString(zobj, 0, gId);
                ReadFieldString(zobj, 1, spMap);
                ReadFieldString(zobj, 2, zLocal);
                if (zLocal.empty() && !gId.empty()) zLocal = SplitGlobalZone(gId, &gMap);
                else if (!gId.empty()) SplitGlobalZone(gId, &gMap);
                if (spMap.empty()) spMap = gMap;
                if (zLocal.empty()) continue;

                bool spawnNeeded = neededCargos.empty() && o.cargos.empty();
                uintptr_t cargosArr = 0;
                if (!spawnNeeded && ReadFieldObj(sv.ptr(), 3, cargosArr)) {
                    std::vector<SslVal> cgs;
                    if (ReadSslArray(poolBase, cargosArr, cgs, 64)) {
                        for (const SslVal& cv : cgs) {
                            if (cv.tag() != kSslTagObject) continue;
                            SslObjHeader cph;
                            if (!ReadSslObjHeader(poolBase, cv.ptr(), cph) ||
                                cph.className != "CargoPack" || cph.numFields < 1 ||
                                cph.nativeSizeFn != 0) {
                                continue;
                            }
                            std::string cname;
                            ReadFieldString(cv.ptr(), 0, cname);
                            if (!cname.empty() && neededCargos.count(cname)) {
                                spawnNeeded = true;
                                break;
                            }
                        }
                    }
                }
                if (fallbackSeen.insert(zLocal).second) fallbackZones.push_back(zLocal);
                if (spawnNeeded) {
                    recordMap(spMap, true);
                    if (seen.insert(zLocal).second) o.zones.push_back(std::move(zLocal));
                }
            }
        }
    }

    // [4] visitAllZonesState & [5] makeActionInZone: both VisitAllZonesState
    // VisitAllZonesState: [0] map, [1] zoneStates (array<ZoneVisitState>)
    // ZoneVisitState: [0] zone, [1] isVisited, [4] hideZone
    auto addVisitAllZones = [&](int fieldIdx) {
        uintptr_t vObj = 0;
        if (!ReadFieldObj(stageObj, fieldIdx, vObj)) return;
        SslObjHeader vh;
        if (!ReadSslObjHeader(poolBase, vObj, vh) || vh.className != "VisitAllZonesState" ||
            vh.numFields < 2 || vh.nativeSizeFn != 0) {
            return;
        }
        std::string visitMap;
        ReadFieldString(vObj, 0, visitMap);
        if (fallbackMap.empty() && !visitMap.empty()) fallbackMap = visitMap;
        uintptr_t zsArr = 0;
        if (!ReadFieldObj(vObj, 1, zsArr)) return;
        std::vector<SslVal> zStates;
        if (!ReadSslArray(poolBase, zsArr, zStates, 256)) return;
        for (const SslVal& zv : zStates) {
            if (zv.tag() != kSslTagObject) continue;
            SslObjHeader zvh;
            if (!ReadSslObjHeader(poolBase, zv.ptr(), zvh) ||
                zvh.className != "ZoneVisitState" || zvh.numFields < 5 ||
                zvh.nativeSizeFn != 0) {
                continue;
            }
            bool visited = false, hideZone = false;
            std::string rawZone;
            ReadFieldString(zv.ptr(), 0, rawZone);
            ReadFieldBool(zv.ptr(), 1, visited, false);
            ReadFieldBool(zv.ptr(), 4, hideZone, false);
            if (hideZone) continue;
            std::string zMap;
            std::string s = SplitGlobalZone(rawZone, &zMap);
            if (s.empty()) continue;
            const std::string effMap = !visitMap.empty() ? visitMap : zMap;
            VisitNeed vn;
            vn.map = effMap;
            vn.zone = s;
            vn.visited = visited;
            o.visits.push_back(std::move(vn));
            if (fallbackSeen.insert(s).second) fallbackZones.push_back(s);
            if (!visited) {
                hasUnfinished = true;
                recordMap(effMap, true);
                if (seen.insert(s).second) o.zones.push_back(std::move(s));
            }
        }
    };
    addVisitAllZones(4);
    addVisitAllZones(5);

    if (o.zones.empty() && !fallbackZones.empty()) o.zones = std::move(fallbackZones);
    if (o.map.empty() && !fallbackMap.empty()) o.map = std::move(fallbackMap);
    return hasUnfinished;
}

struct LiveSslCache {
    std::mutex mu;
    uintptr_t poolBase = 0;
    uint32_t offSaveSystem = 0;
    uint32_t offTrackedCtrl = 0;
    std::vector<uintptr_t> clsSaveSystemCands;
    std::vector<uintptr_t> clsTrackedCtrlCands;
    uintptr_t saveSystemObj = 0;
    uintptr_t trackedCtrlObj = 0;
    std::chrono::steady_clock::time_point lastScan{};
    bool loggedAttach = false;
    bool loggedCtrlAttach = false;
};

LiveSslCache g_sslCache;

bool ValidateSaveSystem(uintptr_t poolBase, uintptr_t obj, int& slotOut, uintptr_t& saveObjOut) {
    slotOut = 0;
    saveObjOut = 0;
    SslObjHeader h;
    if (!ReadSslObjHeader(poolBase, obj, h) || h.className != "SaveSystem" ||
        h.numFields != kSaveSystemNumFields || h.nativeSizeFn != 0) {
        return false;
    }
    float checkInterval = 0.0f;
    if (!ReadFieldFloat(obj, 0, checkInterval) || checkInterval <= 0.0f || checkInterval > 1000.0f) {
        return false;
    }
    int curSlot = -1;
    if (!ReadFieldInt(obj, 10, curSlot, -1) || curSlot < 0 || curSlot > 15) return false;

    uintptr_t emptySave = 0;
    if (!ReadFieldObj(obj, 28, emptySave)) return false;
    SslObjHeader eh;
    if (!ReadSslObjHeader(poolBase, emptySave, eh) || eh.className != "SaveObject" ||
        eh.numFields != kSaveObjectNumFields || eh.nativeSizeFn != 0) {
        return false;
    }

    uintptr_t savesArr = 0;
    if (!ReadFieldObj(obj, 6, savesArr)) return false;
    std::vector<SslVal> saves;
    if (!ReadSslArray(poolBase, savesArr, saves, 16) || saves.empty()) return false;
    if (static_cast<size_t>(curSlot) >= saves.size()) return false;
    if (saves[static_cast<size_t>(curSlot)].tag() != kSslTagObject) return false;

    const uintptr_t activeSave = saves[static_cast<size_t>(curSlot)].ptr();
    SslObjHeader ah;
    if (!ReadSslObjHeader(poolBase, activeSave, ah) || ah.className != "SaveObject" ||
        ah.numFields != kSaveObjectNumFields || ah.nativeSizeFn != 0) {
        return false;
    }
    slotOut = curSlot;
    saveObjOut = activeSave;
    return true;
}

bool ValidateTrackedCtrl(uintptr_t poolBase, uintptr_t obj, uintptr_t& mngOut) {
    mngOut = 0;
    SslObjHeader h;
    if (!ReadSslObjHeader(poolBase, obj, h) || h.className != "TrackedObjectivesController" ||
        h.numFields != kTrackedCtrlNumFields || h.nativeSizeFn != 0) {
        return false;
    }
    bool enabled = false;
    if (!ReadFieldBool(obj, 1, enabled, false)) return false;
    uintptr_t mng = 0;
    if (!ReadFieldObj(obj, 2, mng)) return false;
    SslObjHeader mh;
    if (!ReadSslObjHeader(poolBase, mng, mh) || mh.className != "ObjectiveStatusStorage" ||
        mh.numFields != kObjStatusStorageNumFields || mh.nativeSizeFn != 0) {
        return false;
    }
    // Bi-directional pointer invariant: ObjectiveStatusStorage[49] (trackedObjectiveCtrl) == obj.
    uintptr_t backPtr = 0;
    if (!ReadFieldObj(mng, 49, backPtr) || backPtr != obj) return false;

    SslVal trk;
    if (!ReadSslField(obj, 3, trk) ||
        (trk.tag() != kSslTagString && trk.tag() != kSslTagVoid)) {
        return false;
    }
    mngOut = mng;
    return true;
}

bool ResolveSslPoolOffsets(uintptr_t poolBase, uint32_t& offSaveSystem, uint32_t& offTrackedCtrl) {
    if (offSaveSystem != 0 && offTrackedCtrl != 0) return true;
    if (!IsUserPtr(poolBase)) return false;
    constexpr size_t kPoolScanMax = 12u << 20;
    constexpr size_t kPoolChunk = 1u << 20;
    std::vector<uint8_t> pbuf(kPoolChunk + 128);
    constexpr const char* kNameSave = "SaveSystem";
    constexpr const char* kNameCtrl = "TrackedObjectivesController";
    const size_t lenSave = std::strlen(kNameSave);
    const size_t lenCtrl = std::strlen(kNameCtrl);

    for (size_t off = 0; off < kPoolScanMax; off += kPoolChunk) {
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(poolBase + off),
                               pbuf.data(), kPoolChunk + 64, &got) ||
            got < 8) {
            break;
        }
        const size_t end = std::min<size_t>(kPoolChunk, got - 1);
        for (size_t i = 1; i < end; ++i) {
            if (pbuf[i - 1] != 0) continue;
            if (offSaveSystem == 0 && i + lenSave < got && pbuf[i + lenSave] == 0 &&
                std::memcmp(pbuf.data() + i, kNameSave, lenSave) == 0) {
                offSaveSystem = static_cast<uint32_t>(off + i);
            } else if (offTrackedCtrl == 0 && i + lenCtrl < got && pbuf[i + lenCtrl] == 0 &&
                       std::memcmp(pbuf.data() + i, kNameCtrl, lenCtrl) == 0) {
                offTrackedCtrl = static_cast<uint32_t>(off + i);
            }
        }
        if (offSaveSystem != 0 && offTrackedCtrl != 0) break;
        if (got < kPoolChunk) break;
    }
    return offSaveSystem != 0;
}

void ScanForSslRoots(LiveSslCache& cache, bool needSaveSys, bool needTrackedCtrl) {
    if (!needSaveSys && !needTrackedCtrl) return;
    if (!ResolveSslPoolOffsets(cache.poolBase, cache.offSaveSystem, cache.offTrackedCtrl)) return;

    struct MemRegion {
        uintptr_t baseAddr;
        size_t size;
    };
    std::vector<MemRegion> regions;
    {
        uintptr_t cur = 0x100000ULL;
        MEMORY_BASIC_INFORMATION mbi{};
        size_t totalBytes = 0;
        while (cur < 0x7FFF00000000ULL &&
               VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == sizeof(mbi)) {
            const uintptr_t regBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            const size_t regSize = mbi.RegionSize;
            if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
                mbi.Protect == PAGE_READWRITE && regSize >= 0x1000 && regSize <= (64u << 20)) {
                regions.push_back(MemRegion{regBase, regSize});
                totalBytes += regSize;
                if (totalBytes >= (2048ULL << 20)) break;
            }
            if (regBase + regSize <= cur) break;
            cur = regBase + regSize;
        }
    }

    const bool scanSaveCls = needSaveSys && cache.clsSaveSystemCands.empty();
    const bool scanCtrlCls =
        needTrackedCtrl && cache.offTrackedCtrl != 0 && cache.clsTrackedCtrlCands.empty();

    std::vector<uint8_t> chunk;
    if (scanSaveCls || scanCtrlCls) {
        for (const auto& reg : regions) {
            chunk.resize(reg.size);
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(reg.baseAddr),
                                   chunk.data(), reg.size, &got) ||
                got < 0x170) {
                continue;
            }
            for (size_t off = 0; off + 0x168 <= got; off += 8) {
                uint32_t nameOff = 0;
                std::memcpy(&nameOff, chunk.data() + off + 0x18, 4);
                const bool isSave = scanSaveCls && nameOff == cache.offSaveSystem;
                const bool isCtrl = scanCtrlCls && nameOff == cache.offTrackedCtrl;
                if (!isSave && !isCtrl) continue;
                int32_t refc = 0, nFields = 0;
                uint64_t vmPtr = 0, nativeSizeFn = 0;
                std::memcpy(&refc, chunk.data() + off + 0x00, 4);
                std::memcpy(&vmPtr, chunk.data() + off + 0x38, 8);
                std::memcpy(&nFields, chunk.data() + off + 0x90, 4);
                std::memcpy(&nativeSizeFn, chunk.data() + off + 0x160, 8);
                if (refc < 1 || refc > 1'000'000 || !IsUserPtr(static_cast<uintptr_t>(vmPtr)) ||
                    nativeSizeFn != 0) {
                    continue;
                }
                if (isSave && nFields == kSaveSystemNumFields &&
                    cache.clsSaveSystemCands.size() < 8) {
                    cache.clsSaveSystemCands.push_back(reg.baseAddr + off);
                } else if (isCtrl && nFields == kTrackedCtrlNumFields &&
                           cache.clsTrackedCtrlCands.size() < 8) {
                    cache.clsTrackedCtrlCands.push_back(reg.baseAddr + off);
                }
            }
        }
    }

    auto matchesAny = [](uintptr_t ci, const std::vector<uintptr_t>& cands) -> bool {
        for (uintptr_t c : cands) {
            if (c == ci) return true;
        }
        return false;
    };

    const bool findSave = needSaveSys && !cache.clsSaveSystemCands.empty();
    const bool findCtrl = needTrackedCtrl && !cache.clsTrackedCtrlCands.empty();
    if (!findSave && !findCtrl) return;

    uintptr_t bestCtrl = 0;
    bool bestCtrlEnabled = false;

    for (const auto& reg : regions) {
        if ((!findSave || cache.saveSystemObj != 0) && (!findCtrl || bestCtrlEnabled)) break;
        chunk.resize(reg.size);
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(reg.baseAddr),
                               chunk.data(), reg.size, &got) ||
            got < 0x38) {
            continue;
        }
        for (size_t off = 0; off + 0x30 <= got; off += 8) {
            uint64_t ci = 0;
            std::memcpy(&ci, chunk.data() + off + 0x18, 8);
            if (ci == 0) continue;
            const bool candSave = findSave && cache.saveSystemObj == 0 &&
                                  matchesAny(static_cast<uintptr_t>(ci), cache.clsSaveSystemCands);
            const bool candCtrl = findCtrl && !bestCtrlEnabled &&
                                  matchesAny(static_cast<uintptr_t>(ci), cache.clsTrackedCtrlCands);
            if (!candSave && !candCtrl) continue;
            int32_t refc = 0;
            uint16_t flags = 0;
            std::memcpy(&refc, chunk.data() + off + 0x00, 4);
            std::memcpy(&flags, chunk.data() + off + 0x10, 2);
            if (refc < 1 || refc > 10'000'000 || (flags & 0x04) != 0) continue;
            const uintptr_t addr = reg.baseAddr + off;
            if (candSave) {
                int slot = 0;
                uintptr_t saveObj = 0;
                if (ValidateSaveSystem(cache.poolBase, addr, slot, saveObj)) {
                    cache.saveSystemObj = addr;
                }
            } else if (candCtrl) {
                uintptr_t mng = 0;
                if (ValidateTrackedCtrl(cache.poolBase, addr, mng)) {
                    bool enabled = false;
                    ReadFieldBool(addr, 1, enabled, false);
                    if (enabled || bestCtrl == 0) {
                        bestCtrl = addr;
                        bestCtrlEnabled = enabled;
                    }
                }
            }
        }
    }
    if (findCtrl && bestCtrl != 0) {
        cache.trackedCtrlObj = bestCtrl;
    }
}

void PopulateObjectiveStatesFromDict(uintptr_t poolBase, uintptr_t objDictPtr,
                                     const StringTable* strings, SaveState& out) {
    out.active.clear();
    std::vector<std::pair<std::string, SslVal>> entries;
    if (!ReadSslDict(poolBase, objDictPtr, entries, 4096)) return;

    for (const auto& [key, val] : entries) {
        if (val.tag() != kSslTagObject) continue;
        SslObjHeader oh;
        if (!ReadSslObjHeader(poolBase, val.ptr(), oh) || oh.className != "ObjectiveState" ||
            oh.numFields < 4 || oh.nativeSizeFn != 0) {
            continue;
        }
        std::string id = key;
        if (id.empty()) ReadFieldString(val.ptr(), 0, id);
        if (id.empty()) continue;

        bool finished = false;
        ReadFieldBool(val.ptr(), 2, finished, false);
        if (finished && id != out.tracked) continue;

        ObjectiveState o;
        o.id = id;
        o.finished = finished;

        uintptr_t stagesArr = 0;
        if (ReadFieldObj(val.ptr(), 3, stagesArr)) {
            std::vector<SslVal> stages;
            if (ReadSslArray(poolBase, stagesArr, stages, 64)) {
                if (stages.size() <= 1) {
                    std::set<std::string> seen;
                    for (const SslVal& st : stages) {
                        if (st.tag() == kSslTagObject) {
                            AddSslStage(poolBase, st.ptr(), o, seen, strings);
                        }
                    }
                } else {
                    ObjectiveState fallbackStage;
                    bool foundActiveStage = false;
                    for (const SslVal& st : stages) {
                        if (st.tag() != kSslTagObject) continue;
                        ObjectiveState cand;
                        cand.id = id;
                        cand.finished = finished;
                        std::set<std::string> seen;
                        const bool hasUnfinished =
                            AddSslStage(poolBase, st.ptr(), cand, seen, strings);
                        if (hasUnfinished) {
                            o = std::move(cand);
                            foundActiveStage = true;
                            break;
                        }
                        if (!cand.zones.empty() || !cand.cargos.empty() || !cand.trucks.empty() ||
                            !cand.visits.empty() || cand.hasRepair) {
                            fallbackStage = std::move(cand);
                        }
                    }
                    if (!foundActiveStage) o = std::move(fallbackStage);
                }
            }
        }
        if (o.zones.empty() && o.cargos.empty() && o.trucks.empty() && o.visits.empty() &&
            !o.hasRepair && !finished) {
            continue;
        }
        out.active.push_back(std::move(o));
    }
}

}  // namespace

bool ReadLiveSave(uintptr_t base, SaveState& out, const StringTable* strings,
                  bool forceRescanCtrl, bool* hasLiveWaypoints) {
    if (hasLiveWaypoints) *hasLiveWaypoints = false;
    if (base == 0) return false;
    try {
        std::lock_guard<std::mutex> lock(g_sslCache.mu);

        uintptr_t poolBase = 0;
        if (!ReadAt(base + kSslStringPoolRva, poolBase) || !IsUserPtr(poolBase)) return false;
        if (poolBase != g_sslCache.poolBase) {
            g_sslCache.poolBase = poolBase;
            g_sslCache.offSaveSystem = 0;
            g_sslCache.offTrackedCtrl = 0;
            g_sslCache.clsSaveSystemCands.clear();
            g_sslCache.clsTrackedCtrlCands.clear();
            g_sslCache.saveSystemObj = 0;
            g_sslCache.trackedCtrlObj = 0;
            g_sslCache.loggedAttach = false;
            g_sslCache.loggedCtrlAttach = false;
        }

        int slotIndex = 0;
        uintptr_t saveObj = 0;
        bool saveValid = g_sslCache.saveSystemObj != 0 &&
                         ValidateSaveSystem(poolBase, g_sslCache.saveSystemObj, slotIndex, saveObj);
        if (!saveValid) g_sslCache.saveSystemObj = 0;

        uintptr_t objStatusMng = 0;
        bool ctrlValid = g_sslCache.trackedCtrlObj != 0 &&
                         ValidateTrackedCtrl(poolBase, g_sslCache.trackedCtrlObj, objStatusMng);
        if (!ctrlValid) g_sslCache.trackedCtrlObj = 0;

        const auto now = std::chrono::steady_clock::now();
        const bool scanDue = (now - g_sslCache.lastScan) >= std::chrono::seconds(2);
        const bool needSave = !saveValid;
        const bool needCtrl = !ctrlValid && (forceRescanCtrl || scanDue);
        if ((needSave && (scanDue || forceRescanCtrl)) || needCtrl) {
            g_sslCache.lastScan = now;
            ScanForSslRoots(g_sslCache, needSave, !ctrlValid);
            if (g_sslCache.saveSystemObj != 0) {
                saveValid =
                    ValidateSaveSystem(poolBase, g_sslCache.saveSystemObj, slotIndex, saveObj);
                if (!saveValid) g_sslCache.saveSystemObj = 0;
            }
            if (g_sslCache.trackedCtrlObj != 0) {
                ctrlValid =
                    ValidateTrackedCtrl(poolBase, g_sslCache.trackedCtrlObj, objStatusMng);
                if (!ctrlValid) g_sslCache.trackedCtrlObj = 0;
            }
        }

        if (!saveValid && !ctrlValid) return false;

        SaveState fresh;
        fresh.slotIndex = slotIndex;
        fresh.gameTime = -1.0f;
        fresh.metricSystem = true;
        fresh.fromLiveMemory = true;
        fresh.path = "live://slot" + std::to_string(slotIndex);

        uintptr_t fallbackObjStatesDict = 0;
        if (saveValid) {
            ReadFieldString(saveObj, 5, fresh.lastLevel);
            ReadFieldFloat(saveObj, 7, fresh.gameTime, -1.0f);
            int metricEnum = 0;
            if (ReadFieldInt(saveObj, 13, metricEnum, 0)) {
                fresh.metricSystem = (metricEnum == 0);  // MetricSystems::SI == 0
            }
            ReadFieldString(saveObj, 21, fresh.tracked);
            ReadFieldObj(saveObj, 17, fallbackObjStatesDict);

            // [18] finishedObjs: array<string>
            uintptr_t arrPtr = 0;
            if (ReadFieldObj(saveObj, 18, arrPtr)) {
                std::vector<SslVal> arr;
                if (ReadSslArray(poolBase, arrPtr, arr, 4096)) {
                    for (const SslVal& v : arr) {
                        if (v.tag() != kSslTagString) continue;
                        std::string s;
                        if (ReadSslStringObj(v.ptr(), s) && !s.empty()) fresh.finished.insert(s);
                    }
                }
            }

            // [20] discoveredObjectives: array<string>
            if (ReadFieldObj(saveObj, 20, arrPtr)) {
                std::vector<SslVal> arr;
                if (ReadSslArray(poolBase, arrPtr, arr, 4096)) {
                    for (const SslVal& v : arr) {
                        if (v.tag() != kSslTagString) continue;
                        std::string s;
                        if (ReadSslStringObj(v.ptr(), s) && !s.empty()) fresh.discovered.insert(s);
                    }
                }
            }

            // [25] watchPointsData: WatchpointsOpenedStatus -> [0] data: dict<string, dict<string, bool>>
            uintptr_t wpdObj = 0;
            if (ReadFieldObj(saveObj, 25, wpdObj)) {
                SslObjHeader wh;
                uintptr_t wpdDict = 0;
                if (ReadSslObjHeader(poolBase, wpdObj, wh) &&
                    wh.className == "WatchpointsOpenedStatus" && wh.numFields >= 1 &&
                    wh.nativeSizeFn == 0 && ReadFieldObj(wpdObj, 0, wpdDict)) {
                    std::vector<std::pair<std::string, SslVal>> outer;
                    if (ReadSslDict(poolBase, wpdDict, outer, 512)) {
                        for (const auto& [lvl, v] : outer) {
                            if (v.tag() != kSslTagObject) continue;
                            std::vector<std::pair<std::string, SslVal>> inner;
                            if (!ReadSslDict(poolBase, v.ptr(), inner, 256)) continue;
                            auto& wpSet = fresh.discoveredWatchpoints[lvl];
                            for (const auto& [wid, wv] : inner) {
                                if (wv.tag() == kSslTagBool && wv.asBool() && !wid.empty()) {
                                    wpSet.insert(wid);
                                }
                            }
                        }
                    }
                }
            }

            // [26] upgradesGiverData: dict<string, dict<string, int>> (>= 2 collected)
            uintptr_t dictPtr = 0;
            if (ReadFieldObj(saveObj, 26, dictPtr)) {
                std::vector<std::pair<std::string, SslVal>> outer;
                if (ReadSslDict(poolBase, dictPtr, outer, 512)) {
                    for (const auto& [lvl, v] : outer) {
                        if (v.tag() != kSslTagObject) continue;
                        std::vector<std::pair<std::string, SslVal>> inner;
                        if (!ReadSslDict(poolBase, v.ptr(), inner, 256)) continue;
                        auto& upgSet = fresh.collectedUpgrades[lvl];
                        for (const auto& [uid, uv] : inner) {
                            if (uv.tag() == kSslTagInt && uv.asInt() >= 2 && !uid.empty()) {
                                upgSet.insert(uid);
                            }
                        }
                    }
                }
            }

            // [29] cargoLoadingCounts: dict<string, dict<string, int>>
            if (ReadFieldObj(saveObj, 29, dictPtr)) {
                std::vector<std::pair<std::string, SslVal>> outer;
                if (ReadSslDict(poolBase, dictPtr, outer, 4096)) {
                    for (const auto& [zoneKey, v] : outer) {
                        if (v.tag() != kSslTagObject) continue;
                        std::vector<std::pair<std::string, SslVal>> inner;
                        if (!ReadSslDict(poolBase, v.ptr(), inner, 128)) continue;
                        auto& bucket = fresh.cargoStock[zoneKey];
                        for (const auto& [cargoType, cv] : inner) {
                            if (cv.tag() == kSslTagInt && !cargoType.empty()) {
                                bucket[cargoType] = cv.asInt();
                            }
                        }
                    }
                }
            }

            // [31] waypoints: dict<string, array<MinimapPointInfo>> — check whether any exist
            if (hasLiveWaypoints && ReadFieldObj(saveObj, 31, dictPtr)) {
                std::vector<std::pair<std::string, SslVal>> wpMaps;
                if (ReadSslDict(poolBase, dictPtr, wpMaps, 256)) {
                    for (const auto& [lvl, v] : wpMaps) {
                        if (v.tag() != kSslTagObject) continue;
                        uint32_t cnt = 0;
                        if (ReadAt(v.ptr() + 0x48, cnt) && cnt > 0 && cnt < 256) {
                            *hasLiveWaypoints = true;
                            break;
                        }
                    }
                }
            }
        }

        // Overlay authoritative real-time mission state from TrackedObjectivesController ->
        // ObjectiveStatusStorage (the live objects SnowRunner's own HUD reads).
        uintptr_t activeObjStatesDict = fallbackObjStatesDict;
        if (ctrlValid) {
            std::string ctrlTracked;
            if (ReadFieldString(g_sslCache.trackedCtrlObj, 3, ctrlTracked)) {
                fresh.tracked = std::move(ctrlTracked);
            }
            if (fresh.lastLevel.empty()) {
                ReadFieldString(objStatusMng, 69, fresh.lastLevel);
            }

            // [41] objFinished: dict<string, bool>
            uintptr_t finDict = 0;
            if (ReadFieldObj(objStatusMng, 41, finDict)) {
                std::vector<std::pair<std::string, SslVal>> finEntries;
                if (ReadSslDict(poolBase, finDict, finEntries, 4096)) {
                    fresh.finished.clear();
                    for (const auto& [oid, v] : finEntries) {
                        if (v.tag() == kSslTagBool && v.asBool() && !oid.empty()) {
                            fresh.finished.insert(oid);
                        }
                    }
                }
            }

            // [45] discoveredObj: array<string>
            uintptr_t discArr = 0;
            if (ReadFieldObj(objStatusMng, 45, discArr)) {
                std::vector<SslVal> arr;
                if (ReadSslArray(poolBase, discArr, arr, 4096)) {
                    fresh.discovered.clear();
                    for (const SslVal& v : arr) {
                        if (v.tag() != kSslTagString) continue;
                        std::string s;
                        if (ReadSslStringObj(v.ptr(), s) && !s.empty()) {
                            fresh.discovered.insert(s);
                        }
                    }
                }
            }

            // [40] objStatus: dict<string, ObjectiveState>
            uintptr_t liveStatusDict = 0;
            if (ReadFieldObj(objStatusMng, 40, liveStatusDict)) {
                SslObjHeader dh;
                if (ReadSslObjHeader(poolBase, liveStatusDict, dh) && dh.className == "dict") {
                    activeObjStatesDict = liveStatusDict;
                }
            }
        }

        if (activeObjStatesDict != 0) {
            PopulateObjectiveStatesFromDict(poolBase, activeObjStatesDict, strings, fresh);
        }

        // Reject an uninitialized template slot on the title screen before any save is loaded.
        if (!ctrlValid && fresh.lastLevel.empty() && fresh.active.empty() &&
            fresh.finished.empty()) {
            return false;
        }

        for (const auto& o : fresh.active) {
            if (o.id == fresh.tracked) {
                fresh.trackedMaps = o.activeMaps;
                fresh.trackedMap = (!fresh.lastLevel.empty() && o.activeMaps.count(fresh.lastLevel))
                                       ? fresh.lastLevel
                                       : o.map;
                fresh.trackedZones = o.zones;
                fresh.trackedProgress = o.progress;
                break;
            }
        }

        fresh.valid = true;
        if (!g_sslCache.loggedAttach) {
            g_sslCache.loggedAttach = true;
            g_sslCache.loggedCtrlAttach = ctrlValid;
            Log("live-save: attached (SaveSystem=%p slot=%d SaveObject=%p TrackedCtrl=%p "
                "ObjStorage=%p active=%zu finished=%zu tracked=%s)",
                reinterpret_cast<void*>(g_sslCache.saveSystemObj), slotIndex,
                reinterpret_cast<void*>(saveObj),
                reinterpret_cast<void*>(g_sslCache.trackedCtrlObj),
                reinterpret_cast<void*>(objStatusMng), fresh.active.size(), fresh.finished.size(),
                fresh.tracked.empty() ? "(none)" : fresh.tracked.c_str());
        } else if (ctrlValid && !g_sslCache.loggedCtrlAttach) {
            g_sslCache.loggedCtrlAttach = true;
            Log("live-save: gameplay controller attached (TrackedCtrl=%p ObjStorage=%p active=%zu "
                "finished=%zu tracked=%s)",
                reinterpret_cast<void*>(g_sslCache.trackedCtrlObj),
                reinterpret_cast<void*>(objStatusMng), fresh.active.size(), fresh.finished.size(),
                fresh.tracked.empty() ? "(none)" : fresh.tracked.c_str());
        } else if (!ctrlValid) {
            g_sslCache.loggedCtrlAttach = false;
        }
        out = std::move(fresh);
        return true;
    } catch (const std::exception& e) {
        Log("live-save: exception: %s", e.what());
    } catch (...) {
        Log("live-save: unknown exception");
    }
    return false;
}

bool DumpLiveSslProbe(uintptr_t base, const std::wstring& modDir, const SaveState& save) {
    if (base == 0 || modDir.empty()) return false;
    try {
        FILE* f = std::fopen(Narrow(PathJoin(modDir, L"VXNQRQoL-probe.txt")).c_str(), "w");
        if (!f) return false;

        SaveState live;
        bool hasWps = false;
        const bool liveOk = ReadLiveSave(base, live, nullptr, true, &hasWps);

        std::lock_guard<std::mutex> lock(g_sslCache.mu);
        int slotIndex = -1;
        uintptr_t saveObj = 0;
        uintptr_t objStorage = 0;
        const bool saveValid =
            g_sslCache.saveSystemObj != 0 &&
            ValidateSaveSystem(g_sslCache.poolBase, g_sslCache.saveSystemObj, slotIndex, saveObj);
        const bool ctrlValid =
            g_sslCache.trackedCtrlObj != 0 &&
            ValidateTrackedCtrl(g_sslCache.poolBase, g_sslCache.trackedCtrlObj, objStorage);

        std::fprintf(f, "=== VXNQR Live SSL Diagnostic Dump ===\n");
        std::fprintf(f, "base=%p poolBase=%016llX\n", reinterpret_cast<void*>(base),
                     static_cast<unsigned long long>(g_sslCache.poolBase));
        std::fprintf(f, "poolOff: SaveSystem=0x%08X TrackedObjectivesController=0x%08X\n",
                     g_sslCache.offSaveSystem, g_sslCache.offTrackedCtrl);
        std::fprintf(f, "roots: SaveSystem=%016llX (%s) slot=%d SaveObject=%016llX\n",
                     static_cast<unsigned long long>(g_sslCache.saveSystemObj),
                     saveValid ? "VALID" : "none", slotIndex,
                     static_cast<unsigned long long>(saveObj));
        std::fprintf(f, "       TrackedCtrl=%016llX (%s) ObjStorage=%016llX\n",
                     static_cast<unsigned long long>(g_sslCache.trackedCtrlObj),
                     ctrlValid ? "VALID" : "none",
                     static_cast<unsigned long long>(objStorage));
        std::fprintf(f, "current SaveState: source=%s slot=%d tracked=%s map=%s zones=%zu\n",
                     save.fromLiveMemory ? "LIVE_MEMORY" : "DISK_FALLBACK", save.slotIndex,
                     save.tracked.c_str(), save.trackedMap.c_str(), save.trackedZones.size());
        std::fprintf(f,
                     "fresh ReadLiveSave: ok=%d tracked=%s active=%zu finished=%zu discovered=%zu "
                     "watchpoints_maps=%zu upgrades_maps=%zu cargoStock=%zu hasWaypoints=%d "
                     "metric=%d gameTime=%.2f\n",
                     liveOk ? 1 : 0, live.tracked.c_str(), live.active.size(), live.finished.size(),
                     live.discovered.size(), live.discoveredWatchpoints.size(),
                     live.collectedUpgrades.size(), live.cargoStock.size(), hasWps ? 1 : 0,
                     live.metricSystem ? 1 : 0, live.gameTime);

        if (liveOk && !live.tracked.empty()) {
            std::fprintf(f, "\n--- Tracked Objective Detail (%s) ---\n", live.tracked.c_str());
            for (const ObjectiveState& o : live.active) {
                if (o.id != live.tracked) continue;
                std::fprintf(f, "  map=%s finished=%d progress=%s\n", o.map.c_str(),
                             o.finished ? 1 : 0, o.progress.c_str());
                std::fprintf(f, "  zones (%zu):", o.zones.size());
                for (const std::string& z : o.zones) std::fprintf(f, " %s", z.c_str());
                std::fprintf(f, "\n  cargos (%zu):\n", o.cargos.size());
                for (const CargoNeed& c : o.cargos) {
                    std::fprintf(f, "    [%d] %s @ %s/%s : %d/%d\n", c.actionId, c.cargo.c_str(),
                                 c.map.c_str(), c.zone.c_str(), c.cur, c.aim);
                }
                std::fprintf(f, "  trucks (%zu):\n", o.trucks.size());
                for (const TruckNeed& t : o.trucks) {
                    std::fprintf(f, "    %s @ %s/%s delivered=%d\n", t.truckId.c_str(),
                                 t.map.c_str(), t.zone.c_str(), t.delivered ? 1 : 0);
                }
                std::fprintf(f, "  visits (%zu):\n", o.visits.size());
                for (const VisitNeed& v : o.visits) {
                    std::fprintf(f, "    %s/%s visited=%d\n", v.map.c_str(), v.zone.c_str(),
                                 v.visited ? 1 : 0);
                }
            }
        }

        // If any live waypoints exist, dump the first MinimapPointInfo raw bytes for verification
        if (saveValid && hasWps) {
            uintptr_t wpDict = 0;
            if (ReadFieldObj(saveObj, 31, wpDict)) {
                std::vector<std::pair<std::string, SslVal>> wpMaps;
                if (ReadSslDict(g_sslCache.poolBase, wpDict, wpMaps, 256)) {
                    for (const auto& [lvl, v] : wpMaps) {
                        if (v.tag() != kSslTagObject) continue;
                        std::vector<SslVal> pts;
                        if (!ReadSslArray(g_sslCache.poolBase, v.ptr(), pts, 64) || pts.empty())
                            continue;
                        std::fprintf(f, "\n--- First Live Waypoint on %s (count=%zu) ---\n",
                                     lvl.c_str(), pts.size());
                        if (pts[0].tag() == kSslTagObject && IsUserPtr(pts[0].ptr())) {
                            uint8_t raw[0x80]{};
                            if (ReadBytes(pts[0].ptr(), raw, sizeof(raw))) {
                                for (size_t i = 0; i < sizeof(raw); i += 16) {
                                    std::fprintf(f, "  +%02zX:", i);
                                    for (size_t j = 0; j < 16; ++j)
                                        std::fprintf(f, " %02X", raw[i + j]);
                                    std::fprintf(f, "\n");
                                }
                            }
                        }
                        break;
                    }
                }
            }
        }

        std::fclose(f);
        Log("probe: wrote VXNQRQoL-probe.txt (liveOk=%d tracked=%s)", liveOk ? 1 : 0,
            live.tracked.c_str());
        return true;
    } catch (...) {
        Log("probe: exception");
        return false;
    }
}

bool ReadLiveLevel(uintptr_t base, std::string& levelId) {
    levelId.clear();
    if (base == 0) return false;
    uintptr_t gameLogic = 0;
    if (!ReadAt(base + kGameLogicRva, gameLogic) || gameLogic == 0) return false;
    uint64_t length = 0;
    if (!ReadAt(gameLogic + kGameLogicLevelLen, length) || length < 6 || length > 63)
        return false;
    uintptr_t text = 0;
    if (!ReadAt(gameLogic + kGameLogicLevelPtr, text) || text == 0) return false;
    char buffer[64]{};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(text), buffer,
                           static_cast<SIZE_T>(length), &got) ||
        got != length)
        return false;
    if (std::memcmp(buffer, "level_", 6) != 0) return false;
    for (uint64_t i = 0; i < length; ++i) {
        const unsigned char c = static_cast<unsigned char>(buffer[i]);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    levelId.assign(buffer, static_cast<size_t>(length));
    return true;
}

bool ReadLevelStamp(std::string& levelId, uint64_t& stamp, int slotIndex) {
    levelId.clear();
    stamp = 0;
    std::wstring bestName;
    size_t bestPrefixLen = 0;
    std::vector<std::wstring> remotes;
    RemoteDirs(remotes);

    static constexpr const wchar_t* kSlotPrefixes[4] = {L"", L"1_", L"2_", L"3_"};
    static constexpr const wchar_t* kKinds[2] = {L"sts_level_", L"fog_level_"};

    for (const std::wstring& remote : remotes) {
        for (int s = 0; s < 4; ++s) {
            if (slotIndex >= 0 && slotIndex < 4 && s != slotIndex) continue;
            const std::wstring slotPfx = kSlotPrefixes[s];
            for (const wchar_t* kind : kKinds) {
                const std::wstring prefix = slotPfx + kind;
                // Strip "<slotPfx>sts_" or "<slotPfx>fog_" so "level_<id>" remains.
                const size_t stripLen = slotPfx.size() + 4;
                WIN32_FIND_DATAW fd{};
                const std::wstring pattern = PathJoin(remote, prefix + L"*.cfg");
                HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
                if (h == INVALID_HANDLE_VALUE) continue;
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    const uint64_t t = FileTimeOf(fd);
                    if (t > stamp) {
                        stamp = t;
                        bestName = fd.cFileName;
                        bestPrefixLen = stripLen;
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
    }
    if (stamp == 0 || bestPrefixLen == 0 || bestName.size() <= bestPrefixLen) return false;
    std::wstring id = bestName.substr(bestPrefixLen);
    if (const size_t dot = id.rfind(L'.'); dot != std::wstring::npos) id.resize(dot);
    levelId = Narrow(id);
    return !levelId.empty();
}
