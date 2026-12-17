// SPDX-License-Identifier: MIT
// Unit tests for declarative Config schema, INI round-trip parity, keyboard-only
// Dispatch Board & Settings navigation/rendering, and XInput gamepad chord tracking.
#include "board_nav.h"
#include "config_schema.h"
#include "gamepad_input.h"
#include "hud_state.h"
#include "imgui.h"
#include "types.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void CheckImpl(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __LINE__)

bool FloatEq(float a, float b, float eps = 1e-5f) {
    return std::fabs(a - b) <= eps;
}

bool ConfigsEqual(const Config& a, const Config& b) {
    return a.minimapEnabled == b.minimapEnabled &&
           a.minimapSize == b.minimapSize &&
           FloatEq(a.zoomMeters, b.zoomMeters) &&
           a.rotateWithPlayer == b.rotateWithPlayer &&
           a.mirrorMapX == b.mirrorMapX &&
           FloatEq(a.opacity, b.opacity) &&
           a.showPickup == b.showPickup &&
           a.showDropoff == b.showDropoff &&
           a.showGarage == b.showGarage &&
           a.showFuel == b.showFuel &&
           a.showTrailer == b.showTrailer &&
           a.showWatchpoint == b.showWatchpoint &&
           a.showUpgrade == b.showUpgrade &&
           a.showGateway == b.showGateway &&
           a.showTaskGiver == b.showTaskGiver &&
           a.showContractGiver == b.showContractGiver &&
           a.showQuestZones == b.showQuestZones &&
           a.focusTrackedJob == b.focusTrackedJob &&
           a.circularMinimap == b.circularMinimap &&
           a.frostedGlass == b.frostedGlass &&
           a.showMinimapHud == b.showMinimapHud &&
           a.minimapCorner == b.minimapCorner &&
           FloatEq(a.minimapMargin, b.minimapMargin) &&
           FloatEq(a.topClearance, b.topClearance) &&
           FloatEq(a.bottomClearance, b.bottomClearance) &&
           a.showPositionCoords == b.showPositionCoords &&
           a.showWaypoints == b.showWaypoints &&
           FloatEq(a.waypointScale, b.waypointScale) &&
           a.smoothHeading == b.smoothHeading &&
           FloatEq(a.markerScale, b.markerScale) &&
           a.showStatus == b.showStatus &&
           a.showQuestPanel == b.showQuestPanel &&
           a.showNearbyNeeds == b.showNearbyNeeds &&
           a.showLogisticsBoard == b.showLogisticsBoard &&
           a.boardTab == b.boardTab &&
           a.showUnacceptedQuests == b.showUnacceptedQuests &&
           a.showMinimapLabels == b.showMinimapLabels &&
           a.hideCompletedMarkers == b.hideCompletedMarkers &&
           a.showInstruments == b.showInstruments &&
           a.showBreadcrumbs == b.showBreadcrumbs &&
           a.hudPreset == b.hudPreset &&
           a.minimapZoomStep == b.minimapZoomStep &&
           FloatEq(a.nearbyRadiusMeters, b.nearbyRadiusMeters) &&
           FloatEq(a.routeCorridorMeters, b.routeCorridorMeters) &&
           FloatEq(a.warehouseAlertMeters, b.warehouseAlertMeters) &&
           FloatEq(a.gatewayAlertMeters, b.gatewayAlertMeters) &&
           FloatEq(a.overpackRadiusMeters, b.overpackRadiusMeters) &&
           a.routeSlotBudget == b.routeSlotBudget &&
           a.routeSlotBudgetManual == b.routeSlotBudgetManual &&
           a.hotkeyToggleMinimap == b.hotkeyToggleMinimap &&
           a.hotkeyToggleStatus == b.hotkeyToggleStatus &&
           a.hotkeyToggleQuest == b.hotkeyToggleQuest &&
           a.hotkeyToggleNearby == b.hotkeyToggleNearby &&
           a.hotkeyToggleBoard == b.hotkeyToggleBoard &&
           a.hotkeyBoardPrevTab == b.hotkeyBoardPrevTab &&
           a.hotkeyBoardNextTab == b.hotkeyBoardNextTab &&
           a.hotkeyCyclePreset == b.hotkeyCyclePreset &&
           a.hotkeyCycleCorner == b.hotkeyCycleCorner &&
           a.hotkeyCycleZoom == b.hotkeyCycleZoom &&
           a.hotkeyReload == b.hotkeyReload &&
           a.hotkeyZoomIn == b.hotkeyZoomIn &&
           a.hotkeyZoomOut == b.hotkeyZoomOut &&
           a.hotkeyDump == b.hotkeyDump &&
           a.hotkeyCapture == b.hotkeyCapture &&
           a.hotkeyToggleRotate == b.hotkeyToggleRotate &&
           a.hotkeyToggleHud == b.hotkeyToggleHud &&
           a.logPointers == b.logPointers &&
           a.captureOnStart == b.captureOnStart &&
           a.dataDelayMs == b.dataDelayMs &&
           a.winchAssistEnabled == b.winchAssistEnabled &&
           a.winchAssistHoldKey == b.winchAssistHoldKey &&
           a.winchQuickScan == b.winchQuickScan &&
           a.winchAssistIntervalMs == b.winchAssistIntervalMs &&
           FloatEq(a.mapOffsetX, b.mapOffsetX) &&
           FloatEq(a.mapOffsetZ, b.mapOffsetZ) &&
           FloatEq(a.headingOffsetDeg, b.headingOffsetDeg) &&
           FloatEq(a.hudScale, b.hudScale) &&
           FloatEq(a.hudMaxAspect, b.hudMaxAspect) &&
           a.colorTheme == b.colorTheme &&
           a.autoHideInMenus == b.autoHideInMenus &&
           a.drawerTriggerMode == b.drawerTriggerMode &&
           FloatEq(a.bridgeFirstDetourMeters, b.bridgeFirstDetourMeters) &&
           a.showRouteHazards == b.showRouteHazards &&
           a.gamepadChordsEnabled == b.gamepadChordsEnabled &&
           a.hotkeyDrawerPeek == b.hotkeyDrawerPeek &&
           a.hotkeyToggleSettings == b.hotkeyToggleSettings &&
           a.hotkeyBundleBridge == b.hotkeyBundleBridge &&
           a.routeMode == b.routeMode &&
           a.haulScope == b.haulScope &&
           a.hotkeyCycleRouteMode == b.hotkeyCycleRouteMode;
}

