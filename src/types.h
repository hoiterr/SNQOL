// SPDX-License-Identifier: MIT
// Pure C++20 data types shared across the Windows ASI and headless tools.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class RoadNavGrid;

enum ZoneTypeBits : uint32_t {
    kZoneBitPickup = 1u << 0,
    kZoneBitPickupManual = 1u << 1,
    kZoneBitDropoff = 1u << 2,
    kZoneBitObjective = 1u << 3,
    kZoneBitObjectiveCargo = 1u << 4,
    kZoneBitGarage = 1u << 5,
    kZoneBitGarageExit = 1u << 6,
    kZoneBitFuel = 1u << 7,
    kZoneBitRefuel = 1u << 8,
    kZoneBitTrailer = 1u << 9,
    kZoneBitWatchpoint = 1u << 10,
    kZoneBitUpgrade = 1u << 11,
    kZoneBitGateway = 1u << 12,
    kZoneBitGatewayWinch = 1u << 13,
};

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
    bool frostedGlass = true;
    bool showMinimapHud = true;
    int minimapCorner = 2;       // 0=top-right, 1=top-left, 2=bottom-right, 3=bottom-left
    float minimapMargin = 18.0f;
    float topClearance = 28.0f;  // minimum top margin so top-edge HUD/FPS bars stay clear
    float bottomClearance = 400.0f;  // raises right-side minimap to middle-bottom above Handbrake/Gearbox HUD
    bool showPositionCoords = false;
    bool showWaypoints = true;
    float waypointScale = 100.0f;  // save waypoint units -> metres (calibratable)
    bool smoothHeading = true;
    float markerScale = 1.0f;

    bool showStatus = true;
    bool showQuestPanel = true;
    bool showNearbyNeeds = true;
    bool showLogisticsBoard = false;
    int boardTab = 0;  // F12 board: 0=Manifest, 1=Mission Progression, 2=World Vehicles
    bool showUnacceptedQuests = true;
    bool showMinimapLabels = true;
    bool hideCompletedMarkers = true;
    bool showInstruments = true;
    bool showBreadcrumbs = true;
    int hudPreset = 0;  // 0=Full, 1=Focused, 2=Minimal, 3=Hidden
    int minimapZoomStep = 0;  // 0=Cruising (zoomMeters), 1=Regional (520m), 2=Full-Map Tactical
    float nearbyRadiusMeters = 480.0f;
    float routeCorridorMeters = 280.0f;
    float warehouseAlertMeters = 240.0f;
    float gatewayAlertMeters = 260.0f;
    float overpackRadiusMeters = 26.0f;  // detects packed + loose/floating overpacked cargo near truck
    int routeSlotBudget = 4;  // 0 = unlimited; default 4 slots (truck bed + trailer or 4-slot bed)

    int hotkeyToggleMinimap = 0x77;   // VK_F8
    int hotkeyToggleStatus = 0x78;    // VK_F9
    int hotkeyToggleQuest = 0x79;     // VK_F10
    int hotkeyToggleNearby = 0x7A;    // VK_F11
    int hotkeyToggleBoard = 0x7B;     // VK_F12
    int hotkeyBoardPrevTab = 0xDB;    // '['
    int hotkeyBoardNextTab = 0xDD;    // ']'
    int hotkeyCyclePreset = 0x71;     // VK_F2
    int hotkeyCycleCorner = 0x2D;     // VK_INSERT
    int hotkeyCycleZoom = 0x30;       // '0' cycles 3 minimap zoom levels (180m -> 520m -> Full Map)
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
    uint32_t typeMask = 0;
    std::vector<std::string> types;
    std::vector<std::string> props;
    std::string task;
    std::string contract;
    std::string gatewayToMap;
    std::string gatewayToZone;
    std::vector<ZoneCargo> loads;
    std::vector<CraftRecipe> crafts;
};

inline uint32_t ComputeZoneTypeMask(const std::vector<std::string>& types) {
    uint32_t mask = 0;
    for (const std::string& t : types) {
        if (t == "pickup") mask |= kZoneBitPickup;
        else if (t == "pickup_manual") mask |= kZoneBitPickupManual;
        else if (t == "dropoff") mask |= kZoneBitDropoff;
        else if (t == "objective") mask |= kZoneBitObjective;
        else if (t == "objective_cargo") mask |= kZoneBitObjectiveCargo;
        else if (t == "garage") mask |= kZoneBitGarage;
        else if (t == "garage_exit") mask |= kZoneBitGarageExit;
        else if (t == "fuel") mask |= kZoneBitFuel;
        else if (t == "refuel") mask |= kZoneBitRefuel;
        else if (t == "trailer") mask |= kZoneBitTrailer;
        else if (t == "watchpoint") mask |= kZoneBitWatchpoint;
        else if (t == "upgrade") mask |= kZoneBitUpgrade;
        else if (t == "gateway") mask |= kZoneBitGateway;
        else if (t == "gateway_winch") mask |= kZoneBitGatewayWinch;
    }
    return mask;
}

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
    std::vector<StageDelivery> spawns;
    std::vector<StageTruck> trucks;
    std::vector<StageTruck> repairs;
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
    std::shared_ptr<const RoadNavGrid> roadGrid;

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
    std::string truckId;
    bool valid = false;
    std::string levelId;
    std::string error;
};

// Pure, unit-testable fuel burn & remaining range estimator.
// Smooths fuel efficiency (km/L) while moving and computes live range = fuelCur * km/L every
// tick so slow mud crawling updates remaining range smoothly as the tank drains, and refueling
// the same vehicle preserves learned km/L instead of blanking the range gauge.
struct FuelRangeEstimator {
    uintptr_t lastVeh = 0;
    float winStartFuel = 0.0f;
    float prevFuel = 0.0f;
    double winStartSec = 0.0;
    bool initialized = false;
    float smoothedLpm = 0.0f;
    float smoothedKmPerLitre = -1.0f;

    void Reset() {
        lastVeh = 0;
        winStartFuel = 0.0f;
        prevFuel = 0.0f;
        winStartSec = 0.0;
        initialized = false;
        smoothedLpm = 0.0f;
        smoothedKmPerLitre = -1.0f;
    }

