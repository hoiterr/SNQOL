// SPDX-License-Identifier: MIT
// Pure C++20 data types shared across the Windows ASI and headless tools.
#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct Quat {
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
};

struct Config {
    bool minimapEnabled = true;
    int minimapSize = 320;
    float zoomMeters = 180.0f;   // half-extent of the minimap in world metres
    bool rotateWithPlayer = true;
    bool mirrorMapX = true;      // game world x is mirrored relative to map image
    float opacity = 0.92f;
    bool showPickup = true;
    bool showDropoff = true;
    bool showGarage = true;
    bool showFuel = true;
    bool showTrailer = true;
    bool showWatchpoint = true;
    bool showUpgrade = true;
    bool showGateway = false;
    bool showTaskGiver = true;
    bool showContractGiver = true;
    bool showQuestZones = true;
    bool focusTrackedJob = true;

    bool circularMinimap = true;
    bool showMinimapHud = true;
    int minimapCorner = 2;       // 0=top-right, 1=top-left, 2=bottom-right, 3=bottom-left
    float minimapMargin = 18.0f;
    float topClearance = 28.0f;  // minimum top margin so top-edge HUD/FPS bars stay clear
    float bottomClearance = 400.0f;  // raises right-side minimap to middle-bottom above Handbrake/Gearbox HUD
    bool showPositionCoords = true;
    bool showWaypoints = true;
    float waypointScale = 100.0f;  // save waypoint units -> metres (calibratable)
    bool smoothHeading = true;
    float markerScale = 1.0f;

    bool showStatus = true;
    bool showQuestPanel = true;
    bool showNearbyNeeds = true;
    bool showLogisticsBoard = false;
    bool showUnacceptedQuests = true;
    bool showMinimapLabels = true;
    bool hideCompletedMarkers = true;
    bool showInstruments = true;
    bool showBreadcrumbs = true;
    int hudPreset = 0;  // 0=Full, 1=Focused, 2=Minimal, 3=Hidden
    float nearbyRadiusMeters = 480.0f;
    float routeCorridorMeters = 280.0f;
    float warehouseAlertMeters = 240.0f;
    float gatewayAlertMeters = 260.0f;
    int routeSlotBudget = 4;  // 0 = unlimited; default 4 slots (truck bed + trailer or 4-slot bed)

    int hotkeyToggleMinimap = 0x77;   // VK_F8
    int hotkeyToggleStatus = 0x78;    // VK_F9
    int hotkeyToggleQuest = 0x79;     // VK_F10
    int hotkeyToggleNearby = 0x7A;    // VK_F11
    int hotkeyToggleBoard = 0x7B;     // VK_F12
    int hotkeyCyclePreset = 0x71;     // VK_F2
    int hotkeyCycleCorner = 0x2D;     // VK_INSERT
    int hotkeyReload = 0x76;          // VK_F7
    int hotkeyZoomIn = 0xBB;          // VK_OEM_PLUS
    int hotkeyZoomOut = 0xBD;         // VK_OEM_MINUS
    int hotkeyDump = 0x75;            // VK_F6
    int hotkeyCapture = 0x74;         // VK_F5
    int hotkeyToggleRotate = 0x73;    // VK_F4
    int hotkeyToggleHud = 0x72;       // VK_F3

    bool logPointers = true;
    bool captureOnStart = false;
    int dataDelayMs = 5000;

    // Experimental: hold this VK and the mod sends the game's own QuickWinch
    // scan code on a cooldown. The game selects the point at its crosshair.
    bool winchAssistEnabled = false;
    int winchAssistHoldKey = 'X';
    int winchQuickScan = 0x21;  // DirectInput scan code for F
    int winchAssistIntervalMs = 700;

    // Calibration: shifts the map image under the player, and rotates it.
    float mapOffsetX = 0.0f;
    float mapOffsetZ = 0.0f;
    float headingOffsetDeg = 0.0f;
};

struct ZoneCargo {
    std::string cargo;
    int count = -1;  // -1 = infinite
};

struct CraftRecipe {
    std::string output;
    int outCount = 1;
    std::vector<ZoneCargo> inputs;
};

struct Zone {
    std::string name;
    std::string icon;
    std::string label;
    float x = 0.0f, z = 0.0f;
    float sx = 0.0f, sz = 0.0f;
    int show = 0;
    std::vector<std::string> types;
    std::vector<std::string> props;
    std::string task;
    std::string contract;
    std::string gatewayToMap;
    std::string gatewayToZone;
    std::vector<ZoneCargo> loads;
    std::vector<CraftRecipe> crafts;
};

struct StageDelivery {
    std::string map;
    std::string zone;
    std::string cargo;
    int count = 1;
};

struct StageTruck {
    std::string map;
    std::string zone;
    std::string truckId;
};

struct StageZoneRef {
    std::string map;
    std::string zone;
};

struct QuestStage {
    std::vector<std::string> zones;
    std::string desc;
    std::vector<StageDelivery> deliveries;
    std::vector<StageTruck> trucks;
    std::vector<StageZoneRef> visits;
    std::vector<StageZoneRef> actions;
};

