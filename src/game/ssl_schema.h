// SPDX-License-Identifier: MIT
// Pure C++20 dynamic SSL class-info schema parser, session field-index cache,
// and HUD auto-hide decision helper (platform-independent, strictly read-only).
#pragma once

#include "types.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Generic read-only byte-reader callback. Returns true iff all `len` bytes at `addr`
// were safely copied into `dst`. On Windows this wraps ReadProcessMemory; on Linux tests
// it reads from a synthetic virtual memory map.
using MemoryReadFn = std::function<bool(uintptr_t addr, void* dst, size_t len)>;

inline bool IsValidUserAddr(uintptr_t p) noexcept {
    return p >= 0x100000ULL && p <= 0x7FFFFFFFFFFFULL;
}

inline bool IsValidUserPtr(uintptr_t p, uintptr_t align = 8) noexcept {
    return IsValidUserAddr(p) && (align <= 1 || (p & (align - 1)) == 0);
}

// Verified sslCLASS_INFO / MemberDesc / PropDesc layout (docs/MEMORY_MAPPINGS.md §2.5, §12.1).
namespace SslClassLayout {
constexpr size_t kRefCountOff = 0x00;       // int32_t
constexpr size_t kFlagsOff = 0x10;          // uint32_t (0x0006 script, 0x1006 native)
constexpr size_t kNamePoolOff = 0x18;       // uint32_t offset into g_sslStringPool
constexpr size_t kModulePoolOff = 0x1C;     // uint32_t offset into g_sslStringPool
constexpr size_t kVmPtrOff = 0x38;          // sslVM*
constexpr size_t kMembersPtrOff = 0x58;     // MemberDesc*
constexpr size_t kMemberCountOff = 0x60;    // int32_t
constexpr size_t kMemberCapOff = 0x64;      // int32_t
constexpr size_t kFieldTablePtrOff = 0x88;  // uint32_t* (indices into members[])
constexpr size_t kNumFieldsOff = 0x90;      // int32_t
constexpr size_t kFieldCapOff = 0x94;       // int32_t
constexpr size_t kNativeSizeFnOff = 0x160;  // void* (0 for pure script classes)
constexpr size_t kMinClassInfoBytes = 0x168;

// MemberDesc (0x20 bytes each)
constexpr size_t kMemberDescSize = 0x20;
constexpr size_t kMemberNamePoolOff = 0x00;  // uint32_t
constexpr size_t kMemberFlagsOff = 0x04;     // uint32_t (0x05 = field/property)
constexpr size_t kMemberPropDescOff = 0x08;  // void*

// Property descriptor (pointed to by MemberDesc + 0x08)
constexpr size_t kPropFlagsOff = 0x10;     // uint32_t
constexpr size_t kPropTypePoolOff = 0x18;  // uint32_t type name offset in g_sslStringPool
constexpr size_t kMinPropDescBytes = 0x20;

constexpr int32_t kMaxFields = 512;
constexpr int32_t kMaxMembers = 4096;
constexpr uint32_t kMaxPoolOffset = 0x2000000U;  // 32 MiB
constexpr size_t kMaxPoolNameLen = 96;
}  // namespace SslClassLayout

struct SslFieldDesc {
    int index = -1;
    std::string name;
    std::string typeName;
    uint32_t memberFlags = 0;
};

struct SslClassSchema {
    uintptr_t classInfoPtr = 0;
    std::string className;
    int32_t numFields = 0;
    int32_t memberCount = 0;
    uint32_t classFlags = 0;
    uint64_t nativeSizeFn = 0;
    bool valid = false;
    std::vector<SslFieldDesc> fields;
    std::unordered_map<std::string, int> nameToIndex;
};

struct SslFieldSpec {
    const char* className = "";
    const char* primaryName = "";
    const char* aliasName = nullptr;  // Optional alternate name for forward compatibility
    int fallbackIdx = -1;             // Verified Steam build 26218478 index
};

struct SslFieldAuditEntry {
    std::string className;
    std::string fieldName;
    int resolvedIndex = -1;
    int fallbackIndex = -1;
    bool resolvedLive = false;
    bool indexShifted = false;
    uint64_t liveHits = 0;
    uint64_t fallbackHits = 0;
};

// Safely reads a NUL-terminated printable ASCII string from g_sslStringPool + offset.
// Handles strings near page/buffer boundaries cleanly without over-reading past EOF.
std::string ReadSslPoolCString(uintptr_t poolBase, uint32_t offset, const MemoryReadFn& readBytes);

