// SPDX-License-Identifier: MIT
// SnowRunner-native ImGui HUD & minimap renderer (pure C++20 + imgui.h).
#pragma once

#include "imgui.h"
#include "logistics.h"
#include "types.h"

#include <vector>

struct UiFonts {
    ImFont* regular = nullptr;  // ~22px Medium
    ImFont* bold = nullptr;     // ~26px DemiBold
    ImFont* small = nullptr;    // ~19px Medium
};

struct UiToast {
    std::string text;
    float remainingSec = 0.0f;
    ImU32 accent = 0;
};

struct OverlayFeedback {
    std::vector<std::string> quickWinKeys;
    std::vector<std::string> quickWinTitles;
    std::string activePickupKey;
    std::string activePickupZone;
    int maxBoardPage = 0;
};

// Apply SnowRunner-inspired dark slate industrial styling to current ImGui context.
void ApplyUiTheme();

// Render minimap, telemetry strip, instruments, tracked job card, active route plan,
// nearby/route/gateway logistics cards, optional toast pill, and full-map logistics board.
void DrawOverlay(const GameState& gs, const SaveState& save, const Config& cfg,
                 const LevelInfo* level, ImTextureID mapTex, const StringTable& strings,
                 const UiFonts& fonts, const std::vector<LevelInfo>& siblings = {},
                 RoutePlannerState* planner = nullptr, OverlayFeedback* feedback = nullptr,
                 const UiToast* toast = nullptr,
                 const std::vector<WorldVehicleEntry>* worldVehicles = nullptr,
                 const MapLogistics* precomputedLogi = nullptr, int boardPage = 0,
                 ImTextureID blurTex = 0, ImTextureID hudAtlasTex = 0);
