// SPDX-License-Identifier: MIT
// Read-only XInput gamepad chord tracker (pure C++20 core + dynamic Windows XInput loader).
// Zero link-time xinput.lib dependency; never hooks or suppresses game input.
#pragma once

#include <cstddef>
#include <cstdint>

// Portable XInput button bitmasks matching Microsoft <xinput.h> XINPUT_GAMEPAD_* definitions.
inline constexpr uint16_t kGamepadDpadUp = 0x0001u;
inline constexpr uint16_t kGamepadDpadDown = 0x0002u;
inline constexpr uint16_t kGamepadDpadLeft = 0x0004u;
inline constexpr uint16_t kGamepadDpadRight = 0x0008u;
inline constexpr uint16_t kGamepadStart = 0x0010u;
inline constexpr uint16_t kGamepadBack = 0x0020u;
inline constexpr uint16_t kGamepadLeftThumb = 0x0040u;
inline constexpr uint16_t kGamepadRightThumb = 0x0080u;
inline constexpr uint16_t kGamepadLeftShoulder = 0x0100u;
inline constexpr uint16_t kGamepadRightShoulder = 0x0200u;
inline constexpr uint16_t kGamepadA = 0x1000u;
inline constexpr uint16_t kGamepadB = 0x2000u;
inline constexpr uint16_t kGamepadX = 0x4000u;
inline constexpr uint16_t kGamepadY = 0x8000u;

enum class GamepadChord : uint8_t {
    None = 0,
    CycleMinimapZoom,     // LB + D-Pad Up   -> Cycle Minimap Zoom ('0')
    CycleHudPreset,       // LB + D-Pad Down -> Cycle HUD Density Preset (F2)
    TogglePlanLock,       // LB + D-Pad Right-> Toggle Plan Lock (Alt+L)
    ToggleDrawerPeek,     // LB + D-Pad Left -> Toggle Stopped Drawer Peek (Home)
    ToggleDispatchBoard,  // LB + Back/View  -> Toggle Dispatch Board (F12)
};

const char* GamepadChordName(GamepadChord chord) noexcept;

// Edge-triggered, debounced tracker for read-only LB + secondary button HUD chords.
// Pure C++20 and deterministic for Linux unit testing.
class GamepadChordTracker {
public:
    explicit GamepadChordTracker(double debounceSec = 0.22) noexcept;

    void Reset() noexcept;
    void SetDebounceSec(double debounceSec) noexcept;
    double DebounceSec() const noexcept { return debounceSec_; }

    // Feeds a raw XInput wButtons bitmask at monotonic timestamp `nowSec`.
    // Returns a GamepadChord only on a rising edge while LB is held and outside debounce window.
    GamepadChord Update(uint16_t buttons, double nowSec, bool enabled = true) noexcept;

    // Convenience overload handling controller connection state cleanly.
    GamepadChord UpdateConnection(bool connected, uint16_t buttons, double nowSec,
                                  bool enabled = true) noexcept;

    uint16_t LastButtons() const noexcept { return prevButtons_; }

private:
    static constexpr std::size_t kChordSlotCount = 5;

    uint16_t prevButtons_ = 0;
    double debounceSec_ = 0.22;
    double lastTriggerSec_[kChordSlotCount]{};
    bool hasTriggered_[kChordSlotCount]{};
};

// Dynamic, zero-link-dependency Windows XInput poller (xinput1_4.dll -> xinput9_1_0.dll).
// Read-only polling of controller 0; safe no-op returning false on non-Win32 platforms.
class XInputPoller {
public:
    XInputPoller() = default;
    // Destructor intentionally avoids FreeLibrary to prevent Win32 loader-lock deadlocks
    // if owned statically in an injected DLL; call Shutdown() explicitly before unload.
    ~XInputPoller() = default;

    XInputPoller(const XInputPoller&) = delete;
    XInputPoller& operator=(const XInputPoller&) = delete;

    bool PollButtons(uint16_t& outButtons, uint32_t userIndex = 0) noexcept;
    GamepadChord PollChord(GamepadChordTracker& tracker, double nowSec, bool enabled = true,
                           uint32_t userIndex = 0) noexcept;
    void Shutdown() noexcept;
    bool IsLoaded() const noexcept;

private:
    bool EnsureLoaded() noexcept;

#ifdef _WIN32
    void* module_ = nullptr;
    void* getStateFn_ = nullptr;
    bool loadAttempted_ = false;
#endif
};