// Parses an sslCLASS_INFO descriptor's member table (+0x58/+0x60) and field table (+0x88/+0x90),
// resolving instance field index -> field name & type via g_sslStringPool.
// Strictly bounds-checked: rejects corrupted counts, unaligned pointers, or out-of-bounds indices.
bool ParseSslClassSchema(uintptr_t poolBase, uintptr_t classInfoPtr, const MemoryReadFn& readBytes,
                         SslClassSchema& out);

// Session-scoped cache mapping classInfoPtr -> parsed SslClassSchema (fieldName -> fieldIndex).
// Also tracks live-resolution vs fallback audit statistics for F6 diagnostic dumps.
class SslFieldCache {
public:
    static constexpr size_t kMaxCachedClasses = 2048;
    static constexpr size_t kMaxAuditEntries = 512;

    explicit SslFieldCache(uintptr_t poolBase = 0) : poolBase_(poolBase) {}

    void Reset(uintptr_t poolBase);
    uintptr_t PoolBase() const noexcept { return poolBase_; }
    size_t CachedClassCount() const noexcept { return schemas_.size(); }

    // Parses and caches the schema for classInfoPtr on first access (including negative caching
    // for unreadable/corrupt descriptors). Returns nullptr if invalid.
    const SslClassSchema* GetSchema(uintptr_t classInfoPtr, const MemoryReadFn& readBytes);

    // Resolves a single field name on classInfoPtr, returning its live index when available or
    // safely falling back to fallbackIdx.
    int ResolveField(uintptr_t classInfoPtr, std::string_view fieldName, int fallbackIdx,
                     const MemoryReadFn& readBytes, bool* resolvedLive = nullptr,
                     std::string_view auditClassHint = {});

    // Resolves the first matching field name from candidateNames, falling back to fallbackIdx.
    int ResolveFieldAny(uintptr_t classInfoPtr, std::initializer_list<std::string_view> names,
                        int fallbackIdx, const MemoryReadFn& readBytes,
                        bool* resolvedLive = nullptr, std::string_view auditClassHint = {});

    // Convenience overload for pre-defined SslFieldSpec constants.
    int ResolveField(uintptr_t classInfoPtr, const SslFieldSpec& spec,
                     const MemoryReadFn& readBytes, bool* resolvedLive = nullptr);

    // Returns a deterministically sorted snapshot of all field-resolution audits recorded since
    // the last Reset().
    std::vector<SslFieldAuditEntry> SnapshotAudit() const;

private:
    void RecordAudit(std::string_view className, std::string_view fieldName, int resolvedIdx,
                     int fallbackIdx, bool live);

    uintptr_t poolBase_ = 0;
    std::unordered_map<uintptr_t, SslClassSchema> schemas_;
    std::unordered_map<std::string, SslFieldAuditEntry> audit_;
};