    void Update(uintptr_t veh, float fuelCur, float fuelMax, float speedKmh, double nowSec,
                float& outLpm, float& outRangeKm) {
        outLpm = 0.0f;
        outRangeKm = -1.0f;
        if (!std::isfinite(fuelCur) || !std::isfinite(fuelMax) || fuelMax <= 0.0f ||
            !std::isfinite(speedKmh) || !std::isfinite(nowSec)) {
            return;
        }
        fuelCur = std::clamp(fuelCur, 0.0f, fuelMax);
        const double dtSec = initialized ? (nowSec - winStartSec) : 0.0;
        const bool vehicleSwitched = !initialized || (veh != lastVeh);
        const bool refueled = !vehicleSwitched && (fuelCur > prevFuel + 0.05f);
        const bool timeJump = !vehicleSwitched && (dtSec < 0.0 || dtSec > 15.0);

        if (vehicleSwitched) {
            lastVeh = veh;
            winStartFuel = fuelCur;
            prevFuel = fuelCur;
            winStartSec = nowSec;
            initialized = true;
            smoothedLpm = 0.0f;
            smoothedKmPerLitre = -1.0f;
        } else if (refueled || timeJump) {
            winStartFuel = fuelCur;
            prevFuel = fuelCur;
            winStartSec = nowSec;
            if (refueled) smoothedLpm = 0.0f;
        } else {
            prevFuel = fuelCur;
            if (dtSec >= 3.0) {
                const float burned = std::max(0.0f, winStartFuel - fuelCur);
                const float instLpm = static_cast<float>((burned / dtSec) * 60.0);
                smoothedLpm =
                    smoothedLpm <= 0.01f ? instLpm : (smoothedLpm * 0.65f + instLpm * 0.35f);
                winStartFuel = fuelCur;
                winStartSec = nowSec;
            }
        }

        outLpm = smoothedLpm;
        if (speedKmh > 3.5f && smoothedLpm > 0.08f) {
            const float instKmPerL = std::clamp(speedKmh / (smoothedLpm * 60.0f), 0.002f, 5.0f);
            smoothedKmPerLitre = (smoothedKmPerLitre < 0.0f)
                                     ? instKmPerL
                                     : (smoothedKmPerLitre * 0.80f + instKmPerL * 0.20f);
        }
        if (smoothedKmPerLitre > 0.0f) {
            outRangeKm = (fuelCur <= 0.01f)
                             ? 0.0f
                             : std::clamp(fuelCur * smoothedKmPerLitre, 0.0f, 999.0f);
        }
    }
};

// Returns the largest byte length <= maxBytes that ends cleanly on a valid UTF-8 codepoint boundary.
inline size_t Utf8SafePrefixBytes(std::string_view text, size_t maxBytes) {
    const size_t limit = std::min(maxBytes, text.size());
    size_t pos = 0;
    while (pos < limit) {
        const unsigned char c = static_cast<unsigned char>(text[pos]);
        size_t len = 1;
        if (c < 0x80) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        else break;
        if (pos + len > limit) break;
        bool ok = true;
        for (size_t k = 1; k < len; ++k) {
            if ((static_cast<unsigned char>(text[pos + k]) & 0xC0) != 0x80) {
                ok = false;
                break;
            }
        }
        if (!ok) break;
        pos += len;
    }
    return pos;
}

inline std::string ShortenUtf8(std::string_view value, size_t limit) {
    if (value.size() <= limit) return std::string(value);
    if (limit < 4) return std::string(value.substr(0, Utf8SafePrefixBytes(value, limit)));
    const size_t cut = Utf8SafePrefixBytes(value, limit - 3);
    std::string out(value.substr(0, cut));
    out += "...";
    return out;
}

// Bounded, infinite-loop-proof dash stepper for DX11 minimap polylines.
// Keeps `phase` normalized in [0, dashLen + gapLen), guards non-finite inputs, and breaks if
// floating-point ULP prevents cursor progress or `maxIters` is reached.
struct DashInterval {
    float start = 0.0f;
    float end = 0.0f;
};

inline void StepDashSegment(float segLen, float& phase, float dashLen, float gapLen,
                            std::vector<DashInterval>& out, int maxIters = 512) {
    out.clear();
    if (!std::isfinite(segLen) || segLen <= 0.0f || !std::isfinite(dashLen) ||
        !std::isfinite(gapLen) || dashLen <= 0.0f || gapLen < 0.0f) {
        return;
    }
    const float period = dashLen + gapLen;
    if (!std::isfinite(period) || period <= 0.0f) return;
    if (!std::isfinite(phase)) phase = 0.0f;
    phase = std::fmod(phase, period);
    if (phase < 0.0f) phase += period;
    if (phase >= period) phase = 0.0f;

    float cursor = 0.0f;
    for (int iter = 0; iter < maxIters && cursor < segLen; ++iter) {
        const float rem = segLen - cursor;
        float step = 0.0f;
        if (phase < dashLen) {
            step = std::min(rem, dashLen - phase);
            if (step > 0.0f) {
                out.push_back(DashInterval{cursor, cursor + step});
            }
        } else {
            step = std::min(rem, period - phase);
        }
        const float nextCursor = cursor + step;
        if (!(nextCursor > cursor)) break;  // no representable float progress left
        cursor = nextCursor;
        phase = std::fmod(phase + step, period);
        if (phase < 0.0f) phase += period;
        if (phase >= period) phase = 0.0f;
    }
}

// Debounces rapid in-game hotkey edits (e.g. zoom +/- taps) into a single atomic config flush.
struct ConfigAutoSaver {
    bool dirty = false;
    double lastDirtySec = 0.0;
    double debounceSec = 1.5;

    void MarkDirty(double nowSec) {
        dirty = true;
        lastDirtySec = nowSec;
    }
    void Clear() { dirty = false; }
    bool ShouldFlush(double nowSec, bool force = false) const {
        if (!dirty) return false;
        return force || (nowSec - lastDirtySec >= debounceSec) || (nowSec < lastDirtySec);
    }
    void MarkFlushed() { dirty = false; }
};

// Best-fit-decreasing rack assignment for the Rig Cargo Bay schematic so mixed truck+trailer loads
// (e.g. a 4-slot trailer cargo + two 1-slot bed cargos) always display every packed cargo item.
struct RackAssignment {
    std::vector<size_t> bedIndices;
    std::vector<size_t> trailerIndices;
};

