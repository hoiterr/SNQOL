// SPDX-License-Identifier: MIT
#include "game.h"

#include "game/sig_scan.h"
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
constexpr uintptr_t kTruckCargoesVtableRva = 0x2205540;
constexpr uintptr_t kMinimapNavRva = 0x2A93BB0;
constexpr uintptr_t kMinimapNavVtableRva = 0x22042B8;
constexpr uintptr_t kSslStringPoolDefaultRva = 0x2B38E58;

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
constexpr uintptr_t kGameLogicVtableRva = 0x2228548;
constexpr int kGameLogicLevelLen = 0x698;
constexpr int kGameLogicLevelPtr = 0x6A0;

const MemoryReadFn& GetWin32ReadFn() {
    static const MemoryReadFn kFn = [](uintptr_t addr, void* dst, size_t len) -> bool {
        if (!IsValidUserAddr(addr) || dst == nullptr || len == 0) return false;
        SIZE_T got = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), dst, len,
                                 &got) == TRUE &&
               got == len;
    };
    return kFn;
}

struct ActiveNativeAddrs {
    bool exactBuild = false;
    bool ready = false;
    uintptr_t truckControlRva = 0;
    uintptr_t truckControlVtableRva = 0;
    uintptr_t rigidBodyVtableRva = 0;
    uintptr_t gameLogicRva = 0;
    uintptr_t gameLogicVtableRva = 0;
    uintptr_t minimapNavRva = 0;
    uintptr_t minimapNavVtableRva = 0;
    uintptr_t truckCargoesRva = 0;
    uintptr_t truckCargoesVtableRva = 0;
    uintptr_t sslStringPoolRva = 0;
    NativeCapabilities caps{};
};

struct PatchFallbackRuntime {
    std::mutex mu;
    bool exactBuildMatch = false;
    bool initCalled = false;
    uintptr_t scannedBase = 0;
    PeImageInfo pe;
    PatchFallbackAddresses addrs;
    std::chrono::steady_clock::time_point lastScan{};
    bool loggedActivated = false;
    bool loggedUnvalidated = false;
};

PatchFallbackRuntime g_patchRuntime;
std::atomic<bool> g_exactBuildMatchAtomic{true};

bool IsExactBuildMatch() {
    return g_exactBuildMatchAtomic.load(std::memory_order_relaxed);
}

ActiveNativeAddrs GetActiveNativeAddrs() {
    std::lock_guard<std::mutex> lock(g_patchRuntime.mu);
    ActiveNativeAddrs out;
    if (g_patchRuntime.exactBuildMatch || !g_patchRuntime.initCalled) {
        out.exactBuild = true;
        out.ready = true;
        out.truckControlRva = kTruckControlRva;
        out.truckControlVtableRva = kTruckControlVtableRva;
        out.rigidBodyVtableRva = kRigidBodyVtableRva;
        out.gameLogicRva = kGameLogicRva;
        out.gameLogicVtableRva = kGameLogicVtableRva;
        out.minimapNavRva = kMinimapNavRva;
        out.minimapNavVtableRva = kMinimapNavVtableRva;
        out.truckCargoesRva = kTruckCargoesRva;
        out.truckCargoesVtableRva = kTruckCargoesVtableRva;
        out.sslStringPoolRva = kSslStringPoolDefaultRva;
        out.caps = NativeCapabilities{true, true, true, true, true};
        return out;
    }
    out.exactBuild = false;
    out.caps = g_patchRuntime.addrs.Capabilities();
    // Graceful per-capability degradation: expose whichever subsystems independently validated
    // instead of blacking out the entire overlay when a patch shifts one unrelated class.
    out.ready = out.caps.HasAny();
    if (!out.ready) return out;
    if (out.caps.truck) {
        out.truckControlRva = g_patchRuntime.addrs.truckControlSlotRva;
        out.truckControlVtableRva = g_patchRuntime.addrs.truckControlVtableRva;
        out.rigidBodyVtableRva = g_patchRuntime.addrs.rigidBodyVtableRva;
    }
    if (out.caps.level) {
        out.gameLogicRva = g_patchRuntime.addrs.gameLogicSlotRva;
        out.gameLogicVtableRva = g_patchRuntime.addrs.gameLogicVtableRva;
    }
    if (out.caps.minimap) {
        out.minimapNavRva = g_patchRuntime.addrs.minimapNavSlotRva;
        out.minimapNavVtableRva = g_patchRuntime.addrs.minimapNavVtableRva;
    }
    if (out.caps.cargo) {
        out.truckCargoesRva = g_patchRuntime.addrs.truckCargoesSlotRva;
        out.truckCargoesVtableRva = g_patchRuntime.addrs.truckCargoesVtableRva;
    }
    if (out.caps.sslPool) {
        out.sslStringPoolRva = g_patchRuntime.addrs.sslStringPoolSlotRva;
    }
    return out;
}

// Strict patch-resilient fallback resolver invoked only when SnowRunner.exe SHA-256 mismatches
// build 26218478. Parses PE64 + MSVC x64 RTTI once, then scans .data throttled until
// (TRUCK_CONTROL || GAME_LOGIC) && g_sslStringPool validate cleanly.
bool TryResolvePatchFallback(uintptr_t base) {
    if (base == 0) return false;
    std::lock_guard<std::mutex> lock(g_patchRuntime.mu);
    if (g_patchRuntime.exactBuildMatch) return true;

    const auto now = std::chrono::steady_clock::now();
    const bool alreadyValid = g_patchRuntime.addrs.validated;
    const bool missingOptionalSlots =
        alreadyValid && (g_patchRuntime.addrs.truckControlSlotRva == 0 ||
                         g_patchRuntime.addrs.gameLogicSlotRva == 0 ||
                         g_patchRuntime.addrs.minimapNavSlotRva == 0);
    if (alreadyValid && !missingOptionalSlots) return true;

    const auto interval =
        alreadyValid ? std::chrono::seconds(5) : std::chrono::seconds(3);
    if (g_patchRuntime.scannedBase == base && g_patchRuntime.lastScan != std::chrono::steady_clock::time_point{} &&
        (now - g_patchRuntime.lastScan) < interval) {
        return alreadyValid;
    }
    g_patchRuntime.lastScan = now;

    const MemoryReadFn& reader = GetWin32ReadFn();
    if (g_patchRuntime.scannedBase != base) {
        g_patchRuntime.scannedBase = base;
        g_patchRuntime.pe = PeImageInfo{};
        g_patchRuntime.addrs = PatchFallbackAddresses{};
        g_patchRuntime.loggedActivated = false;
        g_patchRuntime.loggedUnvalidated = false;
        if (ParsePe64Sections(base, reader, g_patchRuntime.pe)) {
            g_patchRuntime.addrs.peValid = true;
            ScanRttiVtables(g_patchRuntime.pe, reader, g_patchRuntime.addrs);
        } else {
            g_patchRuntime.addrs.diagnostics.push_back(
                "sig-scan: PE64 parse failed; staying on disk-save fallback");
        }
        for (const std::string& d : g_patchRuntime.addrs.diagnostics) {
            Log("%s", d.c_str());
        }
        g_patchRuntime.addrs.diagnostics.clear();
    }

    if (g_patchRuntime.pe.valid && g_patchRuntime.addrs.rttiScanned) {
        const size_t prevDiag = g_patchRuntime.addrs.diagnostics.size();
        ScanDataSingletonsAndStringPool(g_patchRuntime.pe, reader, g_patchRuntime.addrs);
        const bool nowValid = g_patchRuntime.addrs.validated;
        if ((nowValid && !g_patchRuntime.loggedActivated) ||
            (!nowValid && !g_patchRuntime.loggedUnvalidated)) {
            for (size_t i = prevDiag; i < g_patchRuntime.addrs.diagnostics.size(); ++i) {
                Log("%s", g_patchRuntime.addrs.diagnostics[i].c_str());
            }
            if (nowValid) {
                g_patchRuntime.loggedActivated = true;
                Log("sig-scan: patch fallback ACTIVE (TC=%d GL=%d pool=0x%llX)",
                    g_patchRuntime.addrs.HasTruckControl() ? 1 : 0,
                    g_patchRuntime.addrs.HasGameLogic() ? 1 : 0,
                    static_cast<unsigned long long>(g_patchRuntime.addrs.sslStringPoolSlotRva));
            } else {
                g_patchRuntime.loggedUnvalidated = true;
                Log("sig-scan: fallback not validated yet — degrading cleanly to disk-save fallback");
            }
        }
        if (g_patchRuntime.addrs.diagnostics.size() > 16) {
            g_patchRuntime.addrs.diagnostics.erase(
                g_patchRuntime.addrs.diagnostics.begin(),
                g_patchRuntime.addrs.diagnostics.end() - 16);
        }
    }
    return g_patchRuntime.addrs.validated;
}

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
    std::string unfinishedProgress;
    std::string allProgress;
    auto appendProgress = [&](const std::string& item, bool unfinished) {
        if (item.empty()) return;
        if (!allProgress.empty()) allProgress += ", ";
        allProgress += item;
        if (unfinished) {
            if (!unfinishedProgress.empty()) unfinishedProgress += ", ";
            unfinishedProgress += item;
        }
    };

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
                const std::string cname = strings ? strings->CargoName(type) : PrettifyName(type);
                appendProgress(cname + " " + std::to_string(curVal) + "/" + std::to_string(aimVal),
                               !actionDone);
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
            appendProgress(PrettifyName(truck) + (delivered ? " delivered" : " not delivered"),
                           !delivered);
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
            const std::string label = truck.empty() ? std::string("Vehicle") : PrettifyName(truck);
            if (!repaired && !refueled) appendProgress(label + " needs repair & refuel", true);
            else if (!repaired) appendProgress(label + " needs repair", true);
            else appendProgress(label + " needs refuel", true);
        }
    }
    const std::string& chosenProg = !unfinishedProgress.empty() ? unfinishedProgress : allProgress;
    if (!chosenProg.empty()) {
        if (!o.progress.empty()) o.progress += ", ";
        o.progress += chosenProg;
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
    bool exactMatch = false;
    if (GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path))) != 0 &&
        Sha256File(path, hashOut)) {
        exactMatch = (hashOut == kExpectedHash);
    }
    {
        std::lock_guard<std::mutex> lock(g_patchRuntime.mu);
        g_patchRuntime.initCalled = true;
        g_patchRuntime.exactBuildMatch = exactMatch;
    }
    g_exactBuildMatchAtomic.store(exactMatch, std::memory_order_relaxed);
    return exactMatch;
}

