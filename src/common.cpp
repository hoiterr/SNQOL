// SPDX-License-Identifier: MIT
#include "common.h"

#include <bcrypt.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

std::atomic<bool> g_processExiting{false};

namespace {

std::mutex g_logMutex;
std::ofstream g_logFile;
std::wstring g_logPath;

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

void LogInit(const std::wstring& dir) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logPath = PathJoin(dir, L"VXNQRQoL.log");
    g_logFile.open(g_logPath, std::ios::out | std::ios::app);
}

void Log(const char* fmt, ...) {
    char message[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logFile.is_open()) return;
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) %
                    1000;
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    if (const std::tm* local = std::localtime(&t)) tm = *local;
    g_logFile << '[' << std::put_time(&tm, "%H:%M:%S") << '.' << std::setw(3)
              << std::setfill('0') << ms.count() << "] " << message << '\n';
    g_logFile.flush();
}

std::wstring ModuleDir(HMODULE module) {
    wchar_t path[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
    if (n == 0) return L".";
    std::wstring s(path, n);
    const size_t slash = s.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L".";
    return s.substr(0, slash);
}

std::wstring PathJoin(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}

std::string Narrow(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0,
                                      nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr,
                        nullptr);
    return out;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

bool FileExists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

uint64_t FileWriteTime(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    return (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
           data.ftLastWriteTime.dwLowDateTime;
}

std::string Trim(std::string s) {
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
    s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
    return s;
}

bool ParseBool(const std::string& s, bool fallback) {
    const std::string v = Lower(Trim(s));
    if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
    if (v == "0" || v == "false" || v == "no" || v == "off") return false;
    return fallback;
}

int ParseInt(const std::string& s, int fallback) {
    try {
        return std::stoi(Trim(s), nullptr, 0);
    } catch (...) {
        return fallback;
    }
}

float ParseFloat(const std::string& s, float fallback) {
    try {
        const std::string t = Trim(s);
        if (t.empty()) return fallback;
        size_t pos = 0;
        const float v = std::stof(t, &pos);
        return (pos == t.size() && std::isfinite(v)) ? v : fallback;
    } catch (...) {
        return fallback;
    }
}

namespace {

std::filesystem::path ConfigPath(const std::wstring& dir) {
    return std::filesystem::path(PathJoin(dir, L"VXNQRQoL.ini"));
}

}  // namespace

Config LoadConfig(const std::wstring& dir) {
    Config cfg;
    const auto path = ConfigPath(dir);
    std::ifstream in(path);
    if (!in.is_open()) {
        SaveConfig(dir, cfg);
        return cfg;
    }

    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = Lower(Trim(line.substr(0, eq)));
        const std::string value = Trim(line.substr(eq + 1));

        if (key == "minimapenabled") cfg.minimapEnabled = ParseBool(value, cfg.minimapEnabled);
        else if (key == "minimapsize") cfg.minimapSize = std::clamp(ParseInt(value, cfg.minimapSize), 160, 800);
        else if (key == "zoommeters") cfg.zoomMeters = std::clamp(ParseFloat(value, cfg.zoomMeters), 40.0f, 1200.0f);
        else if (key == "rotatewithplayer") cfg.rotateWithPlayer = ParseBool(value, cfg.rotateWithPlayer);
        else if (key == "mirrormapx") cfg.mirrorMapX = ParseBool(value, cfg.mirrorMapX);
        else if (key == "opacity") cfg.opacity = std::clamp(ParseFloat(value, cfg.opacity), 0.2f, 1.0f);
        else if (key == "showpickup") cfg.showPickup = ParseBool(value, cfg.showPickup);
        else if (key == "showdropoff") cfg.showDropoff = ParseBool(value, cfg.showDropoff);
        else if (key == "showgarage") cfg.showGarage = ParseBool(value, cfg.showGarage);
        else if (key == "showfuel") cfg.showFuel = ParseBool(value, cfg.showFuel);
        else if (key == "showtrailer") cfg.showTrailer = ParseBool(value, cfg.showTrailer);
        else if (key == "showwatchpoint") cfg.showWatchpoint = ParseBool(value, cfg.showWatchpoint);
        else if (key == "showupgrade") cfg.showUpgrade = ParseBool(value, cfg.showUpgrade);
        else if (key == "showgateway") cfg.showGateway = ParseBool(value, cfg.showGateway);
        else if (key == "showtaskgiver") cfg.showTaskGiver = ParseBool(value, cfg.showTaskGiver);
        else if (key == "showcontractgiver") cfg.showContractGiver = ParseBool(value, cfg.showContractGiver);
        else if (key == "showquestzones") cfg.showQuestZones = ParseBool(value, cfg.showQuestZones);
        else if (key == "focustrackedjob") cfg.focusTrackedJob = ParseBool(value, cfg.focusTrackedJob);
        else if (key == "circularminimap") cfg.circularMinimap = ParseBool(value, cfg.circularMinimap);
        else if (key == "frostedglass") cfg.frostedGlass = ParseBool(value, cfg.frostedGlass);
        else if (key == "showminimaphud") cfg.showMinimapHud = ParseBool(value, cfg.showMinimapHud);
        else if (key == "minimapcorner") cfg.minimapCorner = std::clamp(ParseInt(value, cfg.minimapCorner), 0, 3);
        else if (key == "minimapmargin") cfg.minimapMargin = std::clamp(ParseFloat(value, cfg.minimapMargin), 0.0f, 400.0f);
        else if (key == "topclearance") cfg.topClearance = std::clamp(ParseFloat(value, cfg.topClearance), 0.0f, 300.0f);
        else if (key == "bottomclearance") cfg.bottomClearance = std::clamp(ParseFloat(value, cfg.bottomClearance), 0.0f, 900.0f);
        else if (key == "showpositioncoords") cfg.showPositionCoords = ParseBool(value, cfg.showPositionCoords);
        else if (key == "showwaypoints") cfg.showWaypoints = ParseBool(value, cfg.showWaypoints);
        else if (key == "waypointscale") cfg.waypointScale = std::clamp(ParseFloat(value, cfg.waypointScale), 1.0f, 1000.0f);
        else if (key == "smoothheading") cfg.smoothHeading = ParseBool(value, cfg.smoothHeading);
        else if (key == "markerscale") cfg.markerScale = std::clamp(ParseFloat(value, cfg.markerScale), 0.5f, 2.0f);
        else if (key == "showstatus") cfg.showStatus = ParseBool(value, cfg.showStatus);
        else if (key == "showquestpanel") cfg.showQuestPanel = ParseBool(value, cfg.showQuestPanel);
        else if (key == "shownearbyneeds") cfg.showNearbyNeeds = ParseBool(value, cfg.showNearbyNeeds);
        else if (key == "showlogisticsboard") cfg.showLogisticsBoard = ParseBool(value, cfg.showLogisticsBoard);
        else if (key == "boardtab") cfg.boardTab = std::clamp(ParseInt(value, cfg.boardTab), 0, 2);
        else if (key == "showunacceptedquests") cfg.showUnacceptedQuests = ParseBool(value, cfg.showUnacceptedQuests);
        else if (key == "showminimaplabels") cfg.showMinimapLabels = ParseBool(value, cfg.showMinimapLabels);
        else if (key == "hidecompletedmarkers") cfg.hideCompletedMarkers = ParseBool(value, cfg.hideCompletedMarkers);
        else if (key == "showinstruments") cfg.showInstruments = ParseBool(value, cfg.showInstruments);
        else if (key == "showbreadcrumbs") cfg.showBreadcrumbs = ParseBool(value, cfg.showBreadcrumbs);
        else if (key == "hudpreset") cfg.hudPreset = std::clamp(ParseInt(value, cfg.hudPreset), 0, 3);
        else if (key == "minimapzoomstep") cfg.minimapZoomStep = std::clamp(ParseInt(value, cfg.minimapZoomStep), 0, 2);
        else if (key == "nearbyradiusmeters") cfg.nearbyRadiusMeters = std::clamp(ParseFloat(value, cfg.nearbyRadiusMeters), 100.0f, 3000.0f);
        else if (key == "routecorridormeters") cfg.routeCorridorMeters = std::clamp(ParseFloat(value, cfg.routeCorridorMeters), 50.0f, 1000.0f);
        else if (key == "warehousealertmeters") cfg.warehouseAlertMeters = std::clamp(ParseFloat(value, cfg.warehouseAlertMeters), 50.0f, 1000.0f);
        else if (key == "gatewayalertmeters") cfg.gatewayAlertMeters = std::clamp(ParseFloat(value, cfg.gatewayAlertMeters), 50.0f, 1000.0f);
        else if (key == "overpackradiusmeters") cfg.overpackRadiusMeters = std::clamp(ParseFloat(value, cfg.overpackRadiusMeters), 8.0f, 80.0f);
        else if (key == "routeslotbudget") cfg.routeSlotBudget = std::clamp(ParseInt(value, cfg.routeSlotBudget), 0, 16);
        else if (key == "hotkeytoggleminimap" || key == "hotkeytoggeminimap") cfg.hotkeyToggleMinimap = ParseInt(value, cfg.hotkeyToggleMinimap);
        else if (key == "hotkeytogglestatus") cfg.hotkeyToggleStatus = ParseInt(value, cfg.hotkeyToggleStatus);
        else if (key == "hotkeytogglequest") cfg.hotkeyToggleQuest = ParseInt(value, cfg.hotkeyToggleQuest);
        else if (key == "hotkeytogglenearby") cfg.hotkeyToggleNearby = ParseInt(value, cfg.hotkeyToggleNearby);
        else if (key == "hotkeytoggleboard") cfg.hotkeyToggleBoard = ParseInt(value, cfg.hotkeyToggleBoard);
        else if (key == "hotkeyboardprevtab" || key == "hotkey_board_prev_tab") cfg.hotkeyBoardPrevTab = ParseInt(value, cfg.hotkeyBoardPrevTab);
        else if (key == "hotkeyboardnexttab" || key == "hotkey_board_next_tab") cfg.hotkeyBoardNextTab = ParseInt(value, cfg.hotkeyBoardNextTab);
        else if (key == "hotkeycyclepreset") cfg.hotkeyCyclePreset = ParseInt(value, cfg.hotkeyCyclePreset);
        else if (key == "hotkeycyclecorner") cfg.hotkeyCycleCorner = ParseInt(value, cfg.hotkeyCycleCorner);
        else if (key == "hotkeycyclezoom") cfg.hotkeyCycleZoom = ParseInt(value, cfg.hotkeyCycleZoom);
        else if (key == "hotkeyreload") cfg.hotkeyReload = ParseInt(value, cfg.hotkeyReload);
        else if (key == "hotkeyzoomin") cfg.hotkeyZoomIn = ParseInt(value, cfg.hotkeyZoomIn);
        else if (key == "hotkeyzoomout") cfg.hotkeyZoomOut = ParseInt(value, cfg.hotkeyZoomOut);
        else if (key == "hotkeydump") cfg.hotkeyDump = ParseInt(value, cfg.hotkeyDump);
        else if (key == "hotkeytogglerotate") cfg.hotkeyToggleRotate = ParseInt(value, cfg.hotkeyToggleRotate);
        else if (key == "hotkeytogglehud") cfg.hotkeyToggleHud = ParseInt(value, cfg.hotkeyToggleHud);
        else if (key == "logpointers") cfg.logPointers = ParseBool(value, cfg.logPointers);
        else if (key == "captureonstart") cfg.captureOnStart = ParseBool(value, cfg.captureOnStart);
        else if (key == "hotkeycapture") cfg.hotkeyCapture = ParseInt(value, cfg.hotkeyCapture);
        else if (key == "datadelayms") cfg.dataDelayMs = std::clamp(ParseInt(value, cfg.dataDelayMs), 0, 60000);
        else if (key == "winchassistenabled") cfg.winchAssistEnabled = ParseBool(value, cfg.winchAssistEnabled);
        else if (key == "winchassistholdkey") cfg.winchAssistHoldKey = ParseInt(value, cfg.winchAssistHoldKey);
        else if (key == "winchquickscan") cfg.winchQuickScan = ParseInt(value, cfg.winchQuickScan);
        else if (key == "winchassistintervalms") cfg.winchAssistIntervalMs = std::clamp(ParseInt(value, cfg.winchAssistIntervalMs), 100, 5000);
        else if (key == "mapoffsetx") cfg.mapOffsetX = ParseFloat(value, cfg.mapOffsetX);
        else if (key == "mapoffsetz") cfg.mapOffsetZ = ParseFloat(value, cfg.mapOffsetZ);
        else if (key == "headingoffsetdeg") cfg.headingOffsetDeg = ParseFloat(value, cfg.headingOffsetDeg);
    }
    return cfg;
}

void SaveConfig(const std::wstring& dir, const Config& cfg) {
    const auto path = ConfigPath(dir);
    std::filesystem::path tmpPath = path;
    tmpPath += L".tmp";
    std::ofstream out(tmpPath, std::ios::out | std::ios::trunc);
    if (!out.is_open()) return;
    out << "# VXNQR SnowRunner QoL mod\n"
        << "# Hotkeys are Windows virtual-key codes (F6=0x75, F7=0x76, F8=0x77, F9=0x78, F10=0x79, F11=0x7A, F12=0x7B).\n"
        << "MinimapEnabled=" << (cfg.minimapEnabled ? 1 : 0) << '\n'
        << "MinimapSize=" << cfg.minimapSize << '\n'
        << "ZoomMeters=" << cfg.zoomMeters << '\n'
        << "RotateWithPlayer=" << (cfg.rotateWithPlayer ? 1 : 0) << '\n'
        << "MirrorMapX=" << (cfg.mirrorMapX ? 1 : 0) << '\n'
        << "Opacity=" << cfg.opacity << '\n'
        << "ShowPickup=" << (cfg.showPickup ? 1 : 0) << '\n'
        << "ShowDropoff=" << (cfg.showDropoff ? 1 : 0) << '\n'
        << "ShowGarage=" << (cfg.showGarage ? 1 : 0) << '\n'
        << "ShowFuel=" << (cfg.showFuel ? 1 : 0) << '\n'
        << "ShowTrailer=" << (cfg.showTrailer ? 1 : 0) << '\n'
        << "ShowWatchpoint=" << (cfg.showWatchpoint ? 1 : 0) << '\n'
        << "ShowUpgrade=" << (cfg.showUpgrade ? 1 : 0) << '\n'
        << "ShowGateway=" << (cfg.showGateway ? 1 : 0) << '\n'
        << "ShowTaskGiver=" << (cfg.showTaskGiver ? 1 : 0) << '\n'
        << "ShowContractGiver=" << (cfg.showContractGiver ? 1 : 0) << '\n'
        << "ShowQuestZones=" << (cfg.showQuestZones ? 1 : 0) << '\n'
        << "FocusTrackedJob=" << (cfg.focusTrackedJob ? 1 : 0) << '\n'
        << "CircularMinimap=" << (cfg.circularMinimap ? 1 : 0) << '\n'
        << "FrostedGlass=" << (cfg.frostedGlass ? 1 : 0) << '\n'
        << "ShowMinimapHud=" << (cfg.showMinimapHud ? 1 : 0) << '\n'
        << "MinimapCorner=" << cfg.minimapCorner << '\n'
        << "MinimapMargin=" << cfg.minimapMargin << '\n'
        << "TopClearance=" << cfg.topClearance << '\n'
        << "BottomClearance=" << cfg.bottomClearance << '\n'
        << "ShowPositionCoords=" << (cfg.showPositionCoords ? 1 : 0) << '\n'
        << "ShowWaypoints=" << (cfg.showWaypoints ? 1 : 0) << '\n'
        << "WaypointScale=" << cfg.waypointScale << '\n'
        << "SmoothHeading=" << (cfg.smoothHeading ? 1 : 0) << '\n'
        << "MarkerScale=" << cfg.markerScale << '\n'
        << "ShowStatus=" << (cfg.showStatus ? 1 : 0) << '\n'
        << "ShowQuestPanel=" << (cfg.showQuestPanel ? 1 : 0) << '\n'
        << "ShowNearbyNeeds=" << (cfg.showNearbyNeeds ? 1 : 0) << '\n'
        << "ShowLogisticsBoard=" << (cfg.showLogisticsBoard ? 1 : 0) << '\n'
        << "BoardTab=" << cfg.boardTab << '\n'
        << "ShowUnacceptedQuests=" << (cfg.showUnacceptedQuests ? 1 : 0) << '\n'
        << "ShowMinimapLabels=" << (cfg.showMinimapLabels ? 1 : 0) << '\n'
        << "HideCompletedMarkers=" << (cfg.hideCompletedMarkers ? 1 : 0) << '\n'
        << "ShowInstruments=" << (cfg.showInstruments ? 1 : 0) << '\n'
        << "ShowBreadcrumbs=" << (cfg.showBreadcrumbs ? 1 : 0) << '\n'
        << "HudPreset=" << cfg.hudPreset << '\n'
        << "MinimapZoomStep=" << cfg.minimapZoomStep << '\n'
        << "NearbyRadiusMeters=" << cfg.nearbyRadiusMeters << '\n'
        << "RouteCorridorMeters=" << cfg.routeCorridorMeters << '\n'
        << "WarehouseAlertMeters=" << cfg.warehouseAlertMeters << '\n'
        << "GatewayAlertMeters=" << cfg.gatewayAlertMeters << '\n'
        << "OverpackRadiusMeters=" << cfg.overpackRadiusMeters << '\n'
        << "RouteSlotBudget=" << cfg.routeSlotBudget << '\n'
        << "HotkeyToggleMinimap=" << cfg.hotkeyToggleMinimap << '\n'
        << "HotkeyToggleStatus=" << cfg.hotkeyToggleStatus << '\n'
        << "HotkeyToggleQuest=" << cfg.hotkeyToggleQuest << '\n'
        << "HotkeyToggleNearby=" << cfg.hotkeyToggleNearby << '\n'
        << "HotkeyToggleBoard=" << cfg.hotkeyToggleBoard << '\n'
        << "HotkeyBoardPrevTab=" << cfg.hotkeyBoardPrevTab << '\n'
        << "HotkeyBoardNextTab=" << cfg.hotkeyBoardNextTab << '\n'
        << "HotkeyCyclePreset=" << cfg.hotkeyCyclePreset << '\n'
        << "HotkeyCycleCorner=" << cfg.hotkeyCycleCorner << '\n'
        << "HotkeyCycleZoom=" << cfg.hotkeyCycleZoom << '\n'
        << "HotkeyReload=" << cfg.hotkeyReload << '\n'
        << "HotkeyZoomIn=" << cfg.hotkeyZoomIn << '\n'
        << "HotkeyZoomOut=" << cfg.hotkeyZoomOut << '\n'
        << "HotkeyDump=" << cfg.hotkeyDump << '\n'
        << "HotkeyToggleRotate=" << cfg.hotkeyToggleRotate << '\n'
        << "HotkeyToggleHud=" << cfg.hotkeyToggleHud << '\n'
        << "LogPointers=" << (cfg.logPointers ? 1 : 0) << '\n'
        << "CaptureOnStart=" << (cfg.captureOnStart ? 1 : 0) << '\n'
        << "HotkeyCapture=" << cfg.hotkeyCapture << '\n'
        << "DataDelayMs=" << cfg.dataDelayMs << '\n'
        << "WinchAssistEnabled=" << (cfg.winchAssistEnabled ? 1 : 0) << '\n'
        << "WinchAssistHoldKey=" << cfg.winchAssistHoldKey << '\n'
        << "WinchQuickScan=" << cfg.winchQuickScan << '\n'
        << "WinchAssistIntervalMs=" << cfg.winchAssistIntervalMs << '\n'
        << "MapOffsetX=" << cfg.mapOffsetX << '\n'
        << "MapOffsetZ=" << cfg.mapOffsetZ << '\n'
        << "HeadingOffsetDeg=" << cfg.headingOffsetDeg << '\n';
    out.flush();
    const bool writeOk = out.good();
    out.close();
    if (writeOk) {
        if (!MoveFileExW(tmpPath.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmpPath.c_str());
        }
    } else {
        DeleteFileW(tmpPath.c_str());
    }
}

bool Sha256File(const std::wstring& path, std::string& outHex) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objLen = 0, hashLen = 0, cb = 0;
    bool ok = false;
    std::vector<UCHAR> object, digest;

    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen),
                          sizeof(objLen), &cb, 0) < 0)
        goto done;
    if (BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen),
                          sizeof(hashLen), &cb, 0) < 0)
        goto done;
    object.resize(objLen);
    digest.resize(hashLen);
    if (BCryptCreateHash(alg, &hash, object.data(), objLen, nullptr, 0, 0) < 0) goto done;

    {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) goto done;
        std::vector<UCHAR> buffer(1 << 20);
        DWORD read = 0;
        while (ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) &&
               read > 0) {
            if (BCryptHashData(hash, buffer.data(), read, 0) < 0) {
                CloseHandle(file);
                goto done;
            }
        }
        CloseHandle(file);
    }

    if (BCryptFinishHash(hash, digest.data(), hashLen, 0) < 0) goto done;
    outHex.clear();
    outHex.reserve(hashLen * 2);
    static const char* hex = "0123456789ABCDEF";
    for (UCHAR b : digest) {
        outHex.push_back(hex[b >> 4]);
        outHex.push_back(hex[b & 0xF]);
    }
    ok = true;

done:
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}