// Pre-defined critical SSL field descriptors, cross-checked against docs/memory/ssl_classes.json
// (Steam build 26218478). Primary names match exact live SSL identifiers; optional aliases guard
// against minor renames across updates.
namespace SslFields {

// GameSession (100 fields)
inline constexpr SslFieldSpec kGameSessionEffectsCtrl{"GameSession", "effectsController", nullptr,
                                                      7};
inline constexpr SslFieldSpec kGameSessionLevelStatesCtrl{"GameSession", "levelStatesCtrl",
                                                          "levelStatesController", 8};
inline constexpr SslFieldSpec kGameSessionModelsBuildingMgr{"GameSession", "modelsBuildingManager",
                                                            nullptr, 17};
inline constexpr SslFieldSpec kGameSessionTrucksMgr{"GameSession", "trucksManager", nullptr, 19};
inline constexpr SslFieldSpec kGameSessionMarkersProvider{"GameSession", "markersProvider",
                                                          "ingameMarkersProvider", 22};
inline constexpr SslFieldSpec kGameSessionObjectiveTruckResolver{
    "GameSession", "objectiveTruckResolver", nullptr, 26};
inline constexpr SslFieldSpec kGameSessionTrailerStatCtrl{"GameSession", "trailerStatController",
                                                          nullptr, 37};
inline constexpr SslFieldSpec kGameSessionHudMngr{"GameSession", "hudMngr", "hudStateManager", 48};
inline constexpr SslFieldSpec kGameSessionCinematicMngr{"GameSession", "cinematicMngr", nullptr,
                                                        49};
inline constexpr SslFieldSpec kGameSessionGameStateMgr{"GameSession", "gameStateManager", nullptr,
                                                       53};
inline constexpr SslFieldSpec kGameSessionNetEntityMgr{"GameSession", "netEntityManager", nullptr,
                                                       59};
inline constexpr SslFieldSpec kGameSessionLoadingCargoMgr{"GameSession", "loadingCargoManager",
                                                          nullptr, 65};
inline constexpr SslFieldSpec kGameSessionTruckCollisionCtrl{
    "GameSession", "truckCollisionController", nullptr, 69};
inline constexpr SslFieldSpec kGameSessionLevelLoadMgr{"GameSession", "levelLoadManager", nullptr,
                                                       77};
inline constexpr SslFieldSpec kGameSessionLevelInitReady{
    "GameSession", "isGameSessionLevelInitReady", nullptr, 81};
inline constexpr SslFieldSpec kGameSessionMapTransition{
    "GameSession", "isMapTransitionInProgress", nullptr, 86};

// MrLevelLoadManager (31 fields) & MrCinematicManager (31 fields)
inline constexpr SslFieldSpec kLevelLoadMgrLoadingScreen{"MrLevelLoadManager", "loadingScreen",
                                                         nullptr, 17};
inline constexpr SslFieldSpec kLevelLoadMgrStopTask{"MrLevelLoadManager", "stopLoadingScreenTask",
                                                    nullptr, 19};
inline constexpr SslFieldSpec kLevelLoadMgrIsInProcess{"MrLevelLoadManager", "isInProcess", nullptr,
                                                       21};
inline constexpr SslFieldSpec kLevelLoadMgrMainMenuReq{"MrLevelLoadManager", "isMainMenuRequested",
                                                       nullptr, 24};
inline constexpr SslFieldSpec kLevelLoadMgrMainMenuLoaded{"MrLevelLoadManager", "isMainMenuLoaded",
                                                          nullptr, 25};
inline constexpr SslFieldSpec kCinematicMgrIsInProcess{"MrCinematicManager", "isInProcess", nullptr,
                                                       11};

// HudStateManagerMr (5 fields)
inline constexpr SslFieldSpec kHudStateMgrCurrentState{"HudStateManagerMr", "currentState", nullptr,
                                                       2};
inline constexpr SslFieldSpec kHudStateMgrStatesStack{"HudStateManagerMr", "statesStack", nullptr,
                                                      4};

// HudStateIngame (6 fields)
inline constexpr SslFieldSpec kHudStateIngameControllersMgr{"HudStateIngame",
                                                            "hudControllersManager", nullptr, 4};
inline constexpr SslFieldSpec kHudStateIngameIsEnabled{"HudStateIngame", "isEnabled", nullptr, 5};

// HudControllersManagerMr (6 fields)
inline constexpr SslFieldSpec kHudControllersMgrControllers{"HudControllersManagerMr",
                                                            "controllers", nullptr, 5};

// HudCargoSlotsUiController (11 fields) & View (7 fields) & Pool (12 fields)
inline constexpr SslFieldSpec kHudCargoCtrlIsEnabled{"HudCargoSlotsUiController", "isEnabled",
                                                     nullptr, 0};
inline constexpr SslFieldSpec kHudCargoCtrlIsHideMode{"HudCargoSlotsUiController", "isHideMode",
                                                      nullptr, 1};
inline constexpr SslFieldSpec kHudCargoCtrlView{"HudCargoSlotsUiController", "view", nullptr, 4};
inline constexpr SslFieldSpec kHudCargoCtrlDescStorage{"HudCargoSlotsUiController",
                                                       "cargoTypesDescStorage", nullptr, 7};
inline constexpr SslFieldSpec kHudCargoCtrlAddonsMgr{"HudCargoSlotsUiController",
                                                     "truckAddonsManager", nullptr, 8};
inline constexpr SslFieldSpec kHudCargoViewTruckSlots{"HudCargoSlotsUiView", "truckSlots", nullptr,
                                                      1};
inline constexpr SslFieldSpec kHudCargoViewIsOnFadeOut{"HudCargoSlotsUiView", "isOnFadeOut",
                                                       nullptr, 3};
inline constexpr SslFieldSpec kHudCargoViewSlotPool{"HudCargoSlotsUiView", "cargoSlotPool", nullptr,
                                                    4};
inline constexpr SslFieldSpec kHudCargoViewTrailerHasSlots{"HudCargoSlotsUiView", "trailerHasSlots",
                                                           nullptr, 5};
inline constexpr SslFieldSpec kHudCargoViewTruckHasSlots{"HudCargoSlotsUiView", "truckHasSlots",
                                                         nullptr, 6};
inline constexpr SslFieldSpec kCargoSlotPoolTaken{"CargoSlotPool", "takenObjects", nullptr, 4};
inline constexpr SslFieldSpec kCargoSlotViewWidth{"CargoSlotView", "cargoWidth", nullptr, 1};
inline constexpr SslFieldSpec kCargoSlotViewShift{"CargoSlotView", "cargoShift", nullptr, 2};
inline constexpr SslFieldSpec kCargoSlotViewIconHolder{"CargoSlotView", "iconHolder", nullptr, 4};
inline constexpr SslFieldSpec kImageHolderImageName{"UiModOrLegacyImageHolder", "imageName",
                                                    nullptr, 1};
inline constexpr SslFieldSpec kCargoTypesUiDescs{"CargoTypesDescsStorage", "uiDescs", nullptr, 3};

// HudTruckStatsUiController (18) / HudTruckStatsData (5) / TruckInfoPanelViewData (25) / Value (3)
inline constexpr SslFieldSpec kHudTruckStatsPrevInfo{"HudTruckStatsUiController", "prevTruckInfo",
                                                     nullptr, 10};
inline constexpr SslFieldSpec kHudTruckStatsData{"HudTruckStatsUiController", "data", nullptr, 16};
inline constexpr SslFieldSpec kHudTruckStatsDataActualInfo{"HudTruckStatsData", "truckActualInfo",
                                                           nullptr, 3};
inline constexpr SslFieldSpec kTruckInfoPanelTruckName{"TruckInfoPanelViewData", "truckName",
                                                       nullptr, 0};
inline constexpr SslFieldSpec kTruckInfoPanelIntegrity{"TruckInfoPanelViewData", "integrity",
                                                       nullptr, 17};
inline constexpr SslFieldSpec kTruckInfoPanelValValue{"TruckInfoPanelValueViewData", "value",
                                                      nullptr, 0};
inline constexpr SslFieldSpec kTruckInfoPanelValMin{"TruckInfoPanelValueViewData", "min", nullptr,
                                                    1};
inline constexpr SslFieldSpec kTruckInfoPanelValMax{"TruckInfoPanelValueViewData", "max", nullptr,
                                                    2};

// DamageBarController (8) / DamageProgressBarData (2) / HudTruckStateIndicationController (10)
inline constexpr SslFieldSpec kDamageBarCtrlIsEnabled{"DamageBarController", "isEnabled", nullptr,
                                                      0};
inline constexpr SslFieldSpec kDamageBarCtrlData{"DamageBarController", "damageData", nullptr, 5};
inline constexpr SslFieldSpec kDamageProgCurrent{"DamageProgressBarData", "currentDamage", nullptr,
                                                 0};
inline constexpr SslFieldSpec kDamageProgMax{"DamageProgressBarData", "maxDamage", nullptr, 1};
inline constexpr SslFieldSpec kHudTruckStateCtrlView{"HudTruckStateIndicationController", "view",
                                                     nullptr, 7};
inline constexpr SslFieldSpec kHudTruckStateViewDmgVisible{
    "HudTruckStateIndicationUiView", "isDamageMarkersVisible", nullptr, 16};
inline constexpr SslFieldSpec kHudTruckStateViewWarnings{"HudTruckStateIndicationUiView",
                                                         "warningMarkers", nullptr, 22};

// TrucksManager (24 fields)
inline constexpr SslFieldSpec kTrucksMgrCurTruck{"TrucksManager", "curTruck", nullptr, 9};
inline constexpr SslFieldSpec kTrucksMgrInputCtrl{"TrucksManager", "truckInputController", nullptr,
                                                  10};

// TruckInputController (104 fields)
inline constexpr SslFieldSpec kTruckInputCtrlCurrTruck{"TruckInputController", "currTruck", nullptr,
                                                       56};
inline constexpr SslFieldSpec kTruckInputCtrlAddonMgr{"TruckInputController", "truckAddonManager",
                                                      nullptr, 64};
inline constexpr SslFieldSpec kTruckInputCtrlWinchCtrl{"TruckInputController", "winchController",
                                                       nullptr, 66};
inline constexpr SslFieldSpec kTruckInputCtrlEffectsCtrl{"TruckInputController",
                                                         "effectsController", nullptr, 68};
inline constexpr SslFieldSpec kTruckInputCtrlIngameMenu{"TruckInputController",
                                                        "ingameMenuController", nullptr, 70};
inline constexpr SslFieldSpec kTruckInputCtrlCachedState{"TruckInputController",
                                                         "cachedTruckInputState", nullptr, 71};
inline constexpr SslFieldSpec kTruckInputCtrlIsEngineWorking{"TruckInputController",
                                                             "isEngineWorking", nullptr, 73};
inline constexpr SslFieldSpec kTruckInputCtrlIsDriving{"TruckInputController", "isDriving", nullptr,
                                                       74};
inline constexpr SslFieldSpec kTruckInputCtrlIsMoving{"TruckInputController", "isMoving", nullptr,
                                                      77};
inline constexpr SslFieldSpec kTruckInputCtrlCustomAddonMode{
    "TruckInputController", "isCustomAddonControlMode", nullptr, 100};
inline constexpr SslFieldSpec kTruckInputCtrlFastAddonMode{
    "TruckInputController", "isFastAddonControlMode", nullptr, 101};

// TruckInputState (7 fields)
inline constexpr SslFieldSpec kTruckInputStateHandBrake{"TruckInputState", "handBrake", nullptr, 3};
inline constexpr SslFieldSpec kTruckInputStateIsCraneMode{"TruckInputState", "isCraneMode", nullptr,
                                                          5};
inline constexpr SslFieldSpec kTruckInputStateIsAdvancedMode{"TruckInputState", "isAdvancedMode",
                                                             nullptr, 6};

// TruckState (61 fields)
inline constexpr SslFieldSpec kTruckStateIsSubmerged{"TruckState", "isSubmerged", nullptr, 0};
inline constexpr SslFieldSpec kTruckStatePrevGear{"TruckState", "prevGear", nullptr, 1};
inline constexpr SslFieldSpec kTruckStateWasHandbrake{"TruckState", "wasHandbrake", nullptr, 7};
inline constexpr SslFieldSpec kTruckStateWasDiffLock{"TruckState", "wasDifferentialLocked", nullptr,
                                                     8};
inline constexpr SslFieldSpec kTruckStateWasAwd{"TruckState", "wasAllWheelDrive", nullptr, 9};
inline constexpr SslFieldSpec kTruckStateIsSteaming{"TruckState", "isSteaming", nullptr, 23};
inline constexpr SslFieldSpec kTruckStateIsEngineIgnited{"TruckState", "isEngineIgnited", nullptr,
                                                         54};

// TruckEffectsController (46 fields) & TruckEffectsHandler (30 fields)
inline constexpr SslFieldSpec kTruckEffectsCtrlTruckHandler{"TruckEffectsController",
                                                            "truckHandler", nullptr, 32};
inline constexpr SslFieldSpec kTruckEffectsHandlerSubscribed{"TruckEffectsHandler",
                                                             "subscribedTrucks", nullptr, 27};
inline constexpr SslFieldSpec kTruckEffectsHandlerSubscribedSounds{
    "TruckEffectsHandler", "subscribedTruckSounds", nullptr, 28};
inline constexpr SslFieldSpec kTruckEffectsHandlerCurrentTruck{"TruckEffectsHandler", "currentTruck",
                                                               nullptr, 29};

// WinchController (24 fields)
inline constexpr SslFieldSpec kWinchCtrlIsPulling{"WinchController", "isWinchPulling", nullptr, 12};
inline constexpr SslFieldSpec kWinchCtrlIsPushing{"WinchController", "isWinchPushing", nullptr, 13};
inline constexpr SslFieldSpec kWinchCtrlIsRotating{"WinchController", "isWinchRotating", nullptr,
                                                   14};

// GameStatesManager (5 fields), IngameMenuController (6 fields), LevelStatesController (12), Garage
inline constexpr SslFieldSpec kGameStatesMgrCurState{"GameStatesManager", "curState", nullptr, 3};
inline constexpr SslFieldSpec kIngameMenuCtrlFsm{"IngameMenuController", "ingameMenuFsm", nullptr,
                                                 2};
inline constexpr SslFieldSpec kIngameMenuCtrlIsShown{"IngameMenuController", "isShown", nullptr, 5};
inline constexpr SslFieldSpec kLevelStatesCtrlGarageCtrl{"LevelStatesController", "garageCtrl",
                                                         nullptr, 2};
inline constexpr SslFieldSpec kLevelStatesCtrlLevelName{"LevelStatesController", "levelName",
                                                        nullptr, 9};
inline constexpr SslFieldSpec kLevelStatesCtrlTruckAddonMgr{"LevelStatesController",
                                                            "truckAddonManager", nullptr, 11};
inline constexpr SslFieldSpec kGarageCtrlIsActive{"GarageController", "isActive", nullptr, 7};

// TruckAddonsManager (native class, 40 fields, instance fields start at +0x40)
inline constexpr SslFieldSpec kTruckAddonsMgrAddonsByCats{"TruckAddonsManager",
                                                          "truckAddonsByCategories", nullptr, 11};
inline constexpr SslFieldSpec kTruckAddonsMgrOriginals{"TruckAddonsManager", "truckAddonsOriginals",
                                                       nullptr, 12};
inline constexpr SslFieldSpec kTruckAddonsMgrAddonsGameData{"TruckAddonsManager", "addonsGameData",
                                                            nullptr, 14};
inline constexpr SslFieldSpec kTruckAddonsMgrTrucksGameData{"TruckAddonsManager", "trucksGameData",
                                                            nullptr, 15};
inline constexpr SslFieldSpec kTruckAddonsMgrUiDescs{"TruckAddonsManager", "uiDescs", nullptr, 16};
inline constexpr SslFieldSpec kTruckAddonsMgrTrailersCache{"TruckAddonsManager", "trailersCache",
                                                           nullptr, 21};
inline constexpr SslFieldSpec kTruckAddonsMgrCargoesCache{"TruckAddonsManager", "cargoesCache",
                                                          nullptr, 22};
inline constexpr SslFieldSpec kTruckAddonsMgrCargosByType{"TruckAddonsManager", "cargosByType",
                                                          nullptr, 33};
inline constexpr SslFieldSpec kTruckAddonsMgrWorldId{"TruckAddonsManager", "worldId", nullptr, 37};

// Core mission, cargo, marker, and save classes
inline constexpr SslFieldSpec kTruckCollisionLevelCargo{"TruckCollisionController",
                                                        "levelSpawnedCargoById", nullptr, 30};
inline constexpr SslFieldSpec kNetEntityMgrLoadedCargo{"MrNetEntityManager",
                                                       "loadedCargoIdToNetCargo", nullptr, 8};
inline constexpr SslFieldSpec kIngameMarkersObjStorage{"IngameMarkersProvider", "objStorage",
                                                       nullptr, 10};
inline constexpr SslFieldSpec kIngameMarkersCurrTruck{"IngameMarkersProvider", "currTruck", nullptr,
                                                      12};
inline constexpr SslFieldSpec kIngameMarkersCurrTrailer{"IngameMarkersProvider", "currTrailer",
                                                        nullptr, 14};
inline constexpr SslFieldSpec kIngameMarkersMarkers{"IngameMarkersProvider", "markers", nullptr,
                                                    18};
inline constexpr SslFieldSpec kIngameMarkersCurrStageIdx{"IngameMarkersProvider", "currStageIdx",
                                                         nullptr, 19};
inline constexpr SslFieldSpec kIngameMarkersCurrObjId{"IngameMarkersProvider", "currObjId", nullptr,
                                                      20};
inline constexpr SslFieldSpec kTrailerStatCurrTrailerName{"TrailerStatController",
                                                          "currentTrailerName", nullptr, 4};
inline constexpr SslFieldSpec kObjTruckResolverSpawnLevel{"ObjectiveTruckResolver",
                                                          "truckSpawnLevel", nullptr, 5};
inline constexpr SslFieldSpec kModelsPhaseBuildStates{"ModelsPhaseBuildingManager",
                                                      "currentObjModelStateIdByTag", nullptr, 4};
inline constexpr SslFieldSpec kLoadingCargoStorageById{"LoadingCargoManager", "cargoStorageById",
                                                       nullptr, 0};
inline constexpr SslFieldSpec kCargoStoragePacks{"CargoStorage", "cargoPacks", nullptr, 3};

inline constexpr SslFieldSpec kSaveSystemCheckInterval{"SaveSystem", "saveCheckInterval", nullptr,
                                                       0};
inline constexpr SslFieldSpec kSaveSystemSaves{"SaveSystem", "saves", nullptr, 6};
inline constexpr SslFieldSpec kSaveSystemCurrentSaveNum{"SaveSystem", "currentSaveNum", nullptr,
                                                        10};
inline constexpr SslFieldSpec kSaveSystemEmptySave{"SaveSystem", "emptySave", nullptr, 28};

inline constexpr SslFieldSpec kSaveObjLastLoadedLevel{"SaveObject", "lastLoadedLevel", nullptr, 5};
inline constexpr SslFieldSpec kSaveObjGameTime{"SaveObject", "gameTime", nullptr, 7};
inline constexpr SslFieldSpec kSaveObjMetricSystem{"SaveObject", "metricSystem", nullptr, 13};
inline constexpr SslFieldSpec kSaveObjObjectiveStates{"SaveObject", "objectiveStates", nullptr, 17};
inline constexpr SslFieldSpec kSaveObjFinishedObjs{"SaveObject", "finishedObjs", nullptr, 18};
inline constexpr SslFieldSpec kSaveObjDiscoveredObjs{"SaveObject", "discoveredObjectives", nullptr,
                                                     20};
inline constexpr SslFieldSpec kSaveObjTrackedObjective{"SaveObject", "trackedObjective", nullptr,
                                                       21};
inline constexpr SslFieldSpec kSaveObjWatchPointsData{"SaveObject", "watchPointsData", nullptr, 25};
inline constexpr SslFieldSpec kSaveObjUpgradesGiverData{"SaveObject", "upgradesGiverData", nullptr,
                                                        26};
inline constexpr SslFieldSpec kSaveObjCargoLoadingCounts{"SaveObject", "cargoLoadingCounts",
                                                         nullptr, 29};
inline constexpr SslFieldSpec kSaveObjWaypoints{"SaveObject", "waypoints", nullptr, 31};

inline constexpr SslFieldSpec kTrackedCtrlIsEnabled{"TrackedObjectivesController", "isEnabled",
                                                    nullptr, 1};
inline constexpr SslFieldSpec kTrackedCtrlMng{"TrackedObjectivesController", "mng", nullptr, 2};
inline constexpr SslFieldSpec kTrackedCtrlTrackedObjective{"TrackedObjectivesController",
                                                           "trackedObjective", nullptr, 3};

inline constexpr SslFieldSpec kObjStatusObjStatus{"ObjectiveStatusStorage", "objStatus", nullptr,
                                                  40};
inline constexpr SslFieldSpec kObjStatusObjFinished{"ObjectiveStatusStorage", "objFinished",
                                                    nullptr, 41};
inline constexpr SslFieldSpec kObjStatusDiscoveredObj{"ObjectiveStatusStorage", "discoveredObj",
                                                      nullptr, 45};
inline constexpr SslFieldSpec kObjStatusTrackedCtrl{"ObjectiveStatusStorage",
                                                    "trackedObjectiveCtrl", nullptr, 49};
inline constexpr SslFieldSpec kObjStatusCurrentLevel{"ObjectiveStatusStorage", "currentLevel",
                                                     nullptr, 69};

}  // namespace SslFields