inline RackAssignment AssignCargoSpansToRacks(const std::vector<int>& spanSlots, int bedSlots,
                                              int trailerSlots) {
    RackAssignment out;
    std::vector<size_t> order(spanSlots.size());
    for (size_t i = 0; i < spanSlots.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return spanSlots[a] > spanSlots[b];
    });
    int bedRem = std::max(0, bedSlots);
    int trlRem = std::max(0, trailerSlots);
    for (size_t idx : order) {
        const int sz = std::max(1, spanSlots[idx]);
        const bool fitsBed = (sz <= bedRem);
        const bool fitsTrl = (sz <= trlRem);
        if (fitsBed && fitsTrl) {
            if (bedRem <= trlRem) {
                out.bedIndices.push_back(idx);
                bedRem -= sz;
            } else {
                out.trailerIndices.push_back(idx);
                trlRem -= sz;
            }
        } else if (fitsBed) {
            out.bedIndices.push_back(idx);
            bedRem -= sz;
        } else if (fitsTrl) {
            out.trailerIndices.push_back(idx);
            trlRem -= sz;
        }
    }
    return out;
}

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

struct RepairNeed {
    std::string truckId;
    bool repaired = false;
    bool refueled = false;
};

struct ObjectiveState {
    std::string id;
    std::string map;
    std::set<std::string> activeMaps;
    bool finished = false;
    bool hasRepair = false;
    int stageIndex = -1;  // 0-based active stage index from save/memory (-1 = unknown)
    std::vector<std::string> zones;
    std::string progress;
    std::vector<CargoNeed> cargos;
    std::vector<TruckNeed> trucks;
    std::vector<VisitNeed> visits;
    std::vector<RepairNeed> repairs;
};

struct Waypoint {
    std::string map;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    int type = 0;
};

struct CarriedCargo {
    std::string cargoId;
    int packedCount = 0;   // snapped into truck/trailer bed slots
    int looseCount = 0;    // unpacked / overpacked / crane-held within overpackRadiusMeters of truck
    float minDistMeters = 0.0f;
    int total() const { return packedCount + looseCount; }
};

struct SlowSaveData {
    std::unordered_map<std::string, std::unordered_map<std::string, int>> cargoStock;
    std::unordered_map<std::string, std::set<std::string>> discoveredWatchpoints;
    std::unordered_map<std::string, std::set<std::string>> collectedUpgrades;
};

struct SaveState {
    bool valid = false;
    bool fromLiveMemory = false;
    bool cargoTelemetryValid = false;
    uint64_t revision = 0;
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
    std::unordered_map<std::string, CarriedCargo> carriedCargos;  // cargoId -> packed + overpacked near truck
    bool worldCargoPositionsValid = false;
    std::unordered_map<std::string, std::vector<Vec3>> worldCargoPositions;  // live unpacked world cargo positions
    int totalCarriedUnits = 0;
    int totalLooseUnits = 0;
    // Live packed-slot capacity. 0 = unknown; trailerAttached means the trailer adds slots
    // but its own capacity was not measured on this read.
    int truckCargoCapacity = 0;
    int trailerCargoCapacity = 0;
    bool trailerAttached = false;
    bool cargoCapacityValid = false;
    bool cargoTelemetryRead = false;  // slot views were read, even when empty/unresolved
    int packedSlotWidth = 0;          // summed slot width units of occupied HUD cargo slots
    std::string attachedTrailerName;  // GameSession[37] TrailerStatController[4]
    bool hasLiveTrailerPtr = false;   // GameSession[22] IngameMarkersProvider[14] != 0
    int liveCurrStageIdx = -1;        // GameSession[22] IngameMarkersProvider[19]
    std::string liveCurrObjId;        // GameSession[22] IngameMarkersProvider[20]
    std::unordered_map<std::string, Vec3> liveObjectivePositions;          // IngameMarkersProvider[18]
    std::unordered_map<std::string, std::string> liveObjectiveTruckLevels; // ObjectiveTruckResolver[4..5]
    std::unordered_map<std::string, std::string> livePhasedBuildings;      // ModelsPhaseBuildingManager[4]
    // Inline maps used by disk saves & unit test fixtures; live 10 Hz polls populate `slowData`
    // once per second to avoid deep-copying 500+ stock entries every 100 ms.
    std::unordered_map<std::string, std::unordered_map<std::string, int>> cargoStock;
    std::unordered_map<std::string, std::set<std::string>> discoveredWatchpoints;
    std::unordered_map<std::string, std::set<std::string>> collectedUpgrades;
    std::shared_ptr<const SlowSaveData> slowData;
    uint64_t slowDataHash = 0;
    bool slowDataHashValid = false;
    float gameTime = 0.0f;
    bool metricSystem = true;

    const std::unordered_map<std::string, std::unordered_map<std::string, int>>& CargoStock()
        const {
        return slowData ? slowData->cargoStock : cargoStock;
    }
    const std::unordered_map<std::string, std::set<std::string>>& DiscoveredWatchpoints() const {
        return slowData ? slowData->discoveredWatchpoints : discoveredWatchpoints;
    }
    const std::unordered_map<std::string, std::set<std::string>>& CollectedUpgrades() const {
        return slowData ? slowData->collectedUpgrades : collectedUpgrades;
    }

    static bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            unsigned char ca = static_cast<unsigned char>(a[i]);
            unsigned char cb = static_cast<unsigned char>(b[i]);
            if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + 32);
            if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + 32);
            if (ca != cb) return false;
        }
        return true;
    }

    static bool ContainsQuestIdIgnoreCase(const std::set<std::string>& set,
                                          const std::string& id) {
        if (id.empty() || set.empty()) return false;
        if (set.count(id) != 0) return true;
        bool hasLower = false;
        bool hasUpper = false;
        for (unsigned char c : id) {
            if (c >= 'a' && c <= 'z') hasLower = true;
            else if (c >= 'A' && c <= 'Z') hasUpper = true;
        }
        if (hasLower) {
            std::string up = id;
            for (char& ch : up) {
                if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 32);
            }
            if (set.count(up) != 0) return true;
        }
        if (hasUpper) {
            std::string lo = id;
            for (char& ch : lo) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
            }
            if (set.count(lo) != 0) return true;
        }
        return false;
    }

    bool HasFinishedQuest(const std::string& id) const {
        return ContainsQuestIdIgnoreCase(finished, id);
    }
    bool HasDiscoveredQuest(const std::string& id) const {
        return ContainsQuestIdIgnoreCase(discovered, id);
    }
    bool IsTrackedQuest(std::string_view id) const noexcept {
        return !id.empty() && !tracked.empty() && EqualsIgnoreCaseAscii(id, tracked);
    }

    int GetCarriedCount(const std::string& cargoId, int* packedOut = nullptr,
                        int* looseOut = nullptr) const {
        const auto it = carriedCargos.find(cargoId);
        if (it == carriedCargos.end()) {
            if (packedOut) *packedOut = 0;
            if (looseOut) *looseOut = 0;
            return 0;
        }
        if (packedOut) *packedOut = it->second.packedCount;
        if (looseOut) *looseOut = it->second.looseCount;
        return it->second.total();
    }
};