void TestSchemaIntegrity() {
    const auto& fields = GetConfigFields();
    CHECK(fields.size() == 90);
    CHECK(Config{}.hotkeyCycleRouteMode == 'K');

    std::set<std::string> seenKeys;
    size_t catTotal = 0;
    for (int ci = 0; ci < kConfigCategoryCount; ++ci) {
        const auto catFields = GetConfigFieldsForCategory(static_cast<ConfigCategory>(ci));
        CHECK(!catFields.empty());
        catTotal += catFields.size();
    }
    CHECK(catTotal == fields.size());

    for (const auto& f : fields) {
        CHECK(f.iniKey != nullptr && f.iniKey[0] != '\0');
        CHECK(f.label != nullptr && f.label[0] != '\0');
        CHECK(f.description != nullptr && f.description[0] != '\0');
        CHECK(f.minVal <= f.maxVal);

        std::string lo = f.iniKey;
        for (char& ch : lo) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
        }
        CHECK(seenKeys.insert(lo).second);
        for (const char* alias : f.legacyAliases) {
            std::string alo = alias;
            for (char& ch : alo) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
            }
            CHECK(seenKeys.insert(alo).second);
        }

        switch (f.kind) {
            case ConfigFieldKind::Bool:
                CHECK(f.getBool != nullptr && f.setBool != nullptr);
                break;
            case ConfigFieldKind::Int:
            case ConfigFieldKind::Hotkey:
                CHECK(f.getInt != nullptr && f.setInt != nullptr);
                break;
            case ConfigFieldKind::Enum:
                CHECK(f.getInt != nullptr && f.setInt != nullptr);
                CHECK(!f.enumLabels.empty());
                break;
            case ConfigFieldKind::Float:
                CHECK(f.getFloat != nullptr && f.setFloat != nullptr);
                break;
        }
    }
}