// Pure decision helper determining whether the driving HUD should auto-hide while the player is
// viewing the map, pause menu, garage, shop, cinematic, loading screen, or photo mode.
// Fail-safe invariant: returns false whenever cfg.autoHideInMenus is disabled OR gs.uiStateKnown
// is false (i.e. game UI memory could not be verified), so the HUD never silently vanishes.
inline bool ShouldAutoHideHud(const Config& cfg, const GameState& gs) noexcept {
    if (!cfg.autoHideInMenus) return false;
    if (!gs.uiStateKnown) return false;
    return gs.inMapScreen || gs.inMenuOrGarage || gs.inPhotoMode || gs.inLoadingScreen ||
           !gs.hudVisibleInGame;
}

// Pure normalizer for TruckInfoPanelValueViewData (value / min / max).
// Strictly rejects uninitialized structs (e.g. val=0, min=0, max=0) by returning -1.0f
// so an unpopulated UI view never triggers false "0% integrity / critical repair" advisories.
inline float NormalizeTruckIntegrity(float val, float minV, float maxV, bool hasVal, bool hasMin,
                                     bool hasMax) noexcept {
    if (!hasVal || !std::isfinite(val)) return -1.0f;
    if (hasMin && hasMax && std::isfinite(minV) && std::isfinite(maxV) && maxV > minV + 1e-4f) {
        return std::clamp((val - minV) / (maxV - minV), 0.0f, 1.0f);
    }
    if (!hasMin && hasMax && std::isfinite(maxV) && maxV > 1e-4f) {
        return std::clamp(val / maxV, 0.0f, 1.0f);
    }
    return -1.0f;
}

