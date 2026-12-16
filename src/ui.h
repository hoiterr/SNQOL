// SPDX-License-Identifier: MIT
// SnowRunner-native ImGui HUD & minimap renderer (pure C++20 + imgui.h).
#pragma once

#include "hud_state.h"
#include "imgui.h"
#include "logistics.h"
#include "types.h"

#include <vector>

struct UiFonts {
    ImFont* regular = nullptr;  // ~22px Medium (at 1080p)
    ImFont* bold = nullptr;     // ~26px DemiBold (at 1080p)
    ImFont* small = nullptr;    // ~19px Medium (at 1080p)
    float bakedScale = 1.0f;    // Scale factor at which these fonts were rasterized
};

struct UiToast {
    std::string text;
    float remainingSec = 0.0f;
    float totalDurationSec = 2.4f;
    ImU32 accent = 0;
};

struct BoardNavState;
struct CoPilotAdvisoryBundle;

struct OverlayFeedback {
    std::vector<std::string> quickWinKeys;
    std::vector<std::string> quickWinTitles;
    std::vector<bool> quickWinSelected;
    std::vector<std::string> routeAllocKeys;
    std::vector<std::string> routeAllocTitles;
    std::vector<bool> routeAllocSelected;
    std::vector<std::string> missionRowQuestIds;
    std::vector<std::string> missionRowTitles;
    std::vector<bool> missionRowPinned;
    std::vector<bool> missionRowSelectable;
    std::vector<std::string> bulkHubIds;
    std::vector<std::string> bulkHubNames;
    std::string activePickupKey;
    std::string activePickupZone;
    std::string bridgeFirstKey;
    std::string bridgeFirstTitle;
    int maxBoardPage = 0;
};

// Self-documenting frame context passed to DrawOverlay(const OverlayFrame&).
// Replaces brittle 16+ positional arguments and makes explicit HudRuntimeState ownership
// first-class for DX11 lifecycle resets and deterministic unit testing.
struct OverlayFrame {
    const GameState* gs = nullptr;
    const SaveState* save = nullptr;
    const Config* cfg = nullptr;
    const LevelInfo* level = nullptr;
    ImTextureID mapTex = 0;
    const StringTable* strings = nullptr;
    const UiFonts* fonts = nullptr;
    const std::vector<LevelInfo>* siblings = nullptr;
    RoutePlannerState* planner = nullptr;
    OverlayFeedback* feedback = nullptr;
    const UiToast* toast = nullptr;
    const std::vector<WorldVehicleEntry>* worldVehicles = nullptr;
    const MapLogistics* precomputedLogi = nullptr;
    int boardPage = 0;
    ImTextureID blurTex = 0;
    ImTextureID hudAtlasTex = 0;
    HudRuntimeState* state = nullptr;  // Optional: falls back to thread-local default when null
    BoardNavState* boardNav = nullptr;  // Optional: keyboard-only Settings & Board nav state
    Config* mutableCfg = nullptr;       // Optional: allows Settings tab to render live values
    const CoPilotAdvisoryBundle* advisories = nullptr;  // Optional: async Bridge-First/Hazard/Recovery
};

// Apply SnowRunner-inspired dark slate industrial styling to current ImGui context.
void ApplyUiTheme();

// Primary structured entry point with explicit HudRuntimeState lifecycle ownership.
void DrawOverlay(const OverlayFrame& frame);

// Backwards-compatible convenience overload forwarding to DrawOverlay(const OverlayFrame&).
void DrawOverlay(const GameState& gs, const SaveState& save, const Config& cfg,
                 const LevelInfo* level, ImTextureID mapTex, const StringTable& strings,
                 const UiFonts& fonts, const std::vector<LevelInfo>& siblings = {},
                 RoutePlannerState* planner = nullptr, OverlayFeedback* feedback = nullptr,
                 const UiToast* toast = nullptr,
                 const std::vector<WorldVehicleEntry>* worldVehicles = nullptr,
                 const MapLogistics* precomputedLogi = nullptr, int boardPage = 0,
                 ImTextureID blurTex = 0, ImTextureID hudAtlasTex = 0,
                 HudRuntimeState* state = nullptr);