// Evaluates a SnowRunner ModelsPhaseBuildingManager state value ("0", "2", "built_phase_2",
// "broken", etc.) and returns true only when it positively indicates a constructed/cleared phase.
inline bool IsPhasedBuildingStateBuilt(std::string_view rawState) noexcept {
    while (!rawState.empty() &&
           (rawState.front() == ' ' || rawState.front() == '\t' || rawState.front() == '\r' ||
            rawState.front() == '\n')) {
        rawState.remove_prefix(1);
    }
    while (!rawState.empty() &&
           (rawState.back() == ' ' || rawState.back() == '\t' || rawState.back() == '\r' ||
            rawState.back() == '\n')) {
        rawState.remove_suffix(1);
    }
    if (rawState.empty()) return false;

    // Fast path: pure signed integer state (SnowRunner phase index: 0 = initial/unbuilt, >0 = built)
    {
        size_t pos = 0;
        bool neg = false;
        if (rawState[0] == '-' || rawState[0] == '+') {
            neg = (rawState[0] == '-');
            pos = 1;
        }
        if (pos < rawState.size()) {
            bool allDigits = true;
            long long val = 0;
            for (size_t i = pos; i < rawState.size(); ++i) {
                const char c = rawState[i];
                if (c < '0' || c > '9') {
                    allDigits = false;
                    break;
                }
                if (val < 1000000LL) val = val * 10LL + (c - '0');
            }
            if (allDigits) return !neg && val > 0;
        }
    }

    std::string lo(rawState.size(), '\0');
    for (size_t i = 0; i < rawState.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(rawState[i]);
        lo[i] = static_cast<char>((c >= 'A' && c <= 'Z') ? (c + 32) : c);
    }

    if (lo == "false" || lo == "none" || lo == "null" || lo == "default" || lo == "initial" ||
        lo == "init" || lo == "start" || lo == "empty" || lo == "inactive" || lo == "locked") {
        return false;
    }
    if (lo.find("unbuilt") != std::string::npos || lo.find("broken") != std::string::npos ||
        lo.find("damaged") != std::string::npos || lo.find("collapsed") != std::string::npos ||
        lo.find("destroyed") != std::string::npos || lo.find("blocked") != std::string::npos ||
        lo.find("ruined") != std::string::npos || lo.find("phase_0") != std::string::npos ||
        lo.find("stage_0") != std::string::npos || lo.find("state_0") != std::string::npos ||
        lo.find("step_0") != std::string::npos || lo.find("phase0") != std::string::npos ||
        lo.find("stage0") != std::string::npos || lo.find("state0") != std::string::npos ||
        lo.find("step0") != std::string::npos || lo.find("_initial") != std::string::npos ||
        lo.find("_default") != std::string::npos || lo.find("_start") != std::string::npos) {
        return false;
    }
    if (lo.size() >= 2 && lo.back() == '0' &&
        (lo[lo.size() - 2] == '_' || lo[lo.size() - 2] == '-')) {
        return false;
    }

    if (lo == "true" || lo == "done" || lo == "open" || lo == "opened" ||
        lo.find("built") != std::string::npos || lo.find("repaired") != std::string::npos ||
        lo.find("restored") != std::string::npos || lo.find("fixed") != std::string::npos ||
        lo.find("complete") != std::string::npos || lo.find("finished") != std::string::npos ||
        lo.find("final") != std::string::npos || lo.find("cleared") != std::string::npos ||
        lo.find("constructed") != std::string::npos) {
        return true;
    }

    // Trailing positive phase number after delimiter or phase/stage/state/step keyword
    size_t digitStart = lo.size();
    while (digitStart > 0 && lo[digitStart - 1] >= '0' && lo[digitStart - 1] <= '9') {
        --digitStart;
    }
    if (digitStart < lo.size()) {
        int tailVal = 0;
        for (size_t i = digitStart; i < lo.size(); ++i) {
            if (tailVal < 100000) tailVal = tailVal * 10 + (lo[i] - '0');
        }
        if (tailVal > 0 && digitStart > 0) {
            const std::string_view prefix(lo.data(), digitStart);
            if (prefix.back() == '_' || prefix.back() == '-' ||
                prefix.ends_with("phase") || prefix.ends_with("stage") ||
                prefix.ends_with("state") || prefix.ends_with("step")) {
                return true;
            }
        }
    }
    return false;
}

// Directional roll/pitch stability evaluation for the HUD tilt gauge.
// Predicts roll 0.40s ahead ONLY when angular velocity is worsening tilt (moving away
// from upright), avoiding false red flashes while counter-steering/winching back level,
// while catching fast side-slope tip-overs early and flagging steep nose/tail pitch hazards.
struct TiltStability {
    bool warn = false;
    bool danger = false;
    bool dynamicTipPredicted = false;
    bool pitchHazard = false;
    float predictedRollDeg = 0.0f;
};

inline TiltStability EvaluateTiltStability(float rollDeg, float rollRateDegPerSec,
                                           float pitchDeg) noexcept {
    TiltStability out;
    if (!std::isfinite(rollDeg)) rollDeg = 0.0f;
    if (!std::isfinite(rollRateDegPerSec)) rollRateDegPerSec = 0.0f;
    if (!std::isfinite(pitchDeg)) pitchDeg = 0.0f;
    constexpr float kLookaheadSec = 0.40f;
    const float absRoll = std::fabs(rollDeg);
    const float absPitch = std::fabs(pitchDeg);
    const float pred = rollDeg + rollRateDegPerSec * kLookaheadSec;
    out.predictedRollDeg = pred;
    const float absPred = std::fabs(pred);
    const bool worsening = (absPred > absRoll + 0.5f) &&
                           ((rollDeg * rollRateDegPerSec >= 0.0f) || absPred >= 25.0f);
    const bool staticRollDanger = absRoll >= 22.0f;
    const bool dynamicRollDanger =
        worsening && absPred >= 25.0f && std::fabs(rollRateDegPerSec) >= 12.0f;
    const bool pitchDanger = absPitch >= 30.0f;
    out.danger = staticRollDanger || dynamicRollDanger || pitchDanger;
    out.dynamicTipPredicted = dynamicRollDanger && !staticRollDanger;
    out.pitchHazard = pitchDanger || (!out.danger && absPitch >= 20.0f);
    if (!out.danger) {
        const bool staticRollWarn = absRoll >= 12.0f;
        const bool dynamicRollWarn =
            worsening && absPred >= 16.0f && std::fabs(rollRateDegPerSec) >= 10.0f;
        const bool pitchWarn = absPitch >= 20.0f;
        out.warn = staticRollWarn || dynamicRollWarn || pitchWarn;
    }
    return out;
}

