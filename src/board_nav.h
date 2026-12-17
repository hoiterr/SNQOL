// SPDX-License-Identifier: MIT
// Keyboard-only state machine for the 5-tab Dispatch Board & SnowRunner-native Settings tab.
// Pure C++20 + imgui.h, zero Win32 dependencies, zero mouse usage.
#pragma once

#include "config_schema.h"
#include "imgui.h"
#include "ui.h"

#include <cstdint>
#include <string>

inline constexpr int kBoardTabCargoGrid = 0;
inline constexpr int kBoardTabMissions = 1;
inline constexpr int kBoardTabFleet = 2;
inline constexpr int kBoardTabLegend = 3;
inline constexpr int kBoardTabSettings = 4;
inline constexpr int kBoardTabCount = 5;

const char* BoardTabName(int tab) noexcept;

enum class MissionFilter : uint8_t {
    All = 0,
    PickedUp = 1,
    Ready = 2,
    Locked = 3,
};

inline constexpr int kMissionFilterCount = 4;

const char* MissionFilterLabel(MissionFilter filter) noexcept;

enum class BoardKeyAction : uint8_t {
    None = 0,
    Up,
    Down,
    Left,
    Right,
    PageUp,
    PageDown,
    Enter,            // Settings: start hotkey capture, toggle Bool/Enum, or reset numeric field
    Backspace,        // Settings: reset selected field to default; Missions: reset filter to All
    Escape,           // Cancel hotkey capture if active; otherwise request closing the board
    TabNext,          // Settings: next category; Missions: cycle filter; other tabs: next board tab
    TabPrev,          // Settings: prev category; Missions: prev filter; other tabs: prev board tab
    BoardPrevTab,     // '[' previous board tab (wraps 0..4)
    BoardNextTab,     // ']' next board tab (wraps 0..4)
    CycleFilter,      // 'F' cycles MissionFilter on Missions tab
    CategoryPrev,     // Explicit previous Settings category
    CategoryNext,     // Explicit next Settings category
    SelectCategory1,  // '1'..'6' direct category jump on Settings tab
    SelectCategory2,
    SelectCategory3,
    SelectCategory4,
    SelectCategory5,
    SelectCategory6,
    ResetCategory,    // Reset all fields in current Settings category to defaults
    UnbindHotkey,     // Unbind selected Hotkey field to 0
    CaptureKey,       // Delivers raw Windows VK in `capturedVk` while `capturingHotkey` is true
};

struct SettingsNavState {
    int categoryIndex = 0;       // 0..kConfigCategoryCount-1
    int rowIndex = 0;            // 0..rowsInCategory-1
    int scrollOffset = 0;        // top visible row index in right column
    bool capturingHotkey = false;
    bool dirtyConfig = false;    // set when Config is modified; cleared after ConfigAutoSaver flush
};

struct BoardNavState {
    MissionFilter missionFilter = MissionFilter::All;
    int selectedRow = 0;         // row cursor on Cargo Grid / Missions / Fleet / Settings
    int routeAllocCursor = 0;    // focused allocation leg in F12 Tab 0 "Why This Load?" receipt
    int boardPage = 0;           // current page on paged board tabs
    SettingsNavState settings;
};

struct BoardActionResult {
    bool handled = false;
    bool closeRequested = false;  // true if Esc was pressed outside hotkey capture mode
    bool configChanged = false;   // true if any Config field was mutated
    bool tabChanged = false;
    bool filterChanged = false;
    std::string toastText;
};

// Returns true if `vk` is a valid bindable keyboard virtual-key code (rejects mouse buttons
// and standalone modifier keys like Shift/Ctrl/Alt/Win).
bool IsBindableHotkeyVk(int vk) noexcept;

// Edge detector for the Settings hotkey-capture modal. The first Poll snapshots all keys that
// are already held and returns 0, so entering capture with Enter (or any key held while opening
// the board) never binds that held key immediately. The key must be released and pressed again.
struct HotkeyCaptureEdgeDetector {
    bool prevDown[256]{};
    bool primed = false;

    void Reset() noexcept {
        for (int i = 0; i < 256; ++i) prevDown[i] = false;
        primed = false;
    }

    void Prime(const bool* downNow) noexcept {
        for (int i = 0; i < 256; ++i) prevDown[i] = downNow ? downNow[i] : false;
        primed = true;
    }