void TestIniRoundTripParity() {
    // Mutate EVERY SINGLE ONE of the 90 Config fields away from default!
    Config mutated;
    mutated.minimapEnabled = false;
    mutated.minimapSize = 464;
    mutated.zoomMeters = 315.5f;
    mutated.rotateWithPlayer = false;
    mutated.mirrorMapX = false;
    mutated.opacity = 0.65f;
    mutated.showPickup = false;
    mutated.showDropoff = false;
    mutated.showGarage = false;
    mutated.showFuel = false;
    mutated.showTrailer = false;
    mutated.showWatchpoint = false;
    mutated.showUpgrade = false;
    mutated.showGateway = true;
    mutated.showTaskGiver = false;
    mutated.showContractGiver = false;
    mutated.showQuestZones = false;
    mutated.focusTrackedJob = false;

    mutated.circularMinimap = false;
    mutated.frostedGlass = false;
    mutated.showMinimapHud = false;
    mutated.minimapCorner = 1;
    mutated.minimapMargin = 42.5f;
    mutated.topClearance = 64.0f;
    mutated.bottomClearance = 210.0f;
    mutated.showPositionCoords = true;
    mutated.showWaypoints = false;
    mutated.waypointScale = 125.0f;
    mutated.smoothHeading = false;
    mutated.markerScale = 1.45f;

    mutated.showStatus = false;
    mutated.showQuestPanel = false;
    mutated.showNearbyNeeds = false;
    mutated.showLogisticsBoard = true;
    mutated.boardTab = 4;
    mutated.showUnacceptedQuests = false;
    mutated.showMinimapLabels = false;
    mutated.hideCompletedMarkers = false;
    mutated.showInstruments = false;
    mutated.showBreadcrumbs = false;
    mutated.hudPreset = 2;
    mutated.minimapZoomStep = 2;
    mutated.nearbyRadiusMeters = 760.0f;
    mutated.routeCorridorMeters = 410.0f;
    mutated.warehouseAlertMeters = 320.0f;
    mutated.gatewayAlertMeters = 510.0f;
    mutated.overpackRadiusMeters = 44.0f;
    mutated.routeSlotBudget = 8;
    mutated.routeSlotBudgetManual = true;

    mutated.hotkeyToggleMinimap = 0x51;  // 'Q'
    mutated.hotkeyToggleStatus = 0x57;   // 'W'
    mutated.hotkeyToggleQuest = 0x45;    // 'E'
    mutated.hotkeyToggleNearby = 0x52;   // 'R'
    mutated.hotkeyToggleBoard = 0x54;    // 'T'
    mutated.hotkeyBoardPrevTab = 0xBC;   // ','
    mutated.hotkeyBoardNextTab = 0xBE;   // '.'
    mutated.hotkeyCyclePreset = 0x59;    // 'Y'
    mutated.hotkeyCycleCorner = 0x23;    // END
    mutated.hotkeyCycleZoom = 0x39;      // '9'
    mutated.hotkeyReload = 0x55;         // 'U'
    mutated.hotkeyZoomIn = 0x6B;         // NUM+
    mutated.hotkeyZoomOut = 0x6D;        // NUM-
    mutated.hotkeyDump = 0x49;           // 'I'
    mutated.hotkeyCapture = 0x4F;        // 'O'
    mutated.hotkeyToggleRotate = 0x50;   // 'P'
    mutated.hotkeyToggleHud = 0x4B;      // 'K'

    mutated.logPointers = false;
    mutated.captureOnStart = true;
    mutated.dataDelayMs = 8500;

    mutated.winchAssistEnabled = true;
    mutated.winchAssistHoldKey = 'V';
    mutated.winchQuickScan = 0x22;
    mutated.winchAssistIntervalMs = 1250;

    mutated.mapOffsetX = -137.25f;
    mutated.mapOffsetZ = 84.75f;
    mutated.headingOffsetDeg = -17.5f;

    mutated.hudScale = 1.35f;
    mutated.hudMaxAspect = 1.78f;
    mutated.colorTheme = 2;
    mutated.autoHideInMenus = false;
    mutated.drawerTriggerMode = 2;
    mutated.bridgeFirstDetourMeters = 650.0f;
    mutated.showRouteHazards = false;
    mutated.gamepadChordsEnabled = false;
    mutated.hotkeyDrawerPeek = 0x2E;      // DEL
    mutated.hotkeyToggleSettings = 0x7E;  // F15
    mutated.hotkeyBundleBridge = 'N';
    mutated.routeMode = 1;
    mutated.haulScope = 2;
    mutated.hotkeyCycleRouteMode = 'H';

    // Confirm every single one of the 90 fields differs from default.
    CHECK(CountTotalModifiedFields(mutated) == 90);

    const std::string iniText = SerializeConfigIniText(mutated);
    const Config parsed = ParseConfigIniText(iniText);
    CHECK(ConfigsEqual(mutated, parsed));

    // Also verify default config round-trip.
    const Config def;
    const Config defParsed = ParseConfigIniText(SerializeConfigIniText(def));
    CHECK(ConfigsEqual(def, defParsed));
    CHECK(CountTotalModifiedFields(defParsed) == 0);

    // Verify VXNQRQoL.ini.example parses cleanly and matches 100% of all 90 defaults.
    std::ifstream exFile("VXNQRQoL.ini.example", std::ios::binary);
    if (exFile.is_open()) {
        const std::string exText((std::istreambuf_iterator<char>(exFile)),
                                 std::istreambuf_iterator<char>());
        const Config exCfg = ParseConfigIniText(exText);
        CHECK(ConfigsEqual(exCfg, def));

        int matchedKeys = 0;
        for (const auto& f : GetConfigFields()) {
            const std::string needle = std::string("\n") + f.iniKey + "=";
            if (exText.find(needle) != std::string::npos ||
                exText.rfind(std::string(f.iniKey) + "=", 0) == 0) {
                ++matchedKeys;
            }
        }
        CHECK(matchedKeys == 90);
    }
}

void TestLegacyAliasesAndClamping() {
    // Legacy aliases + BOM + CRLF + hex codes + inline comments + case insensitivity
    const std::string legacyIni =
        "\xEF\xBB\xBF"
        "# legacy config sample\r\n"
        "hotkeytoggeminimap = 0x71 # F2 hex\r\n"
        "hotkey_board_prev_tab=0x41 ; A\r\n"
        "hotkey_board_next_tab=66\r\n"
        "HUDSCALE=1.25\r\n"
        "colortheme=High-Contrast Snow\r\n"
        "UnknownFutureKey=999\r\n";

    const Config cfg = ParseConfigIniText(legacyIni);
    CHECK(cfg.hotkeyToggleMinimap == 0x71);
    CHECK(cfg.hotkeyBoardPrevTab == 0x41);
    CHECK(cfg.hotkeyBoardNextTab == 66);
    CHECK(FloatEq(cfg.hudScale, 1.25f));
    CHECK(cfg.colorTheme == 2);

    // Out-of-range clamping & malformed values
    const std::string clampIni =
        "MinimapSize=10\n"
        "ZoomMeters=99999\n"
        "Opacity=-5.0\n"
        "HudScale=9.99\n"
        "HudMaxAspect=-2.0\n"
        "ColorTheme=99\n"
        "BoardTab=12\n"
        "DrawerTriggerMode=-4\n"
        "RouteSlotBudget=99\n"
        "OverpackRadiusMeters=1.0\n"
        "BridgeFirstDetourMeters=99999\n"
        "DataDelayMs=999999\n"
        "WinchAssistIntervalMs=10\n"
        "HotkeyToggleBoard=999\n"
        "HotkeyReload=-10\n"
        "MinimapCorner=abc\n"
        "MarkerScale=NaN\n";

    const Config cl = ParseConfigIniText(clampIni);
    CHECK(cl.minimapSize == 160);
    CHECK(FloatEq(cl.zoomMeters, 1200.0f));
    CHECK(FloatEq(cl.opacity, 0.20f));
    CHECK(FloatEq(cl.hudScale, 1.75f));
    CHECK(FloatEq(cl.hudMaxAspect, 0.0f));
    CHECK(cl.colorTheme == 2);
    CHECK(cl.boardTab == 4);
    CHECK(cl.drawerTriggerMode == 0);
    CHECK(cl.routeSlotBudget == 16);
    CHECK(FloatEq(cl.overpackRadiusMeters, 8.0f));
    CHECK(FloatEq(cl.bridgeFirstDetourMeters, 3000.0f));
    CHECK(cl.dataDelayMs == 60000);
    CHECK(cl.winchAssistIntervalMs == 100);
    CHECK(cl.hotkeyToggleBoard == 255);
    CHECK(cl.hotkeyReload == 0);
    // Malformed values leave defaults intact
    CHECK(cl.minimapCorner == 2);
    CHECK(FloatEq(cl.markerScale, 1.0f));
}