struct QuestUnlock {
    std::string map;
    std::string zone;
    std::string kind;
    std::vector<ZoneCargo> loads;
    std::vector<CraftRecipe> crafts;
};

struct Quest {
    std::string id;
    std::string name;
    std::string kind;
    std::string giver;
    std::string employer;
    std::string region;
    std::string recommendedTruck;
    std::vector<QuestStage> stages;
    std::vector<std::string> blockers;
    std::vector<QuestUnlock> unlocks;
    std::string infraTag;
    int money = 0;
    int exp = 0;
};

struct LevelInfo {
    std::string id;
    std::string region;
    std::string image;
    float mapX = 0.0f;
    float mapZ = 0.0f;
    float mapHeight = 0.0f;
    std::vector<Zone> zones;
    std::vector<Quest> quests;
    std::unordered_map<std::string, size_t> zoneIndex;
    std::unordered_map<std::string, size_t> questIndex;
    int texW = 0;
    int texH = 0;
    bool loaded = false;

    const Zone* FindZone(const std::string& name) const {
        const auto it = zoneIndex.find(name);
        return it == zoneIndex.end() ? nullptr : &zones[it->second];
    }
    const Quest* FindQuest(const std::string& qid) const {
        const auto it = questIndex.find(qid);
        return it == questIndex.end() ? nullptr : &quests[it->second];
    }
};

struct GameState {
    bool initialized = false;
    bool buildOk = false;
    std::string hash;
    uintptr_t base = 0;
    uintptr_t truckControl = 0;
    uintptr_t vehicle = 0;
    uintptr_t rigidBody = 0;
    uintptr_t addon = 0;
    Vec3 position{};
    Quat rotation{};
    Vec3 forward{};
    Vec3 velocity{};
    float speedKmh = 0.0f;
    float rollDeg = 0.0f;
    float pitchDeg = 0.0f;
    float gradePct = 0.0f;
    float rollRateDegPerSec = 0.0f;
    bool fuelValid = false;
    float fuelCur = 0.0f;
    float fuelMax = 0.0f;
    float fuelRateLpm = 0.0f;
    float fuelRangeKm = -1.0f;
    bool valid = false;
    std::string levelId;
    std::string error;
};

struct CargoNeed {
    std::string map;
    std::string zone;
    std::string cargo;
    int cur = 0;
    int aim = 0;
    int actionId = 0;
};

struct TruckNeed {
    std::string map;
    std::string zone;
    std::string truckId;
    bool delivered = false;
};

struct VisitNeed {
    std::string map;
    std::string zone;
    bool visited = false;
};

struct ObjectiveState {
    std::string id;
    std::string map;
    std::set<std::string> activeMaps;
    bool finished = false;
    bool hasRepair = false;
    std::vector<std::string> zones;
    std::string progress;
    std::vector<CargoNeed> cargos;
    std::vector<TruckNeed> trucks;
    std::vector<VisitNeed> visits;
};

struct Waypoint {
    std::string map;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    int type = 0;
};

struct SaveState {
    bool valid = false;
    bool fromLiveMemory = false;
    std::string path;
    int slotIndex = 0;  // 0=CompleteSave, 1..3=CompleteSave1..3
    uint64_t mtime = 0;
    uint64_t saveTimestampMs = 0;
    std::string lastLevel;
    std::string tracked;
    std::string trackedMap;
    std::set<std::string> trackedMaps;
    std::vector<std::string> trackedZones;
    std::string trackedProgress;
    std::set<std::string> finished;
    std::set<std::string> discovered;
    std::vector<ObjectiveState> active;
    std::vector<Waypoint> waypoints;
    std::unordered_map<std::string, std::unordered_map<std::string, int>> cargoStock;
    std::unordered_map<std::string, std::set<std::string>> discoveredWatchpoints;
    std::unordered_map<std::string, std::set<std::string>> collectedUpgrades;
    float gameTime = 0.0f;
    bool metricSystem = true;
};

// Display-only prettifier: strips trailing _DESC/_REWARD/_CNT/_OBJ/_TSK suffixes
// and region prefixes ("US_02_04_...").
std::string PrettifyName(const std::string& id);

struct StringTable {
    std::unordered_map<std::string, std::string> cargos;
    std::unordered_map<std::string, int> cargoSlots;
    std::unordered_map<std::string, std::string> quests;
    std::unordered_map<std::string, std::string> zones;
    std::unordered_map<std::string, std::string> levels;

    bool LoadStringsJsonText(const std::string& jsonText);
    bool LoadNamesJsonText(const std::string& jsonText);

    std::string CargoName(const std::string& cargoId) const;
    int CargoSlots(const std::string& cargoId) const;
    std::string QuestName(const std::string& questId, const std::string& fallbackName = {}) const;
    std::string ZoneName(const Zone& z) const;
    std::string ZoneIdName(const std::string& zoneId) const;
    std::string LevelName(const std::string& levelId) const;
};