struct HudCargoSlotSplit {
    int truckSlots = 0;
    int trailerSlots = 0;
};

// Pure helper splitting HudCargoSlotsUiView's combined CargoSlotView list into truck bed slots
// vs attached trailer slots using live UI flags, pool separation, cargoShift resets, cached solo
// truck bed capacity, and optional trailer slot hints.
inline HudCargoSlotSplit SplitHudCargoSlotCapacity(const std::vector<int>& slotUnits,
                                                   const std::vector<int>& cargoShifts,
                                                   const std::vector<bool>& inTruckSlotsArr,
                                                   bool truckHasSlots, bool trailerHasSlots,
                                                   int cachedSoloBedCap = 0,
                                                   int trailerHintSlots = 0) noexcept {
    HudCargoSlotSplit out;
    const size_t n = slotUnits.size();
    int total = 0;
    int arrSum = 0;
    int poolOnlySum = 0;
    for (size_t i = 0; i < n; ++i) {
        const int u = std::max(1, slotUnits[i]);
        total += u;
        if (i < inTruckSlotsArr.size() && inTruckSlotsArr[i]) arrSum += u;
        else poolOnlySum += u;
    }
    if (total <= 0) return out;

    // 1. Trailer-only (tractor with saddle + semitrailer, zero bed slots on truck)
    if (trailerHasSlots && !truckHasSlots) {
        out.truckSlots = 0;
        out.trailerSlots = total;
        return out;
    }

    // 2. Truck-only (no trailer slots active)
    if (!trailerHasSlots) {
        if (arrSum > 0 && poolOnlySum > 0) {
            out.truckSlots = arrSum;
            out.trailerSlots = poolOnlySum;
        } else {
            out.truckSlots = total;
            out.trailerSlots = 0;
        }
        return out;
    }

    // 3. Both truck bed and trailer have slots active
    if (arrSum > 0 && poolOnlySum > 0) {
        out.truckSlots = arrSum;
        out.trailerSlots = poolOnlySum;
        return out;
    }

    // 3a. Structural split if CargoSlotView.cargoShift resets between bed and trailer
    if (cargoShifts.size() == n && n >= 2) {
        int prefix = 0;
        for (size_t i = 0; i < n; ++i) {
            const int u = std::max(1, slotUnits[i]);
            if (i > 0 && cargoShifts[i] >= 0 && cargoShifts[i - 1] >= 0 &&
                cargoShifts[i] <= cargoShifts[i - 1]) {
                out.truckSlots = prefix;
                out.trailerSlots = total - prefix;
                return out;
            }
            prefix += u;
        }
    }

    // 3b. Live-observed solo bed capacity for this truck before trailer hitch
    if (cachedSoloBedCap > 0 && cachedSoloBedCap < total) {
        out.truckSlots = cachedSoloBedCap;
        out.trailerSlots = total - cachedSoloBedCap;
        return out;
    }

    // 3c. Known trailer slot count hint (e.g. trailer_flatbed_2 -> 2)
    if (trailerHintSlots > 0 && trailerHintSlots < total) {
        out.trailerSlots = trailerHintSlots;
        out.truckSlots = total - trailerHintSlots;
        return out;
    }

    // Safe fallback: preserve exact total rig capacity without guessing an unverified split
    out.truckSlots = total;
    out.trailerSlots = 0;
    return out;
}