void TestFormattingSteppingAndConflicts() {
    Config cfg;

    // Formatting checks matching UX specification
    const ConfigFieldDesc* themeF = FindConfigField("ColorTheme");
    const ConfigFieldDesc* scaleF = FindConfigField("HudScale");
    const ConfigFieldDesc* aspectF = FindConfigField("HudMaxAspect");
    const ConfigFieldDesc* boardKeyF = FindConfigField("HotkeyToggleBoard");
    const ConfigFieldDesc* settingsKeyF = FindConfigField("HotkeyToggleSettings");
    const ConfigFieldDesc* bridgeKeyF = FindConfigField("HotkeyBundleBridge");
    const ConfigFieldDesc* minimapF = FindConfigField("MinimapEnabled");
    const ConfigFieldDesc* budgetF = FindConfigField("RouteSlotBudget");

    CHECK(themeF && scaleF && aspectF && boardKeyF && settingsKeyF && bridgeKeyF && minimapF &&
          budgetF);

    cfg.colorTheme = 2;
    CHECK(FormatConfigValue(cfg, *themeF) == "High-Contrast Snow");
    cfg.hudScale = 1.25f;
    CHECK(FormatConfigValue(cfg, *scaleF) == "1.25x");
    CHECK(FormatConfigValue(cfg, *aspectF) == "21:9");
    CHECK(FormatConfigValue(cfg, *boardKeyF) == "F12 (Steam conflict)");
    CHECK(FormatConfigValue(cfg, *settingsKeyF) == "F1");
    CHECK(FormatConfigValue(cfg, *bridgeKeyF) == "Alt+B");
    CHECK(FormatConfigValue(cfg, *minimapF) == "ON");
    cfg.minimapEnabled = false;
    CHECK(FormatConfigValue(cfg, *minimapF) == "OFF");
    cfg.routeSlotBudget = 0;
    CHECK(FormatConfigValue(cfg, *budgetF) == "Unlimited");

    // Steam & duplicate conflict detection
    CHECK(HasSteamKeyConflict(0x7B) == "Steam conflict");
    CHECK(HasSteamKeyConflict(0x70).empty());
    CHECK(HasSteamKeyConflict(0).empty());

    // Duplicate non-Steam key
    cfg.hotkeyToggleMinimap = cfg.hotkeyToggleSettings;  // F1 duplicate
    CHECK(HasSteamKeyConflict(cfg.hotkeyToggleMinimap, &cfg, "HotkeyToggleMinimap") ==
          "Duplicate key");
    CHECK(FormatConfigValue(cfg, *settingsKeyF) == "F1 (Duplicate key)");
    const auto dups = FindDuplicateHotkeyFields(cfg, *settingsKeyF);
    CHECK(dups.size() == 1);

    // Combined Steam + duplicate
    cfg.hotkeyToggleMinimap = 0x7B;  // F12 duplicate with HotkeyToggleBoard
    CHECK(HasSteamKeyConflict(0x7B, &cfg, "HotkeyToggleMinimap") == "Steam + duplicate");

    // Unbound never flags duplicate even if two keys are unbound
    cfg.hotkeyToggleMinimap = 0;
    cfg.hotkeyToggleStatus = 0;
    CHECK(HasSteamKeyConflict(0, &cfg, "HotkeyToggleMinimap").empty());

    // Fixed Alt+ route chords are reserved and cannot be bound as Alt hotkeys.
    CHECK(HasSteamKeyConflict('A', &cfg, "HotkeyBundleBridge", true) == "Reserved Alt route");
    CHECK(HasSteamKeyConflict('S', &cfg, "HotkeyCycleRouteMode", true) == "Reserved Alt route");
    CHECK(HasSteamKeyConflict('K', &cfg, "HotkeyCycleRouteMode", true).empty());
    CHECK(HasSteamKeyConflict('A', &cfg, "HotkeyBundleBridge", false).empty());

    // Unbound Alt chords render cleanly without an "ALT+UNBOUND" prefix.
    CHECK(FormatAltChordName(0) == "UNBOUND");
    CHECK(FormatAltChordName('K') == "ALT+K");

    // Stepping tests
    cfg = Config{};
    CHECK(StepConfigValue(cfg, *minimapF, 1));
    CHECK(!cfg.minimapEnabled);
    CHECK(StepConfigValue(cfg, *themeF, -1));
    CHECK(cfg.colorTheme == 2);  // wrapped 0 -> 2
    CHECK(StepConfigValue(cfg, *themeF, 1));
    CHECK(cfg.colorTheme == 0);  // wrapped 2 -> 0

    // Aspect ratio preset stepping: 2.39 -> 3.56, then down -> 2.39 -> 1.78 -> 1.60 -> 0.0
    CHECK(StepConfigValue(cfg, *aspectF, 1));
    CHECK(FormatConfigValue(cfg, *aspectF) == "32:9");
    CHECK(StepConfigValue(cfg, *aspectF, -1));
    CHECK(FormatConfigValue(cfg, *aspectF) == "21:9");
    CHECK(StepConfigValue(cfg, *aspectF, -1));
    CHECK(FormatConfigValue(cfg, *aspectF) == "16:9");
    CHECK(StepConfigValue(cfg, *aspectF, -1));
    CHECK(FormatConfigValue(cfg, *aspectF) == "16:10");
    CHECK(StepConfigValue(cfg, *aspectF, -1));
    CHECK(FormatConfigValue(cfg, *aspectF) == "Full Width");
    CHECK(!StepConfigValue(cfg, *aspectF, -1));  // clamped at 0.0

    // Reset back to default
    CHECK(ResetConfigFieldToDefault(cfg, *aspectF));
    CHECK(FloatEq(cfg.hudMaxAspect, 2.39f));
    CHECK(!ResetConfigFieldToDefault(cfg, *aspectF));  // already default
}

