// SPDX-License-Identifier: MIT
// Pure HUD session decisions shared by overlay.cpp and host tests.
// Keeping these transitions deterministic makes route/HUD state bugs testable without Win32/ImGui.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace hud_session {

struct SlotBudgetCycleResult {
    bool manual = false;
    int budget = 0;
};

// Alt+S cycle: Auto -> 2 -> 4 -> 5 -> 6 -> 8 -> Unlimited -> Auto.
inline SlotBudgetCycleResult NextSlotBudget(bool manual, int currentBudget) noexcept {
    static constexpr int kBudgets[] = {2, 4, 5, 6, 8, 0};
    constexpr size_t kCount = sizeof(kBudgets) / sizeof(kBudgets[0]);
    if (!manual) return SlotBudgetCycleResult{true, kBudgets[0]};
    int idx = -1;
    for (size_t i = 0; i < kCount; ++i) {
        if (currentBudget == kBudgets[i]) {
            idx = static_cast<int>(i);
            break;
        }
    }
    if (idx >= 0 && static_cast<size_t>(idx + 1) >= kCount) {
        return SlotBudgetCycleResult{false, 4};
    }
    return SlotBudgetCycleResult{true, (idx >= 0) ? kBudgets[idx + 1] : 4};
}

// H-cycle: -1 represents Auto (no override); otherwise index into the current hub option list.
inline int CurrentHubCycleIndex(const std::string& overrideZoneId,
                                const std::vector<std::string>& hubIds) noexcept {
    if (overrideZoneId.empty()) return -1;
    for (size_t i = 0; i < hubIds.size(); ++i) {
        if (hubIds[i] == overrideZoneId) return static_cast<int>(i);
    }
    return -1;
}

inline int NextHubCycleIndex(int currentIndex, size_t hubCount) noexcept {
    if (hubCount == 0) return -1;
    const int next = currentIndex + 1;
    if (next >= static_cast<int>(hubCount)) return -1;
    return next;
}

// A non-empty override that is no longer in the offered hub list is stale and must be dropped.
inline bool IsStaleHubOverride(const std::string& overrideZoneId,
                               const std::vector<std::string>& hubIds) noexcept {
    if (overrideZoneId.empty() || hubIds.empty()) return false;
    for (const std::string& id : hubIds) {
        if (id == overrideZoneId) return false;
    }
    return true;
}

struct DrawerPeekResult {
    bool stoppedOpen = false;
    bool manualPeek = false;
};

// Home / LB+Left toggles the drawer as a manual peek; a manual peek stays open at speed.
inline DrawerPeekResult ToggleDrawerPeek(bool currentlyOpen) noexcept {
    const bool nextOpen = !currentlyOpen;
    return DrawerPeekResult{nextOpen, nextOpen};
}

// Alt+L / LB+Right may lock only a live route from the current level while the HUD is visible.
inline bool CanLockRoute(bool hudHidden, bool levelMatches, bool hasRoute,
                         size_t stopCount) noexcept {
    return !hudHidden && levelMatches && hasRoute && stopCount > 0;
}

inline bool CaptureOwnsKeyboard(bool boardOpen, int boardTab, int settingsTab,
                                bool capturingHotkey) noexcept {
    return boardOpen && boardTab == settingsTab && capturingHotkey;
}

}  // namespace hud_session
