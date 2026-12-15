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