void TestBoardKeyboardNavigation() {
    Config cfg;
    BoardNavState nav;

    // 1. Open directly to Settings tab (Tab 4)
    OpenSettingsBoardTab(nav, cfg);
    CHECK(cfg.showLogisticsBoard);
    CHECK(cfg.boardTab == kBoardTabSettings);
    CHECK(nav.settings.categoryIndex == 0);
    CHECK(nav.settings.rowIndex == 0);

    // 2. Step HudPreset (row 0 of Layout & Display) right & left
    BoardActionResult r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::Right);
    CHECK(r.handled && r.configChanged && nav.settings.dirtyConfig);
    CHECK(cfg.hudPreset == 1);

    // 3. Move down to ColorTheme (row 1) and step right twice -> High-Contrast Snow
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::Down);
    CHECK(r.handled && nav.settings.rowIndex == 1 && nav.selectedRow == 1);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::Right);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::Right);
    CHECK(cfg.colorTheme == 2);

    // 4. Backspace resets ColorTheme back to default 0
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::Backspace);
    CHECK(r.handled && r.configChanged && cfg.colorTheme == 0);

    // 5. Jump directly to Hotkeys category (Category 5 = index 4)
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::SelectCategory5);
    CHECK(r.handled && nav.settings.categoryIndex == 4 && nav.settings.rowIndex == 0);

    // Move down to HotkeyToggleBoard (row 1 of Hotkeys)
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::Down);
    const ConfigFieldDesc* sel = GetSelectedSettingsField(nav);
    CHECK(sel && std::string(sel->iniKey) == "HotkeyToggleBoard");

    // Enter begins hotkey capture
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::Enter);
    CHECK(r.handled && nav.settings.capturingHotkey);

    // Modifier-only & mouse VK codes must NOT bind or exit capture mode
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::CaptureKey, 0x10);  // Shift
    CHECK(r.handled && nav.settings.capturingHotkey && cfg.hotkeyToggleBoard == 0x7B);
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::CaptureKey, 0x01);  // LMB
    CHECK(r.handled && nav.settings.capturingHotkey && cfg.hotkeyToggleBoard == 0x7B);

    // Escape cancels capture WITHOUT requesting board close!
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::Escape);
    CHECK(r.handled && !nav.settings.capturingHotkey && !r.closeRequested);
    CHECK(cfg.hotkeyToggleBoard == 0x7B);

    // Capture a real new binding (F9 = 0x78)
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::Enter);
    CHECK(nav.settings.capturingHotkey);
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::CaptureKey, 0x78);
    CHECK(r.handled && !nav.settings.capturingHotkey && r.configChanged);
    CHECK(cfg.hotkeyToggleBoard == 0x78);
    CHECK(r.toastText.find("Duplicate") != std::string::npos);

    // Escape outside capture mode requests board close
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::Escape);
    CHECK(r.handled && r.closeRequested);

    // Category wrap via TabNext / TabPrev
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::SelectCategory6);
    CHECK(nav.settings.categoryIndex == 5);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::TabNext);
    CHECK(nav.settings.categoryIndex == 0);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::TabPrev);
    CHECK(nav.settings.categoryIndex == 5);

    // Board tab switching across all 5 tabs & Mission filter cycling
    cfg.boardTab = kBoardTabMissions;
    CHECK(nav.missionFilter == MissionFilter::All);
    r = HandleBoardKeyAction(nav, cfg, BoardKeyAction::CycleFilter);
    CHECK(r.handled && r.filterChanged && nav.missionFilter == MissionFilter::PickedUp);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::TabNext);
    CHECK(nav.missionFilter == MissionFilter::Ready);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::CycleFilter);
    CHECK(nav.missionFilter == MissionFilter::Locked);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::CycleFilter);
    CHECK(nav.missionFilter == MissionFilter::All);

    // Row selection cursor on Missions tab clamps to [0, maxRows - 1]
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::Down, 0, 3);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::Down, 0, 3);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::Down, 0, 3);
    CHECK(nav.selectedRow == 2);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::Up, 0, 3);
    CHECK(nav.selectedRow == 1);

    // BoardPrevTab / BoardNextTab wrap cleanly across 0..4
    cfg.boardTab = 0;
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::BoardPrevTab);
    CHECK(cfg.boardTab == 4);
    HandleBoardKeyAction(nav, cfg, BoardKeyAction::BoardNextTab);
    CHECK(cfg.boardTab == 0);
}

