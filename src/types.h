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

// All decoded marker positions identical across multiple distinct markers is the signature of a
// failed Vector3d decode (observed live: every marker on 4 maps decoded to (0,0,39.9)). Treat such
// a set as unresolved rather than poisoning live vehicle positions.
inline bool AreMarkerPositionsDegenerate(const std::vector<Vec3>& positions) {
    if (positions.size() < 2) return false;
    const Vec3& p0 = positions[0];
    for (size_t i = 1; i < positions.size(); ++i) {
        if (std::fabs(positions[i].x - p0.x) > 0.01f ||
            std::fabs(positions[i].y - p0.y) > 0.01f ||
            std::fabs(positions[i].z - p0.z) > 0.01f) {
            return false;
        }
    }
    return true;
}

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
    int boardTab = 0;  // F12 board: 0=Manifest, 1=Mission Progression, 2=World Vehicles, 3=Legend & Keys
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
    bool routeSlotBudgetManual = false;  // true = use routeSlotBudget; false = auto live rig capacity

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

    // HUD v3 scaling, accessibility, context-awareness & keyboard/gamepad ergonomics
    float hudScale = 1.0f;                 // user multiplier on top of resolution scale (0.70..1.75)
    float hudMaxAspect = 2.39f;            // ultrawide safe-zone max aspect (0 = full monitor width)
    int colorTheme = 0;                    // 0=Industrial Default, 1=Colorblind-Safe, 2=High-Contrast Snow
    bool autoHideInMenus = true;           // auto-hide driving HUD in map/pause/garage/photo mode
    int drawerTriggerMode = 0;             // 0=Handbrake/Smart Dwell, 1=Legacy Speed<3km/h, 2=Manual Peek
    float bridgeFirstDetourMeters = 400.0f;  // min detour saved to surface Bridge-First advisor
    bool showRouteHazards = true;          // show terrain hazard summary/markers along active route
    bool gamepadChordsEnabled = true;      // optional XInput LB+D-Pad/Back/Start HUD chords
    int hotkeyDrawerPeek = 0x24;           // VK_HOME: manual peek/toggle Stopped Dispatch Drawer
    int hotkeyToggleSettings = 0x70;       // VK_F1: open Dispatch Board directly to Settings tab
    int hotkeyBundleBridge = 'B';          // Alt+B: bundle suggested Repair-Bridge-First quest
    int routeMode = 0;                     // 0=Mission Completion, 1=Bulk Hauling (cargo-only fill & multi-drop)
    int haulScope = 0;                     // 0=Open+Future Stages, 1=Open Only, 2=Include Locked Pre-stage
    int hotkeyCycleRouteMode = 'K';        // Alt+K: toggle Mission Completion vs Bulk Hauling mode
};

enum class RouteMode : int {
    Mission = 0,  // Complete missions/tasks along the road (pickups, dropoffs, bridges, recoveries, visits)
    Hauling = 1,  // Bulk hauling: maximize cargo loaded at one optimal hub & drop off across current + future needs
};

inline RouteMode SanitizeRouteMode(int raw) noexcept {
    return (raw == static_cast<int>(RouteMode::Hauling)) ? RouteMode::Hauling : RouteMode::Mission;
}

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

    // Live game UI / menu state (for auto-hiding HUD over map/pause/garage/photo/loading screens)
    bool uiStateKnown = false;
    bool inMapScreen = false;      // combine::MINIMAP_NAVIGATION != nullptr
    bool inMenuOrGarage = false;   // HudStateManagerMr currentState != HudStateIngame or !isEnabled
    bool inPhotoMode = false;      // ConnectFsmStatePhotoMode active
    bool inLoadingScreen = false;  // map transition / MrLevelLoadManager.isInProcess / !levelInitReady
    bool hudVisibleInGame = true;  // HudStateIngame[5] isEnabled
    std::string activeHudStateName;

    // Live truck driving & integrity telemetry (TruckState / TruckInputState / TruckInfoPanelViewData)
    bool truckStateKnown = false;
    bool handbrakeEngaged = false;  // TruckState[7] wasHandbrake
    bool engineIgnited = true;      // TruckState[54] isEngineIgnited
    bool awdEngaged = false;        // TruckState[9] wasAllWheelDrive
    bool diffLockEngaged = false;   // TruckState[8] wasDifferentialLocked
    bool isSubmerged = false;       // TruckState[0] isSubmerged
    bool isSteaming = false;        // TruckState[23] isSteaming
    bool isCraneMode = false;       // TruckInputState[5] isCraneMode
    float truckIntegrity = -1.0f;   // 0..1 normalized health (<0 = unknown)
    bool patchFallbackActive = false;  // true when RTTI/AOB fallback resolved pointers after exe update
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
    int looseCount = 0;    // rig-envelope loose/overpacked or crane-held cargo only
    float minDistMeters = 0.0f;
    bool rigEnvelope = false;  // true when loose cargo qualified via truck+trailer rig envelope
    int total() const { return packedCount + looseCount; }
};