// Directional peripheral tip-over halo intensities (0..1) computed from live roll, roll rate,
// and pitch. Fires strictly on the tipping side and suppresses red flashes while recovering
// upright, giving instant peripheral cockpit feedback without blocking the center trail.
struct TipEdgeHalo {
    float leftAlpha = 0.0f;
    float rightAlpha = 0.0f;
    float pitchAlpha = 0.0f;
    bool danger = false;
    bool dynamicTip = false;
};

inline TipEdgeHalo ComputeTipEdgeHalo(float rollDeg, float rollRateDegPerSec,
                                      float pitchDeg) noexcept {
    TipEdgeHalo h;
    if (!std::isfinite(rollDeg)) rollDeg = 0.0f;
    if (!std::isfinite(rollRateDegPerSec)) rollRateDegPerSec = 0.0f;
    if (!std::isfinite(pitchDeg)) pitchDeg = 0.0f;

    const TiltStability st = EvaluateTiltStability(rollDeg, rollRateDegPerSec, pitchDeg);
    h.danger = st.danger;
    h.dynamicTip = st.dynamicTipPredicted;

    const float absRoll = std::fabs(rollDeg);
    const float absPred = std::fabs(st.predictedRollDeg);
    float rollIntensity = 0.0f;
    if (st.dynamicTipPredicted) {
        rollIntensity = std::clamp(0.55f + (absPred - 25.0f) * 0.04f, 0.55f, 0.95f);
    } else if (absRoll >= 22.0f) {
        rollIntensity = std::clamp(0.55f + (absRoll - 22.0f) * 0.035f, 0.55f, 0.95f);
    } else if (st.warn && absRoll >= 15.0f) {
        rollIntensity = std::clamp(0.14f + (absRoll - 15.0f) * 0.045f, 0.14f, 0.45f);
    }
    if (rollIntensity > 0.0f) {
        const float dirSign =
            (std::fabs(rollDeg) >= 2.0f) ? rollDeg : st.predictedRollDeg;
        if (dirSign < 0.0f) h.leftAlpha = rollIntensity;
        else if (dirSign > 0.0f) h.rightAlpha = rollIntensity;
    }

    const float absPitch = std::fabs(pitchDeg);
    if (absPitch >= 24.0f) {
        h.pitchAlpha = std::clamp(0.22f + (absPitch - 24.0f) * 0.055f, 0.22f, 0.85f);
    }
    return h;
}

// Smooth hauling ETA estimator for the top-center Co-Driver Cue.
// Tracks a rolling EMA of effective driving speed while moving (>= 1.5 km/h) and freezes
// cleanly during mud pauses or winching so ETA never explodes to absurd durations.
struct RouteEtaEstimator {
    std::string levelId;
    float emaKmh = 18.0f;
    bool seeded = false;

    void Reset() {
        levelId.clear();
        emaKmh = 18.0f;
        seeded = false;
    }

    void Update(const std::string& curLevelId, float speedKmh, float dtSec) {
        if (curLevelId != levelId) {
            levelId = curLevelId;
            emaKmh = 18.0f;
            seeded = false;
        }
        if (!std::isfinite(speedKmh) || !std::isfinite(dtSec) || dtSec <= 0.0f) return;
        const float clampedSpd = std::clamp(speedKmh, 0.0f, 110.0f);
        if (clampedSpd < 1.5f) return;  // hold last rolling haul pace while stopped/winching
        const float effSpd = std::max(4.5f, clampedSpd);
        if (!seeded) {
            emaKmh = 0.5f * 18.0f + 0.5f * effSpd;
            seeded = true;
            return;
        }
        const float alpha = std::clamp(dtSec * 0.28f, 0.01f, 0.25f);
        emaKmh += (effSpd - emaKmh) * alpha;
    }

    float EstimateSeconds(float distMeters) const noexcept {
        if (!std::isfinite(distMeters) || distMeters < 15.0f) return 0.0f;
        const float mps = std::max(4.5f, emaKmh) * (1000.0f / 3600.0f);
        return std::clamp(distMeters / mps, 5.0f, 3600.0f);
    }

    static std::string FormatCompact(float seconds) {
        if (!std::isfinite(seconds) || seconds <= 0.0f) return {};
        if (seconds < 15.0f) return "<15s";
        const int total = static_cast<int>(std::lround(seconds));
        if (total < 60) {
            const int rounded = std::max(15, ((total + 2) / 5) * 5);
            return std::to_string(rounded) + "s";
        }
        const int mins = total / 60;
        const int secs = ((total % 60) / 10) * 10;
        if (mins >= 10 || secs == 0) return std::to_string(mins) + "m";
        return std::to_string(mins) + "m " + std::to_string(secs) + "s";
    }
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
    bool HasCargoSlotEntry(const std::string& cargoId) const;
    int CargoSlots(const std::string& cargoId) const;
    std::string QuestName(const std::string& questId, const std::string& fallbackName = {}) const;
    std::string ZoneName(const Zone& z) const;
    std::string ZoneIdName(const std::string& zoneId) const;
    std::string LevelName(const std::string& levelId) const;
};

enum class MilestoneKind {
    MissionComplete,
    CargoDelivered,
    WatchpointFound,
    UpgradeFound
};

struct MilestoneBanner {
    MilestoneKind kind = MilestoneKind::MissionComplete;
    std::string kicker;
    std::string headline;
    std::string subline;
    float durationSec = 4.4f;
    float elapsedSec = 0.0f;
};

struct SessionHaulStats {
    int missionsCompleted = 0;
    int cargoUnitsDelivered = 0;
    int watchpointsFound = 0;
    int upgradesFound = 0;
    float distanceDrivenMeters = 0.0f;
};

// Detects live save transitions (quest completion, cargo deliveries, watchpoints, upgrades)
// and queues cinematic celebration banners while maintaining live session haul stats.
// Silently primes on first valid frame and on save-slot switches to prevent stale banner spam.
struct MilestoneCelebrationTracker {
    bool primed = false;
    int lastSlot = -2;
    std::string lastLevelId;
    bool hasLastPos = false;
    Vec3 lastPos{};