void TestSettingsOffscreenImGuiRender() {
    IMGUI_CHECKVERSION();
    ImGuiContext* ctx = ImGui::CreateContext();
    CHECK(ctx != nullptr);

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
    io.DeltaTime = 1.0f / 60.0f;
    unsigned char* texPixels = nullptr;
    int texW = 0, texH = 0;
    io.Fonts->GetTexDataAsRGBA32(&texPixels, &texW, &texH);
    CHECK(texPixels != nullptr && texW > 0 && texH > 0);

    UiFonts fonts{};
    fonts.regular = ImGui::GetFont();
    fonts.bold = ImGui::GetFont();
    fonts.small = ImGui::GetFont();

    Config cfg;
    cfg.hotkeyToggleMinimap = cfg.hotkeyToggleSettings;  // exercise duplicate badge path
    BoardNavState nav;
    OpenSettingsBoardTab(nav, cfg);

    // Render across all 6 categories, themes, scrolled view, and hotkey capture mode
    for (int cat = 0; cat < kConfigCategoryCount; ++cat) {
        cfg.colorTheme = cat % 3;
        nav.settings.categoryIndex = cat;
        nav.settings.rowIndex = (cat == 1) ? 14 : (cat == 4 ? 1 : 0);
        nav.settings.scrollOffset = (cat == 1) ? 8 : 0;
        nav.settings.capturingHotkey = (cat == 4);
        nav.settings.dirtyConfig = (cat % 2 == 1);

        ImGui::NewFrame();
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const int vtxBefore = dl->VtxBuffer.Size;
        const int idxBefore = dl->IdxBuffer.Size;

        DrawSettingsBoardTab(dl, ImVec2(420.0f, 260.0f), ImVec2(1500.0f, 820.0f), cfg, nav, fonts,
                             1.15f, 0);

        const int vtxGen = dl->VtxBuffer.Size - vtxBefore;
        const int idxGen = dl->IdxBuffer.Size - idxBefore;
        CHECK(vtxGen > 100);
        CHECK(idxGen > 150);

        for (int vi = vtxBefore; vi < dl->VtxBuffer.Size; ++vi) {
            CHECK(std::isfinite(dl->VtxBuffer[vi].pos.x));
            CHECK(std::isfinite(dl->VtxBuffer[vi].pos.y));
        }

        ImGui::EndFrame();
    }

    ImGui::DestroyContext(ctx);
}

