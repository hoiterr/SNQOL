// SPDX-License-Identifier: MIT
// Declarative configuration schema, INI parser/serializer, formatting & hotkey conflict checks.
// Pure C++20, zero Win32 dependencies.
#pragma once

#include "types.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

enum class ConfigCategory : int {
    LayoutDisplay = 0,
    MinimapMarkers = 1,
    LogisticsRouting = 2,
    AutomationAssist = 3,
    Hotkeys = 4,
    CalibrationDebug = 5,
};

inline constexpr int kConfigCategoryCount = 6;

const char* ConfigCategoryName(ConfigCategory category) noexcept;
const char* ConfigCategoryShortName(ConfigCategory category) noexcept;
const char* ConfigCategoryDescription(ConfigCategory category) noexcept;

enum class ConfigFieldKind : uint8_t {
    Bool = 0,
    Int = 1,
    Float = 2,
    Enum = 3,
    Hotkey = 4,
};

enum class ConfigValueFormat : uint8_t {
    Default = 0,
    MultiplierX,   // e.g. 1.25x
    Percent,       // e.g. 92%
    AspectRatio,   // e.g. 21:9, 16:9, Full Width
    Meters,        // e.g. 180 m
    Pixels,        // e.g. 320 px
    Milliseconds,  // e.g. 5000 ms
    Degrees,       // e.g. +0 deg
    Slots,         // e.g. 4 slots / Unlimited
    HexByte,       // e.g. 0x21
};

struct ConfigFieldDesc {
    const char* iniKey = "";
    std::vector<const char*> legacyAliases;
    ConfigCategory category = ConfigCategory::LayoutDisplay;
    const char* label = "";
    const char* description = "";
    ConfigFieldKind kind = ConfigFieldKind::Bool;
    float minVal = 0.0f;
    float maxVal = 0.0f;
    float step = 1.0f;
    std::vector<const char*> enumLabels;
    ConfigValueFormat valueFormat = ConfigValueFormat::Default;
    bool isAltChord = false;

    bool (*getBool)(const Config&) = nullptr;
    void (*setBool)(Config&, bool) = nullptr;
    int (*getInt)(const Config&) = nullptr;
    void (*setInt)(Config&, int) = nullptr;
    float (*getFloat)(const Config&) = nullptr;
    void (*setFloat)(Config&, float) = nullptr;
};

// Single declarative table covering every field of Config.
const std::vector<ConfigFieldDesc>& GetConfigFields();

// Returns pointers into GetConfigFields() for a specific category, in display order.
std::vector<const ConfigFieldDesc*> GetConfigFieldsForCategory(ConfigCategory category);

// Case-insensitive lookup by canonical iniKey or any legacy alias.
const ConfigFieldDesc* FindConfigField(std::string_view iniKeyOrAlias);

// Applies one key=value pair to `cfg` (handling legacy aliases and bounds clamping).
// Returns true if `key` matched a known field in the schema.
bool ApplyConfigIniLine(Config& cfg, std::string_view key, std::string_view value);

// Parses full INI text into a Config struct, starting from built-in defaults.
Config ParseConfigIniText(std::string_view iniText);

// Serializes all Config fields grouped by category with clean comments (100% parser parity).
std::string SerializeConfigIniText(const Config& cfg);

// Formats a Config field's value into a human-readable string for HUD/Settings display
// (e.g. "High-Contrast Snow", "1.25x", "21:9", "F12 (Steam conflict)", "F1", "ON"/"OFF").
std::string FormatConfigValue(const Config& cfg, const ConfigFieldDesc& field);

// Formats only the base hotkey keycap text without conflict suffixes (e.g. "F12", "Alt+B").
std::string FormatConfigHotkeyCap(const Config& cfg, const ConfigFieldDesc& field);

// Adjusts Bool/Int/Float/Enum fields by `dir` (-1 or +1), clamping numeric ranges and
// wrapping Enum values. Returns true if the field value changed.
bool StepConfigValue(Config& cfg, const ConfigFieldDesc& field, int dir);

// Resets a single field in `cfg` back to its built-in default value.
// Returns true if the field value changed.
bool ResetConfigFieldToDefault(Config& cfg, const ConfigFieldDesc& field);

// Returns true if `field` currently matches its built-in default value.
bool IsConfigFieldDefault(const Config& cfg, const ConfigFieldDesc& field);

// Counts how many fields in `category` (or across all fields) differ from built-in defaults.
int CountModifiedFieldsInCategory(const Config& cfg, ConfigCategory category);
int CountTotalModifiedFields(const Config& cfg);

// Detects Steam overlay screenshot key conflict (VK_F12 = 0x7B) and, when `cfg` is supplied,
// duplicate hotkey bindings across `cfg` (excluding `excludeIniKey`).
// Returns a short warning label (e.g. "Steam conflict", "Duplicate key", "Steam + duplicate"),
// or an empty string when there is no conflict.
std::string HasSteamKeyConflict(int vk, const Config* cfg = nullptr,
                                std::string_view excludeIniKey = {},
                                bool isAltChord = false);

// Returns all other Hotkey fields in `cfg` bound to the same virtual key as `field`.
std::vector<const ConfigFieldDesc*> FindDuplicateHotkeyFields(const Config& cfg,
                                                              const ConfigFieldDesc& field);
