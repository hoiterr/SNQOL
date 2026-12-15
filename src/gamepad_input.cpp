// SPDX-License-Identifier: MIT
#include "gamepad_input.h"

#include <algorithm>
#include <cmath>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

struct XInputGamepadRaw {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};

struct XInputStateRaw {
    DWORD dwPacketNumber;
    XInputGamepadRaw Gamepad;
};

static_assert(sizeof(XInputGamepadRaw) == 12, "XINPUT_GAMEPAD ABI mismatch");
static_assert(sizeof(XInputStateRaw) == 16, "XINPUT_STATE ABI mismatch");

using XInputGetStateFn = DWORD(WINAPI*)(DWORD dwUserIndex, XInputStateRaw* pState);

}  // namespace
#endif  // _WIN32

namespace {

struct ChordBinding {
    uint16_t buttonMask;
    GamepadChord chord;
    std::size_t slotIndex;
};

constexpr ChordBinding kChordBindings[5] = {
    {kGamepadBack, GamepadChord::ToggleDispatchBoard, 0},
    {kGamepadDpadUp, GamepadChord::CycleMinimapZoom, 1},
    {kGamepadDpadDown, GamepadChord::CycleHudPreset, 2},
    {kGamepadDpadRight, GamepadChord::TogglePlanLock, 3},
    {kGamepadDpadLeft, GamepadChord::ToggleDrawerPeek, 4},
};

}  // namespace

const char* GamepadChordName(GamepadChord chord) noexcept {
    switch (chord) {
        case GamepadChord::None: return "None";
        case GamepadChord::CycleMinimapZoom: return "Cycle Minimap Zoom";
        case GamepadChord::CycleHudPreset: return "Cycle HUD Preset";
        case GamepadChord::TogglePlanLock: return "Toggle Plan Lock";
        case GamepadChord::ToggleDrawerPeek: return "Toggle Drawer Peek";
        case GamepadChord::ToggleDispatchBoard: return "Toggle Dispatch Board";
    }
    return "None";
}

GamepadChordTracker::GamepadChordTracker(double debounceSec) noexcept
    : debounceSec_(std::isfinite(debounceSec) ? std::clamp(debounceSec, 0.0, 5.0) : 0.22) {}

void GamepadChordTracker::Reset() noexcept {
    prevButtons_ = 0;
    for (size_t i = 0; i < kChordSlotCount; ++i) {
        lastTriggerSec_[i] = 0.0;
        hasTriggered_[i] = false;
    }
}

void GamepadChordTracker::SetDebounceSec(double debounceSec) noexcept {
    if (!std::isfinite(debounceSec)) return;
    debounceSec_ = std::clamp(debounceSec, 0.0, 5.0);
}

GamepadChord GamepadChordTracker::Update(uint16_t buttons, double nowSec, bool enabled) noexcept {
    const uint16_t prev = prevButtons_;
    prevButtons_ = buttons;
    if (!enabled) return GamepadChord::None;

    const bool lbHeld = (buttons & kGamepadLeftShoulder) != 0;
    if (!lbHeld) return GamepadChord::None;

    const uint16_t newlyPressed = static_cast<uint16_t>(buttons & static_cast<uint16_t>(~prev));
    if (newlyPressed == 0) return GamepadChord::None;

    const bool timeValid = std::isfinite(nowSec);
    for (const ChordBinding& b : kChordBindings) {
        if ((newlyPressed & b.buttonMask) == 0) continue;
        const size_t slot = b.slotIndex;
        if (hasTriggered_[slot] && timeValid) {
            const double elapsed = nowSec - lastTriggerSec_[slot];
            if (elapsed >= 0.0 && elapsed < debounceSec_) {
                return GamepadChord::None;
            }
        }
        hasTriggered_[slot] = true;
        lastTriggerSec_[slot] = timeValid ? nowSec : 0.0;
        return b.chord;
    }
    return GamepadChord::None;
}

GamepadChord GamepadChordTracker::UpdateConnection(bool connected, uint16_t buttons, double nowSec,
                                                   bool enabled) noexcept {
    if (!connected) {
        prevButtons_ = 0;
        return GamepadChord::None;
    }
    return Update(buttons, nowSec, enabled);
}

bool XInputPoller::EnsureLoaded() noexcept {
#ifdef _WIN32
    if (loadAttempted_) return getStateFn_ != nullptr;
    loadAttempted_ = true;

    HMODULE mod = LoadLibraryW(L"xinput1_4.dll");
    if (!mod) {
        mod = LoadLibraryW(L"xinput9_1_0.dll");
    }
    if (!mod) return false;

    FARPROC proc = GetProcAddress(mod, "XInputGetState");
    if (!proc) {
        FreeLibrary(mod);
        return false;
    }
    module_ = static_cast<void*>(mod);
    getStateFn_ = reinterpret_cast<void*>(proc);
    return true;
#else
    return false;
#endif
}

bool XInputPoller::PollButtons(uint16_t& outButtons, uint32_t userIndex) noexcept {
    outButtons = 0;
#ifdef _WIN32
    if (userIndex >= 4u) return false;
    if (!EnsureLoaded()) return false;
    const auto fn = reinterpret_cast<XInputGetStateFn>(getStateFn_);
    if (!fn) return false;

    XInputStateRaw state{};
    if (fn(static_cast<DWORD>(userIndex), &state) != ERROR_SUCCESS) {
        return false;
    }
    outButtons = static_cast<uint16_t>(state.Gamepad.wButtons);
    return true;
#else
    (void)userIndex;
    return false;
#endif
}

GamepadChord XInputPoller::PollChord(GamepadChordTracker& tracker, double nowSec, bool enabled,
                                     uint32_t userIndex) noexcept {
    uint16_t buttons = 0;
    const bool connected = PollButtons(buttons, userIndex);
    return tracker.UpdateConnection(connected, buttons, nowSec, enabled);
}

void XInputPoller::Shutdown() noexcept {
#ifdef _WIN32
    if (module_) {
        FreeLibrary(static_cast<HMODULE>(module_));
        module_ = nullptr;
    }
    getStateFn_ = nullptr;
    loadAttempted_ = false;
#endif
}

bool XInputPoller::IsLoaded() const noexcept {
#ifdef _WIN32
    return getStateFn_ != nullptr;
#else
    return false;
#endif
}