void TestGamepadChordTracker() {
    GamepadChordTracker tracker(0.22);

    // Secondary buttons without LB must NEVER trigger
    CHECK(tracker.Update(kGamepadDpadUp, 1.00) == GamepadChord::None);
    CHECK(tracker.Update(kGamepadBack, 1.05) == GamepadChord::None);
    CHECK(tracker.Update(0, 1.10) == GamepadChord::None);

    // Hold secondary first, THEN press LB -> must NOT accidentally trigger
    CHECK(tracker.Update(kGamepadDpadUp, 1.20) == GamepadChord::None);
    CHECK(tracker.Update(kGamepadLeftShoulder | kGamepadDpadUp, 1.25) == GamepadChord::None);
    CHECK(tracker.Update(0, 1.30) == GamepadChord::None);

    // Test all 5 LB chords with hold-spam protection
    struct Case {
        uint16_t btn;
        GamepadChord expected;
    };
    const Case cases[5] = {
        {kGamepadDpadUp, GamepadChord::CycleMinimapZoom},
        {kGamepadDpadDown, GamepadChord::CycleHudPreset},
        {kGamepadDpadRight, GamepadChord::TogglePlanLock},
        {kGamepadDpadLeft, GamepadChord::ToggleDrawerPeek},
        {kGamepadBack, GamepadChord::ToggleDispatchBoard},
    };

    double t = 2.0;
    for (const Case& tc : cases) {
        // Hold LB first
        CHECK(tracker.Update(kGamepadLeftShoulder, t) == GamepadChord::None);
        t += 0.05;
        // Tap secondary -> fires once
        CHECK(tracker.Update(static_cast<uint16_t>(kGamepadLeftShoulder | tc.btn), t) ==
              tc.expected);
        // Holding across multiple frames never spams
        for (int hold = 0; hold < 5; ++hold) {
            t += 0.10;
            CHECK(tracker.Update(static_cast<uint16_t>(kGamepadLeftShoulder | tc.btn), t) ==
                  GamepadChord::None);
        }
        // Release secondary
        t += 0.05;
        CHECK(tracker.Update(kGamepadLeftShoulder, t) == GamepadChord::None);
        t += 0.30;
    }

    // Debounce check: quick release + bounce within < 0.22s must be suppressed
    CHECK(tracker.Update(kGamepadLeftShoulder, 10.00) == GamepadChord::None);
    CHECK(tracker.Update(kGamepadLeftShoulder | kGamepadDpadUp, 10.05) ==
          GamepadChord::CycleMinimapZoom);
    CHECK(tracker.Update(kGamepadLeftShoulder, 10.09) == GamepadChord::None);
    CHECK(tracker.Update(kGamepadLeftShoulder | kGamepadDpadUp, 10.12) == GamepadChord::None);
    // After debounce expires, re-tap fires cleanly
    CHECK(tracker.Update(kGamepadLeftShoulder, 10.25) == GamepadChord::None);
    CHECK(tracker.Update(kGamepadLeftShoulder | kGamepadDpadUp, 10.30) ==
          GamepadChord::CycleMinimapZoom);

    // Disabled flag suppresses chords cleanly and does not trigger on re-enable
    CHECK(tracker.Update(kGamepadLeftShoulder, 11.00, false) == GamepadChord::None);
    CHECK(tracker.Update(kGamepadLeftShoulder | kGamepadDpadDown, 11.05, false) ==
          GamepadChord::None);
    CHECK(tracker.Update(kGamepadLeftShoulder | kGamepadDpadDown, 11.10, true) ==
          GamepadChord::None);

    // Disconnect resets previous button mask so reconnecting works cleanly
    CHECK(tracker.UpdateConnection(false, 0, 12.00) == GamepadChord::None);
    CHECK(tracker.UpdateConnection(true, kGamepadLeftShoulder | kGamepadBack, 12.10) ==
          GamepadChord::ToggleDispatchBoard);

    // XInputPoller safe no-op on Linux
    XInputPoller poller;
    uint16_t btns = 0xFFFF;
    CHECK(!poller.PollButtons(btns, 0));
    CHECK(btns == 0);
    CHECK(poller.PollChord(tracker, 13.00) == GamepadChord::None);
    poller.Shutdown();
}

void TestHotkeyCaptureEdgeDetector() {
    HotkeyCaptureEdgeDetector det;
    bool down[256]{};
    // Enter is still physically held when capture mode opens (the normal Enter->capture path).
    down[0x0D] = true;
    CHECK(det.Poll(down) == 0);  // first poll primes from held keys
    CHECK(det.Poll(down) == 0);  // held Enter must not be captured
    down[0x0D] = false;
    CHECK(det.Poll(down) == 0);  // release clears the edge tracker
    down[0x0D] = true;
    CHECK(det.Poll(down) == 0x0D);  // deliberate re-press is captured

    // Any key held while entering capture (e.g. 'W' while driving) is ignored until re-pressed.
    det.Reset();
    bool heldW[256]{};
    heldW['W'] = true;
    CHECK(det.Poll(heldW) == 0);
    CHECK(det.Poll(heldW) == 0);
    bool pressK[256]{};
    pressK[0x12] = true;  // Alt held
    pressK['K'] = true;   // new key pressed while another key remains held
    CHECK(det.Poll(pressK) == 'K');

    // Non-bindable modifier edges are ignored but still consumed.
    det.Reset();
    bool modOnly[256]{};
    CHECK(det.Poll(modOnly) == 0);
    modOnly[0x12] = true;
    CHECK(det.Poll(modOnly) == 0);
    bool modAndF9[256]{};
    modAndF9[0x12] = true;
    modAndF9[0x78] = true;
    CHECK(det.Poll(modAndF9) == 0x78);
}