    int Poll(const bool* downNow) noexcept {
        if (downNow == nullptr) return 0;
        if (!primed) {
            Prime(downNow);
            return 0;
        }
        int captured = 0;
        for (int vk = 0; vk < 256; ++vk) {
            const bool down = downNow[vk];
            const bool edge = down && !prevDown[vk];
            prevDown[vk] = down;
            if (captured == 0 && vk >= 0x08 && vk <= 0xDF && edge && IsBindableHotkeyVk(vk)) {
                captured = vk;
            }
        }
        return captured;
    }
};

// Returns the currently focused ConfigFieldDesc in the Settings tab (or nullptr if invalid).
const ConfigFieldDesc* GetSelectedSettingsField(const BoardNavState& nav);

// Opens the Dispatch Board directly to Tab 4 (Settings) cleanly without stale capture state.
void OpenSettingsBoardTab(BoardNavState& nav, Config& cfg);

// Pure keyboard-only state transition handler for the Dispatch Board and Settings tab.
// Fully testable without Win32 or ImGui.
BoardActionResult HandleBoardKeyAction(BoardNavState& nav, Config& cfg, BoardKeyAction action,
                                       int capturedVk = 0, int maxRowsForCurrentTab = 0,
                                       int visibleSettingsRows = 9);

// Renders Tab 4 (Settings) inside the Dispatch Board body area. 100% keyboard-driven
// visual presentation (no mouse cursor, hover, or click handling).
void DrawSettingsBoardTab(ImDrawList* dl, const ImVec2& bodyMin, const ImVec2& bodyMax,
                          Config& cfg, const BoardNavState& nav, const UiFonts& fonts,
                          float uiScale = 1.0f, ImTextureID atlasTex = 0);

// Pure keyboard-only predicate deciding whether a Win32 key-down event should be swallowed
// while the F1/F12 Dispatch Board is open so Esc/Arrows/Tab/Enter/1-6/F do not leak into
// SnowRunner's own menus, camera, or QuickWinch. Never swallows key-up events (preventing
// stuck game keys), mouse events, standalone modifiers, or Alt/Ctrl shortcuts (e.g. Alt+Tab).
inline bool ShouldSwallowBoardKey(bool isKeyDown, int vk, bool boardOpen, int boardTab,
                                  bool capturingHotkey, bool altHeld, bool ctrlHeld,
                                  int hotkeyPrevTab = 0xDB, int hotkeyNextTab = 0xDD) noexcept {
    if (!boardOpen || !isKeyDown) return false;
    if (altHeld || ctrlHeld) return false;
    // Never swallow standalone modifier or system keys
    if (vk == 0x10 || vk == 0x11 || vk == 0x12 || vk == 0xA0 || vk == 0xA1 || vk == 0xA2 ||
        vk == 0xA3 || vk == 0xA4 || vk == 0xA5 || vk == 0x5B || vk == 0x5C) {
        return false;
    }
    if (capturingHotkey) {
        return vk == 0x1B || IsBindableHotkeyVk(vk);
    }
    if (vk == 0x1B /*VK_ESCAPE*/ || vk == 0x09 /*VK_TAB*/ || vk == 0x21 /*VK_PRIOR*/ ||
        vk == 0x22 /*VK_NEXT*/ || vk == 0xBF /*'/'*/ || vk == 0x6F /*VK_DIVIDE*/ ||
        (hotkeyPrevTab > 0 && vk == hotkeyPrevTab) || (hotkeyNextTab > 0 && vk == hotkeyNextTab)) {
        return true;
    }
    if (boardTab == kBoardTabCargoGrid) {
        if (vk == 0x25 /*LEFT*/ || vk == 0x26 /*UP*/ || vk == 0x27 /*RIGHT*/ ||
            vk == 0x28 /*DOWN*/ || vk == 0x0D /*RETURN*/ || vk == 0x20 /*SPACE*/ ||
            vk == 'H' || vk == 'S') {
            return true;
        }
    } else if (boardTab == kBoardTabSettings) {
        if (vk == 0x25 /*LEFT*/ || vk == 0x26 /*UP*/ || vk == 0x27 /*RIGHT*/ ||
            vk == 0x28 /*DOWN*/ || vk == 0x0D /*RETURN*/ || vk == 0x08 /*BACK*/ ||
            vk == 0x2E /*DELETE*/ || (vk >= '1' && vk <= '6')) {
            return true;
        }
    } else if (boardTab == kBoardTabMissions) {
        if (vk == 'F' || vk == 0x08 /*BACK*/ || vk == 0x0D /*RETURN*/ || vk == 0x20 /*SPACE*/ ||
            vk == 0x25 /*LEFT*/ || vk == 0x26 /*UP*/ || vk == 0x27 /*RIGHT*/ ||
            vk == 0x28 /*DOWN*/) {
            return true;
        }
    }
    return false;
}