// Proximity envelope for loose cargo that is actually riding on the rig. World cargo outside
// this envelope stays a world pickup spot; it must never be counted as onboard cargo (yard
// stock, log piles and roadside crates are routinely inside the wider scan radius).
inline constexpr float kOnboardLooseMaxHorizMeters = 6.5f;
inline constexpr float kOnboardLooseMaxVertMeters = 4.0f;

// Rig-aware loose-cargo envelope. Without a trailer this is the tight bed sphere; with an
// attached trailer it also covers the trailer bed behind the tractor (semi-trailers run long).
inline bool IsPointInRigLooseEnvelope(const Vec3& cargoPos, const Vec3& truckPos,
                                      const Vec3& forward, bool trailerAttached) {
    const float dx = cargoPos.x - truckPos.x;
    const float dz = cargoPos.z - truckPos.z;
    const float dy = std::fabs(cargoPos.y - truckPos.y);
    const float fwdLen = std::hypot(forward.x, forward.z);
    if (!trailerAttached || fwdLen < 1e-3f) {
        return std::hypot(dx, dz) <= kOnboardLooseMaxHorizMeters &&
               dy <= kOnboardLooseMaxVertMeters;
    }
    const float fx = forward.x / fwdLen;
    const float fz = forward.z / fwdLen;
    const float fwdDot = dx * fx + dz * fz;
    const float rightDot = dx * (-fz) + dz * fx;
    if (fwdDot >= -4.5f && fwdDot <= 3.5f && std::fabs(rightDot) <= 3.0f &&
        dy <= kOnboardLooseMaxVertMeters) {
        return true;
    }
    // Trailer bed behind the tractor: bounded to a realistic trailer length/width/height so
    // roadside log piles sitting behind a hitched trailer are not counted as onboard cargo.
    if (fwdDot >= -16.0f && fwdDot <= -1.0f && std::fabs(rightDot) <= 3.2f && dy <= 3.6f) {
        return true;
    }
    return false;
}

// Medium/short/long logs are physically individual trunks in level cargo; 3 logs = 1 deliverable
// cargo unit. `rawRigTrunks` may include the physical logs backing HUD packed slots, so subtract
// packed loads to avoid double-counting strapped or packed logs on the rig/trailer.
inline int ComputeLooseLogLoadsOnRig(int rawRigTrunks, int packedLoads) {
    if (rawRigTrunks <= 0) return 0;
    return std::max(0, rawRigTrunks / 3 - std::max(0, packedLoads));
}

inline CarriedCargo SanitizeOnboardCarriedCargo(const CarriedCargo& cc) {
    CarriedCargo out = cc;
    if (out.looseCount > 0 && !out.rigEnvelope &&
        out.minDistMeters > kOnboardLooseMaxHorizMeters) {
        out.looseCount = 0;
    }
    return out;
}