// Extracts an explicit slot count hint from standard SnowRunner cargo trailer IDs
// (e.g. "trailer_flatbed_2" -> 2, "semitrailer_flatbed_5" -> 5, "trailer_ramped_flatbed_4" -> 4).
// Returns 0 for non-cargo / fuel / service / log / custom trailers.
inline int InferTrailerSlotsFromName(std::string_view trailerName) noexcept {
    if (trailerName.empty()) return 0;
    auto hasSub = [&](std::string_view s) { return trailerName.find(s) != std::string_view::npos; };
    if (hasSub("fuel") || hasSub("repair") || hasSub("service") || hasSub("maintenance") ||
        hasSub("scout") || hasSub("log") || hasSub("generator") || hasSub("radar") ||
        hasSub("water")) {
        return 0;
    }
    if (!hasSub("flatbed") && !hasSub("sideboard") && !hasSub("cargo") && !hasSub("heavy") &&
        !hasSub("lowboy") && !hasSub("stepdeck") && !hasSub("superheavy")) {
        return 0;
    }
    const size_t us = trailerName.rfind('_');
    if (us == std::string_view::npos || us + 1 >= trailerName.size()) return 0;
    int val = 0;
    for (size_t i = us + 1; i < trailerName.size(); ++i) {
        const char ch = trailerName[i];
        if (ch < '0' || ch > '9') return 0;
        val = val * 10 + (ch - '0');
    }
    return (val >= 1 && val <= 8) ? val : 0;
}
