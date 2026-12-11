// SPDX-License-Identifier: MIT
#include "game.h"

#include "logistics.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <unordered_set>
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
constexpr uintptr_t kTruckCargoesRva = 0x2A93B78;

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
        if (!truck.empty()) {
            o.repairs.push_back(RepairNeed{truck, repaired, refueled});
        }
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
    auto addVisitJson = [&](const json& v, bool allowZonesFallback) {
        const std::string visitMap = JsonString(v, "map");
        if (fallbackMap.empty() && !visitMap.empty()) fallbackMap = visitMap;
        const auto& zStates = JsonArray(v, "zoneStates");
        for (const auto& z : zStates) {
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
        if (!allowZonesFallback || !zStates.empty()) return;
        for (const auto& z : JsonArray(v, "zones")) {
            if (z.is_string()) {
                std::string m;
                std::string s = SplitGlobalZone(z.get<std::string>(), &m);
                const std::string effMap = !visitMap.empty() ? visitMap : m;
                if (!s.empty()) {
                    hasUnfinished = true;
                    recordMap(effMap, true);
                    if (seen.insert(s).second) o.zones.push_back(std::move(s));
                }
            } else if (z.is_object()) {
                if (JsonBool(z, "hideZone")) continue;
                std::string m;
                std::string s = SplitGlobalZone(JsonString(z, "globalZoneId"), &m);
                const std::string effMap = !visitMap.empty() ? visitMap : m;
                if (!s.empty()) {
                    hasUnfinished = true;
                    recordMap(effMap, true);
                    VisitNeed vn;
                    vn.map = effMap;
                    vn.zone = s;
                    vn.visited = false;
                    o.visits.push_back(std::move(vn));
                    if (seen.insert(s).second) o.zones.push_back(std::move(s));
                }
            }
        }
    };
    if (stage.contains("visitAllZonesState") && stage["visitAllZonesState"].is_object()) {
        addVisitJson(stage["visitAllZonesState"], false);
    }
    if (stage.contains("makeActionInZone") && stage["makeActionInZone"].is_object()) {
        addVisitJson(stage["makeActionInZone"], true);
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

    // Batch-read the contiguous 0xE0-byte Havok transform + velocity span (+0x170..+0x24F)
    // in a single ReadProcessMemory syscall instead of 7 separate calls per tick.
    uint8_t rbBuf[0xE0]{};
    SIZE_T rbGot = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(rb + kRigidBodyForward),
                           rbBuf, sizeof(rbBuf), &rbGot) ||
        rbGot != sizeof(rbBuf)) {
        gs.error = "transform unreadable";
        return;
    }
    auto rbVec3 = [&](int fieldOff) -> Vec3 {
        Vec3 v{};
        std::memcpy(&v, rbBuf + (fieldOff - kRigidBodyForward), sizeof(Vec3));
        return v;
    };

    Vec3 pos = rbVec3(kRigidBodyPosition);
    Quat q{};
    std::memcpy(&q, rbBuf + (kRigidBodyRotation - kRigidBodyForward), sizeof(Quat));
    const float qlen = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!std::isfinite(qlen) || qlen < 0.5f || qlen > 1.5f) {
        gs.error = "rotation is not a unit quaternion";
        return;
    }
    q.x /= qlen;
    q.y /= qlen;
    q.z /= qlen;
    q.w /= qlen;

    Vec3 fwd = rbVec3(kRigidBodyForward);
    const bool haveMatrixForward =
        std::isfinite(fwd.x) && std::isfinite(fwd.y) && std::isfinite(fwd.z);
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

    Vec3 upVec = rbVec3(kRigidBodyUp);
    const bool haveMatrixUp =
        std::isfinite(upVec.x) && std::isfinite(upVec.y) && std::isfinite(upVec.z);
    const float ulen = std::sqrt(upVec.x * upVec.x + upVec.y * upVec.y + upVec.z * upVec.z);
    if (!haveMatrixUp || ulen < 0.5f || ulen > 1.5f) {
        // rb+0x180 is hkRotation column 1: local (0,1,0) rotated by the quaternion.
        upVec.x = 2.0f * (q.x * q.y - q.w * q.z);
        upVec.y = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
        upVec.z = 2.0f * (q.y * q.z + q.w * q.x);
    }

    Vec3 rightVec = rbVec3(kRigidBodyRight);
    const bool haveMatrixRight =
        std::isfinite(rightVec.x) && std::isfinite(rightVec.y) && std::isfinite(rightVec.z);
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

    Vec3 vel = rbVec3(kRigidBodyLinearVelocity);
    if (!std::isfinite(vel.x) || !std::isfinite(vel.y) || !std::isfinite(vel.z) ||
        (vel.x * vel.x + vel.y * vel.y + vel.z * vel.z) > 200.0f * 200.0f) {
        vel = {};
    }

    Vec3 angVel = rbVec3(kRigidBodyAngularVelocity);
    if (!std::isfinite(angVel.x) || !std::isfinite(angVel.y) || !std::isfinite(angVel.z) ||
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
    gs.truckId.clear();
    if (addon) {
        uint8_t adBuf[0x70]{};
        SIZE_T adGot = 0;
        if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addon + 0x588), adBuf,
                              sizeof(adBuf), &adGot) &&
            adGot == sizeof(adBuf)) {
            // addon + 0x588 holds MSVC std::string SSO for the active truck ID (e.g. "royal_bm17")
            uint64_t tLen = 0, tCap = 0;
            std::memcpy(&tLen, adBuf + 0x10, 8);
            std::memcpy(&tCap, adBuf + 0x18, 8);
            if (tLen >= 2 && tLen <= 63 && tCap >= 15 && tCap <= 128) {
                char tTmp[64]{};
                bool tOk = false;
                if (tCap == 15 && tLen <= 15) {
                    std::memcpy(tTmp, adBuf, static_cast<size_t>(tLen));
                    tOk = true;
                } else if (tCap > 15) {
                    uintptr_t tPtr = 0;
                    std::memcpy(&tPtr, adBuf, 8);
                    SIZE_T sGot = 0;
                    if (tPtr >= 0x100000ULL && tPtr <= 0x7FFFFFFFFFFFULL &&
                        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(tPtr),
                                          tTmp, static_cast<SIZE_T>(tLen), &sGot) &&
                        sGot == tLen) {
                        tOk = true;
                    }
                }
                if (tOk) {
                    bool ascii = true;
                    for (size_t ti = 0; ti < tLen; ++ti) {
                        const unsigned char ch = static_cast<unsigned char>(tTmp[ti]);
                        if (ch < 33 || ch >= 127) {
                            ascii = false;
                            break;
                        }
                    }
                    if (ascii) gs.truckId.assign(tTmp, static_cast<size_t>(tLen));
                }
            }

            float fCur = 0.0f;
            float fMax = 0.0f;
            std::memcpy(&fCur, adBuf + (kAddonFuelCur - 0x588), sizeof(float));
            std::memcpy(&fMax, adBuf + (kAddonFuelMax - 0x588), sizeof(float));
            if (std::isfinite(fCur) && std::isfinite(fMax) && fMax >= 20.0f && fMax <= 2000.0f &&
                fCur >= 0.0f && fCur <= fMax * 1.05f) {
                gs.fuelValid = true;
                gs.fuelCur = std::min(fCur, fMax);
                gs.fuelMax = fMax;

                thread_local FuelRangeEstimator s_fuelEst;
                const double nowSec =
                    std::chrono::duration<double>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
                s_fuelEst.Update(veh, gs.fuelCur, gs.fuelMax, curSpeedKmh, nowSec, gs.fuelRateLpm,
                                 gs.fuelRangeKm);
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

    FILE* fp = _wfopen(best.c_str(), L"rb");
    if (!fp) return false;
    std::string text;
    if (std::fseek(fp, 0, SEEK_END) == 0) {
        const long sz = std::ftell(fp);
        if (sz > 0 && sz < (64L << 20)) {
            std::rewind(fp);
            text.resize(static_cast<size_t>(sz));
            const size_t got = std::fread(text.data(), 1, static_cast<size_t>(sz), fp);
            text.resize(got);
        }
    }
    std::fclose(fp);
    if (text.empty()) return false;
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
            if (finished && !id.empty()) out.finished.insert(id);
            if (finished && id != out.tracked) continue;
            ObjectiveState o;
            o.id = id;
            o.finished = finished;
            if (st.contains("stagesState") && st["stagesState"].is_array()) {
                const auto& stages = st["stagesState"];
                if (stages.size() <= 1) {
                    o.stageIndex = stages.empty() ? -1 : 0;
                    std::set<std::string> seen;
                    for (const auto& stage : stages) AddStage(stage, o, seen, strings);
                } else {
                    // Multi-stage save entries: pick the first stage that still has
                    // unfinished actions so earlier completed stages do not pollute
                    // the active stage's zones, cargo rows, or map.
                    ObjectiveState fallbackStage;
                    bool foundActiveStage = false;
                    for (size_t si = 0; si < stages.size(); ++si) {
                        const auto& stage = stages[si];
                        ObjectiveState cand;
                        cand.id = id;
                        cand.finished = finished;
                        cand.stageIndex = static_cast<int>(si);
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

bool ReadSaveIfChanged(SaveState& out, uint64_t& lastMtime, const StringTable* strings,
                       int preferredSlot) {
    try {
        static uint64_t s_lastDigest = 0;
        static int s_lastPreferredSlot = -2;
        std::vector<SaveCandidate> cands;
        uint64_t digest = 0;
        CollectSaveCandidates(cands, digest);
        if (cands.empty()) return false;
        if (lastMtime != 0 && !out.path.empty() && digest == s_lastDigest &&
            preferredSlot == s_lastPreferredSlot) {
            return false;
        }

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
            const bool prefBest = (preferredSlot >= 0 && bestParsed.slotIndex == preferredSlot);
            const bool prefCur = (preferredSlot >= 0 && parsed.slotIndex == preferredSlot);
            if (prefCur != prefBest) {
                if (prefCur) bestParsed = std::move(parsed);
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
        s_lastPreferredSlot = preferredSlot;
        const bool changed = (lastMtime == 0 || bestParsed.mtime != lastMtime ||
                              bestParsed.path != out.path || bestParsed.slotIndex != out.slotIndex);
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
constexpr int kGameSessionNumFields = 100;
constexpr int kIngameMarkersProviderNumFields = 22;
constexpr int kMrNetEntityManagerNumFields = 23;
constexpr int kNetPhysicsEntityNumFields = 15;
constexpr int kSpawnedCargoDataNumFields = 10;
// GameSession[59] = netEntityManager (co-op only), [69] = truckCollisionController.
constexpr int kGameSessionTruckCollisionCtrlField = 69;
// TruckCollisionController[30] = levelSpawnedCargoById.
constexpr int kTruckCollisionLevelCargoField = 30;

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

struct CachedClassMeta {
    int32_t numFields = 0;
    uint64_t nativeSizeFn = 0;
    std::string className;
};

// Guarded by g_sslCache.mu; cleared whenever poolBase changes.
std::unordered_map<uintptr_t, CachedClassMeta> g_classMetaCache;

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

    const auto it = g_classMetaCache.find(out.classInfo);
    if (it != g_classMetaCache.end()) {
        out.numFields = it->second.numFields;
        out.nativeSizeFn = it->second.nativeSizeFn;
        out.className = it->second.className;
        return true;
    }

    uint8_t cbuf[0x168]{};
    if (!ReadBytes(out.classInfo, cbuf, sizeof(cbuf))) return false;
    uint32_t nameOff = 0;
    std::memcpy(&nameOff, cbuf + 0x18, 4);
    std::memcpy(&out.numFields, cbuf + 0x90, 4);
    std::memcpy(&out.nativeSizeFn, cbuf + 0x160, 8);
    if (out.numFields < 0 || out.numFields > 256) return false;
    out.className = ReadPoolString(poolBase, nameOff);
    if (out.className.empty()) return false;

    if (g_classMetaCache.size() < 4096) {
        g_classMetaCache.emplace(
            out.classInfo, CachedClassMeta{out.numFields, out.nativeSizeFn, out.className});
    }
    return true;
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

// Read all values from either sslARRAY<V> or sslDICT<K, V> (auto-detects DictNode value offset
// +0x20 for string keys vs +0x10 for int/uint64/scalar keys).
bool ReadSslDictValues(uintptr_t poolBase, uintptr_t containerObj, std::vector<SslVal>& out,
                       uint32_t maxEntries = 4096, std::string* containerClassOut = nullptr) {
    out.clear();
    SslObjHeader h;
    if (!ReadSslObjHeader(poolBase, containerObj, h)) return false;
    if (containerClassOut) *containerClassOut = h.className;
    if (h.className == "array") {
        return ReadSslArray(poolBase, containerObj, out, maxEntries);
    }
    if (h.className != "dict") return false;

    uint32_t count = 0;
    uintptr_t bucketsPtr = 0;
    uint32_t bucketCount = 0;
    if (!ReadAt(containerObj + 0x40, count) || !ReadAt(containerObj + 0x48, bucketsPtr) ||
        !ReadAt(containerObj + 0x50, bucketCount)) {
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

    // Auto-detect DictNode value offset (+0x20 for s3d::string key, +0x10 for 8-byte/int key)
    // by inspecting the first non-null bucket node.
    size_t valOffset = 0x20;
    for (uint32_t b = 0; b < bucketCount; ++b) {
        const uintptr_t first = buckets[b];
        if (first == 0) continue;
        if (!IsUserPtr(first)) return false;
        uint8_t probe[0x28]{};
        if (!ReadBytes(first, probe, sizeof(probe))) return false;
        auto isValidObjVal = [&](size_t off) -> bool {
            uint64_t rawVal = 0;
            std::memcpy(&rawVal, probe + off, 8);
            SslVal sv{rawVal};
            if (sv.tag() != kSslTagObject || !IsUserPtr(sv.ptr())) return false;
            SslObjHeader vh;
            return ReadSslObjHeader(poolBase, sv.ptr(), vh);
        };
        auto isValidAnyVal = [&](size_t off) -> bool {
            uint64_t rawVal = 0;
            std::memcpy(&rawVal, probe + off, 8);
            const uint8_t tag = SslVal{rawVal}.tag();
            return tag == kSslTagVoid || tag == kSslTagInt || tag == kSslTagBool ||
                   tag == kSslTagFloat || tag == kSslTagString || tag == kSslTagObject;
        };
        if (isValidObjVal(0x20)) {
            valOffset = 0x20;
        } else if (isValidObjVal(0x10)) {
            valOffset = 0x10;
        } else if (isValidObjVal(0x18)) {
            valOffset = 0x18;
        } else if (!isValidAnyVal(0x20) && isValidAnyVal(0x10)) {
            valOffset = 0x10;
        }
        break;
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
            std::memcpy(&valRaw, raw + valOffset, 8);
            out.push_back(SslVal{valRaw});
            node = next;
        }
    }
    return true;
}

void ReadSslZonePairs(uintptr_t poolBase, uintptr_t arrObj,
                      std::vector<std::pair<std::string, std::string>>& outPairs) {
    outPairs.clear();
    std::vector<SslVal> elems;
    if (!ReadSslArray(poolBase, arrObj, elems, 256)) return;
    outPairs.reserve(elems.size());
    for (const SslVal& v : elems) {
        if (v.tag() != kSslTagString) continue;
        std::string rawStr;
        if (!ReadSslStringObj(v.ptr(), rawStr)) continue;
        std::string zMap;
        std::string s = SplitGlobalZone(rawStr, &zMap);
        if (!s.empty()) outPairs.emplace_back(std::move(s), std::move(zMap));
    }
}

void AppendUniqueZones(const std::vector<std::pair<std::string, std::string>>& pairs,
                       std::vector<std::string>& out, std::set<std::string>& seen) {
    for (const auto& [zname, zmap] : pairs) {
        (void)zmap;
        if (seen.insert(zname).second) out.push_back(zname);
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
            std::vector<std::pair<std::string, std::string>> zonePairs;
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
                zonePairs.clear();
                if (ReadFieldObj(av.ptr(), 2, zonesArr)) {
                    ReadSslZonePairs(poolBase, zonesArr, zonePairs);
                    AppendUniqueZones(zonePairs, fallbackZones, fallbackSeen);
                }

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
                            if (!zonePairs.empty()) AppendUniqueZones(zonePairs, o.zones, seen);
                            if (!type.empty()) neededCargos.insert(type);
                        }
                        recordMap(actionMap, !actionDone);
                        if (!type.empty()) {
                            if (!o.progress.empty()) o.progress += ", ";
                            const std::string cname =
                                strings ? strings->CargoName(type) : PrettifyName(type);
                            o.progress +=
                                cname + " " + std::to_string(curVal) + "/" + std::to_string(aimVal);
                            for (const auto& [zname, zMap] : zonePairs) {
                                CargoNeed cn;
                                cn.map = !actionMap.empty() ? actionMap : zMap;
                                cn.zone = zname;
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
            std::vector<std::pair<std::string, std::string>> zonePairs;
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
                zonePairs.clear();
                if (ReadFieldObj(dv.ptr(), 1, zonesArr)) {
                    ReadSslZonePairs(poolBase, zonesArr, zonePairs);
                    AppendUniqueZones(zonePairs, fallbackZones, fallbackSeen);
                }
                if (!delivered) {
                    hasUnfinished = true;
                    if (!zonePairs.empty()) AppendUniqueZones(zonePairs, o.zones, seen);
                }
                recordMap(deliveryMap, !delivered);
                if (!truck.empty()) {
                    if (!o.progress.empty()) o.progress += ", ";
                    o.progress += PrettifyName(truck);
                    o.progress += delivered ? " delivered" : " not delivered";
                    for (const auto& [zname, zMap] : zonePairs) {
                        TruckNeed tn;
                        tn.map = !deliveryMap.empty() ? deliveryMap : zMap;
                        tn.zone = zname;
                        tn.truckId = truck;
                        tn.delivered = delivered;
                        o.trucks.push_back(std::move(tn));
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
                if (!truck.empty()) {
                    o.repairs.push_back(RepairNeed{truck, repaired, refueled});
                }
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
    uint32_t offGameSession = 0;
    std::vector<uintptr_t> clsSaveSystemCands;
    std::vector<uintptr_t> clsTrackedCtrlCands;
    std::vector<uintptr_t> clsGameSessionCands;
    uintptr_t saveSystemObj = 0;
    uintptr_t trackedCtrlObj = 0;
    uintptr_t gameSessionObj = 0;
    std::chrono::steady_clock::time_point lastScan{};
    std::chrono::steady_clock::time_point lastSlowPoll{};
    int cachedSlowSlot = -1;
    std::shared_ptr<const SlowSaveData> cachedSlowData;
    uint64_t cachedSlowHash = 0;
    bool cachedSlowHashValid = false;
    bool loggedAttach = false;
    bool loggedCtrlAttach = false;
    bool loggedSessionAttach = false;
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

bool ValidateTrackedCtrl(uintptr_t poolBase, uintptr_t obj, uintptr_t& mngOut,
                         bool requireEnabled = false) {
    mngOut = 0;
    SslObjHeader h;
    if (!ReadSslObjHeader(poolBase, obj, h) || h.className != "TrackedObjectivesController" ||
        h.numFields != kTrackedCtrlNumFields || h.nativeSizeFn != 0) {
        return false;
    }
    bool enabled = false;
    if (!ReadFieldBool(obj, 1, enabled, false) || (requireEnabled && !enabled)) return false;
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

bool ValidateGameSession(uintptr_t poolBase, uintptr_t obj, uintptr_t expectedObjStorage,
                         uintptr_t& netMgrOut) {
    netMgrOut = 0;
    SslObjHeader h;
    if (!ReadSslObjHeader(poolBase, obj, h) || h.className != "GameSession" ||
        h.numFields != kGameSessionNumFields || h.nativeSizeFn != 0) {
        return false;
    }

    if (expectedObjStorage != 0) {
        uintptr_t markersProv = 0;
        if (ReadFieldObj(obj, 22, markersProv)) {
            SslObjHeader mph;
            if (!ReadSslObjHeader(poolBase, markersProv, mph) ||
                mph.className != "IngameMarkersProvider" ||
                mph.numFields != kIngameMarkersProviderNumFields || mph.nativeSizeFn != 0) {
                return false;
            }
            uintptr_t provStorage = 0;
            if (ReadFieldObj(markersProv, 10, provStorage) && provStorage != expectedObjStorage) {
                return false;
            }
        }
    }

    // Reject data blobs that merely contain the GameSession class pointer. A live gameplay
    // session always has LevelStatesController[8] and TrucksManager[19] objects.
    uintptr_t levelStates = 0;
    if (!ReadFieldObj(obj, 8, levelStates)) return false;
    SslObjHeader lsh;
    if (!ReadSslObjHeader(poolBase, levelStates, lsh) ||
        lsh.className != "LevelStatesController") {
        return false;
    }
    uintptr_t trucksMgr = 0;
    if (!ReadFieldObj(obj, 19, trucksMgr)) return false;
    SslObjHeader tmh;
    if (!ReadSslObjHeader(poolBase, trucksMgr, tmh) || tmh.className != "TrucksManager") {
        return false;
    }

    // MrNetEntityManager is a multiplayer-only manager; single-player sessions have no
    // such field. Treat it as optional: GameSession validity must not depend on it.
    uintptr_t netMgr = 0;
    if (ReadFieldObj(obj, 59, netMgr)) {
        SslObjHeader nmh;
        if (ReadSslObjHeader(poolBase, netMgr, nmh) &&
            nmh.className == "MrNetEntityManager" &&
            nmh.numFields == kMrNetEntityManagerNumFields && nmh.nativeSizeFn == 0) {
            SslVal cargoDictVal;
            if (ReadSslField(netMgr, 8, cargoDictVal) &&
                (cargoDictVal.tag() == kSslTagObject || cargoDictVal.tag() == kSslTagVoid)) {
                netMgrOut = netMgr;
            }
        }
    }
    return true;
}

bool IsPlausibleWorldCoord(const Vec3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
           std::fabs(p.x) < 20000.0f && std::fabs(p.y) < 10000.0f && std::fabs(p.z) < 20000.0f;
}

bool TryExtractMatrixPosFromBuf(const uint8_t* buf, size_t len, Vec3& posOut) {
    if (!buf || len < 0x40) return false;
    for (size_t off = 0; off + 0x40 <= len; off += 4) {
        float m[16]{};
        std::memcpy(m, buf + off, sizeof(m));
        bool allFinite = true;
        for (float f : m) {
            if (!std::isfinite(f)) {
                allFinite = false;
                break;
            }
        }
        if (!allFinite) continue;
        const float r0 = m[0] * m[0] + m[1] * m[1] + m[2] * m[2];
        const float r1 = m[4] * m[4] + m[5] * m[5] + m[6] * m[6];
        const float r2 = m[8] * m[8] + m[9] * m[9] + m[10] * m[10];
        if (r0 < 0.80f || r0 > 1.20f || r1 < 0.80f || r1 > 1.20f || r2 < 0.80f || r2 > 1.20f) {
            continue;
        }
        const float d01 = std::fabs(m[0] * m[4] + m[1] * m[5] + m[2] * m[6]);
        const float d02 = std::fabs(m[0] * m[8] + m[1] * m[9] + m[2] * m[10]);
        const float d12 = std::fabs(m[4] * m[8] + m[5] * m[9] + m[6] * m[10]);
        if (d01 > 0.08f || d02 > 0.08f || d12 > 0.08f) continue;

        const bool isAffine4x4 = std::fabs(m[3]) <= 1e-3f && std::fabs(m[7]) <= 1e-3f &&
                                 std::fabs(m[11]) <= 1e-3f && std::fabs(m[15] - 1.0f) <= 1e-3f;
        // Havok hkTransform leaves w lanes (m[3], m[7], m[11], m[15]) as 0 or padding; require
        // right-handed/left-handed orthonormal determinant near +/-1 and non-origin translation.
        const float det =
            m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) +
            m[2] * (m[4] * m[9] - m[5] * m[8]);
        const bool isHkTransform = (std::fabs(std::fabs(det) - 1.0f) < 0.15f);
        if (!isAffine4x4 && !isHkTransform) continue;

        const Vec3 p{m[12], m[13], m[14]};
        if (!IsPlausibleWorldCoord(p)) continue;
        if (!isAffine4x4 && (std::fabs(p.x) + std::fabs(p.y) + std::fabs(p.z) < 0.05f)) continue;
        posOut = p;
        return true;
    }
    return false;
}

bool TryExtractModelRigidBodyPos(uintptr_t modelObj, uintptr_t expectedRbVtable,
                                 bool allowDeepWrapper, Vec3& posOut) {
    if (!IsUserPtr(modelObj) || expectedRbVtable == 0) return false;
    uint8_t raw[0x140]{};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(modelObj + 0x28), raw,
                           sizeof(raw), &got) ||
        got < 8) {
        return false;
    }

    uintptr_t wrapperCands[8]{};
    int numWrappers = 0;
    for (size_t off = 0; off + 8 <= got; off += 8) {
        uintptr_t cand = 0;
        std::memcpy(&cand, raw + off, 8);
        if (!IsUserPtr(cand)) continue;
        uintptr_t vt = 0;
        if (ReadAt(cand, vt) && vt == expectedRbVtable) {
            Vec3 p{};
            if (ReadAt(cand + kRigidBodyPosition, p) && IsPlausibleWorldCoord(p)) {
                posOut = p;
                return true;
            }
        }
        if (off <= 0x70 && numWrappers < 8) {
            bool dup = false;
            for (int k = 0; k < numWrappers; ++k) {
                if (wrapperCands[k] == cand) {
                    dup = true;
                    break;
                }
            }
            if (!dup) wrapperCands[numWrappers++] = cand;
        }
    }

    // Check inline transform inside model payload if no direct rigid body pointer was found.
    if (TryExtractMatrixPosFromBuf(raw, static_cast<size_t>(got), posOut)) return true;

    // Scan 1-hop native wrapper objects (up to 0x680 bytes; combine::VEHICLE stores hkpRigidBody*
    // at +0x5D0). Optionally allow one bounded second hop when requested.
    uint8_t wbuf[0x680]{};
    uintptr_t hop2Cands[8]{};
    int numHop2 = 0;
    for (int i = 0; i < numWrappers; ++i) {
        SIZE_T wgot = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(wrapperCands[i]),
                               wbuf, sizeof(wbuf), &wgot) ||
            wgot < 8) {
            continue;
        }
        for (size_t off = 0; off + 8 <= wgot; off += 8) {
            uintptr_t cand = 0;
            std::memcpy(&cand, wbuf + off, 8);
            if (!IsUserPtr(cand)) continue;
            uintptr_t vt = 0;
            if (ReadAt(cand, vt) && vt == expectedRbVtable) {
                Vec3 p{};
                if (ReadAt(cand + kRigidBodyPosition, p) && IsPlausibleWorldCoord(p)) {
                    posOut = p;
                    return true;
                }
            }
            if (allowDeepWrapper && off >= 0x08 && off <= 0x100 && numHop2 < 8) {
                bool dup = false;
                for (int k = 0; k < numHop2; ++k) {
                    if (hop2Cands[k] == cand) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) hop2Cands[numHop2++] = cand;
            }
        }
        if (TryExtractMatrixPosFromBuf(wbuf, std::min<size_t>(static_cast<size_t>(wgot), 0x200),
                                       posOut)) {
            return true;
        }
    }

    if (allowDeepWrapper) {
        for (int i = 0; i < numHop2; ++i) {
            SIZE_T wgot = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(hop2Cands[i]),
                                   wbuf, sizeof(wbuf), &wgot) ||
                wgot < 8) {
                continue;
            }
            for (size_t off = 0; off + 8 <= wgot; off += 8) {
                uintptr_t cand = 0;
                std::memcpy(&cand, wbuf + off, 8);
                if (!IsUserPtr(cand)) continue;
                uintptr_t vt = 0;
                if (ReadAt(cand, vt) && vt == expectedRbVtable) {
                    Vec3 p{};
                    if (ReadAt(cand + kRigidBodyPosition, p) && IsPlausibleWorldCoord(p)) {
                        posOut = p;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

bool TryExtractTransform3dPos(uintptr_t xformObj, Vec3& posOut) {
    if (!IsUserPtr(xformObj)) return false;
    uint8_t raw[0xA0]{};
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(xformObj + 0x20), raw,
                           sizeof(raw), &got) ||
        got < 0x48) {
        return false;
    }
    if (TryExtractMatrixPosFromBuf(raw + 0x08, static_cast<size_t>(got - 0x08), posOut)) {
        return true;
    }
    // Fallback: follow 1-hop native pointer at xformObj + 0x30..0x58.
    for (size_t off = 0x10; off + 8 <= got && off <= 0x38; off += 8) {
        uintptr_t sub = 0;
        std::memcpy(&sub, raw + off, 8);
        if (!IsUserPtr(sub)) continue;
        uint8_t sbuf[0xA0]{};
        SIZE_T sgot = 0;
        if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(sub), sbuf,
                              sizeof(sbuf), &sgot) &&
            sgot >= 0x40 && TryExtractMatrixPosFromBuf(sbuf, static_cast<size_t>(sgot), posOut)) {
            return true;
        }
    }
    return false;
}

struct CargoProbeEntity {
    std::string className;
    std::string cargoId;
    std::string slotName;
    bool havePos = false;
    Vec3 pos{};
    float horizDist = -1.0f;
    uintptr_t object = 0;
    uintptr_t physModel = 0;
    uintptr_t terrainModel = 0;
    uintptr_t xformRef = 0;
};

struct CargoProbeStats {
    std::string containerClass;
    bool containerOk = false;
    size_t totalEntries = 0;
    size_t matchedEntities = 0;
    size_t missingCargoId = 0;
    size_t missingPos = 0;
    size_t outOfRange = 0;
    size_t matchedCarried = 0;
    std::vector<CargoProbeEntity> samples;
};

// --- Native SpawnedCargoData reader -------------------------------------------------
// The class is native-backed (numFields=0, nativeSizeFn != 0). Verified live layout:
//   +0x40 s3d::string physName, +0x58 s3d::string type (cargo id), +0x70 landmark,
//   +0x88 Transform3d*, +0x90 TerrainModel*.
constexpr size_t kSpawnedCargoTypeOffset = 0x58;
constexpr size_t kSpawnedCargoXformOffset = 0x88;
constexpr size_t kSpawnedCargoTerrainOffset = 0x90;

bool ReadS3dStringAt(uintptr_t addr, std::string& out) {
    out.clear();
    uint8_t b[24]{};
    if (!ReadBytes(addr, b, sizeof(b))) return false;
    uint32_t len = 0, inlineFlag = 0;
    std::memcpy(&len, b + 0, 4);
    std::memcpy(&inlineFlag, b + 4, 4);
    if (len == 0) return true;
    if (len > 512) return false;
    if (inlineFlag != 0) {
        if (len > 15) return false;
        out.assign(reinterpret_cast<const char*>(b + 8), len);
        return true;
    }
    uintptr_t ptr = 0;
    std::memcpy(&ptr, b + 8, 8);
    if (!IsUserAddr(ptr)) return false;
    out.resize(len);
    return ReadBytes(ptr, out.data(), len);
}

void ReadLiveCarriedCargos(uintptr_t base, uintptr_t poolBase, uintptr_t netMgr,
                           const Vec3& truckPos, float overpackRadiusMeters, SaveState& out,
                           CargoProbeStats* diag = nullptr) {
    SslVal dictVal;
    if (!ReadSslField(netMgr, 8, dictVal)) return;
    if (dictVal.tag() == kSslTagVoid || dictVal.ptr() == 0) {
        out.cargoTelemetryValid = true;
        if (diag) {
            diag->containerClass = "(void)";
            diag->containerOk = true;
        }
        return;
    }
    if (dictVal.tag() != kSslTagObject) return;

    std::vector<SslVal> entries;
    std::string containerClass;
    if (!ReadSslDictValues(poolBase, dictVal.ptr(), entries, 2048, &containerClass)) {
        if (diag) {
            diag->containerClass = containerClass;
            diag->containerOk = false;
        }
        return;
    }
    out.cargoTelemetryValid = true;
    out.worldCargoPositionsValid = true;
    out.worldCargoPositions.clear();
    if (diag) {
        diag->containerClass = containerClass;
        diag->containerOk = true;
        diag->totalEntries = entries.size();
    }

    const uintptr_t expectedRbVtable = base + kRigidBodyVtableRva;
    const float maxHoriz = std::clamp(overpackRadiusMeters, 8.0f, 80.0f);
    const float maxPackedHoriz = std::max(maxHoriz, 38.0f);
    constexpr float kMaxVertMeters = 20.0f;

    for (const SslVal& ev : entries) {
        if (ev.tag() != kSslTagObject) continue;
        const uintptr_t ent = ev.ptr();
        SslObjHeader eh;
        if (!ReadSslObjHeader(poolBase, ent, eh) || eh.nativeSizeFn != 0) continue;
        const bool isNetPhys =
            (eh.className == "NetPhysicsEntity" ||
             eh.className.find("PhysicsEntity") != std::string::npos ||
             eh.className.find("Cargo") != std::string::npos) &&
            eh.numFields >= kNetPhysicsEntityNumFields;
        if (!isNetPhys) continue;
        if (diag) ++diag->matchedEntities;

        // Verified live layout (NetPhysicsEntity, 16 fields):
        //   [4] PhysicsModel, [10] entity id (int), [11] cargo id (string),
        //   [12] flag, [13] SpawnedCargoData. Older builds shifted these by one, so fall back.
        std::string cargoId;
        ReadFieldString(ent, 11, cargoId);
        if (cargoId.empty()) ReadFieldString(ent, 10, cargoId);

        uintptr_t spawnedData = 0;
        std::string slotName;
        uintptr_t xformRef = 0;
        uintptr_t terrainModel = 0;
        if (!ReadFieldObj(ent, 13, spawnedData)) ReadFieldObj(ent, 12, spawnedData);
        if (spawnedData != 0) {
            SslObjHeader sdh;
            if (ReadSslObjHeader(poolBase, spawnedData, sdh) &&
                (sdh.className == "SpawnedCargoData" ||
                 sdh.className.find("CargoData") != std::string::npos)) {
                if (sdh.nativeSizeFn != 0) {
                    // Native object: SSO fields are empty, read the verified native layout.
                    if (cargoId.empty()) {
                        ReadS3dStringAt(spawnedData + kSpawnedCargoTypeOffset, cargoId);
                    }
                    ReadAt(spawnedData + kSpawnedCargoXformOffset, xformRef);
                    ReadAt(spawnedData + kSpawnedCargoTerrainOffset, terrainModel);
                } else if (sdh.numFields >= kSpawnedCargoDataNumFields) {
                    if (cargoId.empty()) ReadFieldString(spawnedData, 2, cargoId);
                    ReadFieldObj(spawnedData, 4, xformRef);
                    ReadFieldObj(spawnedData, 5, terrainModel);
                    ReadFieldString(spawnedData, 9, slotName);
                }
            }
        }
        if (cargoId.empty()) {
            if (diag) ++diag->missingCargoId;
            continue;
        }

        uintptr_t physModel = 0;
        if (!ReadFieldObj(ent, 4, physModel)) ReadFieldObj(ent, 3, physModel);

        Vec3 cargoPos{};
        bool havePos = TryExtractModelRigidBodyPos(physModel, expectedRbVtable, false, cargoPos);
        if (!havePos && terrainModel != 0) {
            havePos = TryExtractModelRigidBodyPos(terrainModel, expectedRbVtable, false, cargoPos);
        }
        if (!havePos && xformRef != 0) {
            havePos = TryExtractTransform3dPos(xformRef, cargoPos);
        }
        if (!havePos && physModel != 0) {
            havePos = TryExtractModelRigidBodyPos(physModel, expectedRbVtable, true, cargoPos);
        }
        if (!havePos && terrainModel != 0) {
            havePos = TryExtractModelRigidBodyPos(terrainModel, expectedRbVtable, true, cargoPos);
        }

        float horizDist = -1.0f;
        float dy = 0.0f;
        if (havePos) {
            if (slotName.empty()) {
                out.worldCargoPositions[cargoId].push_back(cargoPos);
            }
            const float dx = cargoPos.x - truckPos.x;
            dy = std::fabs(cargoPos.y - truckPos.y);
            const float dz = cargoPos.z - truckPos.z;
            horizDist = std::sqrt(dx * dx + dz * dz);
        }

        if (diag && diag->samples.size() < 8) {
            CargoProbeEntity s;
            s.className = eh.className;
            s.cargoId = cargoId;
            s.slotName = slotName;
            s.havePos = havePos;
            s.pos = cargoPos;
            s.horizDist = horizDist;
            s.physModel = physModel;
            s.terrainModel = terrainModel;
            s.xformRef = xformRef;
            diag->samples.push_back(std::move(s));
        }

        if (!havePos) {
            if (diag) ++diag->missingPos;
            continue;
        }
        const float effHoriz = !slotName.empty() ? maxPackedHoriz : maxHoriz;
        if (horizDist > effHoriz || dy > kMaxVertMeters) {
            if (diag) ++diag->outOfRange;
            continue;
        }
        if (diag) ++diag->matchedCarried;

        auto& rec = out.carriedCargos[cargoId];
        if (rec.cargoId.empty()) {
            rec.cargoId = cargoId;
            rec.minDistMeters = horizDist;
        } else {
            rec.minDistMeters = std::min(rec.minDistMeters, horizDist);
        }
        if (!slotName.empty()) {
            ++rec.packedCount;
        } else {
            ++rec.looseCount;
            ++out.totalLooseUnits;
        }
        ++out.totalCarriedUnits;
    }

    static size_t s_lastEntries = static_cast<size_t>(-1);
    static int s_lastUnits = -1;
    if (entries.size() != s_lastEntries || out.totalCarriedUnits != s_lastUnits) {
        s_lastEntries = entries.size();
        s_lastUnits = out.totalCarriedUnits;
        Log("live-save: net cargo entities=%zu carried=%d loose=%d", entries.size(),
            out.totalCarriedUnits, out.totalLooseUnits);
    }
}

bool IsKnownCargoId(const StringTable* strings, const std::string& cargoId) {
    if (cargoId.empty()) return false;
    if (strings != nullptr && !strings->cargos.empty()) {
        return strings->cargos.find(cargoId) != strings->cargos.end();
    }
    // Early load / probe path: reject random native memory but keep unknown mission cargo.
    return cargoId.rfind("Cargo", 0) == 0 || cargoId.rfind("Consumable", 0) == 0;
}

// Transform3d stores a row-major 4x4 at +0x20+off (verified off=0x1c for live cargo).
// The matrix often starts on a 4-byte, not 8-byte, boundary.
bool TryExtractNativeTransformPos(uintptr_t xform, Vec3& posOut) {
    uint8_t buf[0x90]{};
    if (!IsUserPtr(xform) || !ReadBytes(xform + 0x20, buf, sizeof(buf))) return false;
    for (size_t off = 0x08; off + 0x40 <= sizeof(buf); off += 4) {
        float m[16]{};
        std::memcpy(m, buf + off, sizeof(m));
        bool finite = true;
        for (float f : m) {
            if (!std::isfinite(f)) {
                finite = false;
                break;
            }
        }
        if (!finite) continue;
        if (std::fabs(m[3]) > 1e-3f || std::fabs(m[7]) > 1e-3f ||
            std::fabs(m[11]) > 1e-3f || std::fabs(m[15] - 1.0f) > 1e-3f) {
            continue;
        }
        const float r0 = m[0] * m[0] + m[1] * m[1] + m[2] * m[2];
        const float r1 = m[4] * m[4] + m[5] * m[5] + m[6] * m[6];
        const float r2 = m[8] * m[8] + m[9] * m[9] + m[10] * m[10];
        if (r0 < 0.5f || r0 > 1.5f || r1 < 0.5f || r1 > 1.5f || r2 < 0.5f || r2 > 1.5f) {
            continue;
        }
        const Vec3 p{m[12], m[13], m[14]};
        if (IsPlausibleWorldCoord(p)) {
            posOut = p;
            return true;
        }
    }
    return false;
}

// Packed cargo leaves levelSpawnedCargoById and has no verified truck-side storage offset,
// so it is inferred from world/delivery transitions (see ObservePackedCargo in logistics).
PackedCargoTracker g_packedCargo;
HeldCargoTracker g_heldCargo;  // crane/winch-attached cargo, inferred from world drops

// --- Direct packed-cargo read from the HUD cargo slot views --------------------------
// GameSession[48] HudStateManagerMr -> [2] HudStateIngame -> [4] HudControllersManagerMr
//   -> [5] dict["CargoSlots"] = HudCargoSlotsUiController
//   -> [4] HudCargoSlotsUiView -> [4] CargoSlotPool -> [4] array<CargoSlotView> (active)
//   -> [4] UiModOrLegacyImageHolder -> [1] cargo icon name.
// HudCargoSlotsUiController[7] CargoTypesDescsStorage[3] maps cargo id -> {20,40,long} icon
// names, so the icons of the active slot views identify exactly what is packed and how many
// units. Verified live: 5 views with cargoTypeBigBox20 = 5 x CargoCrateLarge on the truck.
struct HudSlotDiagEntry {
    bool isTruckSlot = false;
    bool isPlaceholder = false;
    float width = 0.0f;
    int slotUnits = 0;
    std::string icon;
    std::string resolvedCargoId;
};

int LogTrunksPerLoad(const std::string& cargoId) {
    if (cargoId == "CargoLogsShort" || cargoId == "CargoLogsMedium" ||
        cargoId == "CargoLogsLong") {
        return 3;
    }
    return 1;
}

bool TryExtractSslVec3(uintptr_t poolBase, const SslVal& v, Vec3& posOut) {
    if (v.tag() != kSslTagObject || !IsUserPtr(v.ptr())) return false;
    SslObjHeader h;
    if (!ReadSslObjHeader(poolBase, v.ptr(), h)) return false;
    if (h.nativeSizeFn == 0) {
        if (h.numFields >= 3) {
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (ReadFieldFloat(v.ptr(), 0, x) && ReadFieldFloat(v.ptr(), 1, y) &&
                ReadFieldFloat(v.ptr(), 2, z)) {
                const Vec3 p{x, y, z};
                if (IsPlausibleWorldCoord(p)) {
                    posOut = p;
                    return true;
                }
            }
        }
        return false;
    }
    uint8_t buf[0x4C]{};
    const bool bulkOk = ReadBytes(v.ptr(), buf, sizeof(buf));
    for (size_t off : {size_t(0x20), size_t(0x28), size_t(0x30), size_t(0x38), size_t(0x40)}) {
        Vec3 p{};
        if (bulkOk) {
            std::memcpy(&p, buf + off, sizeof(Vec3));
        } else if (!ReadBytes(v.ptr() + off, &p, sizeof(Vec3))) {
            continue;
        }
        if (IsPlausibleWorldCoord(p) &&
            (std::fabs(p.x) + std::fabs(p.y) + std::fabs(p.z) > 0.05f)) {
            posOut = p;
            return true;
        }
    }
    return false;
}

void ReadIngameMarkersAndTrailer(uintptr_t poolBase, uintptr_t gameSession, SaveState& out,
                                  std::vector<std::string>* probeLines = nullptr) {
    if (gameSession == 0) return;

    // GameSession[22] IngameMarkersProvider:
    //   [14] currTrailer, [18] markers (dict -> IngameMarkerData),
    //   [19] currStageIdx (int), [20] currObjId (string)
    uintptr_t markersProv = 0;
    if (ReadFieldObj(gameSession, 22, markersProv)) {
        SslObjHeader mph;
        if (ReadSslObjHeader(poolBase, markersProv, mph) &&
            mph.className == "IngameMarkersProvider" && mph.nativeSizeFn == 0) {
            uintptr_t currTrailerPtr = 0;
            if (ReadFieldObj(markersProv, 14, currTrailerPtr)) {
                out.hasLiveTrailerPtr = true;
                out.trailerAttached = true;
            }
            int stIdx = -1;
            if (ReadFieldInt(markersProv, 19, stIdx, -1) && stIdx >= 0) {
                out.liveCurrStageIdx = stIdx;
            }
            std::string currObj;
            if (ReadFieldString(markersProv, 20, currObj) && !currObj.empty()) {
                out.liveCurrObjId = std::move(currObj);
            }
            uintptr_t markersDict = 0;
            if (ReadFieldObj(markersProv, 18, markersDict)) {
                std::vector<std::pair<std::string, SslVal>> mEntries;
                if (ReadSslDict(poolBase, markersDict, mEntries, 1024)) {
                    int dumped = 0;
                    for (const auto& [mkey, mv] : mEntries) {
                        if (mv.tag() != kSslTagObject) continue;
                        SslObjHeader mdh;
                        if (!ReadSslObjHeader(poolBase, mv.ptr(), mdh) ||
                            mdh.className != "IngameMarkerData" || mdh.numFields < 8) {
                            continue;
                        }
                        std::string id;
                        ReadFieldString(mv.ptr(), 3, id);
                        bool isObj = false;
                        ReadFieldBool(mv.ptr(), 7, isObj, false);
                        SslVal posVal;
                        Vec3 pos{};
                        const bool hasPos =
                            ReadSslField(mv.ptr(), 4, posVal) &&
                            TryExtractSslVec3(poolBase, posVal, pos);
                        if (isObj && !id.empty() && hasPos) {
                            out.liveObjectivePositions[id] = pos;
                        }
                        if (probeLines && (isObj || dumped < 8)) {
                            std::string iconName;
                            ReadFieldString(mv.ptr(), 1, iconName);
                            char buf[256];
                            std::snprintf(buf, sizeof(buf),
                                          "  marker key=%s id=%s icon=%s isObj=%d hasPos=%d pos=(%.1f,%.1f,%.1f)",
                                          mkey.c_str(), id.c_str(), iconName.c_str(), isObj ? 1 : 0,
                                          hasPos ? 1 : 0, pos.x, pos.y, pos.z);
                            probeLines->emplace_back(buf);
                            ++dumped;
                        }
                    }
                }
            }
        }
    }

    // GameSession[37] TrailerStatController: [4] currentTrailerName (string)
    uintptr_t trlStat = 0;
    if (ReadFieldObj(gameSession, 37, trlStat)) {
        SslObjHeader tsh;
        if (ReadSslObjHeader(poolBase, trlStat, tsh) &&
            tsh.className == "TrailerStatController" && tsh.nativeSizeFn == 0) {
            std::string trlName;
            if (ReadFieldString(trlStat, 4, trlName) && !trlName.empty()) {
                out.attachedTrailerName = trlName;
                out.trailerAttached = true;
            }
        }
    }

    // GameSession[26] ObjectiveTruckResolver: [4] truckLevelData, [5] truckSpawnLevel
    uintptr_t resolver = 0;
    if (ReadFieldObj(gameSession, 26, resolver)) {
        SslObjHeader rh;
        if (ReadSslObjHeader(poolBase, resolver, rh) &&
            rh.className == "ObjectiveTruckResolver" && rh.nativeSizeFn == 0) {
            uintptr_t spawnDict = 0;
            if (ReadFieldObj(resolver, 5, spawnDict)) {
                std::vector<std::pair<std::string, SslVal>> sEntries;
                if (ReadSslDict(poolBase, spawnDict, sEntries, 512)) {
                    for (const auto& [tid, sv] : sEntries) {
                        if (tid.empty() || sv.tag() != kSslTagString) continue;
                        std::string lvl;
                        if (ReadSslStringObj(sv.ptr(), lvl) && !lvl.empty()) {
                            out.liveObjectiveTruckLevels[tid] = lvl;
                        }
                    }
                }
            }
            if (probeLines) {
                char hbuf[256];
                std::snprintf(hbuf, sizeof(hbuf),
                              "  TrailerStat.currentTrailerName='%s' hasLiveTrailerPtr=%d "
                              "currObj='%s' currStage=%d resolverTrucks=%zu",
                              out.attachedTrailerName.c_str(), out.hasLiveTrailerPtr ? 1 : 0,
                              out.liveCurrObjId.c_str(), out.liveCurrStageIdx,
                              out.liveObjectiveTruckLevels.size());
                probeLines->emplace_back(hbuf);
            }
        }
    }
}

void ReadLivePhasedBuildings(uintptr_t poolBase, uintptr_t gameSession, SaveState& out,
                             std::vector<std::string>* probeLines = nullptr) {
    if (gameSession == 0) return;

    // GameSession[17] modelsBuildingManager -> ModelsPhaseBuildingManager[4]
    // currentObjModelStateIdByTag: dict<string, int|string|bool> holding the live 3D world
    // build phase of every bridge, rockslide, pipeline, and phased structure on the active map.
    uintptr_t mbmObj = 0;
    if (!ReadFieldObj(gameSession, 17, mbmObj) || mbmObj == 0) return;
    SslObjHeader mh;
    if (!ReadSslObjHeader(poolBase, mbmObj, mh) || mh.nativeSizeFn != 0) return;

    uintptr_t stateDict = 0;
    if (!ReadFieldObj(mbmObj, 4, stateDict) || stateDict == 0) return;
    std::vector<std::pair<std::string, SslVal>> states;
    if (!ReadSslDict(poolBase, stateDict, states, 512)) return;

    if (probeLines) {
        char hdr[256];
        std::snprintf(hdr, sizeof(hdr),
                      "--- Phased Buildings / Bridges (GameSession[17] %s): %zu entries ---",
                      mh.className.c_str(), states.size());
        probeLines->emplace_back(hdr);
    }

    size_t printed = 0;
    for (const auto& [tag, sv] : states) {
        if (tag.empty()) continue;
        std::string valStr;
        bool validVal = false;
        if (sv.tag() == kSslTagInt) {
            valStr = std::to_string(sv.asInt());
            validVal = true;
        } else if (sv.tag() == kSslTagBool) {
            valStr = sv.asBool() ? "1" : "0";
            validVal = true;
        } else if (sv.tag() == kSslTagString) {
            if (ReadSslStringObj(sv.ptr(), valStr)) {
                validVal = true;
            }
        }
        if (!validVal) continue;
        out.livePhasedBuildings[tag] = valStr;
        if (probeLines && printed < 48) {
            char line[320];
            std::snprintf(line, sizeof(line), "  %s = \"%s\" [%s]", tag.c_str(), valStr.c_str(),
                          IsPhasedBuildingStateBuilt(valStr) ? "BUILT" : "unbuilt");
            probeLines->emplace_back(line);
            ++printed;
        }
    }
}

bool ReadHudPackedCargos(uintptr_t poolBase, uintptr_t gameSession, const StringTable* strings,
                         SaveState& out, CargoProbeStats* diag = nullptr,
                         std::string* statusOut = nullptr,
                         std::vector<HudSlotDiagEntry>* slotDiagOut = nullptr,
                         bool allowClearTracker = false) {
    auto fail = [&](const char* why) {
        if (statusOut) *statusOut = why;
        return false;
    };
    uintptr_t hudMgr = 0, ingame = 0, ctrlMgr = 0, controllers = 0, controller = 0;
    if (!ReadFieldObj(gameSession, 48, hudMgr)) return fail("no GameSession[48] hudMgr");
    if (!ReadFieldObj(hudMgr, 2, ingame)) return fail("no hudMgr[2] ingame");
    if (!ReadFieldObj(ingame, 4, ctrlMgr)) return fail("no ingame[4] ctrlMgr");
    if (!ReadFieldObj(ctrlMgr, 5, controllers)) return fail("no ctrlMgr[5] controllers");

    std::vector<std::pair<std::string, SslVal>> entries;
    if (!ReadSslDict(poolBase, controllers, entries, 256)) return fail("controllers dict unreadable");
    for (const auto& [key, v] : entries) {
        if (key == "CargoSlots" && v.tag() == kSslTagObject) {
            controller = v.ptr();
            break;
        }
    }
    if (controller == 0) return fail("no CargoSlots controller");
    SslObjHeader ctrlH;
    if (!ReadSslObjHeader(poolBase, controller, ctrlH) ||
        ctrlH.className != "HudCargoSlotsUiController") {
        return fail("controller class mismatch");
    }

    bool ctrlEnabled = true, isHideMode = false;
    ReadFieldBool(controller, 0, ctrlEnabled, true);
    ReadFieldBool(controller, 1, isHideMode, false);

    uintptr_t descStorage = 0;
    if (!ReadFieldObj(controller, 7, descStorage)) return fail("no controller[7] descStorage");
    static thread_local uintptr_t s_descStorage = 0;
    static thread_local bool s_descHaveStrings = false;
    static thread_local std::unordered_set<std::string> s_allCargoIcons;
    static thread_local std::unordered_map<std::string, std::string> s_iconToCargo;
    static thread_local std::unordered_map<std::string, std::string> s_iconWidthToCargo;
    static thread_local std::unordered_set<std::string> s_ambiguousCargos;
    static thread_local std::unordered_map<std::string, std::vector<std::string>>
        s_iconCandidates;

    const bool haveStringsNow = (strings != nullptr && !strings->cargoSlots.empty());
    if (descStorage != s_descStorage || (haveStringsNow && !s_descHaveStrings)) {
        uintptr_t descDict = 0;
        std::vector<std::pair<std::string, SslVal>> descs;
        std::unordered_map<std::string, std::set<std::string>> iconCands;
        if (ReadFieldObj(descStorage, 3, descDict) &&
            ReadSslDict(poolBase, descDict, descs, 512) && !descs.empty()) {
            s_allCargoIcons.clear();
            s_iconToCargo.clear();
            s_iconWidthToCargo.clear();
            s_ambiguousCargos.clear();
            s_iconCandidates.clear();
            for (const auto& [cargoId, dv] : descs) {
                if (dv.tag() != kSslTagObject || cargoId.empty()) continue;
                for (int fi = 2; fi <= 4; ++fi) {
                    std::string icon;
                    if (!ReadFieldString(dv.ptr(), fi, icon) || icon.empty()) continue;
                    if (icon.find("Universal") != std::string::npos ||
                        icon.find("Placeholder") != std::string::npos) {
                        continue;
                    }
                    s_allCargoIcons.insert(icon);
                    iconCands[icon].insert(cargoId);
                }
            }
            if (!iconCands.empty()) {
                s_descStorage = descStorage;
                s_descHaveStrings = haveStringsNow;
                for (const auto& [icon, ids] : iconCands) {
                    s_iconCandidates[icon] = std::vector<std::string>(ids.begin(), ids.end());
                    if (ids.size() == 1) {
                        s_iconToCargo.emplace(icon, *ids.begin());
                    } else {
                        std::unordered_map<int, std::vector<std::string>> bySlots;
                        for (const std::string& cid : ids) {
                            const int sl = (strings && strings->HasCargoSlotEntry(cid)) ? strings->CargoSlots(cid) : 0;
                            bySlots[sl > 0 ? sl : 0].push_back(cid);
                        }
                        for (const auto& [sl, cids] : bySlots) {
                            if (sl > 0 && cids.size() == 1) {
                                s_iconWidthToCargo.emplace(
                                    icon + "#" + std::to_string(sl), cids[0]);
                            } else {
                                for (const std::string& cid : cids) {
                                    s_ambiguousCargos.insert(cid);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    if (s_iconToCargo.empty()) return fail("iconToCargo map empty");

    uintptr_t view = 0, pool = 0, active = 0;
    if (!ReadFieldObj(controller, 4, view)) return fail("no controller[4] view");
    SslObjHeader viewH;
    if (!ReadSslObjHeader(poolBase, view, viewH) || viewH.className != "HudCargoSlotsUiView") {
        return fail("view class mismatch");
    }
    if (!ReadFieldObj(view, 4, pool)) return fail("no view[4] cargoSlotPool");
    SslObjHeader poolH;
    if (!ReadSslObjHeader(poolBase, pool, poolH) || poolH.className != "CargoSlotPool") {
        return fail("pool class mismatch");
    }

    bool isOnFadeOut = false;
    bool trailerHasSlots = false, truckHasSlots = false;
    ReadFieldBool(view, 3, isOnFadeOut, false);
    ReadFieldBool(view, 5, trailerHasSlots, false);
    ReadFieldBool(view, 6, truckHasSlots, false);

    // Collect slot views from view[1] truckSlots (bed) and pool[4] takenObjects (bed + trailer).
    // CargoSlotView[1] cargoWidth is UI pixel width (36.0 px per cargo slot).
    std::vector<uintptr_t> slotPtrs;
    std::unordered_set<uintptr_t> seenSlots;
    std::unordered_set<uintptr_t> truckSlotSet;
    auto addSlot = [&](uintptr_t p, bool isTruck) {
        if (p == 0) return;
        if (isTruck) truckSlotSet.insert(p);
        if (seenSlots.insert(p).second) slotPtrs.push_back(p);
    };
    uintptr_t truckSlotsArr = 0;
    if (ReadFieldObj(view, 1, truckSlotsArr)) {
        std::vector<SslVal> truckSlots;
        if (ReadSslArray(poolBase, truckSlotsArr, truckSlots, 128)) {
            for (const SslVal& sv : truckSlots) {
                if (sv.tag() == kSslTagObject) addSlot(sv.ptr(), true);
            }
        }
    }
    if (!ReadFieldObj(pool, 4, active)) return fail("no pool[4] takenObjects");
    std::vector<SslVal> slots;
    if (!ReadSslArray(poolBase, active, slots, 128)) return fail("takenObjects array unreadable");
    for (const SslVal& sv : slots) {
        if (sv.tag() == kSslTagObject) addSlot(sv.ptr(), false);
    }

    int truckCapSlots = 0;
    int trailerCapSlots = 0;
    for (uintptr_t slotPtr : slotPtrs) {
        float w = 0.0f;
        ReadFieldFloat(slotPtr, 1, w, 0.0f);
        const int u = (w >= 18.0f) ? std::max(1, static_cast<int>(std::lround(w / 36.0f))) : 1;
        if (truckSlotSet.count(slotPtr)) truckCapSlots += u;
        else trailerCapSlots += u;
    }
    out.truckCargoCapacity = truckCapSlots;
    out.trailerCargoCapacity = trailerCapSlots;
    out.trailerAttached = out.trailerAttached || trailerHasSlots || (trailerCapSlots > 0);
    out.cargoCapacityValid = (truckCapSlots > 0 || trailerCapSlots > 0);

    std::unordered_map<std::string, int> packed;
    size_t occupiedSlots = 0;
    size_t resolvedSlots = 0;
    size_t unresolvedOccupied = 0;
    int occupiedSlotWidthUnits = 0;
    for (uintptr_t slotPtr : slotPtrs) {
        uintptr_t holder = 0;
        if (!ReadFieldObj(slotPtr, 4, holder)) continue;
        std::string icon;
        ReadFieldString(holder, 1, icon);
        float width = 0.0f;
        ReadFieldFloat(slotPtr, 1, width, 0.0f);
        const int slotUnits =
            (width >= 18.0f) ? std::max(1, static_cast<int>(std::lround(width / 36.0f))) : 1;
        const bool isPlaceholder =
            icon.empty() || icon.find("Universal") != std::string::npos ||
            icon.find("Placeholder") != std::string::npos ||
            icon.find("Empty") != std::string::npos ||
            s_allCargoIcons.find(icon) == s_allCargoIcons.end();

        std::string resolvedId;
        if (!isPlaceholder) {
            ++occupiedSlots;
            occupiedSlotWidthUnits += slotUnits;
            if (const auto it = s_iconToCargo.find(icon); it != s_iconToCargo.end()) {
                resolvedId = it->second;
            } else if (const auto wit = s_iconWidthToCargo.find(
                           icon + "#" + std::to_string(slotUnits));
                       wit != s_iconWidthToCargo.end()) {
                resolvedId = wit->second;
            }
            if (resolvedId.empty()) {
                // Ambiguous container icons (e.g. cargoTypeContainerAlt20) cannot be told
                // apart by width: the HUD slot is one visual cell even when the cargo takes
                // 2+ slots. Use the active mission's remaining cargo as the tie-breaker.
                const auto cit = s_iconCandidates.find(icon);
                if (cit != s_iconCandidates.end() && !out.active.empty()) {
                    std::set<std::string> wanted;
                    for (const ObjectiveState& o : out.active) {
                        if (!out.tracked.empty() && o.id != out.tracked) continue;
                        for (const CargoNeed& c : o.cargos) {
                            if (c.cargo.empty()) continue;
                            if (c.aim > 0 && c.cur >= c.aim) continue;
                            wanted.insert(c.cargo);
                        }
                    }
                    if (wanted.empty()) {
                        for (const ObjectiveState& o : out.active) {
                            for (const CargoNeed& c : o.cargos) {
                                if (!c.cargo.empty() && (c.aim <= 0 || c.cur < c.aim)) {
                                    wanted.insert(c.cargo);
                                }
                            }
                        }
                    }
                    std::string pick;
                    int hits = 0;
                    for (const std::string& cid : cit->second) {
                        if (!wanted.count(cid)) continue;
                        pick = cid;
                        ++hits;
                    }
                    if (hits == 1) resolvedId = pick;
                }
            }
            if (!resolvedId.empty()) {
                ++packed[resolvedId];
                ++resolvedSlots;
            } else {
                ++unresolvedOccupied;
            }
        }
        if (slotDiagOut && slotDiagOut->size() < 32) {
            slotDiagOut->push_back(HudSlotDiagEntry{
                truckSlotSet.count(slotPtr) > 0, isPlaceholder, width, slotUnits, icon,
                resolvedId});
        }
    }
    out.packedSlotWidth = occupiedSlotWidthUnits;
    out.cargoTelemetryRead = true;

    static thread_local uintptr_t s_lastSlotDiagView = 0;
    static thread_local size_t s_lastTruckSlots = static_cast<size_t>(-1);
    static thread_local size_t s_lastTakenSlots = static_cast<size_t>(-1);
    static thread_local bool s_lastTrailerFlag = false;
    static thread_local int s_lastTruckCap = -1;
    static thread_local int s_lastTrlCap = -1;
    if (s_lastSlotDiagView != view || s_lastTruckSlots != truckSlotSet.size() ||
        s_lastTakenSlots != slots.size() || s_lastTrailerFlag != out.trailerAttached ||
        s_lastTruckCap != truckCapSlots || s_lastTrlCap != trailerCapSlots) {
        s_lastSlotDiagView = view;
        s_lastTruckSlots = truckSlotSet.size();
        s_lastTakenSlots = slots.size();
        s_lastTrailerFlag = out.trailerAttached;
        s_lastTruckCap = truckCapSlots;
        s_lastTrlCap = trailerCapSlots;
        Log("hud slots: truckSlots=%zu poolTaken=%zu truckCap=%d trlCap=%d trlSlots=%d trlAtt=%d truck=%d occ=%zu widthSlots=%d",
            truckSlotSet.size(), slots.size(), truckCapSlots, trailerCapSlots,
            trailerHasSlots ? 1 : 0, out.trailerAttached ? 1 : 0, truckHasSlots ? 1 : 0,
            occupiedSlots, occupiedSlotWidthUnits);
    }

    if (occupiedSlots == 0) {
        // When the HUD cargo slots are visibly active and show zero occupied cargo slots,
        // clear stale inferred packed counts so an empty bed does not stay marked loaded.
        if (ctrlEnabled && !isHideMode && !isOnFadeOut) {
            for (auto& [id, rec] : out.carriedCargos) rec.packedCount = 0;
            if (allowClearTracker) {
                g_packedCargo.onTruck.clear();
            }
            out.totalCarriedUnits = 0;
            out.totalLooseUnits = 0;
            for (const auto& [id, rec] : out.carriedCargos) {
                out.totalCarriedUnits += rec.total();
                out.totalLooseUnits += rec.looseCount;
            }
        }
        if (statusOut) {
            *statusOut = "empty (taken=" + std::to_string(slots.size()) +
                         " occ=0 icons=" + std::to_string(s_iconToCargo.size()) + ")";
        }
        return false;
    }

    if (packed.empty()) {
        if (statusOut) {
            *statusOut = "unresolved (taken=" + std::to_string(slots.size()) +
                         " occ=" + std::to_string(occupiedSlots) +
                         " icons=" + std::to_string(s_iconToCargo.size()) + ")";
        }
        return false;
    }

    static thread_local std::string s_lastHud;
    std::string detail;
    for (const auto& [id, n] : packed) {
        if (!detail.empty()) detail += ", ";
        detail += id + ":" + std::to_string(n);
    }
    if (detail != s_lastHud) {
        s_lastHud = detail;
        Log("live-save: hud packed [%s]", detail.c_str());
    }

    // Authoritative for uniquely identifiable packed units; preserve inferred packed counts
    // for genuinely ambiguous-icon cargos when unresolved occupied slots are still present.
    for (auto& [id, rec] : out.carriedCargos) {
        if (unresolvedOccupied == 0 || s_ambiguousCargos.find(id) == s_ambiguousCargos.end()) {
            rec.packedCount = 0;
        }
    }
    for (const auto& [id, n] : packed) {
        auto& rec = out.carriedCargos[id];
        if (rec.cargoId.empty()) rec.cargoId = id;
        rec.packedCount = n;
    }
    if (allowClearTracker && unresolvedOccupied == 0) {
        g_packedCargo.onTruck = packed;
    }
    out.totalCarriedUnits = 0;
    out.totalLooseUnits = 0;
    for (const auto& [id, rec] : out.carriedCargos) {
        out.totalCarriedUnits += rec.total();
        out.totalLooseUnits += rec.looseCount;
    }
    out.cargoTelemetryValid = !(unresolvedOccupied > 0 && resolvedSlots == 0);
    if (diag) {
        diag->containerClass = "hud-cargo-slots";
        diag->containerOk = true;
        diag->matchedCarried += packed.size();
    }
    if (statusOut) {
        *statusOut = "ok (taken=" + std::to_string(slots.size()) +
                     " occ=" + std::to_string(occupiedSlots) +
                     " resolved=" + std::to_string(resolvedSlots) +
                     " unresolved=" + std::to_string(unresolvedOccupied) +
                     " icons=" + std::to_string(s_iconToCargo.size()) + ")";
    }
    return true;
}

// Single-player source: GameSession[69] (TruckCollisionController)[30] (levelSpawnedCargoById)
// is the authoritative list of cargo units that currently exist in the level. Packed units
// leave that dict, so packed counts come from ReadHudPackedCargos above, with
// ObservePackedCargo as the fallback when the HUD path is unreadable.
void ReadLiveSpawnedCargos(uintptr_t poolBase, uintptr_t gameSession, const Vec3& truckPos,
                           float overpackRadiusMeters, float truckSpeedKmh,
                           const StringTable* strings, SaveState& out,
                           const std::string& liveLevel, CargoProbeStats* diag = nullptr,
                           bool feedInference = false,
                           std::unordered_map<std::string, int>* worldOut = nullptr,
                           bool* readOk = nullptr,
                           const std::unordered_map<std::string, int>* deliveredHw = nullptr) {
    uintptr_t collide = 0;
    if (!ReadFieldObj(gameSession, kGameSessionTruckCollisionCtrlField, collide)) return;
    SslObjHeader ch;
    if (!ReadSslObjHeader(poolBase, collide, ch) ||
        ch.className != "TruckCollisionController" || ch.nativeSizeFn != 0) {
        if (diag) diag->containerClass = ch.className.empty() ? "GameSession[69] invalid" : ch.className;
        return;
    }
    uintptr_t dict = 0;
    if (!ReadFieldObj(collide, kTruckCollisionLevelCargoField, dict)) {
        if (diag) diag->containerClass = "levelSpawnedCargoById (null)";
        return;
    }

    std::vector<SslVal> entries;
    std::string dictClass;
    if (!ReadSslDictValues(poolBase, dict, entries, 4096, &dictClass)) {
        if (diag) diag->containerClass = "levelSpawnedCargoById (" + dictClass + ")";
        return;
    }
    if (readOk != nullptr) *readOk = true;
    out.cargoTelemetryValid = true;
    out.worldCargoPositionsValid = true;
    out.worldCargoPositions.clear();
    if (diag) {
        diag->containerClass = "levelSpawnedCargoById:" + dictClass;
        diag->containerOk = true;
        diag->totalEntries = entries.size();
    }
    float maxHoriz = std::clamp(overpackRadiusMeters, 8.0f, 80.0f);
    if (truckSpeedKmh > 8.0f) maxHoriz = std::min(maxHoriz, 12.0f);
    constexpr float kMaxVertMeters = 20.0f;
    std::unordered_map<std::string, int> worldUnits;  // whole level, per cargo id
    std::unordered_map<std::string, int> rawLooseTrunks;
    size_t nearby = 0;

    for (const SslVal& ev : entries) {
        if (ev.tag() != kSslTagObject || ev.ptr() == 0) continue;
        const uintptr_t obj = ev.ptr();
        SslObjHeader oh;
        if (!ReadSslObjHeader(poolBase, obj, oh) || oh.className != "SpawnedCargoData") continue;
        if (diag) ++diag->matchedEntities;

        std::string cargoId;
        if (!ReadS3dStringAt(obj + kSpawnedCargoTypeOffset, cargoId) || cargoId.empty()) {
            if (diag) ++diag->missingCargoId;
            continue;
        }
        if (!IsKnownCargoId(strings, cargoId)) {
            if (diag) ++diag->missingCargoId;
            continue;
        }
        // Counted even when out of range: the level-wide total is the baseline the packed
        // cargo transition tracker needs.
        ++worldUnits[cargoId];

        uintptr_t xformRef = 0, terrainModel = 0;
        ReadAt(obj + kSpawnedCargoXformOffset, xformRef);
        ReadAt(obj + kSpawnedCargoTerrainOffset, terrainModel);

        Vec3 cargoPos{};
        bool havePos = TryExtractNativeTransformPos(xformRef, cargoPos);
        if (havePos) {
            out.worldCargoPositions[cargoId].push_back(cargoPos);
        }
        float horizDist = -1.0f;
        if (havePos) {
            const float dx = cargoPos.x - truckPos.x;
            const float dy = std::fabs(cargoPos.y - truckPos.y);
            const float dz = cargoPos.z - truckPos.z;
            horizDist = std::sqrt(dx * dx + dz * dz);
            if (horizDist > maxHoriz || dy > kMaxVertMeters) havePos = false;
        }
        if (diag && diag->samples.size() < 12) {
            CargoProbeEntity s;
            s.className = oh.className;
            s.cargoId = cargoId;
            s.havePos = havePos;
            s.pos = cargoPos;
            s.horizDist = horizDist;
            s.object = obj;
            s.terrainModel = terrainModel;
            s.xformRef = xformRef;
            diag->samples.push_back(std::move(s));
        }
        if (!havePos) {
            if (horizDist < 0.0f) {
                if (diag) ++diag->missingPos;
            } else if (diag) {
                ++diag->outOfRange;
            }
            continue;
        }
        if (diag) ++diag->matchedCarried;

        ++nearby;
        auto& rec = out.carriedCargos[cargoId];
        if (rec.cargoId.empty()) {
            rec.cargoId = cargoId;
            rec.minDistMeters = horizDist;
        } else {
            rec.minDistMeters = std::min(rec.minDistMeters, horizDist);
        }
        const int trunksPerLoad = LogTrunksPerLoad(cargoId);
        if (trunksPerLoad > 1) {
            ++rawLooseTrunks[cargoId];
        } else {
            ++rec.looseCount;
        }
    }
    for (const auto& [cid, rawCnt] : rawLooseTrunks) {
        const int loads = rawCnt / LogTrunksPerLoad(cid);
        if (loads > 0) {
            out.carriedCargos[cid].looseCount += loads;
        } else if (out.carriedCargos[cid].packedCount == 0 &&
                   out.carriedCargos[cid].looseCount == 0) {
            out.carriedCargos.erase(cid);
        }
    }

    for (auto wit = worldUnits.begin(); wit != worldUnits.end();) {
        const int per = LogTrunksPerLoad(wit->first);
        if (per > 1) {
            const int loads = wit->second / per;
            if (loads <= 0) {
                wit = worldUnits.erase(wit);
                continue;
            }
            wit->second = loads;
        }
        ++wit;
    }

    // The level dict empties during a level load or when the player quits to the menu. Treating
    // that as "everything got packed" produced a false on-truck=5 in the live log, so only infer
    // while the live level still matches the loaded save.
    const bool levelStable = !out.lastLevel.empty() && liveLevel == out.lastLevel;
    if (feedInference && !levelStable) g_packedCargo = PackedCargoTracker{};
    if (feedInference && levelStable) {
        std::unordered_map<std::string, int> delivered;
        if (deliveredHw != nullptr) {
            delivered = *deliveredHw;
        } else {
            for (const ObjectiveState& o : out.active) {
                std::set<int> seenAct;
                for (const CargoNeed& c : o.cargos) {
                    if (c.cargo.empty() || c.cur <= 0) continue;
                    if (c.actionId > 0 && !seenAct.insert(c.actionId).second) continue;
                    if (!c.map.empty() && c.map != out.lastLevel) continue;
                    delivered[c.cargo] += c.cur;
                }
            }
        }
        PackedCargoUpdate upd;
        ObservePackedCargo(g_packedCargo, out.lastLevel, worldUnits, delivered, &upd);
        if (upd.changed) {
            Log("live-save: on-truck cargo [%s]", upd.detail.empty() ? "-" : upd.detail.c_str());
        }
        for (const auto& [id, n] : g_packedCargo.onTruck) {
            if (n <= 0) continue;
            auto& rec = out.carriedCargos[id];
            if (rec.cargoId.empty()) rec.cargoId = id;
            rec.packedCount = std::max(rec.packedCount, n);
        }
    }

    out.totalCarriedUnits = 0;
    out.totalLooseUnits = 0;
    for (const auto& [id, rec] : out.carriedCargos) {
        out.totalCarriedUnits += rec.total();
        out.totalLooseUnits += rec.looseCount;
    }

    static uintptr_t s_lastDict = 0;
    static size_t s_lastNearby = 0;
    static size_t s_lastWorld = 0;
    size_t worldTotal = 0;
    for (const auto& [id, n] : worldUnits) worldTotal += static_cast<size_t>(n);
    if (dict != s_lastDict || nearby != s_lastNearby || worldTotal != s_lastWorld) {
        s_lastDict = dict;
        s_lastNearby = nearby;
        s_lastWorld = worldTotal;
        Log("live-save: world cargo=%zu nearby=%zu on-truck=%d loose=%d", worldTotal, nearby,
            out.totalCarriedUnits - out.totalLooseUnits, out.totalLooseUnits);
    }
    if (worldOut != nullptr) *worldOut = worldUnits;
}

bool ResolveSslPoolOffsets(uintptr_t poolBase, uint32_t& offSaveSystem, uint32_t& offTrackedCtrl,
                           uint32_t& offGameSession) {
    if (offSaveSystem != 0 && offTrackedCtrl != 0 && offGameSession != 0) return true;
    if (!IsUserPtr(poolBase)) return false;
    constexpr size_t kPoolScanMax = 12u << 20;
    constexpr size_t kPoolChunk = 1u << 20;
    std::vector<uint8_t> pbuf(kPoolChunk + 128);
    constexpr const char* kNameSave = "SaveSystem";
    constexpr const char* kNameCtrl = "TrackedObjectivesController";
    constexpr const char* kNameSess = "GameSession";
    const size_t lenSave = std::strlen(kNameSave);
    const size_t lenCtrl = std::strlen(kNameCtrl);
    const size_t lenSess = std::strlen(kNameSess);

    for (size_t off = 0; off < kPoolScanMax; off += kPoolChunk) {
        SIZE_T got = 0;
        const BOOL ok = ReadProcessMemory(GetCurrentProcess(),
                                          reinterpret_cast<LPCVOID>(poolBase + off),
                                          pbuf.data(), kPoolChunk + 64, &got);
        if (!ok) {
            if (GetLastError() != ERROR_PARTIAL_COPY) break;
            if (got < 8) {
                got = 0;
                for (size_t sub = 0; sub < kPoolChunk; sub += 4096) {
                    SIZE_T subGot = 0;
                    if (!ReadProcessMemory(GetCurrentProcess(),
                                           reinterpret_cast<LPCVOID>(poolBase + off + sub),
                                           pbuf.data() + got, 4096, &subGot)) {
                        if (GetLastError() != ERROR_PARTIAL_COPY || subGot == 0) break;
                    }
                    if (subGot == 0) break;
                    got += subGot;
                }
                if (got < 8) break;
            }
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
            } else if (offGameSession == 0 && i + lenSess < got && pbuf[i + lenSess] == 0 &&
                       std::memcmp(pbuf.data() + i, kNameSess, lenSess) == 0) {
                offGameSession = static_cast<uint32_t>(off + i);
            }
        }
        if (offSaveSystem != 0 && offTrackedCtrl != 0 && offGameSession != 0) break;
        if (got < kPoolChunk) break;
    }
    return offSaveSystem != 0;
}

void ScanForSslRoots(LiveSslCache& cache, bool needSaveSys, bool needTrackedCtrl,
                     bool needGameSession, uintptr_t expectedObjStorage) {
    if (!needSaveSys && !needTrackedCtrl && !needGameSession) return;
    if (!ResolveSslPoolOffsets(cache.poolBase, cache.offSaveSystem, cache.offTrackedCtrl,
                               cache.offGameSession)) {
        return;
    }

    struct MemRegion {
        uintptr_t baseAddr;
        size_t size;
    };
    std::vector<MemRegion> regions;
    {
        uintptr_t cur = 0x100000ULL;
        MEMORY_BASIC_INFORMATION mbi{};
        uint64_t totalBytes = 0;
        while (cur < 0x7FFF00000000ULL &&
               VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == sizeof(mbi)) {
            const uintptr_t regBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            const size_t regSize = mbi.RegionSize;
            if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
                mbi.Protect == PAGE_READWRITE && regSize >= 0x1000) {
                regions.push_back(MemRegion{regBase, regSize});
                totalBytes += regSize;
                if (totalBytes >= (8192ULL << 20)) break;
            }
            if (regBase + regSize <= cur) break;
            cur = regBase + regSize;
        }
    }

    const bool scanSaveCls = needSaveSys && cache.clsSaveSystemCands.empty();
    const bool scanCtrlCls =
        needTrackedCtrl && cache.offTrackedCtrl != 0 && cache.clsTrackedCtrlCands.empty();
    const bool scanSessCls =
        needGameSession && cache.offGameSession != 0 && cache.clsGameSessionCands.empty();

    constexpr size_t kScanChunk = 4u << 20;
    constexpr size_t kScanOverlap = 0x200;
    std::vector<uint8_t> chunk(kScanChunk + kScanOverlap);

    if (scanSaveCls || scanCtrlCls || scanSessCls) {
        for (const auto& reg : regions) {
            if ((!scanSaveCls || !cache.clsSaveSystemCands.empty()) &&
                (!scanCtrlCls || !cache.clsTrackedCtrlCands.empty()) &&
                (!scanSessCls || !cache.clsGameSessionCands.empty())) {
                break;
            }
            for (size_t rOff = 0; rOff < reg.size; rOff += kScanChunk) {
                const size_t toRead = std::min<size_t>(kScanChunk + kScanOverlap, reg.size - rOff);
                SIZE_T got = 0;
                if (!ReadProcessMemory(GetCurrentProcess(),
                                       reinterpret_cast<LPCVOID>(reg.baseAddr + rOff),
                                       chunk.data(), toRead, &got) ||
                    got < 0x170) {
                    continue;
                }
                const size_t scanLimit = std::min<size_t>(kScanChunk, got - 0x168);
                for (size_t off = 0; off <= scanLimit; off += 8) {
                    uint32_t nameOff = 0;
                    std::memcpy(&nameOff, chunk.data() + off + 0x18, 4);
                    const bool isSave = scanSaveCls && nameOff == cache.offSaveSystem;
                    const bool isCtrl = scanCtrlCls && nameOff == cache.offTrackedCtrl;
                    const bool isSess = scanSessCls && nameOff == cache.offGameSession;
                    if (!isSave && !isCtrl && !isSess) continue;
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
                    const uintptr_t addr = reg.baseAddr + rOff + off;
                    if (isSave && nFields == kSaveSystemNumFields &&
                        cache.clsSaveSystemCands.size() < 8) {
                        cache.clsSaveSystemCands.push_back(addr);
                    } else if (isCtrl && nFields == kTrackedCtrlNumFields &&
                               cache.clsTrackedCtrlCands.size() < 8) {
                        cache.clsTrackedCtrlCands.push_back(addr);
                    } else if (isSess && nFields == kGameSessionNumFields &&
                               cache.clsGameSessionCands.size() < 8) {
                        cache.clsGameSessionCands.push_back(addr);
                    }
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
    const bool findSess = needGameSession && !cache.clsGameSessionCands.empty();
    if (!findSave && !findCtrl && !findSess) return;

    uintptr_t bestCtrl = 0;
    bool bestCtrlEnabled = false;
    uintptr_t bestCtrlObjStorage = expectedObjStorage;

    for (const auto& reg : regions) {
        if ((!findSave || cache.saveSystemObj != 0) && (!findCtrl || bestCtrlEnabled) &&
            (!findSess || cache.gameSessionObj != 0)) {
            break;
        }
        for (size_t rOff = 0; rOff < reg.size; rOff += kScanChunk) {
            if ((!findSave || cache.saveSystemObj != 0) && (!findCtrl || bestCtrlEnabled) &&
                (!findSess || cache.gameSessionObj != 0)) {
                break;
            }
            const size_t toRead = std::min<size_t>(kScanChunk + kScanOverlap, reg.size - rOff);
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(),
                                   reinterpret_cast<LPCVOID>(reg.baseAddr + rOff), chunk.data(),
                                   toRead, &got) ||
                got < 0x38) {
                continue;
            }
            const size_t scanLimit = std::min<size_t>(kScanChunk, got - 0x30);
            for (size_t off = 0; off <= scanLimit; off += 8) {
                uint64_t ci = 0;
                std::memcpy(&ci, chunk.data() + off + 0x18, 8);
                if (ci == 0) continue;
                const bool candSave = findSave && cache.saveSystemObj == 0 &&
                                      matchesAny(static_cast<uintptr_t>(ci), cache.clsSaveSystemCands);
                const bool candCtrl = findCtrl && !bestCtrlEnabled &&
                                      matchesAny(static_cast<uintptr_t>(ci), cache.clsTrackedCtrlCands);
                const bool candSess = findSess && cache.gameSessionObj == 0 &&
                                      matchesAny(static_cast<uintptr_t>(ci), cache.clsGameSessionCands);
                if (!candSave && !candCtrl && !candSess) continue;
                int32_t refc = 0;
                uint16_t flags = 0;
                std::memcpy(&refc, chunk.data() + off + 0x00, 4);
                std::memcpy(&flags, chunk.data() + off + 0x10, 2);
                if (refc < 1 || refc > 10'000'000 || (flags & 0x04) != 0) continue;
                const uintptr_t addr = reg.baseAddr + rOff + off;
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
                            bestCtrlObjStorage = mng;
                        }
                    }
                } else if (candSess) {
                    uintptr_t netMgr = 0;
                    if (ValidateGameSession(cache.poolBase, addr, bestCtrlObjStorage, netMgr)) {
                        cache.gameSessionObj = addr;
                    }
                }
            }
        }
    }
    if (findCtrl && bestCtrl != 0) {
        cache.trackedCtrlObj = bestCtrl;
        if (cache.gameSessionObj != 0 && bestCtrlObjStorage != 0) {
            uintptr_t netMgr = 0;
            if (!ValidateGameSession(cache.poolBase, cache.gameSessionObj, bestCtrlObjStorage,
                                     netMgr)) {
                cache.gameSessionObj = 0;
            }
        }
    }
}

uint64_t ComputeSlowDataHash(
    const std::unordered_map<std::string, std::unordered_map<std::string, int>>& cargoStock,
    const std::unordered_map<std::string, std::set<std::string>>& watchpoints,
    const std::unordered_map<std::string, std::set<std::string>>& upgrades) {
    auto hashBytes = [](uint64_t h, const void* data, size_t len) -> uint64_t {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < len; ++i) {
            h ^= p[i];
            h *= 1099511628211ULL;
        }
        return h;
    };
    auto hashStr = [&](uint64_t h, const std::string& s) -> uint64_t {
        h = hashBytes(h, s.data(), s.size());
        const uint8_t sep = 0xFF;
        return hashBytes(h, &sep, 1);
    };
    auto hashU64 = [&](uint64_t h, uint64_t v) -> uint64_t { return hashBytes(h, &v, sizeof(v)); };

    uint64_t stockXor = 0, stockSum = 0;
    for (const auto& [zKey, bucket] : cargoStock) {
        for (const auto& [cid, cnt] : bucket) {
            uint64_t eh = hashStr(1469598103934665603ULL, zKey);
            eh = hashStr(eh, cid);
            eh = hashU64(eh, static_cast<uint64_t>(cnt));
            stockXor ^= eh;
            stockSum += eh;
        }
    }
    uint64_t wpXor = 0, upgXor = 0;
    for (const auto& [lvl, wps] : watchpoints) {
        uint64_t lh = hashStr(1469598103934665603ULL, lvl);
        lh = hashU64(lh, wps.size());
        for (const auto& wid : wps) lh = hashStr(lh, wid);
        wpXor ^= lh;
    }
    for (const auto& [lvl, upgs] : upgrades) {
        uint64_t lh = hashStr(1469598103934665603ULL, lvl);
        lh = hashU64(lh, upgs.size());
        for (const auto& uid : upgs) lh = hashStr(lh, uid);
        upgXor ^= lh;
    }
    uint64_t h = 1469598103934665603ULL;
    h = hashU64(h, stockXor);
    h = hashU64(h, stockSum);
    h = hashU64(h, wpXor);
    h = hashU64(h, upgXor);
    return h;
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
        if (finished && !id.empty()) out.finished.insert(id);
        if (finished && id != out.tracked) continue;

        ObjectiveState o;
        o.id = id;
        o.finished = finished;

        uintptr_t stagesArr = 0;
        if (ReadFieldObj(val.ptr(), 3, stagesArr)) {
            std::vector<SslVal> stages;
            if (ReadSslArray(poolBase, stagesArr, stages, 64)) {
                if (stages.size() <= 1) {
                    o.stageIndex = stages.empty() ? -1 : 0;
                    std::set<std::string> seen;
                    for (const SslVal& st : stages) {
                        if (st.tag() == kSslTagObject) {
                            AddSslStage(poolBase, st.ptr(), o, seen, strings);
                        }
                    }
                } else {
                    ObjectiveState fallbackStage;
                    bool foundActiveStage = false;
                    for (size_t si = 0; si < stages.size(); ++si) {
                        const SslVal& st = stages[si];
                        if (st.tag() != kSslTagObject) continue;
                        ObjectiveState cand;
                        cand.id = id;
                        cand.finished = finished;
                        cand.stageIndex = static_cast<int>(si);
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
                    if (!out.liveCurrObjId.empty() && id == out.liveCurrObjId &&
                        out.liveCurrStageIdx >= 0 &&
                        static_cast<size_t>(out.liveCurrStageIdx) < stages.size()) {
                        const SslVal& liveSt = stages[static_cast<size_t>(out.liveCurrStageIdx)];
                        if (liveSt.tag() == kSslTagObject) {
                            ObjectiveState liveCand;
                            liveCand.id = id;
                            liveCand.finished = finished;
                            liveCand.stageIndex = out.liveCurrStageIdx;
                            std::set<std::string> seen;
                            AddSslStage(poolBase, liveSt.ptr(), liveCand, seen, strings);
                            if (!liveCand.zones.empty() || !liveCand.cargos.empty() ||
                                !liveCand.trucks.empty() || !liveCand.visits.empty() ||
                                liveCand.hasRepair) {
                                o = std::move(liveCand);
                            }
                        }
                    }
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
                  bool forceRescanCtrl, bool* hasLiveWaypoints, const GameState* gs,
                  float overpackRadiusMeters, bool readOnlyProbe) {
    if (hasLiveWaypoints) *hasLiveWaypoints = false;
    if (base == 0) return false;
    try {
        std::lock_guard<std::mutex> lock(g_sslCache.mu);

        uintptr_t poolBase = 0;
        if (!ReadAt(base + kSslStringPoolRva, poolBase) || !IsUserPtr(poolBase)) return false;
        if (poolBase != g_sslCache.poolBase) {
            g_sslCache.poolBase = poolBase;
            g_classMetaCache.clear();
            g_sslCache.offSaveSystem = 0;
            g_sslCache.offTrackedCtrl = 0;
            g_sslCache.offGameSession = 0;
            g_sslCache.clsSaveSystemCands.clear();
            g_sslCache.clsTrackedCtrlCands.clear();
            g_sslCache.clsGameSessionCands.clear();
            g_sslCache.saveSystemObj = 0;
            g_sslCache.trackedCtrlObj = 0;
            g_sslCache.gameSessionObj = 0;
            g_sslCache.cachedSlowSlot = -1;
            g_sslCache.cachedSlowData.reset();
            g_sslCache.cachedSlowHashValid = false;
            g_sslCache.loggedAttach = false;
            g_sslCache.loggedCtrlAttach = false;
            g_sslCache.loggedSessionAttach = false;
        }

        int slotIndex = 0;
        uintptr_t saveObj = 0;
        bool saveValid = g_sslCache.saveSystemObj != 0 &&
                         ValidateSaveSystem(poolBase, g_sslCache.saveSystemObj, slotIndex, saveObj);
        if (!saveValid) g_sslCache.saveSystemObj = 0;

        uintptr_t objStatusMng = 0;
        bool ctrlValid = g_sslCache.trackedCtrlObj != 0 &&
                         ValidateTrackedCtrl(poolBase, g_sslCache.trackedCtrlObj, objStatusMng,
                                             true);
        if (!ctrlValid) g_sslCache.trackedCtrlObj = 0;

        uintptr_t netMgr = 0;
        bool sessValid =
            g_sslCache.gameSessionObj != 0 &&
            ValidateGameSession(poolBase, g_sslCache.gameSessionObj, objStatusMng, netMgr);
        if (!sessValid) g_sslCache.gameSessionObj = 0;

        const auto now = std::chrono::steady_clock::now();
        const bool scanDue = (now - g_sslCache.lastScan) >= std::chrono::seconds(2);
        const bool needSave = !saveValid;
        const bool needCtrl = !ctrlValid && (forceRescanCtrl || scanDue);
        const bool needSess =
            !sessValid && (ctrlValid || (gs && gs->valid)) && (forceRescanCtrl || scanDue);
        if ((needSave && (scanDue || forceRescanCtrl)) || needCtrl || needSess) {
            g_sslCache.lastScan = now;
            ScanForSslRoots(g_sslCache, needSave, !ctrlValid, !sessValid, objStatusMng);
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
            if (g_sslCache.gameSessionObj != 0) {
                sessValid =
                    ValidateGameSession(poolBase, g_sslCache.gameSessionObj, objStatusMng, netMgr);
                if (!sessValid) g_sslCache.gameSessionObj = 0;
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

            // Slow-changing large nested dictionaries ([25] watchPointsData, [26] upgradesGiverData,
            // [29] cargoLoadingCounts ~505 warehouse stock dicts) are refreshed at 1 Hz instead of
            // 10 Hz, cutting SSL ReadProcessMemory syscall volume by ~85%.
            const bool slowDue =
                forceRescanCtrl || !g_sslCache.cachedSlowData ||
                slotIndex != g_sslCache.cachedSlowSlot ||
                (now - g_sslCache.lastSlowPoll) >= std::chrono::milliseconds(1000);
            uintptr_t dictPtr = 0;
            if (slowDue) {
                g_sslCache.lastSlowPoll = now;
                g_sslCache.cachedSlowSlot = slotIndex;
                auto nextSlow = std::make_shared<SlowSaveData>();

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
                                auto& wpSet = nextSlow->discoveredWatchpoints[lvl];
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
                if (ReadFieldObj(saveObj, 26, dictPtr)) {
                    std::vector<std::pair<std::string, SslVal>> outer;
                    if (ReadSslDict(poolBase, dictPtr, outer, 512)) {
                        for (const auto& [lvl, v] : outer) {
                            if (v.tag() != kSslTagObject) continue;
                            std::vector<std::pair<std::string, SslVal>> inner;
                            if (!ReadSslDict(poolBase, v.ptr(), inner, 256)) continue;
                            auto& upgSet = nextSlow->collectedUpgrades[lvl];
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
                            auto& bucket = nextSlow->cargoStock[zoneKey];
                            for (const auto& [cargoType, cv] : inner) {
                                if (cv.tag() == kSslTagInt && !cargoType.empty()) {
                                    bucket[cargoType] = cv.asInt();
                                }
                            }
                        }
                    }
                }
                // Live warehouse stock. GameSession[65] LoadingCargoManager[0] is the runtime
                // dict of CargoStorage keyed by "level || zone"; CargoStorage[3] maps cargo ->
                // count (-1 = unlimited). SaveSystem[29] only mirrors it at save time, so this
                // is what keeps "N left" correct right after cargo is taken.
                if (g_sslCache.gameSessionObj != 0) {
                    uintptr_t lcm = 0;
                    uintptr_t stockDict = 0;
                    if (ReadFieldObj(g_sslCache.gameSessionObj, 65, lcm) &&
                        ReadFieldObj(lcm, 0, stockDict)) {
                        std::vector<std::pair<std::string, SslVal>> outer;
                        if (ReadSslDict(poolBase, stockDict, outer, 4096)) {
                            std::unordered_map<std::string,
                                               std::unordered_map<std::string, int>>
                                live;
                            for (const auto& [zoneKey, v] : outer) {
                                if (v.tag() != kSslTagObject) continue;
                                uintptr_t cargoDict = 0;
                                if (!ReadFieldObj(v.ptr(), 3, cargoDict)) continue;
                                std::vector<std::pair<std::string, SslVal>> inner;
                                if (!ReadSslDict(poolBase, cargoDict, inner, 128)) continue;
                                auto& bucket = live[zoneKey];
                                for (const auto& [cargoType, cv] : inner) {
                                    if (cv.tag() == kSslTagInt && !cargoType.empty()) {
                                        bucket[cargoType] = cv.asInt();
                                    }
                                }
                            }
                            if (!live.empty()) {
                                for (auto& [zk, zbucket] : live) {
                                    auto& dst = nextSlow->cargoStock[zk];
                                    for (const auto& [cid, cnt] : zbucket) dst[cid] = cnt;
                                }
                            }
                        }
                    }
                }
                g_sslCache.cachedSlowHash = ComputeSlowDataHash(
                    nextSlow->cargoStock, nextSlow->discoveredWatchpoints,
                    nextSlow->collectedUpgrades);
                g_sslCache.cachedSlowData = std::move(nextSlow);
                g_sslCache.cachedSlowHashValid = true;
            }
            fresh.slowData = g_sslCache.cachedSlowData;
            fresh.slowDataHash = g_sslCache.cachedSlowHash;
            fresh.slowDataHashValid = g_sslCache.cachedSlowHashValid;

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
            std::string liveObjLevel;
            if (ReadFieldString(objStatusMng, 69, liveObjLevel) && !liveObjLevel.empty()) {
                fresh.lastLevel = std::move(liveObjLevel);
            }

            // [41] objFinished: dict<string, bool> — union with SaveObject[18] finishedObjs
            // rather than clearing, because ObjectiveStatusStorage may hold only a session/region
            // subset while SaveObject retains all previously completed bridges and contracts.
            uintptr_t finDict = 0;
            if (ReadFieldObj(objStatusMng, 41, finDict)) {
                std::vector<std::pair<std::string, SslVal>> finEntries;
                if (ReadSslDict(poolBase, finDict, finEntries, 4096)) {
                    for (const auto& [oid, v] : finEntries) {
                        const bool isDone = (v.tag() == kSslTagBool && v.asBool()) ||
                                            (v.tag() == kSslTagInt && v.asInt() != 0);
                        if (isDone && !oid.empty()) {
                            fresh.finished.insert(oid);
                        }
                    }
                }
            }

            // [45] discoveredObj: array<string> — union with SaveObject[19] discoveredObjs.
            uintptr_t discArr = 0;
            if (ReadFieldObj(objStatusMng, 45, discArr)) {
                std::vector<SslVal> arr;
                if (ReadSslArray(poolBase, discArr, arr, 4096)) {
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

        if (sessValid) {
            ReadIngameMarkersAndTrailer(poolBase, g_sslCache.gameSessionObj, fresh);
            ReadLivePhasedBuildings(poolBase, g_sslCache.gameSessionObj, fresh);
        }

        if (activeObjStatesDict != 0) {
            PopulateObjectiveStatesFromDict(poolBase, activeObjStatesDict, strings, fresh);
        }

        // Live physical cargo detection (packed bed/trailer slots + floating overpacked cargo).
        // Single-player has no MrNetEntityManager, so levelSpawnedCargoById is the primary
        // source; the network-entity dict is an additional co-op source.
        if (sessValid && gs && gs->valid) {
            fresh.carriedCargos.clear();
            fresh.worldCargoPositionsValid = false;
            fresh.worldCargoPositions.clear();
            fresh.totalCarriedUnits = 0;
            fresh.totalLooseUnits = 0;
            fresh.cargoTelemetryValid = false;

            // Compute monotonic delivered totals (actionId-deduped) so mission completion
            // never drops deliveredNow back to 0 and triggers false crane-hold resets.
            static int s_hwSlot = -1;
            static std::string s_hwLevel;
            static std::unordered_map<std::string, int> s_hwDelivered;
            static std::unordered_map<std::string, std::unordered_map<std::string, int>> s_lastObjDeliv;
            if (!readOnlyProbe) {
                if (fresh.slotIndex != s_hwSlot || fresh.lastLevel != s_hwLevel) {
                    s_hwSlot = fresh.slotIndex;
                    s_hwLevel = fresh.lastLevel;
                    s_hwDelivered.clear();
                    s_lastObjDeliv.clear();
                }
                for (const ObjectiveState& o : fresh.active) {
                    std::set<std::pair<int, std::string>> seenAct;
                    std::unordered_map<std::string, int> objDeliv;
                    for (const CargoNeed& c : o.cargos) {
                        if (c.cargo.empty() || c.cur <= 0) continue;
                        if (c.actionId > 0 && !seenAct.emplace(c.actionId, c.cargo).second) {
                            continue;
                        }
                        if (!c.map.empty() && !fresh.lastLevel.empty() && c.map != fresh.lastLevel) {
                            continue;
                        }
                        objDeliv[c.cargo] += c.cur;
                    }
                    const std::string objKey = o.id + "#" + std::to_string(o.stageIndex);
                    auto& prevObj = s_lastObjDeliv[objKey];
                    for (const auto& [cid, curSum] : objDeliv) {
                        const int prevSum = prevObj.count(cid) ? prevObj[cid] : 0;
                        if (curSum > prevSum) {
                            s_hwDelivered[cid] += (curSum - prevSum);
                            prevObj[cid] = curSum;
                        } else if (curSum < prevSum) {
                            prevObj[cid] = curSum;
                        }
                    }
                    for (auto pit = prevObj.begin(); pit != prevObj.end();) {
                        if (!objDeliv.count(pit->first)) pit = prevObj.erase(pit);
                        else ++pit;
                    }
                }
            }

            if (netMgr != 0) {
                ReadLiveCarriedCargos(base, poolBase, netMgr, gs->position, overpackRadiusMeters,
                                      fresh);
                if (fresh.totalCarriedUnits == 0) fresh.cargoTelemetryValid = false;
            }
            // Co-op: only fall back to the level dict when the network source yielded nothing.
            std::unordered_map<std::string, int> worldNow;
            bool worldOk = false;
            if (!fresh.cargoTelemetryValid) {
                ReadLiveSpawnedCargos(poolBase, g_sslCache.gameSessionObj, gs->position,
                                      overpackRadiusMeters, gs->speedKmh, strings, fresh,
                                      gs->levelId, nullptr, !readOnlyProbe, &worldNow, &worldOk,
                                      readOnlyProbe ? nullptr : &s_hwDelivered);
            }
            // The game's own HUD slot views are authoritative for identifiable packed units.
            ReadHudPackedCargos(poolBase, g_sslCache.gameSessionObj, strings, fresh, nullptr,
                                nullptr, nullptr, !readOnlyProbe);

            // Cargo on the crane hook / winch leaves levelSpawnedCargoById without entering a
            // bed slot, so both sources lose it. Infer those units from the world drop.
            if (!readOnlyProbe && worldOk && !fresh.lastLevel.empty() &&
                gs->levelId == fresh.lastLevel) {
                std::unordered_map<std::string, int> packedNow;
                for (const auto& [cid, cc] : fresh.carriedCargos) {
                    if (cc.packedCount > 0) packedNow[cid] = cc.packedCount;
                }
                std::string heldDetail;
                g_heldCargo.Update(worldNow, packedNow, s_hwDelivered, gs->speedKmh,
                                   std::chrono::duration<double>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count(),
                                   &heldDetail);
                if (!heldDetail.empty()) Log("live-save: held cargo [%s]", heldDetail.c_str());
                for (const auto& [cid, n] : g_heldCargo.Held()) {
                    if (n <= 0) continue;
                    auto& rec = fresh.carriedCargos[cid];
                    if (rec.cargoId.empty()) rec.cargoId = cid;
                    rec.looseCount += n;
                    fresh.totalLooseUnits += n;
                    fresh.totalCarriedUnits += n;
                    fresh.cargoTelemetryValid = true;
                }
            } else if (!readOnlyProbe) {
                g_heldCargo.Reset();
            }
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
            g_sslCache.loggedSessionAttach = sessValid;
            Log("live-save: attached (SaveSystem=%p slot=%d SaveObject=%p TrackedCtrl=%p "
                "ObjStorage=%p GameSession=%p active=%zu finished=%zu tracked=%s)",
                reinterpret_cast<void*>(g_sslCache.saveSystemObj), slotIndex,
                reinterpret_cast<void*>(saveObj),
                reinterpret_cast<void*>(g_sslCache.trackedCtrlObj),
                reinterpret_cast<void*>(objStatusMng),
                reinterpret_cast<void*>(g_sslCache.gameSessionObj), fresh.active.size(),
                fresh.finished.size(), fresh.tracked.empty() ? "(none)" : fresh.tracked.c_str());
        } else {
            if (ctrlValid && !g_sslCache.loggedCtrlAttach) {
                g_sslCache.loggedCtrlAttach = true;
                Log("live-save: gameplay controller attached (TrackedCtrl=%p ObjStorage=%p "
                    "active=%zu finished=%zu tracked=%s)",
                    reinterpret_cast<void*>(g_sslCache.trackedCtrlObj),
                    reinterpret_cast<void*>(objStatusMng), fresh.active.size(),
                    fresh.finished.size(),
                    fresh.tracked.empty() ? "(none)" : fresh.tracked.c_str());
            } else if (!ctrlValid) {
                g_sslCache.loggedCtrlAttach = false;
            }
            if (sessValid && !g_sslCache.loggedSessionAttach) {
                g_sslCache.loggedSessionAttach = true;
                Log("live-save: GameSession attached (GameSession=%p NetEntityMgr=%p carried=%d "
                    "loose=%d)",
                    reinterpret_cast<void*>(g_sslCache.gameSessionObj),
                    reinterpret_cast<void*>(netMgr), fresh.totalCarriedUnits,
                    fresh.totalLooseUnits);
            } else if (!sessValid) {
                g_sslCache.loggedSessionAttach = false;
            }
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

bool DumpLiveSslProbe(uintptr_t base, const std::wstring& modDir, const GameState& gsSnapshot,
                      const SaveState& save, const StringTable* strings) {
    if (base == 0 || modDir.empty()) return false;
    try {
        FILE* f = _wfopen(PathJoin(modDir, L"VXNQRQoL-probe.txt").c_str(), L"w");
        if (!f) return false;

        const GameState& probeGs = gsSnapshot;

        SaveState live;
        bool hasWps = false;
        const bool liveOk =
            ReadLiveSave(base, live, strings, true, &hasWps, &probeGs, 26.0f, true);

        std::lock_guard<std::mutex> lock(g_sslCache.mu);
        int slotIndex = -1;
        uintptr_t saveObj = 0;
        uintptr_t objStorage = 0;
        uintptr_t netMgr = 0;
        const bool saveValid =
            g_sslCache.saveSystemObj != 0 &&
            ValidateSaveSystem(g_sslCache.poolBase, g_sslCache.saveSystemObj, slotIndex, saveObj);
        const bool ctrlValid =
            g_sslCache.trackedCtrlObj != 0 &&
            ValidateTrackedCtrl(g_sslCache.poolBase, g_sslCache.trackedCtrlObj, objStorage);
        const bool sessValid =
            g_sslCache.gameSessionObj != 0 &&
            ValidateGameSession(g_sslCache.poolBase, g_sslCache.gameSessionObj, objStorage, netMgr);

        std::fprintf(f, "=== VXNQR Live SSL Diagnostic Dump ===\n");
        std::fprintf(f, "base=%p poolBase=%016llX classMetaCached=%zu\n",
                     reinterpret_cast<void*>(base),
                     static_cast<unsigned long long>(g_sslCache.poolBase),
                     g_classMetaCache.size());
        std::fprintf(f,
                     "poolOff: SaveSystem=0x%08X TrackedObjectivesController=0x%08X "
                     "GameSession=0x%08X\n",
                     g_sslCache.offSaveSystem, g_sslCache.offTrackedCtrl,
                     g_sslCache.offGameSession);
        std::fprintf(f, "roots: SaveSystem=%016llX (%s) slot=%d SaveObject=%016llX\n",
                     static_cast<unsigned long long>(g_sslCache.saveSystemObj),
                     saveValid ? "VALID" : "none", slotIndex,
                     static_cast<unsigned long long>(saveObj));
        std::fprintf(f, "       TrackedCtrl=%016llX (%s) ObjStorage=%016llX\n",
                     static_cast<unsigned long long>(g_sslCache.trackedCtrlObj),
                     ctrlValid ? "VALID" : "none",
                     static_cast<unsigned long long>(objStorage));
        std::fprintf(f, "       GameSession=%016llX (%s) NetEntityMgr=%016llX\n",
                     static_cast<unsigned long long>(g_sslCache.gameSessionObj),
                     sessValid ? "VALID" : "none",
                     static_cast<unsigned long long>(netMgr));
        std::fprintf(f, "truck: valid=%d id=%s level=%s pos=(%.1f, %.1f, %.1f) speed=%.1f\n",
                     probeGs.valid ? 1 : 0, probeGs.truckId.c_str(), probeGs.levelId.c_str(),
                     probeGs.position.x, probeGs.position.y, probeGs.position.z,
                     probeGs.speedKmh);
        std::fprintf(f, "current SaveState: source=%s slot=%d tracked=%s map=%s zones=%zu rev=%llu\n",
                     save.fromLiveMemory ? "LIVE_MEMORY" : "DISK_FALLBACK", save.slotIndex,
                     save.tracked.c_str(), save.trackedMap.c_str(), save.trackedZones.size(),
                     static_cast<unsigned long long>(save.revision));
        std::fprintf(f,
                     "fresh ReadLiveSave: ok=%d tracked=%s active=%zu finished=%zu discovered=%zu "
                     "watchpoints_maps=%zu upgrades_maps=%zu cargoStock=%zu hasWaypoints=%d "
                     "cargoTelemetry=%d carried=%d loose=%d truckCap=%d trlCap=%d trlPtr=%d "
                     "trlName='%s' metric=%d gameTime=%.2f\n",
                     liveOk ? 1 : 0, live.tracked.c_str(), live.active.size(), live.finished.size(),
                     live.discovered.size(), live.DiscoveredWatchpoints().size(),
                     live.CollectedUpgrades().size(), live.CargoStock().size(), hasWps ? 1 : 0,
                     live.cargoTelemetryValid ? 1 : 0, live.totalCarriedUnits,
                     live.totalLooseUnits, live.truckCargoCapacity, live.trailerCargoCapacity,
                     live.hasLiveTrailerPtr ? 1 : 0, live.attachedTrailerName.c_str(),
                     live.metricSystem ? 1 : 0, live.gameTime);

        if (sessValid) {
            std::vector<std::string> markerLines;
            SaveState markerDiag;
            ReadIngameMarkersAndTrailer(g_sslCache.poolBase, g_sslCache.gameSessionObj, markerDiag,
                                        &markerLines);
            if (!markerLines.empty()) {
                std::fprintf(f, "\n--- Persistent SSL Markers / Trailer / Resolver ---\n");
                for (const std::string& ml : markerLines) std::fprintf(f, "%s\n", ml.c_str());
            }

            std::vector<std::string> phasedLines;
            ReadLivePhasedBuildings(g_sslCache.poolBase, g_sslCache.gameSessionObj, markerDiag,
                                    &phasedLines);
            if (!phasedLines.empty()) {
                std::fprintf(f, "\n");
                for (const std::string& pl : phasedLines) std::fprintf(f, "%s\n", pl.c_str());
            }
        }

        if (!live.carriedCargos.empty()) {
            std::fprintf(f, "\n--- Carried / Overpacked Cargo Near Truck ---\n");
            for (const auto& [cid, cc] : live.carriedCargos) {
                std::fprintf(f, "  %s: packed=%d loose=%d minDist=%.1fm\n", cid.c_str(),
                             cc.packedCount, cc.looseCount, cc.minDistMeters);
            }
        }

        if (sessValid && netMgr != 0 && probeGs.valid) {
            SaveState diagSave;
            CargoProbeStats cdiag;
            ReadLiveCarriedCargos(base, g_sslCache.poolBase, netMgr, probeGs.position, 26.0f,
                                  diagSave, &cdiag);
            std::fprintf(
                f,
                "\n--- Cargo Telemetry Diagnostics (MrNetEntityManager[8]) ---\n"
                "  containerClass=%s ok=%d entries=%zu matchedEntities=%zu missingCargoId=%zu "
                "missingPos=%zu outOfRange=%zu matchedCarried=%zu\n",
                cdiag.containerClass.empty() ? "(none)" : cdiag.containerClass.c_str(),
                cdiag.containerOk ? 1 : 0, cdiag.totalEntries, cdiag.matchedEntities,
                cdiag.missingCargoId, cdiag.missingPos, cdiag.outOfRange, cdiag.matchedCarried);
            for (size_t i = 0; i < cdiag.samples.size(); ++i) {
                const auto& s = cdiag.samples[i];
                std::fprintf(
                    f,
                    "  [%zu] cls=%s cargo=%s slot=%s havePos=%d pos=(%.1f,%.1f,%.1f) "
                    "dist=%.1fm phys=%016llX terr=%016llX xform=%016llX\n",
                    i, s.className.c_str(), s.cargoId.c_str(),
                    s.slotName.empty() ? "(loose)" : s.slotName.c_str(), s.havePos ? 1 : 0,
                    s.pos.x, s.pos.y, s.pos.z, s.horizDist,
                    static_cast<unsigned long long>(s.physModel),
                    static_cast<unsigned long long>(s.terrainModel),
                    static_cast<unsigned long long>(s.xformRef));
            }
        }

        // Truck-model cargo diagnosis: resolve every 8-byte slot in the active model window to
        // a cargo id string. Identifies where packed cargo lives in the model, if anywhere.
        if (probeGs.valid && probeGs.addon != 0) {
            std::fprintf(f, "\n--- Truck model cargo refs (addon=%016llX) ---\n",
                         static_cast<unsigned long long>(probeGs.addon));
            std::vector<uint8_t> mbuf(0x2000);
            SIZE_T mGot = 0;
            if (ReadProcessMemory(GetCurrentProcess(),
                                  reinterpret_cast<LPCVOID>(probeGs.addon), mbuf.data(),
                                  mbuf.size(), &mGot) &&
                mGot >= 8) {
                int shown = 0;
                for (SIZE_T off = 0; off + 8 <= mGot && shown < 24; off += 8) {
                    uintptr_t ref = 0;
                    std::memcpy(&ref, mbuf.data() + off, 8);
                    if (!IsUserPtr(ref)) continue;
                    std::string s;
                    if (!ReadS3dStringAt(ref, s) || s.empty()) {
                        char tmp[40]{};
                        SIZE_T g = 0;
                        if (ReadProcessMemory(GetCurrentProcess(),
                                              reinterpret_cast<LPCVOID>(ref), tmp,
                                              sizeof(tmp) - 1, &g) &&
                            g > 4) {
                            s.assign(tmp, std::strlen(tmp));
                        }
                    }
                    if (s.rfind("Cargo", 0) != 0) continue;
                    std::fprintf(f, "  +%04zX -> %s\n", off, s.c_str());
                    ++shown;
                }
                if (shown == 0) std::fprintf(f, "  (no cargo id referenced in first 0x2000 bytes)\n");
            } else {
                std::fprintf(f, "  (model unreadable)\n");
            }
        }

        // Single-player cargo source diagnostics: GameSession[69] -> levelSpawnedCargoById.
        if (sessValid && probeGs.valid) {
            SaveState sdiag;
            CargoProbeStats sd;
            ReadLiveSpawnedCargos(g_sslCache.poolBase, g_sslCache.gameSessionObj,
                                  probeGs.position, 26.0f, probeGs.speedKmh, strings, sdiag,
                                  probeGs.levelId, &sd, false);
            std::string hudStatus;
            std::vector<HudSlotDiagEntry> slotDiags;
            const bool hudOk = ReadHudPackedCargos(
                g_sslCache.poolBase, g_sslCache.gameSessionObj, strings, sdiag, nullptr,
                &hudStatus, &slotDiags, false);
            std::fprintf(f, "  hudCargoSlots=%s [%s] truckCap=%d trlCap=%d",
                         hudOk ? "ok" : "unreadable", hudStatus.c_str(),
                         sdiag.truckCargoCapacity, sdiag.trailerCargoCapacity);
            for (const auto& [cid, cc] : sdiag.carriedCargos) {
                if (cc.packedCount > 0) {
                    std::fprintf(f, " %s=%dp", cid.c_str(), cc.packedCount);
                }
            }
            for (size_t si = 0; si < slotDiags.size(); ++si) {
                const auto& hs = slotDiags[si];
                std::fprintf(f,
                             "\n    slot[%zu]: src=%s ph=%d w=%.1f slots=%d icon='%s' cargo='%s'",
                             si, hs.isTruckSlot ? "TRUCK" : "TRL", hs.isPlaceholder ? 1 : 0,
                             hs.width, hs.slotUnits, hs.icon.c_str(),
                             hs.resolvedCargoId.empty() ? "-" : hs.resolvedCargoId.c_str());
            }
            std::fprintf(f, "\n  onTruck inferred:");
            if (g_packedCargo.onTruck.empty()) {
                std::fprintf(f, " (none)");
            } else {
                for (const auto& [id, n] : g_packedCargo.onTruck) {
                    std::fprintf(f, " %s=%d", id.c_str(), n);
                }
            }
            std::fprintf(f, "  level=%s",
                         g_packedCargo.level.empty() ? "(none)" : g_packedCargo.level.c_str());
            std::fprintf(f, "\n  held inferred:");
            if (g_heldCargo.Held().empty()) {
                std::fprintf(f, " (none)");
            } else {
                for (const auto& [id, n] : g_heldCargo.Held()) {
                    std::fprintf(f, " %s=%d", id.c_str(), n);
                }
            }
            std::fprintf(f, "\n");
            std::fprintf(
                f,
                "\n--- Spawned Cargo Diagnostics (GameSession[69]->TruckCollisionController[30]) "
                "---\n"
                "  containerClass=%s ok=%d entries=%zu matchedSpawned=%zu missingCargoId=%zu "
                "missingPos=%zu outOfRange=%zu matchedCarried=%zu\n",
                sd.containerClass.empty() ? "(none)" : sd.containerClass.c_str(),
                sd.containerOk ? 1 : 0, sd.totalEntries, sd.matchedEntities, sd.missingCargoId,
                sd.missingPos, sd.outOfRange, sd.matchedCarried);
            for (size_t i = 0; i < sd.samples.size(); ++i) {
                const auto& s = sd.samples[i];
                const float dy = s.pos.y - probeGs.position.y;
                std::fprintf(
                    f,
                    "  [%zu] obj=%016llX cls=%s cargo=%s slot=%s havePos=%d "
                    "pos=(%.1f,%.1f,%.1f) dist=%.1fm dy=%.1fm terr=%016llX xform=%016llX\n",
                    i, static_cast<unsigned long long>(s.object), s.className.c_str(),
                    s.cargoId.c_str(), s.slotName.empty() ? "(loose)" : s.slotName.c_str(),
                    s.havePos ? 1 : 0, s.pos.x, s.pos.y, s.pos.z, s.horizDist, dy,
                    static_cast<unsigned long long>(s.terrainModel),
                    static_cast<unsigned long long>(s.xformRef));
            }
            if (!sd.samples.empty() && sd.samples[0].object != 0) {
                std::fprintf(f, "  raw fields[0..9]:");
                for (int fi = 0; fi < 10; ++fi) {
                    SslVal fv;
                    if (!ReadSslField(sd.samples[0].object, fi, fv)) break;
                    std::fprintf(f, " [%d]tag=%02X,ptr=%llX", fi, fv.tag(),
                                 static_cast<unsigned long long>(fv.ptr()));
                }
                std::fprintf(f, "\n");
            }
        }

        // Also probe combine::TRUCK_CARGOES singleton (+0x10 sslVAL) for live diagnostics.
        {
            uintptr_t tcMgr = 0;
            if (ReadAt(base + kTruckCargoesRva, tcMgr) && IsUserPtr(tcMgr)) {
                SslVal sv;
                if (ReadAt(tcMgr + 0x10, sv.raw)) {
                    std::fprintf(f, "\n--- combine::TRUCK_CARGOES (%016llX) ---\n",
                                 static_cast<unsigned long long>(tcMgr));
                    std::fprintf(f, "  +0x10 sslVAL: tag=0x%02X ptr=%016llX\n", sv.tag(),
                                 static_cast<unsigned long long>(sv.ptr()));
                    if (sv.tag() == kSslTagObject && IsUserPtr(sv.ptr())) {
                        SslObjHeader tch;
                        if (ReadSslObjHeader(g_sslCache.poolBase, sv.ptr(), tch)) {
                            std::fprintf(f, "  obj: class=%s numFields=%d native=%016llX\n",
                                         tch.className.c_str(), tch.numFields,
                                         static_cast<unsigned long long>(tch.nativeSizeFn));
                        }
                    }
                }
            }
        }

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