// Confirms HUD cargo-slot views are genuinely empty across consecutive stable readings before
// clearing inferred packed counts. Truck/trailer slot-pool rebuilds briefly show all
// placeholders for one tick (observed live), which must not wipe authoritative cargo state.
struct HudSlotTopologyKey {
    uintptr_t view = 0;
    size_t truckSlotCount = 0;
    size_t takenSlotCount = 0;
    bool trailerAttached = false;
    int truckCapSlots = 0;
    int trailerCapSlots = 0;
    bool operator==(const HudSlotTopologyKey&) const = default;
};

struct HudEmptyReadDebouncer {
    HudSlotTopologyKey lastTopo{};
    bool hasLast = false;
    int consecutiveEmpty = 0;

    bool Observe(const HudSlotTopologyKey& topo, size_t occupiedSlots) {
        if (occupiedSlots > 0) {
            consecutiveEmpty = 0;
            return false;
        }
        if (hasLast && topo == lastTopo) {
            ++consecutiveEmpty;
        } else {
            lastTopo = topo;
            hasLast = true;
            consecutiveEmpty = 1;
        }
        return consecutiveEmpty >= 2;
    }

    void Reset() { *this = HudEmptyReadDebouncer{}; }
};

// Evidence for cargo physically left at a map location (staged) for a future/locked job.
// Observed entries are treated as uncertain until the user confirms the match; loose pallets
// are not considered recoverable unless a feasible unload/reload method was established.
struct StagedCargoEvidence {
    std::string mapId;
    std::string locationId;  // zone id (or synthetic spot id) where cargo was staged
    std::string cargoId;
    std::string lotId;       // stable lot identity; empty derives map|location|cargo
    int quantity = 0;
    float x = 0.0f;
    float z = 0.0f;
    bool observed = true;
    bool userConfirmed = false;
    bool recoverable = false;
    bool reachable = false;
    bool unloadReloadFeasible = false;
    bool cleared = false;
    uint64_t evidenceRevision = 0;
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
    bool snapshotCoherent = true;  // False if level/tracked changed mid-ReadLiveSave traversal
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
    std::vector<StagedCargoEvidence> stagedCargoEvidence;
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

// --- Improvement #1: Road Surface Classification & Surface-Aware Route Profile ---

enum class RoadSurfaceKind : uint8_t {
    Tarmac = 0,      // Paved asphalt road or built bridge deck (cost <= 1.28)
    Dirt = 1,        // Gravel / compacted dirt track (1.28 < cost <= 3.2)
    MudOffroad = 2,  // Deep mud, snow bog, or unimproved off-road (cost > 3.2)
};

// Maps a binary .rnav terrain cost multiplier to a semantic road surface tier.
// Built bridge decks (1.2) and paved highways (1.0) classify as Tarmac; dirt roads (~1.4-2.5)
// classify as Dirt; off-road/mud (>=10.0) and impassable/water fallbacks classify as MudOffroad.
inline RoadSurfaceKind ClassifyRoadSurfaceCost(float cost) noexcept {
    if (!std::isfinite(cost) || cost <= 0.0f) return RoadSurfaceKind::MudOffroad;
    if (cost <= 1.28f) return RoadSurfaceKind::Tarmac;
    if (cost <= 3.2f) return RoadSurfaceKind::Dirt;
    return RoadSurfaceKind::MudOffroad;
}

struct RouteSurfaceProfile {
    float totalMeters = 0.0f;
    float tarmacMeters = 0.0f;
    float dirtMeters = 0.0f;
    float mudMeters = 0.0f;
    float nearestMudAheadMeters = -1.0f;  // -1 when no mud/offroad stretch lies ahead
    float nearestMudX = 0.0f;
    float nearestMudZ = 0.0f;
    bool hasNearestMud = false;

    float MudFraction() const noexcept {
        return totalMeters > 1.0f ? std::clamp(mudMeters / totalMeters, 0.0f, 1.0f) : 0.0f;
    }
    float DirtFraction() const noexcept {
        return totalMeters > 1.0f ? std::clamp(dirtMeters / totalMeters, 0.0f, 1.0f) : 0.0f;
    }
    float TarmacFraction() const noexcept {
        return totalMeters > 1.0f ? std::clamp(tarmacMeters / totalMeters, 0.0f, 1.0f) : 0.0f;
    }
};