void TestBoardKeySwallowPredicates() {
    // Board closed: never swallow
    CHECK(!ShouldSwallowBoardKey(true, 0x1B, false, kBoardTabSettings, false, false, false));
    CHECK(!ShouldSwallowBoardChar(0x1B, false, kBoardTabSettings, false, false, false));

    // Key-up must never be swallowed (prevents stuck keys in SnowRunner)
    CHECK(!ShouldSwallowBoardKey(false, 0x1B, true, kBoardTabSettings, false, false, false));
    CHECK(!ShouldSwallowBoardKey(false, 'F', true, kBoardTabMissions, false, false, false));

    // Alt/Ctrl combos (Alt+Tab, Alt+F4, Ctrl+C) & standalone modifiers always pass through
    CHECK(!ShouldSwallowBoardKey(true, 0x09, true, kBoardTabSettings, false, true, false));
    CHECK(!ShouldSwallowBoardKey(true, 0x73, true, kBoardTabSettings, true, true, false));
    CHECK(!ShouldSwallowBoardKey(true, 0x10, true, kBoardTabSettings, true, false, false));
    CHECK(!ShouldSwallowBoardKey(true, 0x12, true, kBoardTabSettings, true, false, false));

    // Settings tab: swallow Esc/Arrows/Tab/Enter/Back/Del/1..6, pass WASD driving keys
    CHECK(ShouldSwallowBoardKey(true, 0x1B, true, kBoardTabSettings, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x26, true, kBoardTabSettings, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x0D, true, kBoardTabSettings, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, '3', true, kBoardTabSettings, false, false, false));
    CHECK(!ShouldSwallowBoardKey(true, 'W', true, kBoardTabSettings, false, false, false));
    CHECK(ShouldSwallowBoardChar('3', true, kBoardTabSettings, false, false, false));
    CHECK(!ShouldSwallowBoardChar('w', true, kBoardTabSettings, false, false, false));

    // Missions tab: swallow 'F' filter key, Backspace, Enter, Space and arrow navigation,
    // pass '1' (driving keys must only be swallowed when the board actually consumes them)
    CHECK(ShouldSwallowBoardKey(true, 'F', true, kBoardTabMissions, false, false, false));
    CHECK(ShouldSwallowBoardChar('f', true, kBoardTabMissions, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x26, true, kBoardTabMissions, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x28, true, kBoardTabMissions, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x25, true, kBoardTabMissions, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x27, true, kBoardTabMissions, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x0D, true, kBoardTabMissions, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x20, true, kBoardTabMissions, false, false, false));
    CHECK(ShouldSwallowBoardChar(' ', true, kBoardTabMissions, false, false, false));
    CHECK(!ShouldSwallowBoardKey(true, '1', true, kBoardTabMissions, false, false, false));

    // Tab 0 (Route & Cargo Builder): swallow Up/Down/Left/Right/Enter/Space/H/S, pass W/A/D
    CHECK(ShouldSwallowBoardKey(true, 0x26, true, kBoardTabCargoGrid, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x28, true, kBoardTabCargoGrid, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x25, true, kBoardTabCargoGrid, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x27, true, kBoardTabCargoGrid, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x0D, true, kBoardTabCargoGrid, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x20, true, kBoardTabCargoGrid, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 'H', true, kBoardTabCargoGrid, false, false, false));
    CHECK(ShouldSwallowBoardKey(true, 'S', true, kBoardTabCargoGrid, false, false, false));
    CHECK(ShouldSwallowBoardChar('h', true, kBoardTabCargoGrid, false, false, false));
    CHECK(ShouldSwallowBoardChar('s', true, kBoardTabCargoGrid, false, false, false));
    CHECK(!ShouldSwallowBoardKey(true, 'W', true, kBoardTabCargoGrid, false, false, false));

    // Hotkey capture mode: swallow bindable keys (including 'W') and Esc
    CHECK(ShouldSwallowBoardKey(true, 'W', true, kBoardTabSettings, true, false, false));
    CHECK(ShouldSwallowBoardKey(true, 0x1B, true, kBoardTabSettings, true, false, false));
    CHECK(ShouldSwallowBoardChar('w', true, kBoardTabSettings, true, false, false));

    // Alt+<route key> chord swallowing (prevents Alt+M/Alt+K from opening game Map or leaking)
    CHECK(ShouldSwallowAltRouteKey(true, 'K', true, false, 'K', 'B'));
    CHECK(ShouldSwallowAltRouteKey(true, 'M', true, false, 'M', 'B'));
    CHECK(ShouldSwallowAltRouteKey(true, '1', true, false, 'K', 'B'));
    CHECK(ShouldSwallowAltRouteKey(true, '4', true, false, 'K', 'B'));
    CHECK(ShouldSwallowAltRouteKey(true, 'A', true, false, 'K', 'B'));
    CHECK(ShouldSwallowAltRouteKey(true, 'L', true, false, 'K', 'B'));
    CHECK(ShouldSwallowAltRouteKey(true, 'C', true, false, 'K', 'B'));
    CHECK(ShouldSwallowAltRouteKey(true, 'B', true, false, 'K', 'B'));
    CHECK(ShouldSwallowAltRouteChar('k', true, false, 'K', 'B'));
    CHECK(ShouldSwallowAltRouteChar('a', true, false, 'K', 'B'));
    // Key-up, non-Alt, Ctrl+Alt, Alt+Tab, Alt+F4, and unbound Alt+M (when K is bound) pass through
    CHECK(!ShouldSwallowAltRouteKey(false, 'K', true, false, 'K', 'B'));
    CHECK(!ShouldSwallowAltRouteKey(true, 'K', false, false, 'K', 'B'));
    CHECK(!ShouldSwallowAltRouteKey(true, 'K', true, true, 'K', 'B'));
    CHECK(!ShouldSwallowAltRouteKey(true, 0x09, true, false, 'K', 'B'));  // Alt+Tab
    CHECK(!ShouldSwallowAltRouteKey(true, 0x73, true, false, 'K', 'B'));  // Alt+F4
    CHECK(!ShouldSwallowAltRouteKey(true, 'M', true, false, 'K', 'B'));   // M now free for game!
}

}  // namespace

int main() {
    TestSchemaIntegrity();
    TestIniRoundTripParity();
    TestLegacyAliasesAndClamping();
    TestFormattingSteppingAndConflicts();
    TestBoardKeyboardNavigation();
    TestSettingsOffscreenImGuiRender();
    TestGamepadChordTracker();
    TestHotkeyCaptureEdgeDetector();
    TestBoardKeySwallowPredicates();

    if (g_failures > 0) {
        std::fprintf(stderr, "FAILED: %d/%d checks failed.\n", g_failures, g_checks);
        return 1;
    }
    std::printf("PASS: %d/%d checks passed (config schema, INI parity, keyboard Settings UI, gamepad chords).\n",
                g_checks, g_checks);
    return 0;
}