    std::set<std::string> knownFinishedLower;
    std::unordered_map<std::string, int> knownCargoCur;  // lower(questId)|cargoId|zone -> cur
    std::set<std::string> knownWatchpointsLower;         // lower(map)|lower(zone)
    std::set<std::string> knownUpgradesLower;            // lower(map)|lower(zone)

    SessionHaulStats session;
    std::vector<MilestoneBanner> queue;

    void Reset() { *this = MilestoneCelebrationTracker{}; }

    const MilestoneBanner* ActiveBanner() const {
        return queue.empty() ? nullptr : &queue.front();
    }

    static std::string LowerKey(const std::string& s) {
        std::string out = s;
        for (char& ch : out) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return out;
    }

    void PushBanner(MilestoneBanner b) {
        if (queue.size() >= 6) return;
        queue.push_back(std::move(b));
    }

    void SnapshotBaseline(const SaveState& save) {
        knownFinishedLower.clear();
        for (const std::string& qid : save.finished) {
            if (!qid.empty()) knownFinishedLower.insert(LowerKey(qid));
        }
        knownCargoCur.clear();
        for (const ObjectiveState& o : save.active) {
            if (o.id.empty()) continue;
            const std::string qLow = LowerKey(o.id);
            for (const CargoNeed& cn : o.cargos) {
                if (cn.cargo.empty()) continue;
                const std::string key = qLow + "|" + cn.cargo + "|" + cn.zone + "|" +
                                        std::to_string(cn.actionId);
                knownCargoCur[key] = std::max(0, cn.cur);
            }
        }
        knownWatchpointsLower.clear();
        for (const auto& [mid, zset] : save.discoveredWatchpoints) {
            const std::string mLow = LowerKey(mid);
            for (const std::string& zn : zset) {
                if (!zn.empty()) knownWatchpointsLower.insert(mLow + "|" + LowerKey(zn));
            }
        }
        knownUpgradesLower.clear();
        for (const auto& [mid, zset] : save.collectedUpgrades) {
            const std::string mLow = LowerKey(mid);
            for (const std::string& zn : zset) {
                if (!zn.empty()) knownUpgradesLower.insert(mLow + "|" + LowerKey(zn));
            }
        }
    }

    void Update(const SaveState& save, const LevelInfo* level, const GameState& gs,
                const StringTable& strings, float dtSec, int wpDone = 0, int wpTotal = 0,
                int upgDone = 0, int upgTotal = 0) {
        const float dt = std::clamp(std::isfinite(dtSec) ? dtSec : 0.0f, 0.0f, 0.25f);
        if (!queue.empty()) {
            queue.front().elapsedSec += dt;
            if (queue.front().elapsedSec >= queue.front().durationSec) {
                queue.erase(queue.begin());
            }
        }

        const std::string curLvl = (level && level->loaded) ? level->id : std::string{};
        if (gs.valid && !curLvl.empty()) {
            if (curLvl != lastLevelId) {
                lastLevelId = curLvl;
                hasLastPos = true;
                lastPos = gs.position;
            } else if (hasLastPos) {
                const float dx = gs.position.x - lastPos.x;
                const float dz = gs.position.z - lastPos.z;
                const float step = std::sqrt(dx * dx + dz * dz);
                if (step > 0.05f && step < 40.0f) {
                    session.distanceDrivenMeters += step;
                }
                lastPos = gs.position;
            } else {
                hasLastPos = true;
                lastPos = gs.position;
            }
        } else {
            hasLastPos = false;
        }

        if (!save.valid) return;
        if (!primed || save.slotIndex != lastSlot) {
            primed = true;
            lastSlot = save.slotIndex;
            SnapshotBaseline(save);
            return;
        }

        // 1. Newly completed missions / contracts
        for (const std::string& qid : save.finished) {
            if (qid.empty()) continue;
            const std::string qLow = LowerKey(qid);
            if (!knownFinishedLower.insert(qLow).second) continue;
            ++session.missionsCompleted;
            const Quest* q = (level && level->loaded) ? level->FindQuest(qid) : nullptr;
            MilestoneBanner b;
            b.kind = MilestoneKind::MissionComplete;
            b.kicker = (q && q->kind == "contract") ? "CONTRACT COMPLETE" : "MISSION COMPLETE";
            b.headline = strings.QuestName(qid, q ? q->name : std::string{});
            if (q && (q->money > 0 || q->exp > 0)) {
                if (q->money > 0) b.subline += "$" + std::to_string(q->money);
                if (q->money > 0 && q->exp > 0) b.subline += "  ·  ";
                if (q->exp > 0) b.subline += "+" + std::to_string(q->exp) + " XP";
            } else {
                b.subline = "Objective cleared";
            }
            b.durationSec = 4.8f;
            PushBanner(std::move(b));
        }

        // 2. Newly delivered cargo units
        std::unordered_map<std::string, int> deliveredDeltaByCargo;
        for (const ObjectiveState& o : save.active) {
            if (o.id.empty()) continue;
            const std::string qLow = LowerKey(o.id);
            for (const CargoNeed& cn : o.cargos) {
                if (cn.cargo.empty()) continue;
                const std::string key = qLow + "|" + cn.cargo + "|" + cn.zone + "|" +
                                        std::to_string(cn.actionId);
                const int curVal = std::max(0, cn.cur);
                auto it = knownCargoCur.find(key);
                if (it != knownCargoCur.end()) {
                    if (curVal > it->second) {
                        deliveredDeltaByCargo[cn.cargo] += (curVal - it->second);
                    }
                    it->second = curVal;
                } else {
                    knownCargoCur[key] = curVal;
                    if (curVal > 0) deliveredDeltaByCargo[cn.cargo] += curVal;
                }
            }
        }
        if (!deliveredDeltaByCargo.empty()) {
            int totalDelta = 0;
            std::string desc;
            for (const auto& [cid, cnt] : deliveredDeltaByCargo) {
                totalDelta += cnt;
                if (!desc.empty()) desc += " + ";
                desc += "+" + std::to_string(cnt) + " " + strings.CargoName(cid);
            }
            session.cargoUnitsDelivered += totalDelta;
            MilestoneBanner b;
            b.kind = MilestoneKind::CargoDelivered;
            b.kicker = "CARGO DELIVERED";
            b.headline = desc;
            b.subline = "Session total: " + std::to_string(session.cargoUnitsDelivered) +
                        " units hauled";
            b.durationSec = 3.6f;
            PushBanner(std::move(b));
        }

        // 3. Newly discovered watchpoints
        int newWps = 0;
        for (const auto& [mid, zset] : save.discoveredWatchpoints) {
            const std::string mLow = LowerKey(mid);
            for (const std::string& zn : zset) {
                if (!zn.empty() && knownWatchpointsLower.insert(mLow + "|" + LowerKey(zn)).second) {
                    ++newWps;
                }
            }
        }
        if (newWps > 0) {
            session.watchpointsFound += newWps;
            MilestoneBanner b;
            b.kind = MilestoneKind::WatchpointFound;
            b.kicker = "WATCHPOINT DISCOVERED";
            b.headline = (level && level->loaded) ? strings.LevelName(level->id) : "Sector Mapped";
            b.subline = (wpTotal > 0)
                            ? (std::to_string(wpDone) + " / " + std::to_string(wpTotal) +
                               " watchpoints")
                            : "Fog cleared";
            b.durationSec = 4.0f;
            PushBanner(std::move(b));
        }

        // 4. Newly collected upgrades
        int newUpgs = 0;
        std::string lastUpgZone;
        for (const auto& [mid, zset] : save.collectedUpgrades) {
            const std::string mLow = LowerKey(mid);
            for (const std::string& zn : zset) {
                if (!zn.empty() && knownUpgradesLower.insert(mLow + "|" + LowerKey(zn)).second) {
                    ++newUpgs;
                    lastUpgZone = zn;
                }
            }
        }
        if (newUpgs > 0) {
            session.upgradesFound += newUpgs;
            MilestoneBanner b;
            b.kind = MilestoneKind::UpgradeFound;
            b.kicker = "UPGRADE UNLOCKED";
            b.headline =
                lastUpgZone.empty() ? "Vehicle Upgrade Found" : strings.ZoneIdName(lastUpgZone);
            b.subline = (upgTotal > 0)
                            ? (std::to_string(upgDone) + " / " + std::to_string(upgTotal) +
                               " map upgrades")
                            : "Installed in garage";
            b.durationSec = 4.2f;
            PushBanner(std::move(b));
        }
    }
};

