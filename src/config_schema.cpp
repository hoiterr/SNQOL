// SPDX-License-Identifier: MIT
#include "config_schema.h"

#include "hud_state.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <locale>
#include <sstream>
#include <unordered_map>

namespace {

std::string_view TrimView(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string_view StripInlineComment(std::string_view sv) noexcept {
    for (size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == '#' || sv[i] == ';') {
            return TrimView(sv.substr(0, i));
        }
    }
    return TrimView(sv);
}

std::string LowerAscii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    for (size_t i = 0; i < sv.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(sv[i]);
        out[i] = static_cast<char>((c >= 'A' && c <= 'Z') ? (c + 32) : c);
    }
    return out;
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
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

bool ParseBoolStrict(std::string_view value, bool& out) noexcept {
    const std::string v = LowerAscii(StripInlineComment(value));
    if (v == "1" || v == "true" || v == "yes" || v == "on") {
        out = true;
        return true;
    }
    if (v == "0" || v == "false" || v == "no" || v == "off") {
        out = false;
        return true;
    }
    return false;
}

bool ParseIntStrict(std::string_view value, int& out) noexcept {
    const std::string t(StripInlineComment(value));
    if (t.empty()) return false;
    char* end = nullptr;
    const long v = std::strtol(t.c_str(), &end, 0);
    if (end == t.c_str() || *end != '\0') return false;
    if (v < -2147483647L - 1L || v > 2147483647L) return false;
    out = static_cast<int>(v);
    return true;
}

bool ParseFloatStrict(std::string_view value, float& out) {
    const std::string t(StripInlineComment(value));
    if (t.empty()) return false;
    std::istringstream iss(t);
    iss.imbue(std::locale::classic());
    float v = 0.0f;
    iss >> v;
    if (iss.fail() || !iss.eof() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

std::string SerializeFloatClean(float value) {
    if (!std::isfinite(value)) value = 0.0f;
    if (value == 0.0f) value = 0.0f;  // normalize -0.0f
    // Prefer shortest clean representation (6, then 7, then 9 digits) that round-trips bit-exact.
    static constexpr int kPrecisions[3] = {6, 7, 9};
    for (int prec : kPrecisions) {
        std::ostringstream oss;
        oss.imbue(std::locale::classic());
        oss << std::setprecision(prec) << value;
        const std::string cand = oss.str();
        float parsed = 0.0f;
        if (prec == 9 || (ParseFloatStrict(cand, parsed) && parsed == value)) {
            return cand;
        }
    }
    return "0";
}

template <bool Config::*Member>
ConfigFieldDesc MakeBoolField(const char* iniKey, std::initializer_list<const char*> aliases,
                              ConfigCategory category, const char* label, const char* desc) {
    ConfigFieldDesc f;
    f.iniKey = iniKey;
    f.legacyAliases.assign(aliases.begin(), aliases.end());
    f.category = category;
    f.label = label;
    f.description = desc;
    f.kind = ConfigFieldKind::Bool;
    f.minVal = 0.0f;
    f.maxVal = 1.0f;
    f.step = 1.0f;
    f.getBool = [](const Config& c) -> bool { return c.*Member; };
    f.setBool = [](Config& c, bool v) { c.*Member = v; };
    return f;
}

template <int Config::*Member>
ConfigFieldDesc MakeIntField(const char* iniKey, std::initializer_list<const char*> aliases,
                             ConfigCategory category, const char* label, const char* desc,
                             int minVal, int maxVal, int step,
                             ConfigValueFormat fmt = ConfigValueFormat::Default) {
    ConfigFieldDesc f;
    f.iniKey = iniKey;
    f.legacyAliases.assign(aliases.begin(), aliases.end());
    f.category = category;
    f.label = label;
    f.description = desc;
    f.kind = ConfigFieldKind::Int;
    f.minVal = static_cast<float>(minVal);
    f.maxVal = static_cast<float>(maxVal);
    f.step = static_cast<float>(step);
    f.valueFormat = fmt;
    f.getInt = [](const Config& c) -> int { return c.*Member; };
    f.setInt = [](Config& c, int v) { c.*Member = v; };
    return f;
}

template <int Config::*Member>
ConfigFieldDesc MakeEnumField(const char* iniKey, std::initializer_list<const char*> aliases,
                              ConfigCategory category, const char* label, const char* desc,
                              std::initializer_list<const char*> enumLabels) {
    ConfigFieldDesc f;
    f.iniKey = iniKey;
    f.legacyAliases.assign(aliases.begin(), aliases.end());
    f.category = category;
    f.label = label;
    f.description = desc;
    f.kind = ConfigFieldKind::Enum;
    f.enumLabels.assign(enumLabels.begin(), enumLabels.end());
    f.minVal = 0.0f;
    f.maxVal = f.enumLabels.empty() ? 0.0f : static_cast<float>(f.enumLabels.size() - 1);
    f.step = 1.0f;
    f.getInt = [](const Config& c) -> int { return c.*Member; };
    f.setInt = [](Config& c, int v) { c.*Member = v; };
    return f;
}

template <float Config::*Member>
ConfigFieldDesc MakeFloatField(const char* iniKey, std::initializer_list<const char*> aliases,
                               ConfigCategory category, const char* label, const char* desc,
                               float minVal, float maxVal, float step,
                               ConfigValueFormat fmt = ConfigValueFormat::Default) {
    ConfigFieldDesc f;
    f.iniKey = iniKey;
    f.legacyAliases.assign(aliases.begin(), aliases.end());
    f.category = category;
    f.label = label;
    f.description = desc;
    f.kind = ConfigFieldKind::Float;
    f.minVal = minVal;
    f.maxVal = maxVal;
    f.step = step;
    f.valueFormat = fmt;
    f.getFloat = [](const Config& c) -> float { return c.*Member; };
    f.setFloat = [](Config& c, float v) { c.*Member = v; };
    return f;
}

template <int Config::*Member>
ConfigFieldDesc MakeHotkeyField(const char* iniKey, std::initializer_list<const char*> aliases,
                                ConfigCategory category, const char* label, const char* desc,
                                bool isAltChord = false) {
    ConfigFieldDesc f;
    f.iniKey = iniKey;
    f.legacyAliases.assign(aliases.begin(), aliases.end());
    f.category = category;
    f.label = label;
    f.description = desc;
    f.kind = ConfigFieldKind::Hotkey;
    f.minVal = 0.0f;
    f.maxVal = 255.0f;
    f.step = 1.0f;
    f.isAltChord = isAltChord;
    f.getInt = [](const Config& c) -> int { return c.*Member; };
    f.setInt = [](Config& c, int v) { c.*Member = v; };
    return f;
}

std::vector<ConfigFieldDesc> BuildConfigSchema() {
    using C = ConfigCategory;
    using F = ConfigValueFormat;
    std::vector<ConfigFieldDesc> fields;
    fields.reserve(90);

    // -------------------------------------------------------------------------
    // 1. Layout & Display (19 fields)
    // -------------------------------------------------------------------------
    fields.push_back(MakeEnumField<&Config::hudPreset>(
        "HudPreset", {}, C::LayoutDisplay, "HUD Density Preset",
        "Controls overall HUD density while driving (cycle live with F2).",
        {"Full", "Focused", "Minimal", "Hidden"}));

    fields.push_back(MakeEnumField<&Config::colorTheme>(
        "ColorTheme", {}, C::LayoutDisplay, "Color Theme",
        "Switches HUD palette for accessibility and bright snow visibility.",
        {"Industrial Default", "Colorblind-Safe", "High-Contrast Snow"}));

    fields.push_back(MakeFloatField<&Config::hudScale>(
        "HudScale", {}, C::LayoutDisplay, "HUD Scale Multiplier",
        "Global UI scale multiplier applied on top of display resolution scaling.",
        0.70f, 1.75f, 0.05f, F::MultiplierX));

    fields.push_back(MakeFloatField<&Config::hudMaxAspect>(
        "HudMaxAspect", {}, C::LayoutDisplay, "Ultrawide Safe-Zone",
        "Clamps HUD edge cards into a centered aspect safe-zone (0 = full monitor width).",
        0.0f, 4.0f, 0.10f, F::AspectRatio));

    fields.push_back(MakeFloatField<&Config::opacity>(
        "Opacity", {}, C::LayoutDisplay, "Overlay Opacity",
        "Master transparency multiplier for minimap and HUD panels.",
        0.20f, 1.00f, 0.05f, F::Percent));

    fields.push_back(MakeBoolField<&Config::frostedGlass>(
        "FrostedGlass", {}, C::LayoutDisplay, "Frosted Glass Backdrop",
        "Uses live DX11 blurred backdrop behind HUD cards and modal panels."));

    fields.push_back(MakeBoolField<&Config::autoHideInMenus>(
        "AutoHideInMenus", {}, C::LayoutDisplay, "Auto-Hide in Menus & Map",
        "Automatically hides driving HUD over the game map, garage, pause, and photo screens."));

    fields.push_back(MakeBoolField<&Config::showStatus>(
        "ShowStatus", {}, C::LayoutDisplay, "Compass Tape & Status Bar",
        "Shows top compass strip with heading, landmark bearings, and speed."));

    fields.push_back(MakeBoolField<&Config::showQuestPanel>(
        "ShowQuestPanel", {}, C::LayoutDisplay, "Co-Driver & Cargo Panel",
        "Shows active mission objective, route ETA, and rig cargo rack schematic."));

    fields.push_back(MakeBoolField<&Config::showNearbyNeeds>(
        "ShowNearbyNeeds", {}, C::LayoutDisplay, "Stopped Dispatch Drawer",
        "Shows nearby quick-win jobs and warehouse stock when stopped or peeked."));

    fields.push_back(MakeBoolField<&Config::showInstruments>(
        "ShowInstruments", {}, C::LayoutDisplay, "Tilt & Pitch Instruments",
        "Shows vehicle roll/pitch inclinometer and dynamic tip-over warnings."));

    fields.push_back(MakeBoolField<&Config::showMinimapHud>(
        "ShowMinimapHud", {}, C::LayoutDisplay, "Minimap Telemetry Readout",
        "Shows zoom scale, heading mode, and fuel range beneath the minimap."));

    fields.push_back(MakeBoolField<&Config::showPositionCoords>(
        "ShowPositionCoords", {}, C::LayoutDisplay, "Show World Coordinates",
        "Displays raw truck world X/Z coordinates on the minimap HUD."));

    fields.push_back(MakeBoolField<&Config::showLogisticsBoard>(
        "ShowLogisticsBoard", {}, C::LayoutDisplay, "Open Board on Launch",
        "Starts with the full-screen Dispatch Board visible."));

    fields.push_back(MakeEnumField<&Config::boardTab>(
        "BoardTab", {}, C::LayoutDisplay, "Dispatch Board Tab",
        "Active tab inside the Dispatch Board (switch with [ and ]).",
        {"Cargo Grid", "Missions", "Fleet", "Legend & Keys", "Settings"}));

    fields.push_back(MakeEnumField<&Config::minimapCorner>(
        "MinimapCorner", {}, C::LayoutDisplay, "Minimap Corner",
        "Anchors the minimap to one of the four screen corners.",
        {"Top-Right", "Top-Left", "Bottom-Right", "Bottom-Left"}));

    fields.push_back(MakeFloatField<&Config::minimapMargin>(
        "MinimapMargin", {}, C::LayoutDisplay, "Minimap Edge Margin",
        "Horizontal/vertical inset from the screen edge in 1080p reference pixels.",
        0.0f, 400.0f, 4.0f, F::Pixels));

    fields.push_back(MakeFloatField<&Config::topClearance>(
        "TopClearance", {}, C::LayoutDisplay, "Top Safe Clearance",
        "Minimum top clearance so top-edge HUD or FPS overlays stay unobstructed.",
        0.0f, 300.0f, 4.0f, F::Pixels));

    fields.push_back(MakeFloatField<&Config::bottomClearance>(
        "BottomClearance", {}, C::LayoutDisplay, "Bottom Safe Clearance",
        "Raises bottom-right minimap clear of the game handbrake and gearbox HUD.",
        0.0f, 900.0f, 10.0f, F::Pixels));

    // -------------------------------------------------------------------------
    // 2. Minimap & Markers (24 fields)
    // -------------------------------------------------------------------------
    fields.push_back(MakeBoolField<&Config::minimapEnabled>(
        "MinimapEnabled", {}, C::MinimapMarkers, "Enable Minimap",
        "Master toggle for the live radar minimap overlay."));

    fields.push_back(MakeIntField<&Config::minimapSize>(
        "MinimapSize", {}, C::MinimapMarkers, "Minimap Size",
        "Minimap diameter/width in 1080p reference pixels.",
        160, 800, 16, F::Pixels));

    fields.push_back(MakeEnumField<&Config::minimapZoomStep>(
        "MinimapZoomStep", {}, C::MinimapMarkers, "Minimap Zoom Mode",
        "Cycles between cruising auto-zoom, regional overview, and full-map tactical.",
        {"Cruising (Auto)", "Regional (520m)", "Full-Map Tactical"}));

    fields.push_back(MakeFloatField<&Config::zoomMeters>(
        "ZoomMeters", {}, C::MinimapMarkers, "Cruising Zoom Radius",
        "Half-extent of the minimap in world meters during Cruising zoom mode.",
        40.0f, 1200.0f, 20.0f, F::Meters));

    fields.push_back(MakeBoolField<&Config::circularMinimap>(
        "CircularMinimap", {}, C::MinimapMarkers, "Circular Radar Frame",
        "Renders the minimap inside a circular bezel instead of a square frame."));

    fields.push_back(MakeBoolField<&Config::rotateWithPlayer>(
        "RotateWithPlayer", {}, C::MinimapMarkers, "Heading-Up Rotation",
        "Rotates the minimap to match truck heading instead of fixed North-Up."));

    fields.push_back(MakeBoolField<&Config::smoothHeading>(
        "SmoothHeading", {}, C::MinimapMarkers, "Smooth Heading Damping",
        "Applies exponential smoothing to minimap rotation during rough terrain jolts."));

    fields.push_back(MakeFloatField<&Config::markerScale>(
        "MarkerScale", {}, C::MinimapMarkers, "Marker Icon Scale",
        "Scales zone icons and objective pins drawn on the minimap.",
        0.50f, 2.00f, 0.10f, F::MultiplierX));

    fields.push_back(MakeBoolField<&Config::showMinimapLabels>(
        "ShowMinimapLabels", {}, C::MinimapMarkers, "Minimap Zone Labels",
        "Shows compact text labels next to key depots and objective pins."));

    fields.push_back(MakeBoolField<&Config::showBreadcrumbs>(
        "ShowBreadcrumbs", {}, C::MinimapMarkers, "Mud & Tilt Breadcrumbs",
        "Draws a driven trail highlighting deep mud drags and steep roll angles."));

    fields.push_back(MakeBoolField<&Config::showWaypoints>(
        "ShowWaypoints", {}, C::MinimapMarkers, "Show In-Game Waypoints",
        "Plots player-placed SnowRunner map waypoints onto the minimap."));

    fields.push_back(MakeBoolField<&Config::focusTrackedJob>(
        "FocusTrackedJob", {}, C::MinimapMarkers, "Focus Tracked Job Pins",
        "Dims unrelated service markers while a job is actively tracked."));

    fields.push_back(MakeBoolField<&Config::hideCompletedMarkers>(
        "HideCompletedMarkers", {}, C::MinimapMarkers, "Hide Completed Markers",
        "Hides discovered watchtowers, collected upgrades, and finished tasks."));

    fields.push_back(MakeBoolField<&Config::showQuestZones>(
        "ShowQuestZones", {}, C::MinimapMarkers, "Quest Objective Zones",
        "Shows active mission delivery, pickup, and visit zones."));

    fields.push_back(MakeBoolField<&Config::showPickup>(
        "ShowPickup", {}, C::MinimapMarkers, "Cargo Pickup Depots",
        "Shows warehouses, lumber mills, and cargo pickup stations."));

    fields.push_back(MakeBoolField<&Config::showDropoff>(
        "ShowDropoff", {}, C::MinimapMarkers, "Cargo Dropoff Zones",
        "Shows unloading and delivery zones on the minimap."));

    fields.push_back(MakeBoolField<&Config::showGarage>(
        "ShowGarage", {}, C::MinimapMarkers, "Garage Markers",
        "Shows garage and recovery entrance markers."));

    fields.push_back(MakeBoolField<&Config::showFuel>(
        "ShowFuel", {}, C::MinimapMarkers, "Fuel Stations",
        "Shows fuel station and refuel point markers."));

    fields.push_back(MakeBoolField<&Config::showTrailer>(
        "ShowTrailer", {}, C::MinimapMarkers, "Trailer Stores",
        "Shows trailer store and service markers."));

    fields.push_back(MakeBoolField<&Config::showWatchpoint>(
        "ShowWatchpoint", {}, C::MinimapMarkers, "Watchtowers",
        "Shows watchpoint tower markers."));

    fields.push_back(MakeBoolField<&Config::showUpgrade>(
        "ShowUpgrade", {}, C::MinimapMarkers, "Upgrade Locations",
        "Shows vehicle upgrade pickup markers."));

    fields.push_back(MakeBoolField<&Config::showGateway>(
        "ShowGateway", {}, C::MinimapMarkers, "Map Gateways",
        "Shows tunnel/portal gateways connecting neighboring region maps."));

    fields.push_back(MakeBoolField<&Config::showTaskGiver>(
        "ShowTaskGiver", {}, C::MinimapMarkers, "Task Givers",
        "Shows roadside task activation zones."));

    fields.push_back(MakeBoolField<&Config::showContractGiver>(
        "ShowContractGiver", {}, C::MinimapMarkers, "Contract Givers",
        "Shows contract activation markers when present on the map."));

    // -------------------------------------------------------------------------
    // 3. Logistics & Routing (10 fields)
    // -------------------------------------------------------------------------
    fields.push_back(MakeEnumField<&Config::drawerTriggerMode>(
        "DrawerTriggerMode", {}, C::LogisticsRouting, "Dispatch Drawer Trigger",
        "Controls when the Stopped Dispatch Drawer slides open automatically.",
        {"Handbrake / Smart Dwell", "Legacy Speed < 3 km/h", "Manual Peek Only"}));

    fields.push_back(MakeIntField<&Config::routeSlotBudget>(
        "RouteSlotBudget", {}, C::LogisticsRouting, "Default Cargo Slot Budget",
        "Fixed cargo bed + trailer slots for route bundling when RouteSlotBudgetManual=1 (0 = Unlimited).",
        0, 16, 1, F::Slots));

    fields.push_back(MakeBoolField<&Config::routeSlotBudgetManual>(
        "RouteSlotBudgetManual", {}, C::LogisticsRouting, "Manual Slot Budget Override",
        "Use the fixed RouteSlotBudget value instead of auto-adopting live rig capacity."));

    fields.push_back(MakeEnumField<&Config::routeMode>(
        "RouteMode", {}, C::LogisticsRouting, "Routing Optimization Mode",
        "Mission Completion optimizes tasks along the road; Bulk Hauling loads max cargo at one hub for multi-drop & future pre-staging (Alt+K).",
        {"Mission Completion", "Bulk Hauling"}));

    fields.push_back(MakeEnumField<&Config::haulScope>(
        "HaulScope", {}, C::LogisticsRouting, "Bulk Hauling Scope",
        "Controls which future demands Bulk Hauling loads for: Open + Future Stages, Open Only, or Include Locked Pre-Stage.",
        {"Open + Future Stages", "Open Missions Only", "Include Locked Pre-Stage"}));

    fields.push_back(MakeFloatField<&Config::bridgeFirstDetourMeters>(
        "BridgeFirstDetourMeters", {}, C::LogisticsRouting, "Bridge-First Min Detour",
        "Minimum detour distance saved before suggesting a bridge/roadblock repair first.",
        0.0f, 3000.0f, 50.0f, F::Meters));

    fields.push_back(MakeBoolField<&Config::showRouteHazards>(
        "ShowRouteHazards", {}, C::LogisticsRouting, "Route Surface & Mud Hazards",
        "Shows tarmac/dirt/mud breakdown and upcoming bog alerts along the active route."));

    fields.push_back(MakeBoolField<&Config::showUnacceptedQuests>(
        "ShowUnacceptedQuests", {}, C::LogisticsRouting, "Include Unaccepted Tasks",
        "Includes nearby unaccepted tasks when suggesting quick-win bundles."));

    fields.push_back(MakeFloatField<&Config::nearbyRadiusMeters>(
        "NearbyRadiusMeters", {}, C::LogisticsRouting, "Nearby Job Scan Radius",
        "Maximum distance from the truck for nearby quick-win job suggestions.",
        100.0f, 3000.0f, 20.0f, F::Meters));

    fields.push_back(MakeFloatField<&Config::routeCorridorMeters>(
        "RouteCorridorMeters", {}, C::LogisticsRouting, "Route Corridor Width",
        "Lateral distance from the planned path considered 'along the way'.",
        50.0f, 1000.0f, 20.0f, F::Meters));

    fields.push_back(MakeFloatField<&Config::warehouseAlertMeters>(
        "WarehouseAlertMeters", {}, C::LogisticsRouting, "Warehouse Proximity Alert",
        "Distance threshold for pass-by warehouse pickup reminders.",
        50.0f, 1000.0f, 20.0f, F::Meters));

    fields.push_back(MakeFloatField<&Config::gatewayAlertMeters>(
        "GatewayAlertMeters", {}, C::LogisticsRouting, "Gateway Proximity Alert",
        "Distance threshold for cross-map gateway cargo checklists.",
        50.0f, 1000.0f, 20.0f, F::Meters));

    fields.push_back(MakeFloatField<&Config::overpackRadiusMeters>(
        "OverpackRadiusMeters", {}, C::LogisticsRouting, "Overpack Detection Radius",
        "Radius around the truck scanned for loose/unpacked overpacked cargo.",
        8.0f, 80.0f, 2.0f, F::Meters));

    // -------------------------------------------------------------------------
    // 4. Automation & Assist (5 fields)
    // -------------------------------------------------------------------------
    fields.push_back(MakeBoolField<&Config::gamepadChordsEnabled>(
        "GamepadChordsEnabled", {}, C::AutomationAssist, "XInput Gamepad LB Chords",
        "Enables read-only LB + D-Pad/Back controller chords for zoom, presets, lock, and board."));

    fields.push_back(MakeBoolField<&Config::winchAssistEnabled>(
        "WinchAssistEnabled", {}, C::AutomationAssist, "Quick-Winch Hold Assist",
        "Experimental: while hold key is pressed, pulses QuickWinch scan code on cooldown."));

    fields.push_back(MakeHotkeyField<&Config::winchAssistHoldKey>(
        "WinchAssistHoldKey", {}, C::AutomationAssist, "Quick-Winch Hold Key",
        "Keyboard key held to trigger experimental Quick-Winch pulse assist."));

    fields.push_back(MakeIntField<&Config::winchQuickScan>(
        "WinchQuickScan", {}, C::AutomationAssist, "Quick-Winch Scan Code",
        "DirectInput hardware scan code sent for QuickWinch (0x21 = F).",
        0, 255, 1, F::HexByte));

    fields.push_back(MakeIntField<&Config::winchAssistIntervalMs>(
        "WinchAssistIntervalMs", {}, C::AutomationAssist, "Quick-Winch Interval",
        "Cooldown interval between Quick-Winch pulses while hold key is down.",
        100, 5000, 50, F::Milliseconds));

    // -------------------------------------------------------------------------
    // 5. Hotkeys (20 fields)
    // -------------------------------------------------------------------------
    fields.push_back(MakeHotkeyField<&Config::hotkeyToggleSettings>(
        "HotkeyToggleSettings", {}, C::Hotkeys, "Open Settings Tab",
        "Opens the Dispatch Board directly to this Settings tab (recommended over F12)."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyToggleBoard>(
        "HotkeyToggleBoard", {}, C::Hotkeys, "Toggle Dispatch Board",
        "Toggles the full-screen Dispatch Board (F12 conflicts with Steam screenshots)."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyBoardPrevTab>(
        "HotkeyBoardPrevTab", {"hotkey_board_prev_tab"}, C::Hotkeys, "Board Previous Tab",
        "Switches to the previous tab while the Dispatch Board is open."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyBoardNextTab>(
        "HotkeyBoardNextTab", {"hotkey_board_next_tab"}, C::Hotkeys, "Board Next Tab",
        "Switches to the next tab while the Dispatch Board is open."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyCyclePreset>(
        "HotkeyCyclePreset", {}, C::Hotkeys, "Cycle HUD Preset",
        "Cycles HUD density preset (Full -> Focused -> Minimal -> Hidden)."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyDrawerPeek>(
        "HotkeyDrawerPeek", {}, C::Hotkeys, "Peek Dispatch Drawer",
        "Manually peeks or dismisses the Stopped Dispatch Drawer at any speed."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyBundleBridge>(
        "HotkeyBundleBridge", {}, C::Hotkeys, "Bundle Bridge-First Job",
        "Pressed with Alt (Alt+Key) to bundle the advised Repair-Bridge-First quest.", true));

    fields.push_back(MakeHotkeyField<&Config::hotkeyCycleRouteMode>(
        "HotkeyCycleRouteMode", {}, C::Hotkeys, "Toggle Mission / Bulk Haul",
        "Pressed with Alt (Alt+Key) to toggle Mission Completion vs Bulk Hauling routing mode.",
        true));

    fields.push_back(MakeHotkeyField<&Config::hotkeyToggleMinimap>(
        "HotkeyToggleMinimap", {"hotkeytoggeminimap"}, C::Hotkeys, "Toggle Minimap",
        "Toggles the minimap radar overlay on or off."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyCycleZoom>(
        "HotkeyCycleZoom", {}, C::Hotkeys, "Cycle Minimap Zoom",
        "Cycles minimap zoom level (Cruising -> Regional 520m -> Full-Map Tactical)."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyZoomIn>(
        "HotkeyZoomIn", {}, C::Hotkeys, "Minimap Zoom In",
        "Zooms the minimap closer around the truck."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyZoomOut>(
        "HotkeyZoomOut", {}, C::Hotkeys, "Minimap Zoom Out",
        "Zooms the minimap further out for wider regional context."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyToggleRotate>(
        "HotkeyToggleRotate", {}, C::Hotkeys, "Toggle Heading-Up / North-Up",
        "Switches minimap orientation between Heading-Up and North-Up."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyCycleCorner>(
        "HotkeyCycleCorner", {}, C::Hotkeys, "Cycle Minimap Corner",
        "Moves the minimap between Top-Right, Top-Left, Bottom-Right, and Bottom-Left."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyToggleHud>(
        "HotkeyToggleHud", {}, C::Hotkeys, "Toggle Minimap Telemetry",
        "Toggles the zoom/fuel readout strip underneath the minimap."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyToggleStatus>(
        "HotkeyToggleStatus", {}, C::Hotkeys, "Toggle Compass Tape",
        "Toggles the top compass tape and landmark strip."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyToggleQuest>(
        "HotkeyToggleQuest", {}, C::Hotkeys, "Toggle Co-Driver Panel",
        "Toggles the Co-Driver objective & rig cargo bay card."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyToggleNearby>(
        "HotkeyToggleNearby", {}, C::Hotkeys, "Toggle Stopped Drawer",
        "Enables or disables the Stopped Dispatch Drawer."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyReload>(
        "HotkeyReload", {}, C::Hotkeys, "Reload VXNQRQoL.ini",
        "Reloads VXNQRQoL.ini live from disk without restarting the game."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyDump>(
        "HotkeyDump", {}, C::Hotkeys, "Dump Diagnostic Log",
        "Writes current memory, save, and logistics state to VXNQRQoL.log."));

    fields.push_back(MakeHotkeyField<&Config::hotkeyCapture>(
        "HotkeyCapture", {}, C::Hotkeys, "Capture Overlay PNG",
        "Saves a backbuffer screenshot (game + overlay) to VXNQRQoL-capture.png."));

    // -------------------------------------------------------------------------
    // 6. Calibration & Debug (8 fields)
    // -------------------------------------------------------------------------
    fields.push_back(MakeBoolField<&Config::mirrorMapX>(
        "MirrorMapX", {}, C::CalibrationDebug, "Mirror Map X Axis",
        "Mirrors world X coordinates to match SnowRunner map image orientation."));

    fields.push_back(MakeFloatField<&Config::waypointScale>(
        "WaypointScale", {}, C::CalibrationDebug, "Waypoint Scale Factor",
        "Conversion multiplier from save waypoint units to world meters (default 100).",
        1.0f, 1000.0f, 10.0f, F::Default));

    fields.push_back(MakeFloatField<&Config::mapOffsetX>(
        "MapOffsetX", {}, C::CalibrationDebug, "Map Offset X",
        "Calibration horizontal shift applied to the map image under the player.",
        -2000.0f, 2000.0f, 1.0f, F::Meters));

    fields.push_back(MakeFloatField<&Config::mapOffsetZ>(
        "MapOffsetZ", {}, C::CalibrationDebug, "Map Offset Z",
        "Calibration vertical shift applied to the map image under the player.",
        -2000.0f, 2000.0f, 1.0f, F::Meters));

    fields.push_back(MakeFloatField<&Config::headingOffsetDeg>(
        "HeadingOffsetDeg", {}, C::CalibrationDebug, "Heading Offset",
        "Calibration angular offset in degrees applied to player heading.",
        -180.0f, 180.0f, 1.0f, F::Degrees));

    fields.push_back(MakeIntField<&Config::dataDelayMs>(
        "DataDelayMs", {}, C::CalibrationDebug, "Map Load Startup Delay",
        "Delay after vehicle resolves before loading map texture (5000 ms verified safe).",
        0, 60000, 500, F::Milliseconds));

    fields.push_back(MakeBoolField<&Config::logPointers>(
        "LogPointers", {}, C::CalibrationDebug, "Log Memory Pointers",
        "Records resolved game pointer diagnostics to VXNQRQoL.log."));

    fields.push_back(MakeBoolField<&Config::captureOnStart>(
        "CaptureOnStart", {}, C::CalibrationDebug, "Capture PNG on Startup",
        "Diagnostic: automatically saves VXNQRQoL-capture.png shortly after launch."));

    return fields;
}

const std::unordered_map<std::string, size_t>& GetFieldLookupMap() {
    static const std::unordered_map<std::string, size_t> kMap = [] {
        std::unordered_map<std::string, size_t> m;
        const auto& fields = GetConfigFields();
        m.reserve(fields.size() * 2);
        for (size_t i = 0; i < fields.size(); ++i) {
            m[LowerAscii(fields[i].iniKey)] = i;
            for (const char* alias : fields[i].legacyAliases) {
                if (alias && *alias) {
                    m[LowerAscii(alias)] = i;
                }
            }
        }
        return m;
    }();
    return kMap;
}

const Config& DefaultConfigInstance() {
    static const Config kDefault{};
    return kDefault;
}

std::string FormatAspectRatioLabel(float v) {
    if (!std::isfinite(v) || v <= 0.01f) return "Full Width";
    if (std::fabs(v - 1.60f) <= 0.03f) return "16:10";
    if (std::fabs(v - 1.78f) <= 0.03f) return "16:9";
    if (v >= 2.30f && v <= 2.42f) return "21:9";
    if (std::fabs(v - 3.56f) <= 0.05f) return "32:9";
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%.2f:1", v);
    return buf;
}

}  // namespace

const char* ConfigCategoryName(ConfigCategory category) noexcept {
    switch (category) {
        case ConfigCategory::LayoutDisplay: return "Layout & Display";
        case ConfigCategory::MinimapMarkers: return "Minimap & Markers";
        case ConfigCategory::LogisticsRouting: return "Logistics & Routing";
        case ConfigCategory::AutomationAssist: return "Automation & Assist";
        case ConfigCategory::Hotkeys: return "Hotkeys";
        case ConfigCategory::CalibrationDebug: return "Calibration & Debug";
    }
    return "Layout & Display";
}

const char* ConfigCategoryShortName(ConfigCategory category) noexcept {
    switch (category) {
        case ConfigCategory::LayoutDisplay: return "Layout";
        case ConfigCategory::MinimapMarkers: return "Minimap";
        case ConfigCategory::LogisticsRouting: return "Logistics";
        case ConfigCategory::AutomationAssist: return "Assist";
        case ConfigCategory::Hotkeys: return "Hotkeys";
        case ConfigCategory::CalibrationDebug: return "Calibration";
    }
    return "Layout";
}

const char* ConfigCategoryDescription(ConfigCategory category) noexcept {
    switch (category) {
        case ConfigCategory::LayoutDisplay:
            return "Scale, ultrawide safe-zone, accessibility themes, and visible HUD cards.";
        case ConfigCategory::MinimapMarkers:
            return "Radar geometry, zoom tiers, breadcrumbs, and map icon filters.";
        case ConfigCategory::LogisticsRouting:
            return "Dispatch drawer trigger, cargo slot budget, bridge advisor, and scan radii.";
        case ConfigCategory::AutomationAssist:
            return "Optional XInput gamepad LB chords and experimental Quick-Winch hold assist.";
        case ConfigCategory::Hotkeys:
            return "Keyboard bindings with Steam F12 and duplicate-key conflict detection.";
        case ConfigCategory::CalibrationDebug:
            return "Map image alignment offsets, startup load delay, and diagnostics.";
    }
    return "";
}

const std::vector<ConfigFieldDesc>& GetConfigFields() {
    static const std::vector<ConfigFieldDesc> kFields = BuildConfigSchema();
    return kFields;
}

std::vector<const ConfigFieldDesc*> GetConfigFieldsForCategory(ConfigCategory category) {
    std::vector<const ConfigFieldDesc*> out;
    for (const auto& f : GetConfigFields()) {
        if (f.category == category) out.push_back(&f);
    }
    return out;
}

const ConfigFieldDesc* FindConfigField(std::string_view iniKeyOrAlias) {
    const std::string key = LowerAscii(TrimView(iniKeyOrAlias));
    if (key.empty()) return nullptr;
    const auto& map = GetFieldLookupMap();
    const auto it = map.find(key);
    if (it == map.end()) return nullptr;
    return &GetConfigFields()[it->second];
}

bool ApplyConfigIniLine(Config& cfg, std::string_view key, std::string_view value) {
    const ConfigFieldDesc* field = FindConfigField(key);
    if (!field) return false;

    switch (field->kind) {
        case ConfigFieldKind::Bool: {
            bool parsed = false;
            if (ParseBoolStrict(value, parsed) && field->setBool) {
                field->setBool(cfg, parsed);
            }
            return true;
        }
        case ConfigFieldKind::Int: {
            int parsed = 0;
            if (ParseIntStrict(value, parsed) && field->setInt) {
                const int lo = static_cast<int>(std::lround(field->minVal));
                const int hi = static_cast<int>(std::lround(field->maxVal));
                field->setInt(cfg, std::clamp(parsed, lo, hi));
            }
            return true;
        }
        case ConfigFieldKind::Enum: {
            if (!field->setInt) return true;
            const int hi = field->enumLabels.empty()
                               ? 0
                               : static_cast<int>(field->enumLabels.size()) - 1;
            int parsed = 0;
            if (ParseIntStrict(value, parsed)) {
                field->setInt(cfg, std::clamp(parsed, 0, hi));
            } else {
                const std::string_view clean = StripInlineComment(value);
                for (size_t i = 0; i < field->enumLabels.size(); ++i) {
                    if (EqualsIgnoreCase(clean, field->enumLabels[i])) {
                        field->setInt(cfg, static_cast<int>(i));
                        break;
                    }
                }
            }
            return true;
        }
        case ConfigFieldKind::Hotkey: {
            int parsed = 0;
            if (ParseIntStrict(value, parsed) && field->setInt) {
                field->setInt(cfg, std::clamp(parsed, 0, 255));
            }
            return true;
        }
        case ConfigFieldKind::Float: {
            float parsed = 0.0f;
            if (ParseFloatStrict(value, parsed) && field->setFloat) {
                field->setFloat(cfg, std::clamp(parsed, field->minVal, field->maxVal));
            }
            return true;
        }
    }
    return true;
}

Config ParseConfigIniText(std::string_view iniText) {
    Config cfg;
    if (iniText.size() >= 3 &&
        static_cast<unsigned char>(iniText[0]) == 0xEF &&
        static_cast<unsigned char>(iniText[1]) == 0xBB &&
        static_cast<unsigned char>(iniText[2]) == 0xBF) {
        iniText.remove_prefix(3);
    }

    size_t pos = 0;
    while (pos <= iniText.size()) {
        const size_t nl = iniText.find('\n', pos);
        std::string_view line =
            (nl == std::string_view::npos) ? iniText.substr(pos) : iniText.substr(pos, nl - pos);
        line = TrimView(line);
        if (!line.empty() && line[0] != '#' && line[0] != ';' && line[0] != '[') {
            const size_t eq = line.find('=');
            if (eq != std::string_view::npos) {
                const std::string_view key = TrimView(line.substr(0, eq));
                const std::string_view val = TrimView(line.substr(eq + 1));
                ApplyConfigIniLine(cfg, key, val);
            }
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return cfg;
}

std::string SerializeConfigIniText(const Config& cfg) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "# VXNQR SnowRunner QoL Configuration\n"
        << "# Copy to Sources\\Bin\\VXNQRQoL.ini (missing keys use built-in defaults).\n"
        << "# Hotkeys are Windows virtual-key codes (F1=112/0x70 .. F12=123/0x7B, Home=36, Ins=45, 0=Unbound).\n";

    for (int ci = 0; ci < kConfigCategoryCount; ++ci) {
        const auto cat = static_cast<ConfigCategory>(ci);
        const auto fields = GetConfigFieldsForCategory(cat);
        if (fields.empty()) continue;

        out << "\n# === " << ConfigCategoryName(cat) << " ===\n";
        for (const ConfigFieldDesc* f : fields) {
            out << f->iniKey << '=';
            switch (f->kind) {
                case ConfigFieldKind::Bool:
                    out << ((f->getBool && f->getBool(cfg)) ? 1 : 0);
                    break;
                case ConfigFieldKind::Int:
                case ConfigFieldKind::Enum:
                case ConfigFieldKind::Hotkey:
                    out << (f->getInt ? f->getInt(cfg) : 0);
                    break;
                case ConfigFieldKind::Float:
                    out << SerializeFloatClean(f->getFloat ? f->getFloat(cfg) : 0.0f);
                    break;
            }
            out << '\n';
        }
    }
    return out.str();
}

std::string FormatConfigHotkeyCap(const Config& cfg, const ConfigFieldDesc& field) {
    const int vk = field.getInt ? field.getInt(cfg) : 0;
    if (vk <= 0) return "UNBOUND";
    const std::string name = FormatVirtualKeyName(vk);
    if (field.isAltChord) return "Alt+" + name;
    return name;
}

std::string HasSteamKeyConflict(int vk, const Config* cfg, std::string_view excludeIniKey,
                                bool isAltChord) {
    if (vk <= 0) return {};
    const bool steamConflict = (vk == 0x7B && !isAltChord);  // VK_F12 (Steam screenshot default)
    // Fixed Alt+ route chords handled by overlay.cpp cannot be rebound as Alt hotkeys.
    const bool reservedAlt =
        isAltChord && ((vk >= '1' && vk <= '4') || vk == 'A' || vk == 'L' || vk == 'O' ||
                       vk == 'S' || vk == 'N' || vk == 'R' || vk == 'C');
    bool duplicateConflict = false;
    if (cfg) {
        for (const auto& f : GetConfigFields()) {
            if (f.kind != ConfigFieldKind::Hotkey || !f.getInt) continue;
            if (!excludeIniKey.empty() && EqualsIgnoreCase(f.iniKey, excludeIniKey)) continue;
            if (f.isAltChord != isAltChord) continue;
            if (f.getInt(*cfg) == vk) {
                duplicateConflict = true;
                break;
            }
        }
    }
    if (steamConflict && duplicateConflict) return "Steam + duplicate";
    if (steamConflict) return "Steam conflict";
    if (duplicateConflict) return "Duplicate key";
    if (reservedAlt) return "Reserved Alt route";
    return {};
}

std::vector<const ConfigFieldDesc*> FindDuplicateHotkeyFields(const Config& cfg,
                                                              const ConfigFieldDesc& field) {
    std::vector<const ConfigFieldDesc*> out;
    if (field.kind != ConfigFieldKind::Hotkey || !field.getInt) return out;
    const int vk = field.getInt(cfg);
    if (vk <= 0) return out;
    for (const auto& f : GetConfigFields()) {
        if (f.kind != ConfigFieldKind::Hotkey || !f.getInt) continue;
        if (EqualsIgnoreCase(f.iniKey, field.iniKey)) continue;
        if (f.isAltChord != field.isAltChord) continue;
        if (f.getInt(cfg) == vk) {
            out.push_back(&f);
        }
    }
    return out;
}

std::string FormatConfigValue(const Config& cfg, const ConfigFieldDesc& field) {
    switch (field.kind) {
        case ConfigFieldKind::Bool:
            return (field.getBool && field.getBool(cfg)) ? "ON" : "OFF";

        case ConfigFieldKind::Enum: {
            const int v = field.getInt ? field.getInt(cfg) : 0;
            if (v >= 0 && static_cast<size_t>(v) < field.enumLabels.size()) {
                return field.enumLabels[static_cast<size_t>(v)];
            }
            return std::to_string(v);
        }

        case ConfigFieldKind::Hotkey: {
            const int vk = field.getInt ? field.getInt(cfg) : 0;
            const std::string cap = FormatConfigHotkeyCap(cfg, field);
            const std::string warn =
                HasSteamKeyConflict(vk, &cfg, field.iniKey, field.isAltChord);
            if (!warn.empty()) return cap + " (" + warn + ")";
            return cap;
        }

        case ConfigFieldKind::Int: {
            const int v = field.getInt ? field.getInt(cfg) : 0;
            switch (field.valueFormat) {
                case ConfigValueFormat::Pixels:
                    return std::to_string(v) + " px";
                case ConfigValueFormat::Milliseconds:
                    return std::to_string(v) + " ms";
                case ConfigValueFormat::Slots:
                    if (v <= 0) return "Unlimited";
                    return std::to_string(v) + (v == 1 ? " slot" : " slots");
                case ConfigValueFormat::HexByte: {
                    char buf[16];
                    std::snprintf(buf, sizeof(buf), "0x%02X", v & 0xFF);
                    return buf;
                }
                default:
                    return std::to_string(v);
            }
        }

        case ConfigFieldKind::Float: {
            const float v = field.getFloat ? field.getFloat(cfg) : 0.0f;
            char buf[32];
            switch (field.valueFormat) {
                case ConfigValueFormat::MultiplierX:
                    std::snprintf(buf, sizeof(buf), "%.2fx", v);
                    return buf;
                case ConfigValueFormat::Percent:
                    std::snprintf(buf, sizeof(buf), "%d%%",
                                  static_cast<int>(std::lround(v * 100.0f)));
                    return buf;
                case ConfigValueFormat::AspectRatio:
                    return FormatAspectRatioLabel(v);
                case ConfigValueFormat::Meters:
                    std::snprintf(buf, sizeof(buf), "%.0f m", v);
                    return buf;
                case ConfigValueFormat::Pixels:
                    std::snprintf(buf, sizeof(buf), "%.0f px", v);
                    return buf;
                case ConfigValueFormat::Degrees:
                    if (std::fabs(v) < 0.05f) return "0 deg";
                    std::snprintf(buf, sizeof(buf), "%+.0f deg", v);
                    return buf;
                default:
                    return SerializeFloatClean(v);
            }
        }
    }
    return {};
}

bool StepConfigValue(Config& cfg, const ConfigFieldDesc& field, int dir) {
    if (dir == 0) return false;
    const int stepDir = (dir > 0) ? 1 : -1;

    switch (field.kind) {
        case ConfigFieldKind::Bool: {
            if (!field.getBool || !field.setBool) return false;
            field.setBool(cfg, !field.getBool(cfg));
            return true;
        }
        case ConfigFieldKind::Enum: {
            if (!field.getInt || !field.setInt || field.enumLabels.empty()) return false;
            const int n = static_cast<int>(field.enumLabels.size());
            const int cur = std::clamp(field.getInt(cfg), 0, n - 1);
            const int next = ((cur + stepDir) % n + n) % n;
            field.setInt(cfg, next);
            return next != cur;
        }
        case ConfigFieldKind::Int: {
            if (!field.getInt || !field.setInt) return false;
            const int cur = field.getInt(cfg);
            const int lo = static_cast<int>(std::lround(field.minVal));
            const int hi = static_cast<int>(std::lround(field.maxVal));
            const int delta = std::max(1, static_cast<int>(std::lround(field.step))) * stepDir;
            const int next = std::clamp(cur + delta, lo, hi);
            field.setInt(cfg, next);
            return next != cur;
        }
        case ConfigFieldKind::Float: {
            if (!field.getFloat || !field.setFloat) return false;
            const float cur = field.getFloat(cfg);
            float next = cur;
            if (field.valueFormat == ConfigValueFormat::AspectRatio) {
                static constexpr float kAspectStops[] = {0.0f, 1.60f, 1.78f, 2.39f, 3.56f};
                if (stepDir > 0) {
                    next = kAspectStops[std::size(kAspectStops) - 1];
                    for (float stop : kAspectStops) {
                        if (stop > cur + 0.01f) {
                            next = stop;
                            break;
                        }
                    }
                } else {
                    next = kAspectStops[0];
                    for (size_t i = std::size(kAspectStops); i-- > 0;) {
                        if (kAspectStops[i] < cur - 0.01f) {
                            next = kAspectStops[i];
                            break;
                        }
                    }
                }
            } else {
                const float raw = cur + field.step * static_cast<float>(stepDir);
                const float snapped = std::round(raw * 1000.0f) * 0.001f;
                next = std::clamp(snapped, field.minVal, field.maxVal);
            }
            field.setFloat(cfg, next);
            return std::fabs(next - cur) > 1e-6f;
        }
        case ConfigFieldKind::Hotkey:
            return false;
    }
    return false;
}

bool ResetConfigFieldToDefault(Config& cfg, const ConfigFieldDesc& field) {
    const Config& def = DefaultConfigInstance();
    switch (field.kind) {
        case ConfigFieldKind::Bool: {
            if (!field.getBool || !field.setBool) return false;
            const bool cur = field.getBool(cfg);
            const bool dv = field.getBool(def);
            field.setBool(cfg, dv);
            return cur != dv;
        }
        case ConfigFieldKind::Int:
        case ConfigFieldKind::Enum:
        case ConfigFieldKind::Hotkey: {
            if (!field.getInt || !field.setInt) return false;
            const int cur = field.getInt(cfg);
            const int dv = field.getInt(def);
            field.setInt(cfg, dv);
            return cur != dv;
        }
        case ConfigFieldKind::Float: {
            if (!field.getFloat || !field.setFloat) return false;
            const float cur = field.getFloat(cfg);
            const float dv = field.getFloat(def);
            field.setFloat(cfg, dv);
            return std::fabs(cur - dv) > 1e-6f;
        }
    }
    return false;
}

bool IsConfigFieldDefault(const Config& cfg, const ConfigFieldDesc& field) {
    const Config& def = DefaultConfigInstance();
    switch (field.kind) {
        case ConfigFieldKind::Bool:
            return !field.getBool || field.getBool(cfg) == field.getBool(def);
        case ConfigFieldKind::Int:
        case ConfigFieldKind::Enum:
        case ConfigFieldKind::Hotkey:
            return !field.getInt || field.getInt(cfg) == field.getInt(def);
        case ConfigFieldKind::Float:
            return !field.getFloat ||
                   std::fabs(field.getFloat(cfg) - field.getFloat(def)) <= 1e-5f;
    }
    return true;
}

int CountModifiedFieldsInCategory(const Config& cfg, ConfigCategory category) {
    int count = 0;
    for (const auto& f : GetConfigFields()) {
        if (f.category == category && !IsConfigFieldDefault(cfg, f)) {
            ++count;
        }
    }
    return count;
}

int CountTotalModifiedFields(const Config& cfg) {
    int count = 0;
    for (const auto& f : GetConfigFields()) {
        if (!IsConfigFieldDefault(cfg, f)) {
            ++count;
        }
    }
    return count;
}