void RefreshGame(GameState& gs) {
    gs.initialized = true;
    gs.base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    gs.valid = false;

    auto clearTruckLiveState = [&]() {
        gs.truckStateKnown = false;
        gs.handbrakeEngaged = false;
        gs.engineIgnited = true;
        gs.awdEngaged = false;
        gs.diffLockEngaged = false;
        gs.isSubmerged = false;
        gs.isSteaming = false;
        gs.isCraneMode = false;
        gs.truckIntegrity = -1.0f;
    };

    if (!IsExactBuildMatch()) {
        const bool fallbackReady = TryResolvePatchFallback(gs.base);
        gs.patchFallbackActive = fallbackReady;
        gs.buildOk = fallbackReady;
        if (!fallbackReady) {
            gs.uiStateKnown = false;
            gs.inMapScreen = false;
            gs.inMenuOrGarage = false;
            gs.inPhotoMode = false;
            gs.inLoadingScreen = false;
            gs.hudVisibleInGame = true;
            gs.activeHudStateName.clear();
            clearTruckLiveState();
            gs.error = "build hash mismatch";
            return;
        }
    } else if (!gs.buildOk) {
        gs.error = "build hash mismatch";
        return;
    }

    // Refresh live UI/menu state before any active-vehicle early return so HUD auto-hide
    // responds immediately in map, pause menu, garage, shop, and photo mode (~12.5 Hz).
    static thread_local auto s_lastUiPoll =
        std::chrono::steady_clock::now() - std::chrono::seconds(1);
    const auto now = std::chrono::steady_clock::now();
    if (now - s_lastUiPoll >= std::chrono::milliseconds(80)) {
        s_lastUiPoll = now;
        ReadGameUiState(gs);
    }

    const ActiveNativeAddrs addrs = GetActiveNativeAddrs();
    if (!addrs.ready || addrs.truckControlRva == 0 || addrs.truckControlVtableRva == 0 ||
        addrs.rigidBodyVtableRva == 0) {
        clearTruckLiveState();
        gs.error = "TRUCK_CONTROL RVA unresolved";
        return;
    }

    uintptr_t tc = 0;
    if (!ReadAt(gs.base + addrs.truckControlRva, tc) || tc == 0) {
        clearTruckLiveState();
        gs.error = "TRUCK_CONTROL not resolvable";
        return;
    }
    uintptr_t vt = 0;
    if (!ReadAt(tc, vt) || vt != gs.base + addrs.truckControlVtableRva) {
        clearTruckLiveState();
        gs.error = "TRUCK_CONTROL vtable mismatch";
        return;
    }
    uintptr_t veh = 0;
    if (!ReadAt(tc + 8, veh) || veh == 0) {
        clearTruckLiveState();
        gs.error = "active vehicle not resolvable";
        return;
    }
    uintptr_t rb = 0;
    if (!ReadAt(veh + kVehicleRigidBody, rb) || rb == 0) {
        clearTruckLiveState();
        gs.error = "rigid body not resolvable";
        return;
    }
    uintptr_t rbvt = 0;
    if (!ReadAt(rb, rbvt) || rbvt != gs.base + addrs.rigidBodyVtableRva) {
        clearTruckLiveState();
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

    // Refresh live truck driving & integrity telemetry at 10 Hz (or immediately on truck switch).
    static thread_local auto s_lastTruckStatePoll =
        std::chrono::steady_clock::now() - std::chrono::seconds(1);
    if (changed || (now - s_lastTruckStatePoll >= std::chrono::milliseconds(100))) {
        s_lastTruckStatePoll = now;
        ReadTruckLiveState(gs);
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
    std::string unfinishedProgress;
    std::string allProgress;
    auto appendProgress = [&](const std::string& item, bool unfinished) {
        if (item.empty()) return;
        if (!allProgress.empty()) allProgress += ", ";
        allProgress += item;
        if (unfinished) {
            if (!unfinishedProgress.empty()) unfinishedProgress += ", ";
            unfinishedProgress += item;
        }
    };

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
                            const std::string cname =
                                strings ? strings->CargoName(type) : PrettifyName(type);
                            appendProgress(cname + " " + std::to_string(curVal) + "/" +
                                               std::to_string(aimVal),
                                           !actionDone);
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
                    appendProgress(PrettifyName(truck) +
                                       (delivered ? " delivered" : " not delivered"),
                                   !delivered);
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
                    const std::string label =
                        truck.empty() ? std::string("Vehicle") : PrettifyName(truck);
                    if (!repaired && !refueled) appendProgress(label + " needs repair & refuel", true);
                    else if (!repaired) appendProgress(label + " needs repair", true);
                    else appendProgress(label + " needs refuel", true);
                }
            }
        }
    }
    const std::string& chosenProg = !unfinishedProgress.empty() ? unfinishedProgress : allProgress;
    if (!chosenProg.empty()) {
        if (!o.progress.empty()) o.progress += ", ";
        o.progress += chosenProg;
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
    SslFieldCache fieldCache;
    uintptr_t cachedTruckStatePtr = 0;
    uintptr_t cachedTruckStateForTruck = 0;
    uintptr_t cachedTruckStatsCtrlPtr = 0;
    uintptr_t cachedDamageBarCtrlPtr = 0;
    uintptr_t cachedTruckStateCtrlPtr = 0;
    std::unordered_map<std::string, int> soloTruckBedCaps;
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

// Caller must hold g_sslCache.mu.
int ResolveSslFieldIdx(uintptr_t classInfoPtr, const SslFieldSpec& spec) {
    if (classInfoPtr == 0) return spec.fallbackIdx;
    return g_sslCache.fieldCache.ResolveField(classInfoPtr, spec, GetWin32ReadFn());
}

bool MatchesExpectedNumFields(int32_t actual, int expected) {
    if (IsExactBuildMatch()) return actual == expected;
    const int minFields = std::max(1, expected - 4);
    const int maxFields = std::min(SslClassLayout::kMaxFields, expected + 24);
    return actual >= minFields && actual <= maxFields;
}

bool ReadNativeSslField(uintptr_t obj, size_t fieldsBaseOff, int fieldIdx, SslVal& out) {
    if (!IsUserPtr(obj) || fieldIdx < 0 || fieldIdx >= SslClassLayout::kMaxFields) return false;
    return ReadAt(obj + fieldsBaseOff + static_cast<size_t>(fieldIdx) * 8, out.raw);
}

bool ValidateSaveSystem(uintptr_t poolBase, uintptr_t obj, int& slotOut, uintptr_t& saveObjOut) {
    slotOut = 0;
    saveObjOut = 0;
    SslObjHeader h;
    if (!ReadSslObjHeader(poolBase, obj, h) || h.className != "SaveSystem" ||
        !MatchesExpectedNumFields(h.numFields, kSaveSystemNumFields) || h.nativeSizeFn != 0) {
        return false;
    }
    const int idxCheckInterval = ResolveSslFieldIdx(h.classInfo, SslFields::kSaveSystemCheckInterval);
    const int idxCurSaveNum = ResolveSslFieldIdx(h.classInfo, SslFields::kSaveSystemCurrentSaveNum);
    const int idxEmptySave = ResolveSslFieldIdx(h.classInfo, SslFields::kSaveSystemEmptySave);
    const int idxSaves = ResolveSslFieldIdx(h.classInfo, SslFields::kSaveSystemSaves);

    float checkInterval = 0.0f;
    if (!ReadFieldFloat(obj, idxCheckInterval, checkInterval) || checkInterval <= 0.0f ||
        checkInterval > 1000.0f) {
        return false;
    }
    int curSlot = -1;
    if (!ReadFieldInt(obj, idxCurSaveNum, curSlot, -1) || curSlot < 0 || curSlot > 15) return false;

    uintptr_t emptySave = 0;
    if (!ReadFieldObj(obj, idxEmptySave, emptySave)) return false;
    SslObjHeader eh;
    if (!ReadSslObjHeader(poolBase, emptySave, eh) || eh.className != "SaveObject" ||
        !MatchesExpectedNumFields(eh.numFields, kSaveObjectNumFields) || eh.nativeSizeFn != 0) {
        return false;
    }

    uintptr_t savesArr = 0;
    if (!ReadFieldObj(obj, idxSaves, savesArr)) return false;
    std::vector<SslVal> saves;
    if (!ReadSslArray(poolBase, savesArr, saves, 16) || saves.empty()) return false;
    if (static_cast<size_t>(curSlot) >= saves.size()) return false;
    if (saves[static_cast<size_t>(curSlot)].tag() != kSslTagObject) return false;

    const uintptr_t activeSave = saves[static_cast<size_t>(curSlot)].ptr();
    SslObjHeader ah;
    if (!ReadSslObjHeader(poolBase, activeSave, ah) || ah.className != "SaveObject" ||
        !MatchesExpectedNumFields(ah.numFields, kSaveObjectNumFields) || ah.nativeSizeFn != 0) {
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
        !MatchesExpectedNumFields(h.numFields, kTrackedCtrlNumFields) || h.nativeSizeFn != 0) {
        return false;
    }
    const int idxEnabled = ResolveSslFieldIdx(h.classInfo, SslFields::kTrackedCtrlIsEnabled);
    const int idxMng = ResolveSslFieldIdx(h.classInfo, SslFields::kTrackedCtrlMng);
    const int idxTracked = ResolveSslFieldIdx(h.classInfo, SslFields::kTrackedCtrlTrackedObjective);

    bool enabled = false;
    if (!ReadFieldBool(obj, idxEnabled, enabled, false) || (requireEnabled && !enabled)) {
        return false;
    }
    uintptr_t mng = 0;
    if (!ReadFieldObj(obj, idxMng, mng)) return false;
    SslObjHeader mh;
    if (!ReadSslObjHeader(poolBase, mng, mh) || mh.className != "ObjectiveStatusStorage" ||
        !MatchesExpectedNumFields(mh.numFields, kObjStatusStorageNumFields) ||
        mh.nativeSizeFn != 0) {
        return false;
    }
    // Bi-directional pointer invariant: ObjectiveStatusStorage.trackedObjectiveCtrl == obj.
    const int idxBackPtr = ResolveSslFieldIdx(mh.classInfo, SslFields::kObjStatusTrackedCtrl);
    uintptr_t backPtr = 0;
    if (!ReadFieldObj(mng, idxBackPtr, backPtr) || backPtr != obj) return false;

    SslVal trk;
    if (!ReadSslField(obj, idxTracked, trk) ||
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
        !MatchesExpectedNumFields(h.numFields, kGameSessionNumFields) || h.nativeSizeFn != 0) {
        return false;
    }

    const int idxMarkers = ResolveSslFieldIdx(h.classInfo, SslFields::kGameSessionMarkersProvider);
    const int idxLevelStates =
        ResolveSslFieldIdx(h.classInfo, SslFields::kGameSessionLevelStatesCtrl);
    const int idxTrucksMgr = ResolveSslFieldIdx(h.classInfo, SslFields::kGameSessionTrucksMgr);
    const int idxNetEntityMgr =
        ResolveSslFieldIdx(h.classInfo, SslFields::kGameSessionNetEntityMgr);

    if (expectedObjStorage != 0) {
        uintptr_t markersProv = 0;
        if (ReadFieldObj(obj, idxMarkers, markersProv)) {
            SslObjHeader mph;
            if (!ReadSslObjHeader(poolBase, markersProv, mph) ||
                mph.className != "IngameMarkersProvider" ||
                !MatchesExpectedNumFields(mph.numFields, kIngameMarkersProviderNumFields) ||
                mph.nativeSizeFn != 0) {
                return false;
            }
            const int idxObjStorage =
                ResolveSslFieldIdx(mph.classInfo, SslFields::kIngameMarkersObjStorage);
            uintptr_t provStorage = 0;
            if (ReadFieldObj(markersProv, idxObjStorage, provStorage) &&
                provStorage != expectedObjStorage) {
                return false;
            }
        }
    }

    // Reject data blobs that merely contain the GameSession class pointer. A live gameplay
    // session always has LevelStatesController and TrucksManager objects.
    uintptr_t levelStates = 0;
    if (!ReadFieldObj(obj, idxLevelStates, levelStates)) return false;
    SslObjHeader lsh;
    if (!ReadSslObjHeader(poolBase, levelStates, lsh) ||
        lsh.className != "LevelStatesController") {
        return false;
    }
    uintptr_t trucksMgr = 0;
    if (!ReadFieldObj(obj, idxTrucksMgr, trucksMgr)) return false;
    SslObjHeader tmh;
    if (!ReadSslObjHeader(poolBase, trucksMgr, tmh) || tmh.className != "TrucksManager") {
        return false;
    }

    // MrNetEntityManager is a multiplayer-only manager; single-player sessions have no
    // such field. Treat it as optional: GameSession validity must not depend on it.
    uintptr_t netMgr = 0;
    if (ReadFieldObj(obj, idxNetEntityMgr, netMgr)) {
        SslObjHeader nmh;
        if (ReadSslObjHeader(poolBase, netMgr, nmh) &&
            nmh.className == "MrNetEntityManager" &&
            MatchesExpectedNumFields(nmh.numFields, kMrNetEntityManagerNumFields) &&
            nmh.nativeSizeFn == 0) {
            const int idxLoadedCargo =
                ResolveSslFieldIdx(nmh.classInfo, SslFields::kNetEntityMgrLoadedCargo);
            SslVal cargoDictVal;
            if (ReadSslField(netMgr, idxLoadedCargo, cargoDictVal) &&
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

void ReadLiveCarriedCargos(uintptr_t base, uintptr_t rigidBodyVtableRva, uintptr_t poolBase,
                           uintptr_t netMgr, const Vec3& truckPos, const Vec3& truckForward,
                           bool trailerAttached, float overpackRadiusMeters, SaveState& out,
                           CargoProbeStats* diag = nullptr) {
    SslObjHeader nmh;
    const int idxLoadedCargo =
        ReadSslObjHeader(poolBase, netMgr, nmh)
            ? ResolveSslFieldIdx(nmh.classInfo, SslFields::kNetEntityMgrLoadedCargo)
            : SslFields::kNetEntityMgrLoadedCargo.fallbackIdx;
    SslVal dictVal;
    if (!ReadSslField(netMgr, idxLoadedCargo, dictVal)) return;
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

    const uintptr_t expectedRbVtable =
        (rigidBodyVtableRva != 0) ? (base + rigidBodyVtableRva) : 0;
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
        const bool isPackedSlot = !slotName.empty();
        if (isPackedSlot) {
            if (horizDist > maxPackedHoriz || dy > kMaxVertMeters) {
                if (diag) ++diag->outOfRange;
                continue;
            }
        } else if (!IsPointInRigLooseEnvelope(cargoPos, truckPos, truckForward,
                                               trailerAttached)) {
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
            rec.rigEnvelope = true;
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
    int cargoShift = -1;
    std::string icon;
    std::string resolvedCargoId;
};

int LogTrunksPerLoad(const std::string& cargoId) {
    if (cargoId == "CargoLogsShort" || cargoId == "CargoLogsMedium" ||
        cargoId == "CargoLogsLong" || cargoId == "CargoLogsMedium_Burnt") {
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
    SslObjHeader gsh;
    if (!ReadSslObjHeader(poolBase, gameSession, gsh) || gsh.nativeSizeFn != 0) return;

    // GameSession.markersProvider -> IngameMarkersProvider:
    //   currTrailer, markers (dict -> IngameMarkerData), currStageIdx (int), currObjId (string)
    const int idxMarkersProv =
        ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionMarkersProvider);
    uintptr_t markersProv = 0;
    if (ReadFieldObj(gameSession, idxMarkersProv, markersProv)) {
        SslObjHeader mph;
        if (ReadSslObjHeader(poolBase, markersProv, mph) &&
            mph.className == "IngameMarkersProvider" && mph.nativeSizeFn == 0) {
            const int idxCurrTrailer =
                ResolveSslFieldIdx(mph.classInfo, SslFields::kIngameMarkersCurrTrailer);
            const int idxCurrStage =
                ResolveSslFieldIdx(mph.classInfo, SslFields::kIngameMarkersCurrStageIdx);
            const int idxCurrObj =
                ResolveSslFieldIdx(mph.classInfo, SslFields::kIngameMarkersCurrObjId);
            const int idxMarkersDict =
                ResolveSslFieldIdx(mph.classInfo, SslFields::kIngameMarkersMarkers);

            uintptr_t currTrailerPtr = 0;
            if (ReadFieldObj(markersProv, idxCurrTrailer, currTrailerPtr)) {
                out.hasLiveTrailerPtr = true;
                out.trailerAttached = true;
            }
            int stIdx = -1;
            if (ReadFieldInt(markersProv, idxCurrStage, stIdx, -1) && stIdx >= 0) {
                out.liveCurrStageIdx = stIdx;
            }
            std::string currObj;
            if (ReadFieldString(markersProv, idxCurrObj, currObj) && !currObj.empty()) {
                out.liveCurrObjId = std::move(currObj);
            }
            uintptr_t markersDict = 0;
            if (ReadFieldObj(markersProv, idxMarkersDict, markersDict)) {
                std::vector<std::pair<std::string, SslVal>> mEntries;
                if (ReadSslDict(poolBase, markersDict, mEntries, 1024)) {
                    int dumped = 0;
                    std::vector<Vec3> allMarkerPositions;
                    std::vector<std::pair<std::string, Vec3>> objectiveCandidates;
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
                        if (hasPos) allMarkerPositions.push_back(pos);
                        if (isObj && !id.empty() && hasPos) {
                            objectiveCandidates.emplace_back(id, pos);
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
                    const bool degenerate = AreMarkerPositionsDegenerate(allMarkerPositions);
                    if (!degenerate) {
                        for (const auto& [id, pos] : objectiveCandidates) {
                            out.liveObjectivePositions[id] = pos;
                        }
                    }
                    if (probeLines) {
                        char pbuf[192];
                        std::snprintf(pbuf, sizeof(pbuf),
                                      "  markerPositions=%s decoded=%zu accepted=%zu",
                                      degenerate ? "rejected-constant" : "accepted",
                                      allMarkerPositions.size(),
                                      degenerate ? size_t{0} : objectiveCandidates.size());
                        probeLines->emplace_back(pbuf);
                    }
                }
            }
        }
    }

    // GameSession.trailerStatController -> TrailerStatController.currentTrailerName (string)
    const int idxTrlStat =
        ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionTrailerStatCtrl);
    uintptr_t trlStat = 0;
    if (ReadFieldObj(gameSession, idxTrlStat, trlStat)) {
        SslObjHeader tsh;
        if (ReadSslObjHeader(poolBase, trlStat, tsh) &&
            tsh.className == "TrailerStatController" && tsh.nativeSizeFn == 0) {
            const int idxTrlName =
                ResolveSslFieldIdx(tsh.classInfo, SslFields::kTrailerStatCurrTrailerName);
            std::string trlName;
            if (ReadFieldString(trlStat, idxTrlName, trlName) && !trlName.empty()) {
                out.attachedTrailerName = trlName;
                out.trailerAttached = true;
            }
        }
    }

    // GameSession.objectiveTruckResolver -> ObjectiveTruckResolver.truckSpawnLevel
    const int idxResolver =
        ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionObjectiveTruckResolver);
    uintptr_t resolver = 0;
    if (ReadFieldObj(gameSession, idxResolver, resolver)) {
        SslObjHeader rh;
        if (ReadSslObjHeader(poolBase, resolver, rh) &&
            rh.className == "ObjectiveTruckResolver" && rh.nativeSizeFn == 0) {
            const int idxSpawnLevel =
                ResolveSslFieldIdx(rh.classInfo, SslFields::kObjTruckResolverSpawnLevel);
            uintptr_t spawnDict = 0;
            if (ReadFieldObj(resolver, idxSpawnLevel, spawnDict)) {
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
    SslObjHeader gsh;
    if (!ReadSslObjHeader(poolBase, gameSession, gsh) || gsh.nativeSizeFn != 0) return;

    // GameSession.modelsBuildingManager -> ModelsPhaseBuildingManager.currentObjModelStateIdByTag:
    // dict<string, int|string|bool> holding the live 3D world build phase of every bridge,
    // rockslide, pipeline, and phased structure on the active map.
    const int idxMbm =
        ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionModelsBuildingMgr);
    uintptr_t mbmObj = 0;
    if (!ReadFieldObj(gameSession, idxMbm, mbmObj) || mbmObj == 0) return;
    SslObjHeader mh;
    if (!ReadSslObjHeader(poolBase, mbmObj, mh) || mh.nativeSizeFn != 0) return;

    const int idxStates =
        ResolveSslFieldIdx(mh.classInfo, SslFields::kModelsPhaseBuildStates);
    uintptr_t stateDict = 0;
    if (!ReadFieldObj(mbmObj, idxStates, stateDict) || stateDict == 0) return;
    std::vector<std::pair<std::string, SslVal>> states;
    if (!ReadSslDict(poolBase, stateDict, states, 512)) return;

    if (probeLines) {
        char hdr[256];
        std::snprintf(hdr, sizeof(hdr),
                      "--- Phased Buildings / Bridges (GameSession[%d] %s): %zu entries ---",
                      idxMbm, mh.className.c_str(), states.size());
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
                         bool allowClearTracker = false,
                         const std::string& truckIdHint = {}) {
    auto fail = [&](const char* why) {
        if (statusOut) *statusOut = why;
        return false;
    };
    SslObjHeader gsh, hmh, inh, cmh;
    if (!ReadSslObjHeader(poolBase, gameSession, gsh)) return fail("GameSession header unreadable");
    const int idxHudMngr = ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionHudMngr);
    uintptr_t hudMgr = 0, ingame = 0, ctrlMgr = 0, controllers = 0, controller = 0;
    if (!ReadFieldObj(gameSession, idxHudMngr, hudMgr)) return fail("no GameSession.hudMngr");
    if (!ReadSslObjHeader(poolBase, hudMgr, hmh)) return fail("hudMgr header unreadable");
    const int idxCurState = ResolveSslFieldIdx(hmh.classInfo, SslFields::kHudStateMgrCurrentState);
    if (!ReadFieldObj(hudMgr, idxCurState, ingame)) return fail("no hudMgr.currentState");
    if (!ReadSslObjHeader(poolBase, ingame, inh)) return fail("ingame header unreadable");
    if (inh.className != "HudStateIngame" && inh.className != "HudStateControllersBase") {
        return fail("currentState not ingame");
    }
    const int idxCtrlMgr =
        ResolveSslFieldIdx(inh.classInfo, SslFields::kHudStateIngameControllersMgr);
    if (!ReadFieldObj(ingame, idxCtrlMgr, ctrlMgr)) return fail("no ingame.hudControllersManager");
    if (!ReadSslObjHeader(poolBase, ctrlMgr, cmh)) return fail("ctrlMgr header unreadable");
    const int idxControllers =
        ResolveSslFieldIdx(cmh.classInfo, SslFields::kHudControllersMgrControllers);
    if (!ReadFieldObj(ctrlMgr, idxControllers, controllers)) return fail("no ctrlMgr.controllers");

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

    const int idxCtrlEnabled =
        ResolveSslFieldIdx(ctrlH.classInfo, SslFields::kHudCargoCtrlIsEnabled);
    const int idxCtrlHide =
        ResolveSslFieldIdx(ctrlH.classInfo, SslFields::kHudCargoCtrlIsHideMode);
    const int idxCtrlDesc =
        ResolveSslFieldIdx(ctrlH.classInfo, SslFields::kHudCargoCtrlDescStorage);

    bool ctrlEnabled = true, isHideMode = false;
    ReadFieldBool(controller, idxCtrlEnabled, ctrlEnabled, true);
    ReadFieldBool(controller, idxCtrlHide, isHideMode, false);

    uintptr_t descStorage = 0;
    if (!ReadFieldObj(controller, idxCtrlDesc, descStorage)) {
        return fail("no controller.cargoTypesDescStorage");
    }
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

    const int idxCtrlView = ResolveSslFieldIdx(ctrlH.classInfo, SslFields::kHudCargoCtrlView);
    uintptr_t view = 0, pool = 0, active = 0;
    if (!ReadFieldObj(controller, idxCtrlView, view)) return fail("no controller.view");
    SslObjHeader viewH;
    if (!ReadSslObjHeader(poolBase, view, viewH) || viewH.className != "HudCargoSlotsUiView") {
        return fail("view class mismatch");
    }
    const int idxViewPool = ResolveSslFieldIdx(viewH.classInfo, SslFields::kHudCargoViewSlotPool);
    const int idxViewFadeOut =
        ResolveSslFieldIdx(viewH.classInfo, SslFields::kHudCargoViewIsOnFadeOut);
    const int idxViewTrlHas =
        ResolveSslFieldIdx(viewH.classInfo, SslFields::kHudCargoViewTrailerHasSlots);
    const int idxViewTruckHas =
        ResolveSslFieldIdx(viewH.classInfo, SslFields::kHudCargoViewTruckHasSlots);
    const int idxViewTruckSlots =
        ResolveSslFieldIdx(viewH.classInfo, SslFields::kHudCargoViewTruckSlots);

    if (!ReadFieldObj(view, idxViewPool, pool)) return fail("no view.cargoSlotPool");
    SslObjHeader poolH;
    if (!ReadSslObjHeader(poolBase, pool, poolH) || poolH.className != "CargoSlotPool") {
        return fail("pool class mismatch");
    }
    const int idxPoolTaken = ResolveSslFieldIdx(poolH.classInfo, SslFields::kCargoSlotPoolTaken);

    bool isOnFadeOut = false;
    bool trailerHasSlots = false, truckHasSlots = false;
    ReadFieldBool(view, idxViewFadeOut, isOnFadeOut, false);
    ReadFieldBool(view, idxViewTrlHas, trailerHasSlots, false);
    ReadFieldBool(view, idxViewTruckHas, truckHasSlots, false);

    // Collect slot views from view.truckSlots (bed) and pool.takenObjects (bed + trailer).
    // CargoSlotView.cargoWidth is UI pixel width (36.0 px per cargo slot).
    std::vector<uintptr_t> slotPtrs;
    std::unordered_set<uintptr_t> seenSlots;
    std::unordered_set<uintptr_t> truckSlotSet;
    auto addSlot = [&](uintptr_t p, bool isTruck) {
        if (p == 0) return;
        if (isTruck) truckSlotSet.insert(p);
        if (seenSlots.insert(p).second) slotPtrs.push_back(p);
    };
    uintptr_t truckSlotsArr = 0;
    if (ReadFieldObj(view, idxViewTruckSlots, truckSlotsArr)) {
        std::vector<SslVal> truckSlots;
        if (ReadSslArray(poolBase, truckSlotsArr, truckSlots, 128)) {
            for (const SslVal& sv : truckSlots) {
                if (sv.tag() == kSslTagObject) addSlot(sv.ptr(), true);
            }
        }
    }
    if (!ReadFieldObj(pool, idxPoolTaken, active)) return fail("no pool.takenObjects");
    std::vector<SslVal> slots;
    if (!ReadSslArray(poolBase, active, slots, 128)) return fail("takenObjects array unreadable");
    for (const SslVal& sv : slots) {
        if (sv.tag() == kSslTagObject) addSlot(sv.ptr(), false);
    }

    int idxSlotWidth = SslFields::kCargoSlotViewWidth.fallbackIdx;
    int idxSlotShift = SslFields::kCargoSlotViewShift.fallbackIdx;
    int idxSlotHolder = SslFields::kCargoSlotViewIconHolder.fallbackIdx;
    if (!slotPtrs.empty()) {
        SslObjHeader svh;
        if (ReadSslObjHeader(poolBase, slotPtrs[0], svh) && svh.className == "CargoSlotView") {
            idxSlotWidth = ResolveSslFieldIdx(svh.classInfo, SslFields::kCargoSlotViewWidth);
            idxSlotShift = ResolveSslFieldIdx(svh.classInfo, SslFields::kCargoSlotViewShift);
            idxSlotHolder = ResolveSslFieldIdx(svh.classInfo, SslFields::kCargoSlotViewIconHolder);
        }
    }

    struct RawHudSlotInfo {
        uintptr_t ptr = 0;
        bool inTruckArr = false;
        bool isPlaceholder = true;
        float width = 0.0f;
        int units = 1;
        int shift = -1;
        std::string icon;
        std::string resolvedId;
    };
    std::vector<RawHudSlotInfo> rawSlots;
    rawSlots.reserve(slotPtrs.size());
    int idxHolderImage = SslFields::kImageHolderImageName.fallbackIdx;
    bool resolvedHolderField = false;
    for (uintptr_t slotPtr : slotPtrs) {
        RawHudSlotInfo info;
        info.ptr = slotPtr;
        info.inTruckArr = truckSlotSet.count(slotPtr) > 0;
        ReadFieldFloat(slotPtr, idxSlotWidth, info.width, 0.0f);
        info.units =
            (info.width >= 18.0f) ? std::max(1, static_cast<int>(std::lround(info.width / 36.0f))) : 1;
        ReadFieldInt(slotPtr, idxSlotShift, info.shift, -1);

        uintptr_t holder = 0;
        if (ReadFieldObj(slotPtr, idxSlotHolder, holder)) {
            if (!resolvedHolderField) {
                SslObjHeader hh;
                if (ReadSslObjHeader(poolBase, holder, hh)) {
                    idxHolderImage =
                        ResolveSslFieldIdx(hh.classInfo, SslFields::kImageHolderImageName);
                    resolvedHolderField = true;
                }
            }
            ReadFieldString(holder, idxHolderImage, info.icon);
            info.isPlaceholder =
                info.icon.empty() || info.icon.find("Universal") != std::string::npos ||
                info.icon.find("Placeholder") != std::string::npos ||
                info.icon.find("Empty") != std::string::npos ||
                s_allCargoIcons.find(info.icon) == s_allCargoIcons.end();

            if (!info.isPlaceholder) {
                if (const auto it = s_iconToCargo.find(info.icon); it != s_iconToCargo.end()) {
                    info.resolvedId = it->second;
                } else if (const auto wit = s_iconWidthToCargo.find(
                               info.icon + "#" + std::to_string(info.units));
                           wit != s_iconWidthToCargo.end()) {
                    info.resolvedId = wit->second;
                }
                if (info.resolvedId.empty()) {
                    // Ambiguous container icons (e.g. cargoTypeContainerAlt20) cannot be told
                    // apart by width: the HUD slot is one visual cell even when the cargo takes
                    // 2+ slots. Use the active mission's remaining cargo as the tie-breaker.
                    const auto cit = s_iconCandidates.find(info.icon);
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
                        if (hits == 1) info.resolvedId = pick;
                    }
                }
                // SnowRunner merges multi-slot oversized cargo (e.g. 5-slot CargoBigDrill) into a
                // single 36px CargoSlotView tile. Floor the tile's slot contribution by the cargo's
                // true slot footprint so rig capacity never collapses to 1 slot (the 5/1 bug).
                if (!info.resolvedId.empty() && strings != nullptr) {
                    const int trueSlots = strings->CargoSlots(info.resolvedId);
                    if (trueSlots > info.units) info.units = trueSlots;
                }
            }
        }
        rawSlots.push_back(std::move(info));
    }

    std::vector<int> perSlotUnits;
    std::vector<int> perSlotShifts;
    std::vector<bool> perSlotInArr;
    perSlotUnits.reserve(rawSlots.size());
    perSlotShifts.reserve(rawSlots.size());
    perSlotInArr.reserve(rawSlots.size());
    for (const RawHudSlotInfo& info : rawSlots) {
        perSlotUnits.push_back(info.units);
        perSlotShifts.push_back(info.shift);
        perSlotInArr.push_back(info.inTruckArr);
    }

    int cachedSoloBedCap = 0;
    if (!truckIdHint.empty()) {
        if (const auto sit = g_sslCache.soloTruckBedCaps.find(truckIdHint);
            sit != g_sslCache.soloTruckBedCaps.end()) {
            cachedSoloBedCap = sit->second;
        }
    }
    const int trailerHintSlots = InferTrailerSlotsFromName(out.attachedTrailerName);
    const HudCargoSlotSplit split = SplitHudCargoSlotCapacity(
        perSlotUnits, perSlotShifts, perSlotInArr, truckHasSlots, trailerHasSlots, cachedSoloBedCap,
        trailerHintSlots);
    const int truckCapSlots = split.truckSlots;
    const int trailerCapSlots = split.trailerSlots;
    if (truckHasSlots && !trailerHasSlots && truckCapSlots > 0 && !truckIdHint.empty()) {
        g_sslCache.soloTruckBedCaps[truckIdHint] = truckCapSlots;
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
    for (const RawHudSlotInfo& info : rawSlots) {
        if (!info.isPlaceholder) {
            ++occupiedSlots;
            occupiedSlotWidthUnits += info.units;
            if (!info.resolvedId.empty()) {
                ++packed[info.resolvedId];
                ++resolvedSlots;
            } else {
                ++unresolvedOccupied;
            }
        }
        if (slotDiagOut && slotDiagOut->size() < 32) {
            slotDiagOut->push_back(HudSlotDiagEntry{info.inTruckArr, info.isPlaceholder, info.width,
                                                    info.units, info.shift, info.icon,
                                                    info.resolvedId});
        }
    }
    out.packedSlotWidth = occupiedSlotWidthUnits;
    out.cargoTelemetryRead = true;

    static thread_local std::string s_lastHud;
    static thread_local HudEmptyReadDebouncer s_emptyDebounce;
    static thread_local std::string s_debounceTruckHint;
    if (s_debounceTruckHint != truckIdHint) {
        s_debounceTruckHint = truckIdHint;
        s_emptyDebounce.Reset();
    }
    const HudSlotTopologyKey topo{view, truckSlotSet.size(), slots.size(), out.trailerAttached,
                                  truckCapSlots, trailerCapSlots};
    bool confirmedEmpty = false;
    if (allowClearTracker && ctrlEnabled && !isHideMode && !isOnFadeOut) {
        confirmedEmpty = s_emptyDebounce.Observe(topo, occupiedSlots);
    } else if (allowClearTracker) {
        // Hidden/fading/probe reads must not pre-charge the empty-read streak.
        s_emptyDebounce.Reset();
    }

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
        std::string shiftsStr;
        for (size_t i = 0; i < perSlotShifts.size() && i < 12; ++i) {
            if (i > 0) shiftsStr += ",";
            shiftsStr += std::to_string(perSlotShifts[i]);
        }
        Log("hud slots: truckSlots=%zu poolTaken=%zu truckCap=%d trlCap=%d trlSlots=%d trlAtt=%d "
            "truck=%d occ=%zu widthSlots=%d shifts=[%s]",
            truckSlotSet.size(), slots.size(), truckCapSlots, trailerCapSlots,
            trailerHasSlots ? 1 : 0, out.trailerAttached ? 1 : 0, truckHasSlots ? 1 : 0,
            occupiedSlots, occupiedSlotWidthUnits, shiftsStr.c_str());
    }

    if (occupiedSlots == 0) {
        // Only clear packed state after consecutive empty reads with a stable slot topology;
        // slot-pool rebuilds during trailer/truck transitions briefly report all placeholders.
        if (confirmedEmpty && ctrlEnabled && !isHideMode && !isOnFadeOut) {
            for (auto& [id, rec] : out.carriedCargos) rec.packedCount = 0;
            if (allowClearTracker) {
                SyncHudPackedCargo(g_packedCargo, {});
            }
            if (!s_lastHud.empty()) {
                s_lastHud.clear();
                Log("live-save: hud packed []");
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
        SyncHudPackedCargo(g_packedCargo, packed);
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
                           const Vec3& truckForward, bool trailerAttached,
                           float overpackRadiusMeters, float truckSpeedKmh,
                           const StringTable* strings, SaveState& out,
                           const std::string& liveLevel, CargoProbeStats* diag = nullptr,
                           bool feedInference = false,
                           std::unordered_map<std::string, int>* worldOut = nullptr,
                           bool* readOk = nullptr,
                           const std::unordered_map<std::string, int>* deliveredHw = nullptr) {
    SslObjHeader gsh;
    if (!ReadSslObjHeader(poolBase, gameSession, gsh) || gsh.nativeSizeFn != 0) return;
    const int idxCollisionCtrl =
        ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionTruckCollisionCtrl);
    uintptr_t collide = 0;
    if (!ReadFieldObj(gameSession, idxCollisionCtrl, collide)) return;
    SslObjHeader ch;
    if (!ReadSslObjHeader(poolBase, collide, ch) ||
        ch.className != "TruckCollisionController" || ch.nativeSizeFn != 0) {
        if (diag) diag->containerClass = ch.className.empty() ? "GameSession[69] invalid" : ch.className;
        return;
    }
    const int idxLevelCargo =
        ResolveSslFieldIdx(ch.classInfo, SslFields::kTruckCollisionLevelCargo);
    uintptr_t dict = 0;
    if (!ReadFieldObj(collide, idxLevelCargo, dict)) {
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
        float vertDist = 0.0f;
        if (havePos) {
            const float dx = cargoPos.x - truckPos.x;
            vertDist = std::fabs(cargoPos.y - truckPos.y);
            const float dz = cargoPos.z - truckPos.z;
            horizDist = std::sqrt(dx * dx + dz * dz);
            if (horizDist > maxHoriz || vertDist > kMaxVertMeters) havePos = false;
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
        // Only cargo inside the rig's own loose-cargo envelope is treated as carried. Wider
        // nearby units are world cargo (pickup spots / yard stock) and remain in
        // worldCargoPositions only.
        if (!IsPointInRigLooseEnvelope(cargoPos, truckPos, truckForward, trailerAttached)) {
            continue;
        }
        auto& rec = out.carriedCargos[cargoId];
        if (rec.cargoId.empty()) {
            rec.cargoId = cargoId;
            rec.minDistMeters = horizDist;
        } else {
            rec.minDistMeters = std::min(rec.minDistMeters, horizDist);
        }
        rec.rigEnvelope = true;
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
                    if (isSave && MatchesExpectedNumFields(nFields, kSaveSystemNumFields) &&
                        cache.clsSaveSystemCands.size() < 8) {
                        cache.clsSaveSystemCands.push_back(addr);
                    } else if (isCtrl && MatchesExpectedNumFields(nFields, kTrackedCtrlNumFields) &&
                               cache.clsTrackedCtrlCands.size() < 8) {
                        cache.clsTrackedCtrlCands.push_back(addr);
                    } else if (isSess && MatchesExpectedNumFields(nFields, kGameSessionNumFields) &&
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

struct GameUiProbeDiag {
    uintptr_t minimapNavPtr = 0;
    uintptr_t hudMgrPtr = 0;
    uintptr_t currentStatePtr = 0;
    std::string hudStateClass;
    bool hasHudEnabled = false;
    bool hudIsEnabled = true;
    int statesStackCount = -1;
    std::string gameStateClass;
    bool hasGarageActive = false;
    bool garageActive = false;
    bool hasIngameMenuShown = false;
    bool ingameMenuShown = false;
    bool hasMapTransition = false;
    bool mapTransition = false;
    bool hasLevelInitReady = false;
    bool levelInitReady = true;
    uintptr_t levelLoadMgrPtr = 0;
    bool hasLoadInProcess = false;
    bool loadInProcess = false;
    bool mainMenuRequested = false;
    bool mainMenuLoaded = false;
    uintptr_t loadingScreenPtr = 0;
    uintptr_t stopLoadingTaskPtr = 0;
    bool hasCinematicInProcess = false;
    bool cinematicInProcess = false;
};

// Caller must hold g_sslCache.mu when poolBase != 0 && gameSession != 0.
void ReadGameUiStateLocked(const ActiveNativeAddrs& addrs, uintptr_t base, uintptr_t poolBase,
                           uintptr_t gameSession, GameState& gs, GameUiProbeDiag* diag = nullptr) {
    bool uiKnown = false;
    bool inMap = false;
    bool inMenu = false;
    bool inPhoto = false;
    bool inLoading = false;
    bool hudVisible = true;
    std::string activeStateName;

    // 1. combine::MINIMAP_NAVIGATION singleton (null unless map overlay is open)
    if (addrs.minimapNavRva != 0 && base != 0) {
        uintptr_t mmPtr = 0;
        if (ReadAt(base + addrs.minimapNavRva, mmPtr) && mmPtr != 0 && IsUserPtr(mmPtr)) {
            bool mmValid = true;
            if (addrs.minimapNavVtableRva != 0) {
                uintptr_t mmVt = 0;
                mmValid = ReadAt(mmPtr, mmVt) && mmVt == base + addrs.minimapNavVtableRva;
            }
            if (mmValid) {
                inMap = true;
                uiKnown = true;
                if (diag) diag->minimapNavPtr = mmPtr;
            }
        }
    }

    // 2. GameSession -> hudMngr (HudStateManagerMr) -> currentState + statesStack
    if (poolBase != 0 && gameSession != 0) {
        SslObjHeader gsh;
        if (ReadSslObjHeader(poolBase, gameSession, gsh) && gsh.className == "GameSession" &&
            gsh.nativeSizeFn == 0) {
            const int idxHudMngr =
                ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionHudMngr);
            uintptr_t hudMgrPtr = 0;
            if (ReadFieldObj(gameSession, idxHudMngr, hudMgrPtr)) {
                SslObjHeader hmh;
                if (ReadSslObjHeader(poolBase, hudMgrPtr, hmh) &&
                    hmh.className == "HudStateManagerMr" && hmh.nativeSizeFn == 0) {
                    if (diag) diag->hudMgrPtr = hudMgrPtr;
                    const int idxCurState = ResolveSslFieldIdx(
                        hmh.classInfo, SslFields::kHudStateMgrCurrentState);
                    const int idxStack = ResolveSslFieldIdx(
                        hmh.classInfo, SslFields::kHudStateMgrStatesStack);

                    uintptr_t curStatePtr = 0;
                    if (ReadFieldObj(hudMgrPtr, idxCurState, curStatePtr)) {
                        SslObjHeader csh;
                        if (ReadSslObjHeader(poolBase, curStatePtr, csh)) {
                            uiKnown = true;
                            activeStateName = csh.className;
                            if (diag) {
                                diag->currentStatePtr = curStatePtr;
                                diag->hudStateClass = csh.className;
                            }
                            if (csh.className == "HudStateIngame") {
                                const int idxEnabled = ResolveSslFieldIdx(
                                    csh.classInfo, SslFields::kHudStateIngameIsEnabled);
                                bool isEnabled = true;
                                const bool gotEnabled =
                                    ReadFieldBool(curStatePtr, idxEnabled, isEnabled, true);
                                hudVisible = isEnabled;
                                inMenu = !isEnabled;
                                inPhoto = false;
                                if (diag) {
                                    diag->hasHudEnabled = gotEnabled;
                                    diag->hudIsEnabled = isEnabled;
                                }
                            } else if (csh.className == "ConnectFsmStatePhotoMode" ||
                                       csh.className.find("PhotoMode") != std::string::npos) {
                                inPhoto = true;
                                hudVisible = false;
                            } else {
                                inMenu = true;
                                hudVisible = false;
                            }
                        }
                    }

                    uintptr_t stackArr = 0;
                    if (ReadFieldObj(hudMgrPtr, idxStack, stackArr)) {
                        std::vector<SslVal> stackVals;
                        if (ReadSslArray(poolBase, stackArr, stackVals, 32)) {
                            if (diag) diag->statesStackCount = static_cast<int>(stackVals.size());
                            for (const SslVal& sv : stackVals) {
                                if (sv.tag() != kSslTagObject) continue;
                                SslObjHeader sh;
                                if (ReadSslObjHeader(poolBase, sv.ptr(), sh) &&
                                    (sh.className == "ConnectFsmStatePhotoMode" ||
                                     sh.className.find("PhotoMode") != std::string::npos)) {
                                    inPhoto = true;
                                    hudVisible = false;
                                    uiKnown = true;
                                    break;
                                }
                            }
                        }
                    }
                }
            }

            // 3. Corroborating GameStatesManager.curState (map / garage / shop / profile)
            const int idxGameStateMgr =
                ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionGameStateMgr);
            uintptr_t gsmPtr = 0;
            if (ReadFieldObj(gameSession, idxGameStateMgr, gsmPtr)) {
                SslObjHeader gsmh;
                if (ReadSslObjHeader(poolBase, gsmPtr, gsmh) &&
                    gsmh.className == "GameStatesManager" && gsmh.nativeSizeFn == 0) {
                    const int idxGsCur = ResolveSslFieldIdx(
                        gsmh.classInfo, SslFields::kGameStatesMgrCurState);
                    uintptr_t gsCurPtr = 0;
                    if (ReadFieldObj(gsmPtr, idxGsCur, gsCurPtr)) {
                        SslObjHeader gsCurH;
                        if (ReadSslObjHeader(poolBase, gsCurPtr, gsCurH)) {
                            if (diag) diag->gameStateClass = gsCurH.className;
                            if (gsCurH.className == "GameStateMinimap" ||
                                gsCurH.className == "GameStateRegionMap") {
                                inMap = true;
                                uiKnown = true;
                            } else if (gsCurH.className == "GameStateCustomization" ||
                                       gsCurH.className == "GameStateTruckShop" ||
                                       gsCurH.className == "GameStateWarehouse" ||
                                       gsCurH.className == "GameStatePlayerProfile" ||
                                       gsCurH.className == "GameStateDlcStore" ||
                                       gsCurH.className == "GameStateSlotMenu") {
                                inMenu = true;
                                hudVisible = false;
                                uiKnown = true;
                            } else if (gsCurH.className.find("PhotoMode") != std::string::npos) {
                                inPhoto = true;
                                hudVisible = false;
                                uiKnown = true;
                            }
                        }
                    }
                }
            }

            // 4. LevelStatesController.garageCtrl.isActive
            const int idxLvlStates =
                ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionLevelStatesCtrl);
            uintptr_t lvlStatesPtr = 0;
            if (ReadFieldObj(gameSession, idxLvlStates, lvlStatesPtr)) {
                SslObjHeader lsh;
                if (ReadSslObjHeader(poolBase, lvlStatesPtr, lsh) &&
                    lsh.className == "LevelStatesController" && lsh.nativeSizeFn == 0) {
                    const int idxGarageCtrl = ResolveSslFieldIdx(
                        lsh.classInfo, SslFields::kLevelStatesCtrlGarageCtrl);
                    uintptr_t garagePtr = 0;
                    if (ReadFieldObj(lvlStatesPtr, idxGarageCtrl, garagePtr)) {
                        SslObjHeader gh;
                        if (ReadSslObjHeader(poolBase, garagePtr, gh) &&
                            gh.className == "GarageController" && gh.nativeSizeFn == 0) {
                            const int idxGarageActive = ResolveSslFieldIdx(
                                gh.classInfo, SslFields::kGarageCtrlIsActive);
                            bool garageActive = false;
                            if (ReadFieldBool(garagePtr, idxGarageActive, garageActive, false)) {
                                if (diag) {
                                    diag->hasGarageActive = true;
                                    diag->garageActive = garageActive;
                                }
                                if (garageActive) {
                                    inMenu = true;
                                    hudVisible = false;
                                    uiKnown = true;
                                }
                            }
                        }
                    }
                }
            }

            // 5. TrucksManager.truckInputController.ingameMenuController.isShown
            const int idxTrucksMgr =
                ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionTrucksMgr);
            uintptr_t trucksMgrPtr = 0;
            if (ReadFieldObj(gameSession, idxTrucksMgr, trucksMgrPtr)) {
                SslObjHeader tmh;
                if (ReadSslObjHeader(poolBase, trucksMgrPtr, tmh) &&
                    tmh.className == "TrucksManager" && tmh.nativeSizeFn == 0) {
                    const int idxInputCtrl =
                        ResolveSslFieldIdx(tmh.classInfo, SslFields::kTrucksMgrInputCtrl);
                    uintptr_t inputCtrlPtr = 0;
                    if (ReadFieldObj(trucksMgrPtr, idxInputCtrl, inputCtrlPtr)) {
                        SslObjHeader ich;
                        if (ReadSslObjHeader(poolBase, inputCtrlPtr, ich) &&
                            ich.className == "TruckInputController" && ich.nativeSizeFn == 0) {
                            const int idxMenuCtrl = ResolveSslFieldIdx(
                                ich.classInfo, SslFields::kTruckInputCtrlIngameMenu);
                            uintptr_t menuCtrlPtr = 0;
                            if (ReadFieldObj(inputCtrlPtr, idxMenuCtrl, menuCtrlPtr)) {
                                SslObjHeader mch;
                                if (ReadSslObjHeader(poolBase, menuCtrlPtr, mch) &&
                                    mch.className == "IngameMenuController" &&
                                    mch.nativeSizeFn == 0) {
                                    const int idxShown = ResolveSslFieldIdx(
                                        mch.classInfo, SslFields::kIngameMenuCtrlIsShown);
                                    bool shown = false;
                                    if (ReadFieldBool(menuCtrlPtr, idxShown, shown, false)) {
                                        if (diag) {
                                            diag->hasIngameMenuShown = true;
                                            diag->ingameMenuShown = shown;
                                        }
                                        if (shown) {
                                            inMenu = true;
                                            hudVisible = false;
                                            uiKnown = true;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // 6. Loading screen & map-transition state (GameSession + MrLevelLoadManager)
            {
                const int idxMapTrans =
                    ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionMapTransition);
                bool mapTrans = false;
                if (ReadFieldBool(gameSession, idxMapTrans, mapTrans, false)) {
                    if (diag) {
                        diag->hasMapTransition = true;
                        diag->mapTransition = mapTrans;
                    }
                    if (mapTrans) {
                        inLoading = true;
                        hudVisible = false;
                        uiKnown = true;
                    }
                }

                const int idxLevelReady =
                    ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionLevelInitReady);
                bool levelReady = true;
                if (ReadFieldBool(gameSession, idxLevelReady, levelReady, true)) {
                    if (diag) {
                        diag->hasLevelInitReady = true;
                        diag->levelInitReady = levelReady;
                    }
                    if (!levelReady) {
                        inLoading = true;
                        hudVisible = false;
                        uiKnown = true;
                    }
                }

                const int idxLoadMgr =
                    ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionLevelLoadMgr);
                uintptr_t loadMgrPtr = 0;
                if (ReadFieldObj(gameSession, idxLoadMgr, loadMgrPtr)) {
                    SslObjHeader lmh;
                    if (ReadSslObjHeader(poolBase, loadMgrPtr, lmh) &&
                        lmh.className == "MrLevelLoadManager" && lmh.nativeSizeFn == 0) {
                        if (diag) diag->levelLoadMgrPtr = loadMgrPtr;
                        bool inProc = false, mmReq = false, mmLoaded = false;
                        const bool gotInProc = ReadFieldBool(
                            loadMgrPtr,
                            ResolveSslFieldIdx(lmh.classInfo, SslFields::kLevelLoadMgrIsInProcess),
                            inProc, false);
                        ReadFieldBool(
                            loadMgrPtr,
                            ResolveSslFieldIdx(lmh.classInfo, SslFields::kLevelLoadMgrMainMenuReq),
                            mmReq, false);
                        ReadFieldBool(
                            loadMgrPtr,
                            ResolveSslFieldIdx(lmh.classInfo,
                                               SslFields::kLevelLoadMgrMainMenuLoaded),
                            mmLoaded, false);
                        if (diag) {
                            diag->hasLoadInProcess = gotInProc;
                            diag->loadInProcess = inProc;
                            diag->mainMenuRequested = mmReq;
                            diag->mainMenuLoaded = mmLoaded;
                            ReadFieldObj(
                                loadMgrPtr,
                                ResolveSslFieldIdx(lmh.classInfo,
                                                   SslFields::kLevelLoadMgrLoadingScreen),
                                diag->loadingScreenPtr);
                            ReadFieldObj(
                                loadMgrPtr,
                                ResolveSslFieldIdx(lmh.classInfo, SslFields::kLevelLoadMgrStopTask),
                                diag->stopLoadingTaskPtr);
                        }
                        if ((gotInProc && inProc) || mmReq || mmLoaded) {
                            inLoading = true;
                            hudVisible = false;
                            uiKnown = true;
                        }
                    }
                }
            }

            // 7. Cutscenes / Cinematics (GameSession.cinematicMngr -> MrCinematicManager.isInProcess)
            {
                const int idxCinem =
                    ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionCinematicMngr);
                uintptr_t cinemPtr = 0;
                if (ReadFieldObj(gameSession, idxCinem, cinemPtr)) {
                    SslObjHeader cmh;
                    if (ReadSslObjHeader(poolBase, cinemPtr, cmh) &&
                        cmh.className == "MrCinematicManager" && cmh.nativeSizeFn == 0) {
                        bool cinemActive = false;
                        if (ReadFieldBool(
                                cinemPtr,
                                ResolveSslFieldIdx(cmh.classInfo,
                                                   SslFields::kCinematicMgrIsInProcess),
                                cinemActive, false)) {
                            if (diag) {
                                diag->hasCinematicInProcess = true;
                                diag->cinematicInProcess = cinemActive;
                            }
                            if (cinemActive) {
                                inMenu = true;
                                hudVisible = false;
                                uiKnown = true;
                            }
                        }
                    }
                }
            }
        }
    }

    gs.uiStateKnown = uiKnown;
    gs.inMapScreen = inMap;
    gs.inMenuOrGarage = inMenu;
    gs.inPhotoMode = inPhoto;
    gs.inLoadingScreen = inLoading;
    gs.hudVisibleInGame = hudVisible;
    gs.activeHudStateName = std::move(activeStateName);
}

struct TruckLiveProbeDiag {
    uintptr_t trucksMgrPtr = 0;
    uintptr_t curTruckPtr = 0;
    uintptr_t inputCtrlPtr = 0;
    bool hasEngineWorking = false;
    bool engineWorking = true;
    bool isDriving = false;
    bool isMoving = false;
    bool isCustomAddonMode = false;
    bool isFastAddonMode = false;
    uintptr_t inputStatePtr = 0;
    bool inputHandBrake = false;
    bool inputCraneMode = false;
    bool inputAdvancedMode = false;
    bool winchActive = false;

    uintptr_t effectsHandlerPtr = 0;
    uintptr_t handlerCurTruckPtr = 0;
    uintptr_t subscribedDictPtr = 0;
    size_t subscribedEntries = 0;
    size_t subscribedValOff = 0;
    std::string subscribedSampleValCls;
    uintptr_t subscribedSoundsDictPtr = 0;
    size_t subscribedSoundsEntries = 0;
    std::string subscribedSoundsSampleValCls;

    uintptr_t truckStatePtr = 0;
    std::string truckStateMatchBy;
    int prevGear = 0;
    bool tsSubmerged = false;
    bool tsWasHandbrake = false;
    bool tsWasDiffLock = false;
    bool tsWasAwd = false;
    bool tsIsSteaming = false;
    bool tsIsEngineIgnited = true;

    std::vector<std::string> hudControllers;
    uintptr_t truckInfoPanelPtr = 0;
    std::string truckInfoSource;
    std::string truckInfoName;
    bool hasIntegrityRaw = false;
    float integrityVal = 0.0f;
    float integrityMin = 0.0f;
    float integrityMax = 0.0f;

    uintptr_t damageBarCtrlPtr = 0;
    bool damageBarEnabled = false;
    int damageBarCur = -1;
    int damageBarMax = -1;

    uintptr_t truckStateCtrlPtr = 0;
    bool tsViewDmgVisible = false;
    int tsViewWarningCount = -1;
};

// Walks an sslDICT (auto-detecting DictNode value offset +0x10/+0x18/+0x20) looking for a
// TruckState value matching targetTruck (via 8-byte pointer key at +0x08 or unique entry).
bool FindTruckStateInDict(uintptr_t poolBase, uintptr_t dictObj, uintptr_t targetTruck,
                          uintptr_t& outTruckState, std::string& matchByOut,
                          TruckLiveProbeDiag* diag = nullptr, bool isSoundsDict = false) {
    outTruckState = 0;
    matchByOut.clear();
    SslObjHeader dh;
    if (!ReadSslObjHeader(poolBase, dictObj, dh) || dh.className != "dict") return false;
    uint32_t count = 0;
    uintptr_t bucketsPtr = 0;
    uint32_t bucketCount = 0;
    if (!ReadAt(dictObj + 0x40, count) || !ReadAt(dictObj + 0x48, bucketsPtr) ||
        !ReadAt(dictObj + 0x50, bucketCount)) {
        return false;
    }
    if (diag) {
        if (isSoundsDict) {
            diag->subscribedSoundsDictPtr = dictObj;
            diag->subscribedSoundsEntries = count;
        } else {
            diag->subscribedDictPtr = dictObj;
            diag->subscribedEntries = count;
        }
    }
    if (count == 0 || count > 512 || bucketCount == 0 || bucketCount > 8192 ||
        !IsUserPtr(bucketsPtr)) {
        return false;
    }

    std::vector<uintptr_t> buckets(bucketCount);
    if (!ReadBytes(bucketsPtr, buckets.data(),
                   static_cast<size_t>(bucketCount) * sizeof(uintptr_t))) {
        return false;
    }

    size_t valOffset = 0x20;
    for (uint32_t b = 0; b < bucketCount; ++b) {
        if (buckets[b] == 0) continue;
        if (!IsUserPtr(buckets[b])) return false;
        uint8_t probe[0x28]{};
        if (!ReadBytes(buckets[b], probe, sizeof(probe))) return false;
        auto isObjAt = [&](size_t off) -> bool {
            uint64_t rawVal = 0;
            std::memcpy(&rawVal, probe + off, 8);
            SslVal sv{rawVal};
            if (sv.tag() != kSslTagObject || !IsUserPtr(sv.ptr())) return false;
            SslObjHeader vh;
            return ReadSslObjHeader(poolBase, sv.ptr(), vh);
        };
        if (isObjAt(0x10)) valOffset = 0x10;
        else if (isObjAt(0x20)) valOffset = 0x20;
        else if (isObjAt(0x18)) valOffset = 0x18;
        break;
    }
    if (diag && !isSoundsDict) diag->subscribedValOff = valOffset;

    uintptr_t soleCand = 0;
    size_t stateCount = 0;
    uint32_t visited = 0;
    const uint32_t maxVisit = std::min<uint32_t>(count + 32, 512);

    for (uint32_t b = 0; b < bucketCount; ++b) {
        uintptr_t node = buckets[b];
        uint32_t chainSteps = 0;
        while (node != 0) {
            if (!IsUserPtr(node) || ++chainSteps > 64 || ++visited > maxVisit) break;
            uint8_t raw[0x28]{};
            if (!ReadBytes(node, raw, sizeof(raw))) break;
            uintptr_t next = 0;
            uint64_t keyRaw = 0;
            uint64_t valRaw = 0;
            std::memcpy(&next, raw + 0x00, 8);
            std::memcpy(&keyRaw, raw + 0x08, 8);
            std::memcpy(&valRaw, raw + valOffset, 8);

            const SslVal sv{valRaw};
            if (sv.tag() == kSslTagObject && IsUserPtr(sv.ptr())) {
                SslObjHeader vh;
                if (ReadSslObjHeader(poolBase, sv.ptr(), vh)) {
                    if (diag) {
                        std::string& sampleCls = isSoundsDict ? diag->subscribedSoundsSampleValCls
                                                              : diag->subscribedSampleValCls;
                        if (sampleCls.empty()) sampleCls = vh.className;
                    }
                    if (vh.className == "TruckState" && vh.nativeSizeFn == 0) {
                        ++stateCount;
                        soleCand = sv.ptr();
                        if (valOffset == 0x10 && targetTruck != 0) {
                            const uintptr_t keyPtr = static_cast<uintptr_t>(keyRaw & kSslPtrMask);
                            if (keyPtr == targetTruck) {
                                outTruckState = sv.ptr();
                                matchByOut = "ptrKey";
                                return true;
                            }
                        }
                    }
                }
            }
            node = next;
        }
    }

    if (stateCount == 1 && soleCand != 0) {
        outTruckState = soleCand;
        matchByOut = "soleEntry";
        return true;
    }
    return false;
}

// Caller must hold g_sslCache.mu.
void ReadTruckLiveStateLocked(uintptr_t poolBase, uintptr_t gameSession, GameState& gs,
                              TruckLiveProbeDiag* diag = nullptr) {
    bool anyVerified = false;
    bool handbrake = false;
    bool haveHandbrake = false;
    bool engineIgnited = true;
    bool haveEngine = false;
    bool awd = false;
    bool diffLock = false;
    bool submerged = false;
    bool steaming = false;
    bool craneMode = false;
    float integrity = -1.0f;

    if (poolBase != 0 && gameSession != 0) {
        SslObjHeader gsh;
        if (ReadSslObjHeader(poolBase, gameSession, gsh) && gsh.className == "GameSession" &&
            gsh.nativeSizeFn == 0) {
            uintptr_t curTruckPtr = 0;

            // 1. GameSession.trucksManager -> curTruck & truckInputController -> TruckInputState
            const int idxTrucksMgr =
                ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionTrucksMgr);
            uintptr_t trucksMgrPtr = 0;
            if (ReadFieldObj(gameSession, idxTrucksMgr, trucksMgrPtr)) {
                SslObjHeader tmh;
                if (ReadSslObjHeader(poolBase, trucksMgrPtr, tmh) &&
                    tmh.className == "TrucksManager" && tmh.nativeSizeFn == 0) {
                    if (diag) diag->trucksMgrPtr = trucksMgrPtr;
                    const int idxCurTruck =
                        ResolveSslFieldIdx(tmh.classInfo, SslFields::kTrucksMgrCurTruck);
                    const int idxInputCtrl =
                        ResolveSslFieldIdx(tmh.classInfo, SslFields::kTrucksMgrInputCtrl);
                    ReadFieldObj(trucksMgrPtr, idxCurTruck, curTruckPtr);
                    if (diag) diag->curTruckPtr = curTruckPtr;

                    uintptr_t inputCtrlPtr = 0;
                    if (ReadFieldObj(trucksMgrPtr, idxInputCtrl, inputCtrlPtr)) {
                        SslObjHeader ich;
                        if (ReadSslObjHeader(poolBase, inputCtrlPtr, ich) &&
                            ich.className == "TruckInputController" && ich.nativeSizeFn == 0) {
                            if (diag) diag->inputCtrlPtr = inputCtrlPtr;
                            if (curTruckPtr == 0) {
                                const int idxIcTruck = ResolveSslFieldIdx(
                                    ich.classInfo, SslFields::kTruckInputCtrlCurrTruck);
                                ReadFieldObj(inputCtrlPtr, idxIcTruck, curTruckPtr);
                                if (diag) diag->curTruckPtr = curTruckPtr;
                            }

                            const int idxEngWork = ResolveSslFieldIdx(
                                ich.classInfo, SslFields::kTruckInputCtrlIsEngineWorking);
                            bool engWork = true;
                            if (ReadFieldBool(inputCtrlPtr, idxEngWork, engWork, true)) {
                                engineIgnited = engWork;
                                haveEngine = true;
                                if (diag) {
                                    diag->hasEngineWorking = true;
                                    diag->engineWorking = engWork;
                                }
                            }

                            bool customAddon = false;
                            if (ReadFieldBool(
                                    inputCtrlPtr,
                                    ResolveSslFieldIdx(ich.classInfo,
                                                       SslFields::kTruckInputCtrlCustomAddonMode),
                                    customAddon, false)) {
                                if (customAddon) craneMode = true;
                                if (diag) diag->isCustomAddonMode = customAddon;
                            }
                            if (diag) {
                                ReadFieldBool(
                                    inputCtrlPtr,
                                    ResolveSslFieldIdx(ich.classInfo,
                                                       SslFields::kTruckInputCtrlIsDriving),
                                    diag->isDriving, false);
                                ReadFieldBool(
                                    inputCtrlPtr,
                                    ResolveSslFieldIdx(ich.classInfo,
                                                       SslFields::kTruckInputCtrlIsMoving),
                                    diag->isMoving, false);
                                ReadFieldBool(
                                    inputCtrlPtr,
                                    ResolveSslFieldIdx(ich.classInfo,
                                                       SslFields::kTruckInputCtrlFastAddonMode),
                                    diag->isFastAddonMode, false);
                            }

                            const int idxCachedState = ResolveSslFieldIdx(
                                ich.classInfo, SslFields::kTruckInputCtrlCachedState);
                            uintptr_t inputStatePtr = 0;
                            if (ReadFieldObj(inputCtrlPtr, idxCachedState, inputStatePtr)) {
                                SslObjHeader ish;
                                if (ReadSslObjHeader(poolBase, inputStatePtr, ish) &&
                                    ish.className == "TruckInputState" && ish.nativeSizeFn == 0) {
                                    if (diag) diag->inputStatePtr = inputStatePtr;
                                    const int idxHb = ResolveSslFieldIdx(
                                        ish.classInfo, SslFields::kTruckInputStateHandBrake);
                                    const int idxCrane = ResolveSslFieldIdx(
                                        ish.classInfo, SslFields::kTruckInputStateIsCraneMode);
                                    const int idxAdv = ResolveSslFieldIdx(
                                        ish.classInfo, SslFields::kTruckInputStateIsAdvancedMode);
                                    bool hb = false, cm = false, adv = false;
                                    if (ReadFieldBool(inputStatePtr, idxHb, hb, false)) {
                                        handbrake = hb;
                                        haveHandbrake = true;
                                        anyVerified = true;
                                        if (diag) diag->inputHandBrake = hb;
                                    }
                                    if (ReadFieldBool(inputStatePtr, idxCrane, cm, false)) {
                                        craneMode = craneMode || cm;
                                        anyVerified = true;
                                        if (diag) diag->inputCraneMode = cm;
                                    }
                                    if (diag && ReadFieldBool(inputStatePtr, idxAdv, adv, false)) {
                                        diag->inputAdvancedMode = adv;
                                    }
                                }
                            }

                            if (diag) {
                                const int idxWinch = ResolveSslFieldIdx(
                                    ich.classInfo, SslFields::kTruckInputCtrlWinchCtrl);
                                uintptr_t winchPtr = 0;
                                if (ReadFieldObj(inputCtrlPtr, idxWinch, winchPtr)) {
                                    SslObjHeader wh;
                                    if (ReadSslObjHeader(poolBase, winchPtr, wh) &&
                                        wh.className == "WinchController" &&
                                        wh.nativeSizeFn == 0) {
                                        bool pull = false, push = false, rot = false;
                                        ReadFieldBool(
                                            winchPtr,
                                            ResolveSslFieldIdx(wh.classInfo,
                                                               SslFields::kWinchCtrlIsPulling),
                                            pull, false);
                                        ReadFieldBool(
                                            winchPtr,
                                            ResolveSslFieldIdx(wh.classInfo,
                                                               SslFields::kWinchCtrlIsPushing),
                                            push, false);
                                        ReadFieldBool(
                                            winchPtr,
                                            ResolveSslFieldIdx(wh.classInfo,
                                                               SslFields::kWinchCtrlIsRotating),
                                            rot, false);
                                        diag->winchActive = pull || push || rot;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // 2. GameSession.effectsController -> TruckEffectsHandler -> subscribedTrucks -> TruckState
            uintptr_t truckStatePtr = 0;
            std::string matchBy;
            if (diag == nullptr && g_sslCache.cachedTruckStatePtr != 0 && curTruckPtr != 0 &&
                g_sslCache.cachedTruckStateForTruck == curTruckPtr) {
                SslObjHeader tsh;
                if (ReadSslObjHeader(poolBase, g_sslCache.cachedTruckStatePtr, tsh) &&
                    tsh.className == "TruckState" && tsh.nativeSizeFn == 0) {
                    truckStatePtr = g_sslCache.cachedTruckStatePtr;
                    matchBy = "cached";
                } else {
                    g_sslCache.cachedTruckStatePtr = 0;
                    g_sslCache.cachedTruckStateForTruck = 0;
                }
            }
            if (truckStatePtr == 0) {
                const int idxEffCtrl =
                    ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionEffectsCtrl);
                uintptr_t effCtrlPtr = 0;
                if (ReadFieldObj(gameSession, idxEffCtrl, effCtrlPtr)) {
                    SslObjHeader ech;
                    if (ReadSslObjHeader(poolBase, effCtrlPtr, ech) &&
                        ech.className == "TruckEffectsController" && ech.nativeSizeFn == 0) {
                        const int idxHandler = ResolveSslFieldIdx(
                            ech.classInfo, SslFields::kTruckEffectsCtrlTruckHandler);
                        uintptr_t handlerPtr = 0;
                        if (ReadFieldObj(effCtrlPtr, idxHandler, handlerPtr)) {
                            SslObjHeader thh;
                            if (ReadSslObjHeader(poolBase, handlerPtr, thh) &&
                                thh.className == "TruckEffectsHandler" && thh.nativeSizeFn == 0) {
                                if (diag) diag->effectsHandlerPtr = handlerPtr;
                                uintptr_t handlerCurTruck = 0;
                                ReadFieldObj(
                                    handlerPtr,
                                    ResolveSslFieldIdx(thh.classInfo,
                                                       SslFields::kTruckEffectsHandlerCurrentTruck),
                                    handlerCurTruck);
                                if (diag) diag->handlerCurTruckPtr = handlerCurTruck;
                                const uintptr_t targetTruck =
                                    curTruckPtr != 0 ? curTruckPtr : handlerCurTruck;

                                uintptr_t subDict = 0;
                                const int idxSub = ResolveSslFieldIdx(
                                    thh.classInfo, SslFields::kTruckEffectsHandlerSubscribed);
                                if (ReadFieldObj(handlerPtr, idxSub, subDict)) {
                                    FindTruckStateInDict(poolBase, subDict, targetTruck,
                                                         truckStatePtr, matchBy, diag, false);
                                }
                                if (truckStatePtr == 0) {
                                    uintptr_t sndDict = 0;
                                    const int idxSnd = ResolveSslFieldIdx(
                                        thh.classInfo,
                                        SslFields::kTruckEffectsHandlerSubscribedSounds);
                                    if (ReadFieldObj(handlerPtr, idxSnd, sndDict)) {
                                        FindTruckStateInDict(poolBase, sndDict, targetTruck,
                                                             truckStatePtr, matchBy, diag, true);
                                    }
                                }
                                if (truckStatePtr != 0 && targetTruck != 0) {
                                    g_sslCache.cachedTruckStatePtr = truckStatePtr;
                                    g_sslCache.cachedTruckStateForTruck = targetTruck;
                                }
                            }
                        }
                    }
                }
            }

            if (truckStatePtr != 0) {
                SslObjHeader tsh;
                if (ReadSslObjHeader(poolBase, truckStatePtr, tsh) &&
                    tsh.className == "TruckState" && tsh.nativeSizeFn == 0) {
                    const int idxSubmerged =
                        ResolveSslFieldIdx(tsh.classInfo, SslFields::kTruckStateIsSubmerged);
                    const int idxPrevGear =
                        ResolveSslFieldIdx(tsh.classInfo, SslFields::kTruckStatePrevGear);
                    const int idxWasHb =
                        ResolveSslFieldIdx(tsh.classInfo, SslFields::kTruckStateWasHandbrake);
                    const int idxWasDiff =
                        ResolveSslFieldIdx(tsh.classInfo, SslFields::kTruckStateWasDiffLock);
                    const int idxWasAwd =
                        ResolveSslFieldIdx(tsh.classInfo, SslFields::kTruckStateWasAwd);
                    const int idxSteaming =
                        ResolveSslFieldIdx(tsh.classInfo, SslFields::kTruckStateIsSteaming);
                    const int idxIgnited =
                        ResolveSslFieldIdx(tsh.classInfo, SslFields::kTruckStateIsEngineIgnited);

                    bool tsSub = false, tsHb = false, tsDiff = false, tsAwd = false, tsStm = false,
                         tsIgn = true;
                    int tsGear = 0;
                    const bool gotSub = ReadFieldBool(truckStatePtr, idxSubmerged, tsSub, false);
                    ReadFieldInt(truckStatePtr, idxPrevGear, tsGear, 0);
                    const bool gotHb = ReadFieldBool(truckStatePtr, idxWasHb, tsHb, false);
                    const bool gotDiff = ReadFieldBool(truckStatePtr, idxWasDiff, tsDiff, false);
                    const bool gotAwd = ReadFieldBool(truckStatePtr, idxWasAwd, tsAwd, false);
                    const bool gotStm = ReadFieldBool(truckStatePtr, idxSteaming, tsStm, false);
                    const bool gotIgn = ReadFieldBool(truckStatePtr, idxIgnited, tsIgn, true);

                    if (gotSub) submerged = tsSub;
                    if (gotHb && !haveHandbrake) {
                        handbrake = tsHb;
                        haveHandbrake = true;
                    }
                    if (gotDiff) diffLock = tsDiff;
                    if (gotAwd) awd = tsAwd;
                    if (gotStm) steaming = tsStm;
                    if (gotIgn) {
                        engineIgnited = tsIgn;
                        haveEngine = true;
                    }
                    if (gotSub || gotHb || gotDiff || gotAwd || gotStm || gotIgn) {
                        anyVerified = true;
                    }
                    if (diag) {
                        diag->truckStatePtr = truckStatePtr;
                        diag->truckStateMatchBy = matchBy;
                        diag->prevGear = tsGear;
                        diag->tsSubmerged = tsSub;
                        diag->tsWasHandbrake = tsHb;
                        diag->tsWasDiffLock = tsDiff;
                        diag->tsWasAwd = tsAwd;
                        diag->tsIsSteaming = tsStm;
                        diag->tsIsEngineIgnited = tsIgn;
                    }
                }
            }

            // 3. HudControllersManagerMr -> HudTruckStatsUiController / DamageBar / TruckState
            uintptr_t statsCtrlPtr = 0;
            uintptr_t dmgBarCtrlPtr = 0;
            uintptr_t truckStateCtrlPtr = 0;
            if (diag == nullptr && g_sslCache.cachedTruckStatsCtrlPtr != 0) {
                SslObjHeader sch;
                if (ReadSslObjHeader(poolBase, g_sslCache.cachedTruckStatsCtrlPtr, sch) &&
                    sch.className == "HudTruckStatsUiController" && sch.nativeSizeFn == 0) {
                    statsCtrlPtr = g_sslCache.cachedTruckStatsCtrlPtr;
                } else {
                    g_sslCache.cachedTruckStatsCtrlPtr = 0;
                }
            }
            if (statsCtrlPtr == 0 || diag != nullptr) {
                const int idxHudMngr =
                    ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionHudMngr);
                uintptr_t hudMgrPtr = 0, ingamePtr = 0, ctrlMgrPtr = 0, ctrlsDict = 0;
                SslObjHeader hmh, inh, cmh;
                if (ReadFieldObj(gameSession, idxHudMngr, hudMgrPtr) &&
                    ReadSslObjHeader(poolBase, hudMgrPtr, hmh) &&
                    ReadFieldObj(hudMgrPtr,
                                 ResolveSslFieldIdx(hmh.classInfo,
                                                    SslFields::kHudStateMgrCurrentState),
                                 ingamePtr) &&
                    ReadSslObjHeader(poolBase, ingamePtr, inh) &&
                    inh.className == "HudStateIngame" &&
                    ReadFieldObj(ingamePtr,
                                 ResolveSslFieldIdx(inh.classInfo,
                                                    SslFields::kHudStateIngameControllersMgr),
                                 ctrlMgrPtr) &&
                    ReadSslObjHeader(poolBase, ctrlMgrPtr, cmh) &&
                    ReadFieldObj(ctrlMgrPtr,
                                 ResolveSslFieldIdx(cmh.classInfo,
                                                    SslFields::kHudControllersMgrControllers),
                                 ctrlsDict)) {
                    std::vector<std::pair<std::string, SslVal>> ctrls;
                    if (ReadSslDict(poolBase, ctrlsDict, ctrls, 256)) {
                        for (const auto& [ckey, cv] : ctrls) {
                            if (cv.tag() != kSslTagObject) continue;
                            SslObjHeader vh;
                            if (!ReadSslObjHeader(poolBase, cv.ptr(), vh)) continue;
                            if (diag && diag->hudControllers.size() < 24) {
                                diag->hudControllers.push_back(ckey + ":" + vh.className);
                            }
                            if (vh.className == "HudTruckStatsUiController" &&
                                vh.nativeSizeFn == 0) {
                                statsCtrlPtr = cv.ptr();
                                g_sslCache.cachedTruckStatsCtrlPtr = statsCtrlPtr;
                            } else if (vh.className == "DamageBarController" &&
                                       vh.nativeSizeFn == 0) {
                                dmgBarCtrlPtr = cv.ptr();
                                g_sslCache.cachedDamageBarCtrlPtr = dmgBarCtrlPtr;
                            } else if (vh.className == "HudTruckStateIndicationController" &&
                                       vh.nativeSizeFn == 0) {
                                truckStateCtrlPtr = cv.ptr();
                                g_sslCache.cachedTruckStateCtrlPtr = truckStateCtrlPtr;
                            }
                        }
                    }
                }
            }

            if (statsCtrlPtr != 0) {
                SslObjHeader sch;
                if (ReadSslObjHeader(poolBase, statsCtrlPtr, sch) &&
                    sch.className == "HudTruckStatsUiController" && sch.nativeSizeFn == 0) {
                    auto tryReadPanelIntegrity = [&](uintptr_t infoViewPtr,
                                                     const char* srcLabel) -> bool {
                        if (infoViewPtr == 0) return false;
                        SslObjHeader ivh;
                        if (!ReadSslObjHeader(poolBase, infoViewPtr, ivh) ||
                            ivh.className != "TruckInfoPanelViewData" || ivh.nativeSizeFn != 0) {
                            return false;
                        }
                        if (diag && diag->truckInfoPanelPtr == 0) {
                            diag->truckInfoPanelPtr = infoViewPtr;
                            diag->truckInfoSource = srcLabel;
                            ReadFieldString(
                                infoViewPtr,
                                ResolveSslFieldIdx(ivh.classInfo,
                                                   SslFields::kTruckInfoPanelTruckName),
                                diag->truckInfoName);
                        }
                        uintptr_t integValPtr = 0;
                        if (!ReadFieldObj(infoViewPtr,
                                          ResolveSslFieldIdx(ivh.classInfo,
                                                             SslFields::kTruckInfoPanelIntegrity),
                                          integValPtr)) {
                            return false;
                        }
                        SslObjHeader vvh;
                        if (!ReadSslObjHeader(poolBase, integValPtr, vvh) ||
                            vvh.className != "TruckInfoPanelValueViewData" ||
                            vvh.nativeSizeFn != 0) {
                            return false;
                        }
                        float val = 0.0f, minV = 0.0f, maxV = 0.0f;
                        const bool gVal = ReadFieldFloat(
                            integValPtr,
                            ResolveSslFieldIdx(vvh.classInfo, SslFields::kTruckInfoPanelValValue),
                            val, 0.0f);
                        const bool gMin = ReadFieldFloat(
                            integValPtr,
                            ResolveSslFieldIdx(vvh.classInfo, SslFields::kTruckInfoPanelValMin),
                            minV, 0.0f);
                        const bool gMax = ReadFieldFloat(
                            integValPtr,
                            ResolveSslFieldIdx(vvh.classInfo, SslFields::kTruckInfoPanelValMax),
                            maxV, 0.0f);
                        const float norm = NormalizeTruckIntegrity(val, minV, maxV, gVal, gMin, gMax);
                        if (diag && (norm >= 0.0f || !diag->hasIntegrityRaw)) {
                            diag->truckInfoPanelPtr = infoViewPtr;
                            diag->truckInfoSource = srcLabel;
                            ReadFieldString(
                                infoViewPtr,
                                ResolveSslFieldIdx(ivh.classInfo,
                                                   SslFields::kTruckInfoPanelTruckName),
                                diag->truckInfoName);
                            diag->hasIntegrityRaw = gVal;
                            diag->integrityVal = val;
                            diag->integrityMin = minV;
                            diag->integrityMax = maxV;
                        }
                        if (norm >= 0.0f) {
                            integrity = norm;
                            return true;
                        }
                        return false;
                    };

                    bool gotInteg = false;
                    uintptr_t statsDataPtr = 0;
                    if (ReadFieldObj(
                            statsCtrlPtr,
                            ResolveSslFieldIdx(sch.classInfo, SslFields::kHudTruckStatsData),
                            statsDataPtr)) {
                        SslObjHeader sdh;
                        if (ReadSslObjHeader(poolBase, statsDataPtr, sdh) &&
                            sdh.className == "HudTruckStatsData" && sdh.nativeSizeFn == 0) {
                            uintptr_t actualInfoPtr = 0;
                            if (ReadFieldObj(
                                    statsDataPtr,
                                    ResolveSslFieldIdx(sdh.classInfo,
                                                       SslFields::kHudTruckStatsDataActualInfo),
                                    actualInfoPtr)) {
                                gotInteg =
                                    tryReadPanelIntegrity(actualInfoPtr, "data.truckActualInfo");
                            }
                        }
                    }
                    if (!gotInteg) {
                        uintptr_t prevInfoPtr = 0;
                        if (ReadFieldObj(
                                statsCtrlPtr,
                                ResolveSslFieldIdx(sch.classInfo,
                                                   SslFields::kHudTruckStatsPrevInfo),
                                prevInfoPtr)) {
                            tryReadPanelIntegrity(prevInfoPtr, "prevTruckInfo");
                        }
                    }
                }
            }

            // Probe DamageBarController & HudTruckStateIndicationController for F6 calibration
            if (diag != nullptr && dmgBarCtrlPtr != 0) {
                SslObjHeader dbh;
                if (ReadSslObjHeader(poolBase, dmgBarCtrlPtr, dbh) &&
                    dbh.className == "DamageBarController" && dbh.nativeSizeFn == 0) {
                    diag->damageBarCtrlPtr = dmgBarCtrlPtr;
                    ReadFieldBool(
                        dmgBarCtrlPtr,
                        ResolveSslFieldIdx(dbh.classInfo, SslFields::kDamageBarCtrlIsEnabled),
                        diag->damageBarEnabled, false);
                    uintptr_t dmgDataPtr = 0;
                    if (ReadFieldObj(
                            dmgBarCtrlPtr,
                            ResolveSslFieldIdx(dbh.classInfo, SslFields::kDamageBarCtrlData),
                            dmgDataPtr)) {
                        SslObjHeader ddh;
                        if (ReadSslObjHeader(poolBase, dmgDataPtr, ddh) &&
                            ddh.className == "DamageProgressBarData" && ddh.nativeSizeFn == 0) {
                            ReadFieldInt(
                                dmgDataPtr,
                                ResolveSslFieldIdx(ddh.classInfo, SslFields::kDamageProgCurrent),
                                diag->damageBarCur, -1);
                            ReadFieldInt(
                                dmgDataPtr,
                                ResolveSslFieldIdx(ddh.classInfo, SslFields::kDamageProgMax),
                                diag->damageBarMax, -1);
                        }
                    }
                }
            }
            if (diag != nullptr && truckStateCtrlPtr != 0) {
                SslObjHeader tsch;
                if (ReadSslObjHeader(poolBase, truckStateCtrlPtr, tsch) &&
                    tsch.className == "HudTruckStateIndicationController" &&
                    tsch.nativeSizeFn == 0) {
                    diag->truckStateCtrlPtr = truckStateCtrlPtr;
                    uintptr_t viewPtr = 0;
                    if (ReadFieldObj(
                            truckStateCtrlPtr,
                            ResolveSslFieldIdx(tsch.classInfo, SslFields::kHudTruckStateCtrlView),
                            viewPtr)) {
                        SslObjHeader tsvh;
                        if (ReadSslObjHeader(poolBase, viewPtr, tsvh) &&
                            tsvh.className == "HudTruckStateIndicationUiView" &&
                            tsvh.nativeSizeFn == 0) {
                            ReadFieldBool(
                                viewPtr,
                                ResolveSslFieldIdx(tsvh.classInfo,
                                                   SslFields::kHudTruckStateViewDmgVisible),
                                diag->tsViewDmgVisible, false);
                            uintptr_t warnArr = 0;
                            if (ReadFieldObj(
                                    viewPtr,
                                    ResolveSslFieldIdx(tsvh.classInfo,
                                                       SslFields::kHudTruckStateViewWarnings),
                                    warnArr)) {
                                std::vector<SslVal> warns;
                                if (ReadSslArray(poolBase, warnArr, warns, 64)) {
                                    diag->tsViewWarningCount = static_cast<int>(warns.size());
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    gs.truckStateKnown = anyVerified;
    if (anyVerified) {
        gs.handbrakeEngaged = handbrake;
        gs.engineIgnited = haveEngine ? engineIgnited : true;
        gs.awdEngaged = awd;
        gs.diffLockEngaged = diffLock;
        gs.isSubmerged = submerged;
        gs.isSteaming = steaming;
        gs.isCraneMode = craneMode;
    } else {
        gs.handbrakeEngaged = false;
        gs.engineIgnited = haveEngine ? engineIgnited : true;
        gs.awdEngaged = false;
        gs.diffLockEngaged = false;
        gs.isSubmerged = false;
        gs.isSteaming = false;
        gs.isCraneMode = craneMode;
    }
    gs.truckIntegrity = integrity;
}

// Safely inspects LevelStatesController[11] truckAddonManager (native class, fields at +0x40,
// MEMORY_MAPPINGS.md §12.4) and sample addonsGameData / cargoesCache entries for F6 probe.
// Caller must hold g_sslCache.mu.
void ProbeTruckAddonsManagerLocked(FILE* f, uintptr_t poolBase, uintptr_t gameSession,
                                   const std::string& activeTruckId) {
    std::fprintf(f, "\n--- TruckAddonsManager & XML CargoSlots Probe (§9.1/§9.3) ---\n");
    if (poolBase == 0 || gameSession == 0) {
        std::fprintf(f, "  (GameSession unavailable)\n");
        return;
    }
    SslObjHeader gsh;
    if (!ReadSslObjHeader(poolBase, gameSession, gsh) || gsh.className != "GameSession") {
        std::fprintf(f, "  (GameSession header unreadable)\n");
        return;
    }

    uintptr_t addonMgr = 0;
    std::string sourcePath;
    const int idxLvlStates =
        ResolveSslFieldIdx(gsh.classInfo, SslFields::kGameSessionLevelStatesCtrl);
    uintptr_t lvlStates = 0;
    if (ReadFieldObj(gameSession, idxLvlStates, lvlStates)) {
        SslObjHeader lsh;
        if (ReadSslObjHeader(poolBase, lvlStates, lsh) &&
            lsh.className == "LevelStatesController" && lsh.nativeSizeFn == 0) {
            const int idxTam = ResolveSslFieldIdx(
                lsh.classInfo, SslFields::kLevelStatesCtrlTruckAddonMgr);
            if (ReadFieldObj(lvlStates, idxTam, addonMgr)) {
                sourcePath = "LevelStatesController[" + std::to_string(idxTam) + "]";
            }
        }
    }
    if (addonMgr == 0) {
        std::fprintf(f, "  (LevelStatesController.truckAddonManager is null/unreadable)\n");
        return;
    }

    SslObjHeader amh;
    if (!ReadSslObjHeader(poolBase, addonMgr, amh)) {
        std::fprintf(f, "  truckAddonManager=%016llX (header unreadable)\n",
                     static_cast<unsigned long long>(addonMgr));
        return;
    }

    // Verify native fields_offset (+0x40 on build 26218478) by confirming [37] worldId is a string.
    const int idxWorldId = ResolveSslFieldIdx(amh.classInfo, SslFields::kTruckAddonsMgrWorldId);
    size_t fieldsOff = 0x40;
    std::string worldId;
    bool offsetVerified = false;
    for (size_t candOff : {size_t(0x40), size_t(0x38), size_t(0x48), size_t(0x50), size_t(0x30)}) {
        SslVal wv;
        if (ReadNativeSslField(addonMgr, candOff, idxWorldId, wv) && wv.tag() == kSslTagString &&
            ReadSslStringObj(wv.ptr(), worldId) && !worldId.empty()) {
            fieldsOff = candOff;
            offsetVerified = true;
            break;
        }
    }

    std::fprintf(f,
                 "  src=%s ptr=%016llX class='%s' numFields=%d native=%016llX fieldsOff=0x%zX(%s) "
                 "worldId='%s'\n",
                 sourcePath.c_str(), static_cast<unsigned long long>(addonMgr),
                 amh.className.c_str(), amh.numFields,
                 static_cast<unsigned long long>(amh.nativeSizeFn), fieldsOff,
                 offsetVerified ? "VERIFIED" : "assumed",
                 worldId.empty() ? "-" : worldId.c_str());

    auto dumpDictCount = [&](const SslFieldSpec& spec) -> uintptr_t {
        const int idx = ResolveSslFieldIdx(amh.classInfo, spec);
        SslVal v;
        if (!ReadNativeSslField(addonMgr, fieldsOff, idx, v) || v.tag() != kSslTagObject ||
            !IsUserPtr(v.ptr())) {
            std::fprintf(f, "  [%2d] %-24s = (null/non-obj tag=0x%02X)\n", idx, spec.primaryName,
                         v.tag());
            return 0;
        }
        SslObjHeader dh;
        uint32_t cnt = 0;
        if (ReadSslObjHeader(poolBase, v.ptr(), dh) && dh.className == "dict" &&
            ReadAt(v.ptr() + 0x40, cnt)) {
            std::fprintf(f, "  [%2d] %-24s = %016llX dict(count=%u)\n", idx, spec.primaryName,
                         static_cast<unsigned long long>(v.ptr()), cnt);
            return v.ptr();
        }
        std::fprintf(f, "  [%2d] %-24s = %016llX cls='%s'\n", idx, spec.primaryName,
                     static_cast<unsigned long long>(v.ptr()), dh.className.c_str());
        return 0;
    };

    dumpDictCount(SslFields::kTruckAddonsMgrAddonsByCats);
    dumpDictCount(SslFields::kTruckAddonsMgrOriginals);
    const uintptr_t addonsDict = dumpDictCount(SslFields::kTruckAddonsMgrAddonsGameData);
    const uintptr_t trucksDict = dumpDictCount(SslFields::kTruckAddonsMgrTrucksGameData);
    dumpDictCount(SslFields::kTruckAddonsMgrUiDescs);
    dumpDictCount(SslFields::kTruckAddonsMgrTrailersCache);
    const uintptr_t cargoesDict = dumpDictCount(SslFields::kTruckAddonsMgrCargoesCache);
    dumpDictCount(SslFields::kTruckAddonsMgrCargosByType);

    auto dumpEntryHeader = [&](const char* label, const std::string& key, const SslVal& v) {
        if (v.tag() != kSslTagObject || !IsUserPtr(v.ptr())) {
            std::fprintf(f, "    %s key='%s' tag=0x%02X raw=%016llX\n", label, key.c_str(),
                         v.tag(), static_cast<unsigned long long>(v.raw));
            return;
        }
        SslObjHeader eh;
        const bool okH = ReadSslObjHeader(poolBase, v.ptr(), eh);
        std::fprintf(f, "    %s key='%s' obj=%016llX cls='%s' nf=%d native=%016llX\n", label,
                     key.c_str(), static_cast<unsigned long long>(v.ptr()),
                     okH ? eh.className.c_str() : "?", eh.numFields,
                     static_cast<unsigned long long>(eh.nativeSizeFn));
        uint8_t raw[0x40]{};
        if (ReadBytes(v.ptr() + 0x30, raw, sizeof(raw))) {
            for (size_t row = 0; row < sizeof(raw); row += 16) {
                std::fprintf(f, "      +%02zX:", 0x30 + row);
                for (size_t j = 0; j < 16; ++j) std::fprintf(f, " %02X", raw[row + j]);
                std::fprintf(f, "  ");
                for (size_t j = 0; j < 16; ++j) {
                    const unsigned char c = raw[row + j];
                    std::fprintf(f, "%c", (c >= 32 && c < 127) ? static_cast<char>(c) : '.');
                }
                std::fprintf(f, "\n");
            }
        }
    };

    if (addonsDict != 0) {
        std::vector<std::pair<std::string, SslVal>> entries;
        if (ReadSslDict(poolBase, addonsDict, entries, 20000)) {
            int shown = 0;
            for (const auto& [k, v] : entries) {
                const bool preferred =
                    k.find("sideboard") != std::string::npos ||
                    k.find("flatbed") != std::string::npos ||
                    (!activeTruckId.empty() && k.find(activeTruckId) != std::string::npos);
                if (!preferred) continue;
                dumpEntryHeader("addon", k, v);
                if (++shown >= 3) break;
            }
            if (shown == 0) {
                for (size_t i = 0; i < entries.size() && i < 3; ++i) {
                    dumpEntryHeader("addon", entries[i].first, entries[i].second);
                }
            }
        }
    }

    if (trucksDict != 0 && !activeTruckId.empty()) {
        std::vector<std::pair<std::string, SslVal>> entries;
        if (ReadSslDict(poolBase, trucksDict, entries, 512)) {
            for (const auto& [k, v] : entries) {
                if (k == activeTruckId || k.find(activeTruckId) != std::string::npos) {
                    dumpEntryHeader("truckXml", k, v);
                    break;
                }
            }
        }
    }

    if (cargoesDict != 0) {
        std::vector<std::pair<std::string, SslVal>> entries;
        if (ReadSslDict(poolBase, cargoesDict, entries, 512)) {
            for (size_t i = 0; i < entries.size() && i < 3; ++i) {
                dumpEntryHeader("cargo", entries[i].first, entries[i].second);
            }
        }
    }
}

}  // namespace

void ReadGameUiState(GameState& gs) {
    if (gs.base == 0 || !gs.buildOk) {
        gs.uiStateKnown = false;
        gs.inMapScreen = false;
        gs.inMenuOrGarage = false;
        gs.inPhotoMode = false;
        gs.inLoadingScreen = false;
        gs.hudVisibleInGame = true;
        gs.activeHudStateName.clear();
        return;
    }
    const ActiveNativeAddrs addrs = GetActiveNativeAddrs();
    if (!addrs.ready) {
        gs.uiStateKnown = false;
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(g_sslCache.mu);
        ReadGameUiStateLocked(addrs, gs.base, g_sslCache.poolBase, g_sslCache.gameSessionObj, gs);
    } catch (...) {
        gs.uiStateKnown = false;
    }
}

void ReadTruckLiveState(GameState& gs) {
    if (gs.base == 0 || !gs.buildOk || !gs.valid) {
        gs.truckStateKnown = false;
        gs.isCraneMode = false;
        gs.truckIntegrity = -1.0f;
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(g_sslCache.mu);
        ReadTruckLiveStateLocked(g_sslCache.poolBase, g_sslCache.gameSessionObj, gs);
    } catch (...) {
        gs.truckStateKnown = false;
    }
}

bool ReadLiveSave(uintptr_t base, SaveState& out, const StringTable* strings,
                  bool forceRescanCtrl, bool* hasLiveWaypoints, const GameState* gs,
                  float overpackRadiusMeters, bool readOnlyProbe) {
    if (hasLiveWaypoints) *hasLiveWaypoints = false;
    if (base == 0) return false;
    const ActiveNativeAddrs addrs = GetActiveNativeAddrs();
    if (!addrs.ready || addrs.sslStringPoolRva == 0) return false;
    try {
        std::lock_guard<std::mutex> lock(g_sslCache.mu);

        uintptr_t poolBase = 0;
        if (!ReadAt(base + addrs.sslStringPoolRva, poolBase) || !IsUserPtr(poolBase)) return false;
        if (poolBase != g_sslCache.poolBase) {
            g_sslCache.poolBase = poolBase;
            g_classMetaCache.clear();
            g_sslCache.fieldCache.Reset(poolBase);
            g_sslCache.offSaveSystem = 0;
            g_sslCache.offTrackedCtrl = 0;
            g_sslCache.offGameSession = 0;
            g_sslCache.clsSaveSystemCands.clear();
            g_sslCache.clsTrackedCtrlCands.clear();
            g_sslCache.clsGameSessionCands.clear();
            g_sslCache.saveSystemObj = 0;
            g_sslCache.trackedCtrlObj = 0;
            g_sslCache.gameSessionObj = 0;
            g_sslCache.cachedTruckStatePtr = 0;
            g_sslCache.cachedTruckStateForTruck = 0;
            g_sslCache.cachedTruckStatsCtrlPtr = 0;
            g_sslCache.cachedDamageBarCtrlPtr = 0;
            g_sslCache.cachedTruckStateCtrlPtr = 0;
            g_sslCache.soloTruckBedCaps.clear();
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
        int coherenceIdxLastLevel = -1;
        int coherenceIdxTracked = -1;
        std::string preSaveLevel;
        std::string preSaveTracked;
        int coherenceIdxCtrlTracked = -1;
        int coherenceIdxObjCurrentLevel = -1;
        bool preCtrlTrackedOk = false;
        bool preObjLevelOk = false;
        std::string preCtrlTracked;
        std::string preObjLevel;
        if (saveValid) {
            SslObjHeader soh;
            const uintptr_t saveCls =
                ReadSslObjHeader(poolBase, saveObj, soh) ? soh.classInfo : 0;
            const int idxLastLevel = ResolveSslFieldIdx(saveCls, SslFields::kSaveObjLastLoadedLevel);
            const int idxGameTime = ResolveSslFieldIdx(saveCls, SslFields::kSaveObjGameTime);
            const int idxMetric = ResolveSslFieldIdx(saveCls, SslFields::kSaveObjMetricSystem);
            const int idxObjStates = ResolveSslFieldIdx(saveCls, SslFields::kSaveObjObjectiveStates);
            const int idxFinished = ResolveSslFieldIdx(saveCls, SslFields::kSaveObjFinishedObjs);
            const int idxDiscovered = ResolveSslFieldIdx(saveCls, SslFields::kSaveObjDiscoveredObjs);
            const int idxTracked = ResolveSslFieldIdx(saveCls, SslFields::kSaveObjTrackedObjective);
            const int idxWatchpoints =
                ResolveSslFieldIdx(saveCls, SslFields::kSaveObjWatchPointsData);
            const int idxUpgrades =
                ResolveSslFieldIdx(saveCls, SslFields::kSaveObjUpgradesGiverData);
            const int idxCargoCounts =
                ResolveSslFieldIdx(saveCls, SslFields::kSaveObjCargoLoadingCounts);
            const int idxWaypoints = ResolveSslFieldIdx(saveCls, SslFields::kSaveObjWaypoints);

            coherenceIdxLastLevel = idxLastLevel;
            coherenceIdxTracked = idxTracked;
            ReadFieldString(saveObj, idxLastLevel, fresh.lastLevel);
            preSaveLevel = fresh.lastLevel;
            ReadFieldFloat(saveObj, idxGameTime, fresh.gameTime, -1.0f);
            int metricEnum = 0;
            if (ReadFieldInt(saveObj, idxMetric, metricEnum, 0)) {
                fresh.metricSystem = (metricEnum == 0);  // MetricSystems::SI == 0
            }
            ReadFieldString(saveObj, idxTracked, fresh.tracked);
            preSaveTracked = fresh.tracked;
            ReadFieldObj(saveObj, idxObjStates, fallbackObjStatesDict);

            // finishedObjs: array<string>
            uintptr_t arrPtr = 0;
            if (ReadFieldObj(saveObj, idxFinished, arrPtr)) {
                std::vector<SslVal> arr;
                if (ReadSslArray(poolBase, arrPtr, arr, 4096)) {
                    for (const SslVal& v : arr) {
                        if (v.tag() != kSslTagString) continue;
                        std::string s;
                        if (ReadSslStringObj(v.ptr(), s) && !s.empty()) fresh.finished.insert(s);
                    }
                }
            }

            // discoveredObjectives: array<string>
            if (ReadFieldObj(saveObj, idxDiscovered, arrPtr)) {
                std::vector<SslVal> arr;
                if (ReadSslArray(poolBase, arrPtr, arr, 4096)) {
                    for (const SslVal& v : arr) {
                        if (v.tag() != kSslTagString) continue;
                        std::string s;
                        if (ReadSslStringObj(v.ptr(), s) && !s.empty()) fresh.discovered.insert(s);
                    }
                }
            }

            // Slow-changing large nested dictionaries (watchPointsData, upgradesGiverData,
            // cargoLoadingCounts ~505 warehouse stock dicts) are refreshed at 1 Hz instead of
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

                // watchPointsData: WatchpointsOpenedStatus -> [0] data: dict<string, dict<string, bool>>
                uintptr_t wpdObj = 0;
                if (ReadFieldObj(saveObj, idxWatchpoints, wpdObj)) {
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

                // upgradesGiverData: dict<string, dict<string, int>> (>= 2 collected)
                if (ReadFieldObj(saveObj, idxUpgrades, dictPtr)) {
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

                // cargoLoadingCounts: dict<string, dict<string, int>>
                if (ReadFieldObj(saveObj, idxCargoCounts, dictPtr)) {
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
                // Live warehouse stock. GameSession.loadingCargoManager -> LoadingCargoManager[0]
                // is the runtime dict of CargoStorage keyed by "level || zone"; CargoStorage[3]
                // maps cargo -> count (-1 = unlimited).
                if (g_sslCache.gameSessionObj != 0) {
                    SslObjHeader gsh;
                    const uintptr_t gsCls =
                        ReadSslObjHeader(poolBase, g_sslCache.gameSessionObj, gsh) ? gsh.classInfo
                                                                                   : 0;
                    const int idxLcm =
                        ResolveSslFieldIdx(gsCls, SslFields::kGameSessionLoadingCargoMgr);
                    uintptr_t lcm = 0;
                    uintptr_t stockDict = 0;
                    if (ReadFieldObj(g_sslCache.gameSessionObj, idxLcm, lcm)) {
                        SslObjHeader lcmh;
                        const int idxStor =
                            ReadSslObjHeader(poolBase, lcm, lcmh)
                                ? ResolveSslFieldIdx(lcmh.classInfo,
                                                     SslFields::kLoadingCargoStorageById)
                                : SslFields::kLoadingCargoStorageById.fallbackIdx;
                        if (ReadFieldObj(lcm, idxStor, stockDict)) {
                            std::vector<std::pair<std::string, SslVal>> outer;
                            if (ReadSslDict(poolBase, stockDict, outer, 4096)) {
                                std::unordered_map<std::string,
                                                   std::unordered_map<std::string, int>>
                                    live;
                                for (const auto& [zoneKey, v] : outer) {
                                    if (v.tag() != kSslTagObject) continue;
                                    SslObjHeader csh;
                                    const int idxPacks =
                                        ReadSslObjHeader(poolBase, v.ptr(), csh)
                                            ? ResolveSslFieldIdx(csh.classInfo,
                                                                 SslFields::kCargoStoragePacks)
                                            : SslFields::kCargoStoragePacks.fallbackIdx;
                                    uintptr_t cargoDict = 0;
                                    if (!ReadFieldObj(v.ptr(), idxPacks, cargoDict)) continue;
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

            // waypoints: dict<string, array<MinimapPointInfo>> — check whether any exist
            if (hasLiveWaypoints && ReadFieldObj(saveObj, idxWaypoints, dictPtr)) {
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
            SslObjHeader tch, osh;
            const uintptr_t tcCls =
                ReadSslObjHeader(poolBase, g_sslCache.trackedCtrlObj, tch) ? tch.classInfo : 0;
            const uintptr_t osCls =
                ReadSslObjHeader(poolBase, objStatusMng, osh) ? osh.classInfo : 0;

            const int idxCtrlTracked =
                ResolveSslFieldIdx(tcCls, SslFields::kTrackedCtrlTrackedObjective);
            const int idxObjStatus = ResolveSslFieldIdx(osCls, SslFields::kObjStatusObjStatus);
            const int idxObjFinished = ResolveSslFieldIdx(osCls, SslFields::kObjStatusObjFinished);
            const int idxDiscoveredObj =
                ResolveSslFieldIdx(osCls, SslFields::kObjStatusDiscoveredObj);
            const int idxCurrentLevel =
                ResolveSslFieldIdx(osCls, SslFields::kObjStatusCurrentLevel);
            coherenceIdxCtrlTracked = idxCtrlTracked;
            coherenceIdxObjCurrentLevel = idxCurrentLevel;

            std::string ctrlTracked;
            if (ReadFieldString(g_sslCache.trackedCtrlObj, idxCtrlTracked, ctrlTracked)) {
                fresh.tracked = ctrlTracked;
                preCtrlTracked = ctrlTracked;
                preCtrlTrackedOk = true;
            }
            std::string liveObjLevel;
            if (ReadFieldString(objStatusMng, idxCurrentLevel, liveObjLevel) &&
                !liveObjLevel.empty()) {
                fresh.lastLevel = liveObjLevel;
                preObjLevel = liveObjLevel;
                preObjLevelOk = true;
            }

            // objFinished: dict<string, bool> — union with SaveObject.finishedObjs
            // rather than clearing, because ObjectiveStatusStorage may hold only a session/region
            // subset while SaveObject retains all previously completed bridges and contracts.
            uintptr_t finDict = 0;
            if (ReadFieldObj(objStatusMng, idxObjFinished, finDict)) {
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

            // discoveredObj: array<string> — union with SaveObject.discoveredObjectives.
            uintptr_t discArr = 0;
            if (ReadFieldObj(objStatusMng, idxDiscoveredObj, discArr)) {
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

            // objStatus: dict<string, ObjectiveState>
            uintptr_t liveStatusDict = 0;
            if (ReadFieldObj(objStatusMng, idxObjStatus, liveStatusDict)) {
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
            static float s_hwGameTime = -1.0f;
            static size_t s_hwFinishedCount = 0;
            static std::unordered_map<std::string, int> s_hwDelivered;
            static std::unordered_map<std::string, std::unordered_map<std::string, int>> s_lastObjDeliv;
            if (!readOnlyProbe) {
                const bool timeRegressed = saveValid && fresh.gameTime >= 0.0f &&
                                           s_hwGameTime >= 0.0f &&
                                           fresh.gameTime + 0.5f < s_hwGameTime;
                const bool finishedRegressed =
                    saveValid && fresh.finished.size() < s_hwFinishedCount;
                if (fresh.slotIndex != s_hwSlot || fresh.lastLevel != s_hwLevel ||
                    timeRegressed || finishedRegressed) {
                    s_hwSlot = fresh.slotIndex;
                    s_hwLevel = fresh.lastLevel;
                    s_hwGameTime = fresh.gameTime;
                    s_hwFinishedCount = fresh.finished.size();
                    s_hwDelivered.clear();
                    s_lastObjDeliv.clear();
                    g_packedCargo = PackedCargoTracker{};
                    g_heldCargo.Reset();
                } else {
                    if (fresh.gameTime >= 0.0f) s_hwGameTime = fresh.gameTime;
                    s_hwFinishedCount = fresh.finished.size();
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
                            const int regressed = prevSum - curSum;
                            if (auto dit = s_hwDelivered.find(cid); dit != s_hwDelivered.end()) {
                                dit->second = std::max(0, dit->second - regressed);
                                if (dit->second == 0) s_hwDelivered.erase(dit);
                            }
                            prevObj[cid] = curSum;
                        }
                    }
                    for (auto pit = prevObj.begin(); pit != prevObj.end();) {
                        if (!objDeliv.count(pit->first)) pit = prevObj.erase(pit);
                        else ++pit;
                    }
                }
            }

            if (!readOnlyProbe && gs->vehicle != 0) {
                static uintptr_t s_lastCargoVehicle = 0;
                if (s_lastCargoVehicle != 0 && gs->vehicle != s_lastCargoVehicle) {
                    SyncHudPackedCargo(g_packedCargo, {});
                    g_heldCargo.Reset();
                }
                s_lastCargoVehicle = gs->vehicle;
            }
            if (netMgr != 0) {
                ReadLiveCarriedCargos(base, addrs.rigidBodyVtableRva, poolBase, netMgr,
                                      gs->position, gs->forward, fresh.trailerAttached,
                                      overpackRadiusMeters, fresh);
                if (fresh.totalCarriedUnits == 0) fresh.cargoTelemetryValid = false;
            }
            // Co-op: only fall back to the level dict when the network source yielded nothing.
            std::unordered_map<std::string, int> worldNow;
            bool worldOk = false;
            if (!fresh.cargoTelemetryValid) {
                ReadLiveSpawnedCargos(poolBase, g_sslCache.gameSessionObj, gs->position,
                                      gs->forward, fresh.trailerAttached, overpackRadiusMeters,
                                      gs->speedKmh, strings, fresh, gs->levelId, nullptr,
                                      !readOnlyProbe, &worldNow, &worldOk,
                                      readOnlyProbe ? nullptr : &s_hwDelivered);
            }
            // The game's own HUD slot views are authoritative for identifiable packed units.
            ReadHudPackedCargos(poolBase, g_sslCache.gameSessionObj, strings, fresh, nullptr,
                                nullptr, nullptr, !readOnlyProbe, gs->truckId);

            // Logs on a trailer/log frame appear as physical SpawnedCargoData trunks (including
            // strapped/unpacked logs). Count trunks inside the rig envelope (truck + attached
            // trailer), convert 3 logs -> 1 deliverable unit, and subtract HUD packed loads so
            // packed + loose never double-count the same logs.
            if (gs != nullptr && gs->valid && fresh.worldCargoPositionsValid &&
                (fresh.lastLevel.empty() || gs->levelId == fresh.lastLevel)) {
                static const char* const kLogCargoIds[] = {
                    "CargoLogsShort", "CargoLogsMedium", "CargoLogsLong",
                    "CargoLogsMedium_Burnt"};
                for (const char* lcid : kLogCargoIds) {
                    const std::string cid(lcid);
                    int rawRig = 0;
                    if (const auto wit = fresh.worldCargoPositions.find(cid);
                        wit != fresh.worldCargoPositions.end()) {
                        for (const Vec3& p : wit->second) {
                            if (IsPointInRigLooseEnvelope(p, gs->position, gs->forward,
                                                          fresh.trailerAttached)) {
                                ++rawRig;
                            }
                        }
                    }
                    auto recIt = fresh.carriedCargos.find(cid);
                    const int packed = recIt != fresh.carriedCargos.end()
                                           ? std::max(0, recIt->second.packedCount)
                                           : 0;
                    const int looseLoads = ComputeLooseLogLoadsOnRig(rawRig, packed);
                    if (recIt != fresh.carriedCargos.end()) {
                        recIt->second.looseCount = looseLoads;
                        recIt->second.rigEnvelope = (looseLoads > 0);
                    } else if (looseLoads > 0) {
                        auto& rec = fresh.carriedCargos[cid];
                        rec.cargoId = cid;
                        rec.looseCount = looseLoads;
                        rec.minDistMeters = kOnboardLooseMaxHorizMeters;
                        rec.rigEnvelope = true;
                    }
                }
                fresh.totalCarriedUnits = 0;
                fresh.totalLooseUnits = 0;
                for (auto it = fresh.carriedCargos.begin(); it != fresh.carriedCargos.end();) {
                    if (it->second.total() <= 0) {
                        it = fresh.carriedCargos.erase(it);
                        continue;
                    }
                    fresh.totalCarriedUnits += it->second.total();
                    fresh.totalLooseUnits += it->second.looseCount;
                    ++it;
                }
            }

            // Cargo on the crane hook / winch leaves levelSpawnedCargoById without entering a
            // bed slot, so both sources lose it. Infer those units from the world drop, gated by
            // live TruckInputState.isCraneMode awareness when available to avoid false crane holds
            // while driving normally without a crane.
            if (!readOnlyProbe && worldOk && !fresh.lastLevel.empty() &&
                gs->levelId == fresh.lastLevel) {
                const double nowSec =
                    std::chrono::duration<double>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
                static double s_lastCraneActiveSec = -1e9;
                if (gs->truckStateKnown && gs->isCraneMode) {
                    s_lastCraneActiveSec = nowSec;
                }
                const bool craneRecentlyActive =
                    gs->isCraneMode || ((nowSec - s_lastCraneActiveSec) <= 15.0);
                float effectiveCraneSpeed = gs->speedKmh;
                if (gs->truckStateKnown) {
                    if (gs->isCraneMode) {
                        // Allow stationary crane hook picks to register immediately.
                        effectiveCraneSpeed = std::max(gs->speedKmh, 5.0f);
                    } else if (!craneRecentlyActive && g_heldCargo.Held().empty()) {
                        // Suppress new crane-hold inferences when not in/recently in crane mode.
                        effectiveCraneSpeed = 0.0f;
                    }
                }

                std::unordered_map<std::string, int> packedNow;
                for (const auto& [cid, cc] : fresh.carriedCargos) {
                    if (cc.packedCount > 0) packedNow[cid] = cc.packedCount;
                }
                std::string heldDetail;
                g_heldCargo.Update(worldNow, packedNow, s_hwDelivered, effectiveCraneSpeed, nowSec,
                                   &heldDetail);
                if (!heldDetail.empty()) Log("live-save: held cargo [%s]", heldDetail.c_str());
                for (const auto& [cid, n] : g_heldCargo.Held()) {
                    if (n <= 0) continue;
                    auto& rec = fresh.carriedCargos[cid];
                    if (rec.cargoId.empty()) rec.cargoId = cid;
                    rec.looseCount += n;
                    // Crane-held cargo is verified carried even if its cached distance came
                    // from a packed slot scan farther away.
                    rec.rigEnvelope = true;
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

        // Pre/post snapshot coherence check: verify BOTH SaveObject and the authoritative live
        // controller fields (which override SaveObject below) did not mutate mid-traversal.
        fresh.snapshotCoherent = true;
        if (saveValid && saveObj != 0 && coherenceIdxLastLevel >= 0) {
            std::string postLevel;
            std::string postTracked;
            const bool lvlOk = ReadFieldString(saveObj, coherenceIdxLastLevel, postLevel);
            const bool trkOk = (coherenceIdxTracked < 0) ||
                               ReadFieldString(saveObj, coherenceIdxTracked, postTracked);
            if (!lvlOk || !trkOk || postLevel != preSaveLevel ||
                (coherenceIdxTracked >= 0 && postTracked != preSaveTracked)) {
                fresh.snapshotCoherent = false;
                static auto s_lastTearLog = std::chrono::steady_clock::time_point{};
                if ((now - s_lastTearLog) >= std::chrono::seconds(5)) {
                    s_lastTearLog = now;
                    Log("live-save: snapshot transition detected mid-read (lvl %s->%s trk %s->%s)",
                        preSaveLevel.c_str(), postLevel.c_str(), preSaveTracked.c_str(),
                        postTracked.c_str());
                }
                // Discard torn map transitions rather than pushing mixed-level quests/cargo.
                if (lvlOk && postLevel != preSaveLevel) return false;
            }
        }
        if (ctrlValid) {
            bool liveTear = false;
            if (coherenceIdxCtrlTracked >= 0 && preCtrlTrackedOk) {
                std::string postCtrlTracked;
                if (!ReadFieldString(g_sslCache.trackedCtrlObj, coherenceIdxCtrlTracked,
                                     postCtrlTracked) ||
                    postCtrlTracked != preCtrlTracked) {
                    liveTear = true;
                }
            }
            if (coherenceIdxObjCurrentLevel >= 0 && preObjLevelOk) {
                std::string postObjLevel;
                if (!ReadFieldString(objStatusMng, coherenceIdxObjCurrentLevel, postObjLevel) ||
                    postObjLevel != preObjLevel) {
                    liveTear = true;
                }
            }
            if (liveTear) {
                fresh.snapshotCoherent = false;
                static auto s_lastLiveTearLog = std::chrono::steady_clock::time_point{};
                if ((now - s_lastLiveTearLog) >= std::chrono::seconds(5)) {
                    s_lastLiveTearLog = now;
                    Log("live-save: live controller transition detected mid-read (lvl %s trk %s)",
                        preObjLevel.c_str(), preCtrlTracked.c_str());
                }
                return false;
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
        static std::mutex s_probeWriteMutex;
        std::lock_guard<std::mutex> probeLock(s_probeWriteMutex);
        FILE* f = _wfopen(PathJoin(modDir, L"VXNQRQoL-probe.txt").c_str(), L"w");
        if (!f) return false;

        const GameState& probeGs = gsSnapshot;

        const ActiveNativeAddrs addrs = GetActiveNativeAddrs();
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
            ReadLiveCarriedCargos(base, addrs.rigidBodyVtableRva, g_sslCache.poolBase, netMgr,
                                  probeGs.position, probeGs.forward, false, 26.0f, diagSave,
                                  &cdiag);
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
                                  probeGs.position, probeGs.forward, false, 26.0f,
                                  probeGs.speedKmh, strings, sdiag, probeGs.levelId, &sd, false);
            std::string hudStatus;
            std::vector<HudSlotDiagEntry> slotDiags;
            const bool hudOk = ReadHudPackedCargos(
                g_sslCache.poolBase, g_sslCache.gameSessionObj, strings, sdiag, nullptr,
                &hudStatus, &slotDiags, false, probeGs.truckId);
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
                std::fprintf(
                    f,
                    "\n    slot[%zu]: src=%s ph=%d w=%.1f slots=%d shift=%d icon='%s' cargo='%s'",
                    si, hs.isTruckSlot ? "TRUCK" : "TRL", hs.isPlaceholder ? 1 : 0, hs.width,
                    hs.slotUnits, hs.cargoShift, hs.icon.c_str(),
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
        if (addrs.truckCargoesRva != 0) {
            uintptr_t tcMgr = 0;
            if (ReadAt(base + addrs.truckCargoesRva, tcMgr) && IsUserPtr(tcMgr)) {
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

        // 1. UI & Driving State Diagnostics
        {
            GameState diagGs = probeGs;
            GameUiProbeDiag uiDiag;
            TruckLiveProbeDiag truckDiag;
            ReadGameUiStateLocked(addrs, base, g_sslCache.poolBase, g_sslCache.gameSessionObj,
                                  diagGs, &uiDiag);
            if (sessValid) {
                ReadTruckLiveStateLocked(g_sslCache.poolBase, g_sslCache.gameSessionObj, diagGs,
                                         &truckDiag);
            }
            std::fprintf(f, "\n--- UI & Driving State Diagnostics ---\n");
            std::fprintf(f, "  build: exact=%d patchFallbackActive=%d buildOk=%d\n",
                         addrs.exactBuild ? 1 : 0, probeGs.patchFallbackActive ? 1 : 0,
                         probeGs.buildOk ? 1 : 0);
            std::fprintf(f,
                         "  MINIMAP_NAVIGATION=%016llX (rva=0x%llX) inMapScreen=%d\n",
                         static_cast<unsigned long long>(uiDiag.minimapNavPtr),
                         static_cast<unsigned long long>(addrs.minimapNavRva),
                         diagGs.inMapScreen ? 1 : 0);
            std::fprintf(
                f,
                "  HudStateManagerMr=%016llX currentState=%016llX class='%s' isEnabled=%d(%s) "
                "statesStack=%d\n",
                static_cast<unsigned long long>(uiDiag.hudMgrPtr),
                static_cast<unsigned long long>(uiDiag.currentStatePtr),
                uiDiag.hudStateClass.empty() ? "-" : uiDiag.hudStateClass.c_str(),
                uiDiag.hudIsEnabled ? 1 : 0, uiDiag.hasHudEnabled ? "read" : "n/a",
                uiDiag.statesStackCount);
            std::fprintf(
                f,
                "  GameStatesManager.curState='%s' Garage.isActive=%d(%s) IngameMenu.isShown=%d(%s)\n",
                uiDiag.gameStateClass.empty() ? "-" : uiDiag.gameStateClass.c_str(),
                uiDiag.garageActive ? 1 : 0, uiDiag.hasGarageActive ? "read" : "n/a",
                uiDiag.ingameMenuShown ? 1 : 0, uiDiag.hasIngameMenuShown ? "read" : "n/a");
            std::fprintf(
                f,
                "  Loading: mapTrans=%d(%s) initReady=%d(%s) loadMgr=%016llX inProc=%d(%s) "
                "mmReq=%d mmLoaded=%d loadScr=%016llX stopTask=%016llX cinematic=%d(%s)\n",
                uiDiag.mapTransition ? 1 : 0, uiDiag.hasMapTransition ? "read" : "n/a",
                uiDiag.levelInitReady ? 1 : 0, uiDiag.hasLevelInitReady ? "read" : "n/a",
                static_cast<unsigned long long>(uiDiag.levelLoadMgrPtr),
                uiDiag.loadInProcess ? 1 : 0, uiDiag.hasLoadInProcess ? "read" : "n/a",
                uiDiag.mainMenuRequested ? 1 : 0, uiDiag.mainMenuLoaded ? 1 : 0,
                static_cast<unsigned long long>(uiDiag.loadingScreenPtr),
                static_cast<unsigned long long>(uiDiag.stopLoadingTaskPtr),
                uiDiag.cinematicInProcess ? 1 : 0, uiDiag.hasCinematicInProcess ? "read" : "n/a");
            std::fprintf(
                f,
                "  uiDerived: uiStateKnown=%d inMap=%d inMenuOrGarage=%d inPhotoMode=%d "
                "inLoading=%d hudVisible=%d activeHudState='%s'\n",
                diagGs.uiStateKnown ? 1 : 0, diagGs.inMapScreen ? 1 : 0,
                diagGs.inMenuOrGarage ? 1 : 0, diagGs.inPhotoMode ? 1 : 0,
                diagGs.inLoadingScreen ? 1 : 0, diagGs.hudVisibleInGame ? 1 : 0,
                diagGs.activeHudStateName.empty() ? "-" : diagGs.activeHudStateName.c_str());
            std::fprintf(
                f,
                "  TrucksManager=%016llX curTruck=%016llX InputCtrl=%016llX isEngineWorking=%d(%s) "
                "driving=%d moving=%d customAddon=%d fastAddon=%d winchActive=%d\n",
                static_cast<unsigned long long>(truckDiag.trucksMgrPtr),
                static_cast<unsigned long long>(truckDiag.curTruckPtr),
                static_cast<unsigned long long>(truckDiag.inputCtrlPtr),
                truckDiag.engineWorking ? 1 : 0, truckDiag.hasEngineWorking ? "read" : "n/a",
                truckDiag.isDriving ? 1 : 0, truckDiag.isMoving ? 1 : 0,
                truckDiag.isCustomAddonMode ? 1 : 0, truckDiag.isFastAddonMode ? 1 : 0,
                truckDiag.winchActive ? 1 : 0);
            std::fprintf(
                f,
                "  TruckInputState=%016llX handBrake=%d isCraneMode=%d isAdvancedMode=%d\n",
                static_cast<unsigned long long>(truckDiag.inputStatePtr),
                truckDiag.inputHandBrake ? 1 : 0, truckDiag.inputCraneMode ? 1 : 0,
                truckDiag.inputAdvancedMode ? 1 : 0);
            std::fprintf(
                f,
                "  TruckEffectsHandler=%016llX curTruck=%016llX subscribedDict=%016llX "
                "(entries=%zu valOff=0x%zX sampleValCls='%s') soundsDict=%016llX "
                "(entries=%zu sampleValCls='%s')\n",
                static_cast<unsigned long long>(truckDiag.effectsHandlerPtr),
                static_cast<unsigned long long>(truckDiag.handlerCurTruckPtr),
                static_cast<unsigned long long>(truckDiag.subscribedDictPtr),
                truckDiag.subscribedEntries, truckDiag.subscribedValOff,
                truckDiag.subscribedSampleValCls.empty()
                    ? "-"
                    : truckDiag.subscribedSampleValCls.c_str(),
                static_cast<unsigned long long>(truckDiag.subscribedSoundsDictPtr),
                truckDiag.subscribedSoundsEntries,
                truckDiag.subscribedSoundsSampleValCls.empty()
                    ? "-"
                    : truckDiag.subscribedSoundsSampleValCls.c_str());
            std::fprintf(
                f,
                "  TruckState=%016llX (match=%s): submerged=%d gear=%d wasHb=%d wasDiff=%d "
                "wasAwd=%d steaming=%d ignited=%d\n",
                static_cast<unsigned long long>(truckDiag.truckStatePtr),
                truckDiag.truckStateMatchBy.empty() ? "none" : truckDiag.truckStateMatchBy.c_str(),
                truckDiag.tsSubmerged ? 1 : 0, truckDiag.prevGear,
                truckDiag.tsWasHandbrake ? 1 : 0, truckDiag.tsWasDiffLock ? 1 : 0,
                truckDiag.tsWasAwd ? 1 : 0, truckDiag.tsIsSteaming ? 1 : 0,
                truckDiag.tsIsEngineIgnited ? 1 : 0);
            if (!truckDiag.hudControllers.empty()) {
                std::fprintf(f, "  HudControllers (%zu):", truckDiag.hudControllers.size());
                for (const std::string& hc : truckDiag.hudControllers) {
                    std::fprintf(f, " %s", hc.c_str());
                }
                std::fprintf(f, "\n");
            }
            std::fprintf(
                f,
                "  DamageBar=%016llX enabled=%d cur=%d max=%d | TruckStateView=%016llX "
                "dmgVisible=%d warnings=%d\n",
                static_cast<unsigned long long>(truckDiag.damageBarCtrlPtr),
                truckDiag.damageBarEnabled ? 1 : 0, truckDiag.damageBarCur, truckDiag.damageBarMax,
                static_cast<unsigned long long>(truckDiag.truckStateCtrlPtr),
                truckDiag.tsViewDmgVisible ? 1 : 0, truckDiag.tsViewWarningCount);
            std::fprintf(
                f,
                "  TruckInfoPanelViewData=%016llX (src=%s truck='%s') integrityRaw=%d "
                "(val=%.3f min=%.3f max=%.3f -> norm=%.3f)\n",
                static_cast<unsigned long long>(truckDiag.truckInfoPanelPtr),
                truckDiag.truckInfoSource.empty() ? "-" : truckDiag.truckInfoSource.c_str(),
                truckDiag.truckInfoName.empty() ? "-" : truckDiag.truckInfoName.c_str(),
                truckDiag.hasIntegrityRaw ? 1 : 0, truckDiag.integrityVal, truckDiag.integrityMin,
                truckDiag.integrityMax, diagGs.truckIntegrity);
            std::fprintf(
                f,
                "  truckDerived: known=%d hb=%d eng=%d awd=%d diff=%d sub=%d stm=%d crane=%d "
                "integrity=%.3f\n",
                diagGs.truckStateKnown ? 1 : 0, diagGs.handbrakeEngaged ? 1 : 0,
                diagGs.engineIgnited ? 1 : 0, diagGs.awdEngaged ? 1 : 0,
                diagGs.diffLockEngaged ? 1 : 0, diagGs.isSubmerged ? 1 : 0,
                diagGs.isSteaming ? 1 : 0, diagGs.isCraneMode ? 1 : 0, diagGs.truckIntegrity);
        }

        // 2. TruckAddonsManager & XML CargoSlots Probe (§9.1 / §9.3)
        if (sessValid) {
            ProbeTruckAddonsManagerLocked(f, g_sslCache.poolBase, g_sslCache.gameSessionObj,
                                          probeGs.truckId);
        }

        // 3. Dynamic Field-Name Resolution Audit
        {
            const std::vector<SslFieldAuditEntry> audit = g_sslCache.fieldCache.SnapshotAudit();
            size_t liveMatched = 0, shifted = 0, fallbacks = 0;
            for (const SslFieldAuditEntry& e : audit) {
                if (e.resolvedLive) {
                    ++liveMatched;
                    if (e.indexShifted) ++shifted;
                } else {
                    ++fallbacks;
                }
            }
            std::fprintf(f, "\n--- Dynamic Field-Name Resolution Audit ---\n");
            std::fprintf(
                f,
                "  cachedClasses=%zu auditedFields=%zu liveMatched=%zu shifted=%zu fallbacks=%zu\n",
                g_sslCache.fieldCache.CachedClassCount(), audit.size(), liveMatched, shifted,
                fallbacks);
            for (const SslFieldAuditEntry& e : audit) {
                const char* status = !e.resolvedLive ? "FALLBACK"
                                                     : (e.indexShifted ? "LIVE_SHIFTED" : "LIVE_OK");
                std::fprintf(f, "  %s.%s -> idx=%d (fallback=%d) [%s] hits=%llu/%llu\n",
                             e.className.empty() ? "?" : e.className.c_str(), e.fieldName.c_str(),
                             e.resolvedIndex, e.fallbackIndex, status,
                             static_cast<unsigned long long>(e.liveHits),
                             static_cast<unsigned long long>(e.liveHits + e.fallbackHits));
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
    const ActiveNativeAddrs addrs = GetActiveNativeAddrs();
    if (!addrs.ready || addrs.gameLogicRva == 0) return false;
    uintptr_t gameLogic = 0;
    if (!ReadAt(base + addrs.gameLogicRva, gameLogic) || gameLogic == 0) return false;
    if (!addrs.exactBuild && addrs.gameLogicVtableRva != 0) {
        uintptr_t glVt = 0;
        if (!ReadAt(gameLogic, glVt) || glVt != base + addrs.gameLogicVtableRva) return false;
    }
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