// Pure, unit-testable Speed- and Yard-Arrival-Adaptive Minimap Zoom controller.
// Active only in Cruising mode (zoomStep == 0). Smoothly widens zoom on fast roads so upcoming
// forks appear earlier, tightens zoom when creeping into yards/mud/arrivals, and immediately
// yields whenever the player taps manual zoom +/- keys (resuming on map switch or zoom cycle).
struct AdaptiveMinimapZoom {
    std::string levelId;
    int lastZoomStep = 0;
    float lastBaseZoom = 0.0f;
    float smoothSpeedKmh = 0.0f;
    float currentZoom = 180.0f;
    bool initialized = false;
    bool manualOverride = false;

    void Reset() {
        levelId.clear();
        lastZoomStep = 0;
        lastBaseZoom = 0.0f;
        smoothSpeedKmh = 0.0f;
        currentZoom = 180.0f;
        initialized = false;
        manualOverride = false;
    }

    float Update(const std::string& curLevelId, int zoomStep, float baseZoomMeters, float speedKmh,
                 float activeStopDistMeters, float dtSec) {
        const float safeBase =
            (std::isfinite(baseZoomMeters) && baseZoomMeters >= 40.0f) ? baseZoomMeters : 180.0f;
        const float safeSpeed =
            (std::isfinite(speedKmh) && speedKmh > 0.0f) ? std::min(speedKmh, 120.0f) : 0.0f;
        const float safeDt =
            (std::isfinite(dtSec) && dtSec > 0.0f) ? std::min(dtSec, 0.25f) : 0.0f;

        const bool levelChanged = !initialized || (curLevelId != levelId);
        const bool stepChanged = initialized && (zoomStep != lastZoomStep);

        if (levelChanged) {
            levelId = curLevelId;
            lastZoomStep = zoomStep;
            lastBaseZoom = safeBase;
            smoothSpeedKmh = safeSpeed;
            currentZoom = safeBase;
            initialized = true;
            manualOverride = false;
        } else if (stepChanged) {
            // Cycling zoom mode (e.g. Regional -> Full -> back to Cruising) restores adaptive zoom
            lastZoomStep = zoomStep;
            lastBaseZoom = safeBase;
            if (zoomStep == 0) {
                manualOverride = false;
                currentZoom = safeBase;
            }
        } else if (std::fabs(safeBase - lastBaseZoom) > 0.5f) {
            // Player tapped manual zoom +/- hotkey: yield immediately and stay out of their way
            lastBaseZoom = safeBase;
            manualOverride = true;
            currentZoom = safeBase;
        }

        if (zoomStep != 0 || manualOverride) {
            currentZoom = safeBase;
            return safeBase;
        }

        // Smooth speed with ~1.4s time constant so wheelspin or mud bumps never cause zoom pumping
        if (safeDt > 0.0f) {
            const float sAlpha = 1.0f - std::exp(-safeDt / 1.4f);
            smoothSpeedKmh += (safeSpeed - smoothSpeedKmh) * sAlpha;
        } else {
            smoothSpeedKmh = safeSpeed;
        }

        const float minZoom = std::clamp(safeBase * 0.72f, 95.0f, safeBase);
        const float crawlZoom = std::clamp(safeBase * 0.78f, 105.0f, safeBase);
        const float maxZoom = std::clamp(safeBase * 1.55f, safeBase, 340.0f);

        // Speed curve: <=10 km/h -> crawlZoom, 10..20 km/h -> crawlZoom..safeBase,
        // 20..44 km/h -> safeBase..maxZoom.
        float targetZoom = safeBase;
        if (smoothSpeedKmh <= 10.0f) {
            targetZoom = crawlZoom;
        } else if (smoothSpeedKmh <= 20.0f) {
            const float t = (smoothSpeedKmh - 10.0f) / 10.0f;
            targetZoom = crawlZoom + (safeBase - crawlZoom) * t;
        } else {
            const float t = std::clamp((smoothSpeedKmh - 20.0f) / 24.0f, 0.0f, 1.0f);
            targetZoom = safeBase + (maxZoom - safeBase) * t;
        }

        // Pull into tight yard detail when approaching an active stop (<=75m) at slow speed
        if (std::isfinite(activeStopDistMeters) && activeStopDistMeters >= 0.0f &&
            activeStopDistMeters <= 75.0f && smoothSpeedKmh < 18.0f) {
            const float proxT = std::clamp(1.0f - activeStopDistMeters / 75.0f, 0.0f, 1.0f);
            const float yardTarget = safeBase + (minZoom - safeBase) * proxT;
            targetZoom = std::min(targetZoom, yardTarget);
        }

        if (safeDt <= 0.0f) {
            currentZoom = targetZoom;
        } else {
            // Asymmetric damping: responsive when speeding up (1.1s), calmer when slowing (1.7s)
            const float tau = (targetZoom > currentZoom) ? 1.1f : 1.7f;
            const float zAlpha = 1.0f - std::exp(-safeDt / tau);
            currentZoom += (targetZoom - currentZoom) * zAlpha;
        }
        currentZoom = std::clamp(currentZoom, minZoom, maxZoom);
        return currentZoom;
    }
};

