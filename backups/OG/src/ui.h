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

// Apply SnowRunner-inspired dark slate industrial styling to current ImGui context.
void ApplyUiTheme();

// Render minimap, telemetry strip, instruments, tracked job card, active route plan,
// nearby/route/gateway logistics cards, and optional full-map logistics board.
// If planner is non-null, DrawOverlay updates visited pickups and returns the active
// quick-win keys (for Alt+1..4 toggling) via quickWinKeysOut.
void DrawOverlay(const GameState& gs, const SaveState& save, const Config& cfg,
                 const LevelInfo* level, ImTextureID mapTex, const StringTable& strings,
                 const UiFonts& fonts, const std::vector<LevelInfo>& siblings = {},
                 RoutePlannerState* planner = nullptr,
                 std::vector<std::string>* quickWinKeysOut = nullptr);