// Companion predicate for WM_CHAR / WM_SYSCHAR character messages while the board is open.
inline bool ShouldSwallowBoardChar(uint32_t ch, bool boardOpen, int boardTab, bool capturingHotkey,
                                   bool altHeld, bool ctrlHeld) noexcept {
    if (!boardOpen || altHeld || ctrlHeld) return false;
    if (capturingHotkey) return true;
    if (ch == 0x1B || ch == 0x09 || ch == '[' || ch == ']' || ch == '/') return true;
    if (boardTab == kBoardTabCargoGrid) {
        if (ch == 0x0D || ch == ' ' || ch == 'h' || ch == 'H' || ch == 's' || ch == 'S') return true;
    } else if (boardTab == kBoardTabSettings) {
        if (ch == 0x0D || ch == 0x08 || (ch >= '1' && ch <= '6')) return true;
    } else if (boardTab == kBoardTabMissions) {
        if (ch == 'f' || ch == 'F' || ch == 0x08 || ch == 0x0D || ch == ' ') return true;
    }
    return false;
}

// Pure predicate deciding whether a Win32 Alt+<key> key-down event belongs to our route planner
// hotkeys so SnowRunner never receives the underlying key (e.g. 'M' opening the Map, 'C' changing
// camera, 'L' toggling headlights) while the game window is focused.
// Never swallows key-up events, Alt+Tab, Alt+F4, Ctrl+Alt combos, or standalone modifiers.
inline bool ShouldSwallowAltRouteKey(bool isKeyDown, int vk, bool altHeld, bool ctrlHeld,
                                     int hotkeyCycleRouteMode = 'K',
                                     int hotkeyBundleBridge = 'B') noexcept {
    if (!isKeyDown || !altHeld || ctrlHeld) return false;
    if (vk == 0x09 /*TAB*/ || vk == 0x73 /*F4*/ || vk == 0x1B /*ESC*/ ||
        vk == 0x10 || vk == 0x11 || vk == 0x12 || vk == 0xA0 || vk == 0xA1 || vk == 0xA2 ||
        vk == 0xA3 || vk == 0xA4 || vk == 0xA5 || vk == 0x5B || vk == 0x5C) {
        return false;
    }
    if ((vk >= '1' && vk <= '4') || vk == 'A' || vk == 'L' || vk == 'O' || vk == 'S' ||
        vk == 'N' || vk == 'R' || vk == 'C') {
        return true;
    }
    if (hotkeyCycleRouteMode > 0 && vk == hotkeyCycleRouteMode) return true;
    if (hotkeyBundleBridge > 0 && vk == hotkeyBundleBridge) return true;
    return false;
}

// Companion predicate for WM_SYSCHAR / WM_CHAR on our Alt+<key> route chords (also eliminates
// the Windows default menu-beep on Alt+letter presses!).
inline bool ShouldSwallowAltRouteChar(uint32_t ch, bool altHeld, bool ctrlHeld,
                                      int hotkeyCycleRouteMode = 'K',
                                      int hotkeyBundleBridge = 'B') noexcept {
    if (!altHeld || ctrlHeld) return false;
    uint32_t up = ch;
    if (up >= 'a' && up <= 'z') up -= 32u;
    if ((up >= '1' && up <= '4') || up == 'A' || up == 'L' || up == 'O' || up == 'S' ||
        up == 'N' || up == 'R' || up == 'C') {
        return true;
    }
    if (hotkeyCycleRouteMode > 0 && up == static_cast<uint32_t>(hotkeyCycleRouteMode)) return true;
    if (hotkeyBundleBridge > 0 && up == static_cast<uint32_t>(hotkeyBundleBridge)) return true;
    return false;
}