// Pure, unit-testable fast-attack / smooth-release temporal filter for directional tip-over halos.
// Responds nearly instantaneously when tipping (tau=0.09s) while fading out smoothly (tau=0.34s)
// so brief rock/root bumps never strobe or flash harshly on the screen edges.
struct TipEdgeHaloSmoother {
    std::string levelId;
    float leftAlpha = 0.0f;
    float rightAlpha = 0.0f;
    float pitchAlpha = 0.0f;
    bool dangerHold = false;
    bool initialized = false;

    void Reset() {
        levelId.clear();
        leftAlpha = 0.0f;
        rightAlpha = 0.0f;
        pitchAlpha = 0.0f;
        dangerHold = false;
        initialized = false;
    }

    TipEdgeHalo Update(const std::string& curLevelId, const TipEdgeHalo& raw, float dtSec) {
        const float safeDt =
            (std::isfinite(dtSec) && dtSec > 0.0f) ? std::min(dtSec, 0.25f) : 0.0f;
        if (!initialized || curLevelId != levelId) {
            levelId = curLevelId;
            leftAlpha = raw.leftAlpha;
            rightAlpha = raw.rightAlpha;
            pitchAlpha = raw.pitchAlpha;
            dangerHold = raw.danger;
            initialized = true;
        } else if (safeDt <= 0.0f) {
            leftAlpha = raw.leftAlpha;
            rightAlpha = raw.rightAlpha;
            pitchAlpha = raw.pitchAlpha;
            dangerHold = raw.danger;
        } else {
            auto smoothChannel = [&](float& cur, float target) {
                const float tau = (target > cur) ? 0.09f : 0.34f;
                const float alpha = 1.0f - std::exp(-safeDt / tau);
                cur += (target - cur) * alpha;
                if (cur < 0.008f && target < 0.008f) cur = 0.0f;
            };
            smoothChannel(leftAlpha, raw.leftAlpha);
            smoothChannel(rightAlpha, raw.rightAlpha);
            smoothChannel(pitchAlpha, raw.pitchAlpha);
            if (raw.danger) {
                dangerHold = true;
            } else if (std::max({leftAlpha, rightAlpha, pitchAlpha}) < 0.12f) {
                dangerHold = false;
            }
        }
        TipEdgeHalo out;
        out.leftAlpha = std::clamp(leftAlpha, 0.0f, 1.0f);
        out.rightAlpha = std::clamp(rightAlpha, 0.0f, 1.0f);
        out.pitchAlpha = std::clamp(pitchAlpha, 0.0f, 1.0f);
        out.danger = dangerHold && (out.leftAlpha > 0.01f || out.rightAlpha > 0.01f ||
                                    out.pitchAlpha > 0.01f);
        return out;
    }
};

// Frame-rate-independent exponential smoothing factor (identical response at 30, 60, 144, 240 FPS).
inline float ExpSmoothAlpha(float dtSec, float rateHz) noexcept {
    if (!std::isfinite(dtSec) || dtSec <= 0.0f || !std::isfinite(rateHz) || rateHz <= 0.0f) {
        return 1.0f;
    }
    const float clampedDt = std::min(dtSec, 0.25f);
    return std::clamp(1.0f - std::exp(-clampedDt * rateHz), 0.0f, 1.0f);
}

struct LabelRect2D {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    bool Overlaps(const LabelRect2D& o) const noexcept {
        return x0 < o.x1 && x1 > o.x0 && y0 < o.y1 && y1 > o.y0;
    }
};

struct CircularLabelPlacement {
    bool ok = false;
    float x = 0.0f;
    float y = 0.0f;
};

// Smart circular minimap micro-label placement: tries above the anchor, then flips below the
// anchor (so upcoming stops straight ahead near the top rim never vanish), and finally tries a
// bounded inward chord nudge while strictly honoring the circular rim and collision boxes.
inline CircularLabelPlacement PlaceCircularLabelRect(float anchorX, float anchorY, float bw,
                                                     float bh, float centerX, float centerY,
                                                     float rLim,
                                                     const std::vector<LabelRect2D>& placed) {
    if (rLim <= 8.0f || bw <= 0.0f || bh <= 0.0f) return {};
    const float aboveY = anchorY - 12.0f - bh;
    const float belowY = anchorY + 12.0f;
    const float inwardY = (anchorY < centerY)
                              ? std::min(centerY - rLim + 2.0f, anchorY + 24.0f)
                              : std::max(centerY + rLim - bh - 2.0f, anchorY - 24.0f - bh);
    const float candYs[3] = {aboveY, belowY, inwardY};
    for (int ci = 0; ci < 3; ++ci) {
        const float cy = candYs[ci];
        if (ci == 2 && std::fabs((cy + bh * 0.5f) - anchorY) > 40.0f + bh) continue;
        const float dyTop = cy - centerY;
        const float dyBot = cy + bh - centerY;
        const float maxDy = std::max(std::fabs(dyTop), std::fabs(dyBot));
        if (maxDy >= rLim) continue;
        const float maxDx = std::sqrt(rLim * rLim - maxDy * maxDy);
        if (bw > maxDx * 2.0f) continue;
        const float cx = std::clamp(anchorX - bw * 0.5f, centerX - maxDx, centerX + maxDx - bw);
        const LabelRect2D padded{cx - 2.0f, cy - 2.0f, cx + bw + 2.0f, cy + bh + 2.0f};
        bool clash = false;
        for (const LabelRect2D& pr : placed) {
            if (padded.Overlaps(pr)) {
                clash = true;
                break;
            }
        }
        if (!clash) return CircularLabelPlacement{true, cx, cy};
    }
    return {};
}
