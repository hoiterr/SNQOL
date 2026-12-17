// SPDX-License-Identifier: MIT
#include "shared.h"
#include "blur_dx11.h"
#include "board_nav.h"
#include "copilot_advisors.h"
#include "game/ssl_schema.h"
#include "gamepad_input.h"
#include "ui.h"
#include "ui_theme.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace {

using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swapchain = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
HWND g_hwnd = nullptr;
bool g_imguiReady = false;
SafeVtableHook g_presentHook(/*autoUninstall=*/false);
SafeVtableHook g_resizeBuffersHook(/*autoUninstall=*/false);
std::atomic<bool> g_overlayActive{false};
std::atomic<WNDPROC> g_origWndProc{nullptr};
std::atomic<HWND> g_hookedWnd{nullptr};
std::atomic<bool> g_swallowGameFocused{false};
std::atomic<bool> g_swallowBoardOpen{false};
std::atomic<bool> g_swallowCapturing{false};
std::atomic<int> g_swallowBoardTab{0};
std::atomic<int> g_swallowPrevTabVk{0xDB};
std::atomic<int> g_swallowNextTabVk{0xDD};
std::atomic<int> g_swallowRouteModeVk{'K'};
std::atomic<int> g_swallowBundleBridgeVk{'B'};
ThrottledErrorGuard g_presentErrorGuard(5.0);
ThrottledErrorGuard g_drawErrorGuard(5.0);
ThrottledErrorGuard g_resizeErrorGuard(5.0);
std::mutex g_renderMutex;
UiFonts g_fonts{};

// Keyboard-only WndProc guard:
//  1) Swallows our Alt+<key> route chords whenever the game window is focused so SnowRunner
//     never opens its Map (M), toggles headlights (L), or switches camera (C) underneath.
//  2) Swallows Dispatch Board navigation key-down & char messages while F1/F12 is open.
// Mouse messages and WM_KEYUP always pass straight through untouched.
LRESULT CALLBACK BoardKeyWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_overlayActive.load(std::memory_order_acquire)) {
        if (g_swallowGameFocused.load(std::memory_order_acquire)) {
            if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
                const bool altHeld =
                    ((GetKeyState(VK_MENU) & 0x8000) != 0) || ((lParam & (1LL << 29)) != 0);
                const bool ctrlHeld = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if (ShouldSwallowAltRouteKey(
                        true, static_cast<int>(wParam), altHeld, ctrlHeld,
                        g_swallowRouteModeVk.load(std::memory_order_relaxed),
                        g_swallowBundleBridgeVk.load(std::memory_order_relaxed))) {
                    return 0;
                }
            } else if (msg == WM_CHAR || msg == WM_SYSCHAR) {
                const bool altHeld =
                    ((GetKeyState(VK_MENU) & 0x8000) != 0) || ((lParam & (1LL << 29)) != 0);
                const bool ctrlHeld = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if (ShouldSwallowAltRouteChar(
                        static_cast<uint32_t>(wParam), altHeld, ctrlHeld,
                        g_swallowRouteModeVk.load(std::memory_order_relaxed),
                        g_swallowBundleBridgeVk.load(std::memory_order_relaxed))) {
                    return 0;
                }
            }
        }
        if (g_swallowBoardOpen.load(std::memory_order_acquire)) {
            if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
                const bool altHeld = (GetKeyState(VK_MENU) & 0x8000) != 0;
                const bool ctrlHeld = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if (ShouldSwallowBoardKey(true, static_cast<int>(wParam), true,
                                          g_swallowBoardTab.load(std::memory_order_relaxed),
                                          g_swallowCapturing.load(std::memory_order_relaxed),
                                          altHeld, ctrlHeld,
                                          g_swallowPrevTabVk.load(std::memory_order_relaxed),
                                          g_swallowNextTabVk.load(std::memory_order_relaxed))) {
                    return 0;
                }
            } else if (msg == WM_CHAR || msg == WM_SYSCHAR) {
                const bool altHeld = (GetKeyState(VK_MENU) & 0x8000) != 0;
                const bool ctrlHeld = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if (ShouldSwallowBoardChar(static_cast<uint32_t>(wParam), true,
                                           g_swallowBoardTab.load(std::memory_order_relaxed),
                                           g_swallowCapturing.load(std::memory_order_relaxed),
                                           altHeld, ctrlHeld)) {
                    return 0;
                }
            }
        }
    }
    const WNDPROC orig = g_origWndProc.load(std::memory_order_acquire);
    return orig ? CallWindowProcW(orig, hwnd, msg, wParam, lParam)
                : DefWindowProcW(hwnd, msg, wParam, lParam);
}

void UninstallBoardWndProcHook() {
    g_swallowGameFocused.store(false, std::memory_order_release);
    g_swallowBoardOpen.store(false, std::memory_order_release);
    g_swallowCapturing.store(false, std::memory_order_release);
    const HWND hwnd = g_hookedWnd.load(std::memory_order_acquire);
    const WNDPROC orig = g_origWndProc.load(std::memory_order_acquire);
    if (hwnd && orig) {
        if (GetWindowLongPtrW(hwnd, GWLP_WNDPROC) ==
            reinterpret_cast<LONG_PTR>(&BoardKeyWndProc)) {
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
            g_hookedWnd.store(nullptr, std::memory_order_release);
            g_origWndProc.store(nullptr, std::memory_order_release);
        }
    }
}

void InstallBoardWndProcHook(HWND hwnd) {
    if (!hwnd) return;
    if (g_hookedWnd.load(std::memory_order_acquire) == hwnd &&
        g_origWndProc.load(std::memory_order_acquire) != nullptr) {
        return;
    }
    if (g_hookedWnd.load(std::memory_order_acquire) != nullptr) {
        UninstallBoardWndProcHook();
    }
    const LONG_PTR prev =
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&BoardKeyWndProc));
    if (prev != 0 && prev != reinterpret_cast<LONG_PTR>(&BoardKeyWndProc)) {
        g_origWndProc.store(reinterpret_cast<WNDPROC>(prev), std::memory_order_release);
        g_hookedWnd.store(hwnd, std::memory_order_release);
        Log("overlay: installed keyboard-only board WndProc guard on hwnd=%p",
            reinterpret_cast<void*>(hwnd));
    }
}

bool Win32PageProtect(void* addr, size_t size, bool makeWritable, uintptr_t& stateToken) {
    if (!addr || size == 0) return false;
    if (makeWritable) {
        DWORD oldProtect = 0;
        if (!VirtualProtect(addr, size, PAGE_EXECUTE_READWRITE, &oldProtect)) {
            return false;
        }
        stateToken = static_cast<uintptr_t>(oldProtect);
        return true;
    }
    DWORD dummy = 0;
    return VirtualProtect(addr, size, static_cast<DWORD>(stateToken), &dummy) != FALSE;
}

bool IsDxgiDeviceLost(HRESULT hr) noexcept {
    return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
           hr == DXGI_ERROR_DEVICE_HUNG || hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

bool g_keyDown[256]{};
bool g_altKeyDown[256]{};
bool g_capturePending = false;
RoutePlannerState g_routePlanner{};
bool g_routePlannerInit = false;
OverlayFeedback g_overlayFeedback{};
UiToast g_toast{};
AsyncLogisticsQueue g_logisticsQueue;
HudBlurDX11 g_hudBlur;
ImTextureID g_blurTex = 0;
MapLogistics g_frameLogi{};
std::shared_ptr<const CoPilotAdvisoryBundle> g_frameAdvisories;
std::shared_ptr<const std::vector<WorldVehicleEntry>> g_regionVehicles;
std::string g_regionVehiclesKey;
LockedPlan g_lockedPlan{};
uint64_t g_frameLogiGen = 0;
std::string g_frameLogiLevel;
bool g_lockedPlanApplied = false;
uint64_t g_lockedSaveRev = 0;
uint64_t g_lockedPlannerRev = 0;
std::string g_minimalLevel;
uint64_t g_minimalSaveRev = ~0ULL;
std::chrono::steady_clock::time_point g_lastToastTick = std::chrono::steady_clock::now();
std::string g_captureLevel;
ConfigAutoSaver g_configAutoSaver{};
BoardNavState g_boardNav{};
GamepadChordTracker g_gamepadTracker{};
XInputPoller g_xinputPoller{};
float g_loadedFontScale = 1.0f;
bool g_captureDown[256]{};

double NowSteadySec() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void MarkConfigDirty() {
    ReplaceConfig(g_config);
    g_configAutoSaver.MarkDirty(NowSteadySec());
}

void FlushConfigIfDue() {
    if (!g_configAutoSaver.ShouldFlush(NowSteadySec())) return;
    Config toSave = g_config;
    toSave.showLogisticsBoard = false;  // transient full-screen board should not reopen on boot
    SaveConfig(g_modDir, toSave);
    g_configAutoSaver.MarkFlushed();
}

void PushToast(const std::string& msg, ImU32 accent = IM_COL32(64, 198, 255, 255),
               float durationSec = 2.4f) {
    g_toast.text = msg;
    g_toast.remainingSec = durationSec;
    g_toast.totalDurationSec = durationSec;
    g_toast.accent = accent;
}
std::string g_lastCapturedLevel;
std::string g_validLevel;
std::chrono::steady_clock::time_point g_validSince{};
bool g_haveValidSince = false;
bool g_initialDataReady = false;
int g_boardPage = 0;
HudRuntimeState g_hudState;

// Hotkeys and the winch assist must only act while the game owns the
// foreground window: GetAsyncKeyState is global, so otherwise typing "x" in
// another application would toggle the minimap and inject QuickWinch presses.
bool GameFocused() {
    const HWND foreground = GetForegroundWindow();
    if (!foreground) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(foreground, &pid);
    return pid == GetCurrentProcessId();
}

bool Pressed(int vk) {
    if (vk <= 0 || vk > 255) return false;
    const bool modHeld = ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) ||
                         ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0);
    const bool rawDown = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool pressed = !modHeld && rawDown && !g_keyDown[vk];
    g_keyDown[vk] = rawDown;
    return pressed;
}

bool AltPressed(int vk) {
    if (vk <= 0 || vk > 255) return false;
    const bool altOnly = ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) &&
                         ((GetAsyncKeyState(VK_CONTROL) & 0x8000) == 0);
    const bool rawDown = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool pressed = altOnly && rawDown && !g_altKeyDown[vk];
    g_altKeyDown[vk] = rawDown;
    return pressed;
}

void SyncBoardKeySwallowState(bool focused) {
    g_swallowBoardTab.store(g_config.boardTab, std::memory_order_relaxed);
    g_swallowPrevTabVk.store(g_config.hotkeyBoardPrevTab, std::memory_order_relaxed);
    g_swallowNextTabVk.store(g_config.hotkeyBoardNextTab, std::memory_order_relaxed);
    g_swallowRouteModeVk.store(g_config.hotkeyCycleRouteMode, std::memory_order_relaxed);
    g_swallowBundleBridgeVk.store(g_config.hotkeyBundleBridge, std::memory_order_relaxed);
    g_swallowCapturing.store(
        focused && g_config.showLogisticsBoard && g_boardNav.settings.capturingHotkey,
        std::memory_order_relaxed);
    g_swallowBoardOpen.store(focused && g_config.showLogisticsBoard, std::memory_order_release);
    g_swallowGameFocused.store(focused, std::memory_order_release);
}

void HandleHotkeys() {
    const bool focused = GameFocused();
    struct SwallowSyncGuard {
        bool focused;
        ~SwallowSyncGuard() { SyncBoardKeySwallowState(focused); }
    } syncGuard{focused};
    if (!focused) {
        std::fill(std::begin(g_keyDown), std::end(g_keyDown), false);
        std::fill(std::begin(g_altKeyDown), std::end(g_altKeyDown), false);
        return;
    }
    if (!g_routePlannerInit) {
        g_routePlanner.slotBudget = g_config.routeSlotBudget;
        g_routePlanner.slotBudgetManual = g_config.routeSlotBudgetManual;
        g_routePlanner.routeMode = SanitizeRouteMode(g_config.routeMode);
        g_routePlanner.haulScope = std::clamp(g_config.haulScope, 0, 2);
        g_routePlannerInit = true;
    } else if (!g_routePlanner.locked) {
        const RouteMode cfgMode = SanitizeRouteMode(g_config.routeMode);
        if (g_routePlanner.routeMode != cfgMode) {
            g_routePlanner.routeMode = cfgMode;
            ++g_routePlanner.revision;
        }
        const int cfgScope = std::clamp(g_config.haulScope, 0, 2);
        if (g_routePlanner.haulScope != cfgScope) {
            g_routePlanner.haulScope = cfgScope;
            ++g_routePlanner.revision;
        }
        if (g_routePlanner.slotBudget != g_config.routeSlotBudget ||
            g_routePlanner.slotBudgetManual != g_config.routeSlotBudgetManual) {
            g_routePlanner.slotBudget = g_config.routeSlotBudget;
            g_routePlanner.slotBudgetManual = g_config.routeSlotBudgetManual;
            ++g_routePlanner.revision;
        }
    }

    auto applyBoardAction = [&](BoardKeyAction act, int capturedVk = 0) {
        const int prevSlotBudget = g_config.routeSlotBudget;
        const bool prevBudgetManual = g_config.routeSlotBudgetManual;
        const BoardActionResult res = HandleBoardKeyAction(g_boardNav, g_config, act, capturedVk);
        if (res.closeRequested) {
            g_config.showLogisticsBoard = false;
            g_boardPage = 0;
            g_boardNav.boardPage = 0;
        }
        if (res.configChanged) {
            if (g_config.routeSlotBudget != prevSlotBudget &&
                g_config.routeSlotBudgetManual == prevBudgetManual) {
                // Editing the numeric budget implicitly switches off auto live capacity.
                g_config.routeSlotBudgetManual = true;
            }
            MarkConfigDirty();
            g_overpackRadiusMeters.store(g_config.overpackRadiusMeters,
                                         std::memory_order_relaxed);
            g_routePlanner.slotBudget = g_config.routeSlotBudget;
            g_routePlanner.slotBudgetManual = g_config.routeSlotBudgetManual;
            ++g_routePlanner.revision;
        }
        if (res.tabChanged || res.filterChanged) {
            g_boardPage = 0;
            g_boardNav.boardPage = 0;
        }
        if (!res.toastText.empty()) {
            PushToast(res.toastText,
                      res.configChanged ? IM_COL32(46, 213, 125, 255)
                                        : IM_COL32(64, 198, 255, 255));
        }
    };

    // Settings hotkey-capture modal owns the keyboard while active: never let a global
    // hotkey or gamepad chord fire and mutate state during a rebind.
    if (g_config.showLogisticsBoard && g_config.boardTab == kBoardTabSettings &&
        g_boardNav.settings.capturingHotkey) {
        if (Pressed(VK_ESCAPE)) {
            applyBoardAction(BoardKeyAction::Escape);
            g_captureDetector.Reset();
        } else {
            bool down[256]{};
            for (int vk = 0; vk < 256; ++vk) {
                down[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
            }
            const int captured = g_captureDetector.Poll(down);
            if (captured != 0) {
                applyBoardAction(BoardKeyAction::CaptureKey, captured);
                g_captureDetector.Reset();
            }
        }
        return;
    }
    g_captureDetector.Reset();

    // Drop a stale Bulk Hub override once the active hub list no longer offers it.
    if (!g_routePlanner.locked && !g_routePlanner.bulkHubOverrideZoneId.empty() &&
        g_frameLogiLevel == g_routePlanner.levelId && !g_overlayFeedback.bulkHubIds.empty() &&
        std::find(g_overlayFeedback.bulkHubIds.begin(), g_overlayFeedback.bulkHubIds.end(),
                  g_routePlanner.bulkHubOverrideZoneId) == g_overlayFeedback.bulkHubIds.end()) {
        g_routePlanner.bulkHubOverrideZoneId.clear();
        ++g_routePlanner.revision;
    }

    // Route planner hotkeys:
    //   Alt+1..4 toggle Quick Win suggestions, Alt+A auto-bundle,
    //   Alt+N mark next pickup loaded, Alt+R reset loaded pickups,
    //   Alt+S cycle slot budget, Alt+C clear route.
    for (int i = 0; i < 4; ++i) {
        if (AltPressed('1' + i)) {
            if (g_routePlanner.locked) {
                PushToast("Plan locked · Alt+L to unlock", IM_COL32(244, 184, 37, 255));
                continue;
            }
            if (static_cast<size_t>(i) < g_overlayFeedback.quickWinKeys.size()) {
                const std::string& key = g_overlayFeedback.quickWinKeys[static_cast<size_t>(i)];
                const std::string title =
                    static_cast<size_t>(i) < g_overlayFeedback.quickWinTitles.size()
                        ? g_overlayFeedback.quickWinTitles[static_cast<size_t>(i)]
                        : ("#" + std::to_string(i + 1));
                if (!key.empty()) {
                    std::string logKey = key;
                    std::replace(logKey.begin(), logKey.end(), '\n', '/');
                    const size_t nl = key.find('\n');
                    const std::string qid = (nl == std::string::npos) ? key : key.substr(0, nl);
                    const std::string wildKey = qid.empty() ? std::string{} : (qid + "\n*");
                    const bool uiSelected =
                        static_cast<size_t>(i) < g_overlayFeedback.quickWinSelected.size() &&
                        g_overlayFeedback.quickWinSelected[static_cast<size_t>(i)];
                    const bool isActive =
                        g_routePlanner.selectedKeys.count(key) > 0 ||
                        (!wildKey.empty() && g_routePlanner.selectedKeys.count(wildKey) > 0) ||
                        uiSelected;
                    if (isActive) {
                        g_routePlanner.selectedKeys.erase(key);
                        if (!wildKey.empty()) g_routePlanner.selectedKeys.erase(wildKey);
                        g_routePlanner.excludedKeys.insert(key);
                        ++g_routePlanner.revision;
                        PushToast("Route: Removed " + title, IM_COL32(190, 200, 214, 255));
                        Log("route: removed suggestion #%d (%s)", i + 1, logKey.c_str());
                    } else {
                        g_routePlanner.excludedKeys.erase(key);
                        if (!wildKey.empty()) g_routePlanner.excludedKeys.erase(wildKey);
                        g_routePlanner.selectedKeys.insert(key);
                        ++g_routePlanner.revision;
                        PushToast("Route: Added " + title, IM_COL32(46, 213, 125, 255));
                        Log("route: added suggestion #%d (%s)", i + 1, logKey.c_str());
                    }
                }
            }
        }
    }
    if (AltPressed('A')) {
        if (g_routePlanner.locked) {
            PushToast("Plan locked · Alt+L to unlock", IM_COL32(244, 184, 37, 255));
        } else {
            g_routePlanner.autoBundle = !g_routePlanner.autoBundle;
            ++g_routePlanner.revision;
            const std::string bStr = g_routePlanner.slotBudget > 0
                                         ? (std::to_string(g_routePlanner.slotBudget) + "s")
                                         : "ANY";
            PushToast(g_routePlanner.autoBundle ? ("Auto-Bundle ON (" + bStr + " budget)")
                                                : "Auto-Bundle OFF",
                      g_routePlanner.autoBundle ? IM_COL32(46, 213, 125, 255)
                                                : IM_COL32(190, 200, 214, 255));
            Log("route: auto-bundle %s (budget=%d)", g_routePlanner.autoBundle ? "ON" : "OFF",
                g_routePlanner.slotBudget);
        }
    }
    if (AltPressed('N')) {
        if (!g_overlayFeedback.activePickupKey.empty()) {
            g_routePlanner.visitedPickupKeys.insert(g_overlayFeedback.activePickupKey);
            ++g_routePlanner.revision;
            PushToast("Marked loaded: " + g_overlayFeedback.activePickupZone,
                      IM_COL32(46, 213, 125, 255));
            Log("route: manually marked pickup loaded (%s)",
                g_overlayFeedback.activePickupKey.c_str());
        } else {
            PushToast("No active pickup stop to mark loaded", IM_COL32(190, 200, 214, 255));
        }
    }
    if (AltPressed('O')) {
        if (g_routePlanner.locked) {
            PushToast("Plan locked · Alt+L to unlock", IM_COL32(244, 184, 37, 255));
        } else {
            g_routePlanner.allowOverpack = !g_routePlanner.allowOverpack;
            ++g_routePlanner.revision;
            PushToast(g_routePlanner.allowOverpack
                          ? "Overpack ON: bundle past the slot budget, excess rides loose"
                          : "Overpack OFF",
                      g_routePlanner.allowOverpack ? IM_COL32(244, 184, 37, 255)
                                                   : IM_COL32(190, 200, 214, 255));
            Log("route: overpack %s", g_routePlanner.allowOverpack ? "ON" : "OFF");
        }
    }
    if (AltPressed('C')) {
        if (g_routePlanner.locked) {
            PushToast("Plan locked · Alt+L to unlock", IM_COL32(244, 184, 37, 255));
        } else {
            g_routePlanner.selectedKeys.clear();
            g_routePlanner.excludedKeys.clear();
            g_routePlanner.bulkHubOverrideZoneId.clear();
            g_routePlanner.visitedPickupKeys.clear();
            g_routePlanner.dwellKey.clear();
            g_routePlanner.dwellSeconds = 0.0f;
            g_routePlanner.autoBundle = false;
            ++g_routePlanner.revision;
            PushToast("Route: Cleared bundled stops & overrides", IM_COL32(244, 184, 37, 255));
            Log("route: cleared bundled stops");
        }
    }
    if (AltPressed('R')) {
        g_routePlanner.visitedPickupKeys.clear();
        g_routePlanner.dwellKey.clear();
        g_routePlanner.dwellSeconds = 0.0f;
        ++g_routePlanner.revision;
        PushToast("Route: Reset loaded pickup flags", IM_COL32(64, 198, 255, 255));
        Log("route: reset visited pickup flags");
    }
    if (AltPressed('S')) {
        if (g_routePlanner.locked) {
            PushToast("Plan locked · Alt+L to unlock", IM_COL32(244, 184, 37, 255));
        } else {
            static constexpr int kBudgets[] = {2, 4, 5, 6, 8, 0};
            if (!g_routePlanner.slotBudgetManual) {
                g_routePlanner.slotBudgetManual = true;
                g_routePlanner.slotBudget = kBudgets[0];
                g_config.routeSlotBudget = kBudgets[0];
                g_config.routeSlotBudgetManual = true;
                MarkConfigDirty();
                ++g_routePlanner.revision;
                PushToast("Route Slot Budget: 2 slots", IM_COL32(64, 198, 255, 255));
                Log("route: slot budget=2 (manual)");
            } else {
                int idx = -1;
                for (size_t bi = 0; bi < std::size(kBudgets); ++bi) {
                    if (g_routePlanner.slotBudget == kBudgets[bi]) {
                        idx = static_cast<int>(bi);
                        break;
                    }
                }
                if (idx >= 0 && static_cast<size_t>(idx + 1) >= std::size(kBudgets)) {
                    g_routePlanner.slotBudgetManual = false;
                    g_routePlanner.slotBudget = 4;
                    g_config.routeSlotBudget = 4;
                    g_config.routeSlotBudgetManual = false;
                    MarkConfigDirty();
                    ++g_routePlanner.revision;
                    PushToast("Route Slot Budget: Auto (live rig)", IM_COL32(64, 198, 255, 255));
                    Log("route: slot budget=auto");
                } else {
                    const int next = (idx >= 0) ? kBudgets[idx + 1] : 4;
                    g_routePlanner.slotBudget = next;
                    g_config.routeSlotBudget = next;
                    g_config.routeSlotBudgetManual = true;
                    MarkConfigDirty();
                    ++g_routePlanner.revision;
                    PushToast(next > 0
                                  ? ("Route Slot Budget: " + std::to_string(next) + " slots")
                                  : "Route Slot Budget: Unlimited",
                              IM_COL32(64, 198, 255, 255));
                    Log("route: slot budget=%d (manual)", next);
                }
            }
        }
    }
    if (AltPressed('L')) {
        if (!g_routePlanner.locked) {
            if (g_frameLogiLevel != g_routePlanner.levelId || g_config.hudPreset == 3 ||
                !g_frameLogi.route.active || g_frameLogi.route.stops.empty()) {
                PushToast("No active route to lock", IM_COL32(244, 184, 37, 255));
            } else {
                g_lockedPlan = CaptureLockedPlan(g_frameLogi, g_routePlanner.levelId);
                g_routePlanner.locked = true;
                g_lockedPlanApplied = false;
                ++g_routePlanner.revision;
                const size_t stops = g_lockedPlan.route.stops.size();
                PushToast("Plan LOCKED · " + std::to_string(stops) +
                              (stops == 1 ? " stop · Alt+L unlock" : " stops · Alt+L unlock"),
                          IM_COL32(244, 184, 37, 255));
                Log("route: plan locked (%zu stops, %zu quick wins, %zu load items)", stops,
                    g_lockedPlan.quickWins.size(), g_lockedPlan.loadPlan.items.size());
            }
        } else {
            g_routePlanner.locked = false;
            g_lockedPlan = LockedPlan{};
            g_lockedPlanApplied = false;
            ++g_routePlanner.revision;
            PushToast("Plan UNLOCKED · scanning resumed", IM_COL32(190, 200, 214, 255));
            Log("route: plan unlocked");
        }
    }
    if (AltPressed(g_config.hotkeyCycleRouteMode)) {
        if (g_routePlanner.locked) {
            PushToast("Plan locked · Alt+L to unlock", IM_COL32(244, 184, 37, 255));
        } else {
            g_routePlanner.routeMode = (g_routePlanner.routeMode == RouteMode::Hauling)
                                           ? RouteMode::Mission
                                           : RouteMode::Hauling;
            g_config.routeMode = static_cast<int>(g_routePlanner.routeMode);
            MarkConfigDirty();
            ++g_routePlanner.revision;
            const bool hauling = (g_routePlanner.routeMode == RouteMode::Hauling);
            std::string modeMsg;
            if (hauling) {
                if (g_frameLogi.onboardHold) {
                    modeMsg = "BULK HAULING ON · deliver onboard cargo first";
                    if (g_frameLogi.loadPlan.valid && !g_frameLogi.loadPlan.zoneName.empty()) {
                        modeMsg += " -> load @ " + g_frameLogi.loadPlan.zoneName;
                    }
                } else {
                    modeMsg = "Mode: BULK HAULING · 1-stop fill & multi-drop";
                }
            } else {
                modeMsg = "Mode: MISSION FOCUS · on-route tasks & objectives";
            }
            PushToast(modeMsg,
                      hauling ? IM_COL32(96, 210, 248, 255) : IM_COL32(244, 184, 37, 255));
            Log("route: mode=%s onboardHold=%d", hauling ? "BulkHauling" : "MissionCompletion",
                g_frameLogi.onboardHold ? 1 : 0);
        }
    }
    if (Pressed(g_config.hotkeyToggleMinimap)) {
        g_config.minimapEnabled = !g_config.minimapEnabled;
        MarkConfigDirty();
        PushToast(g_config.minimapEnabled ? "Minimap ON" : "Minimap OFF",
                  g_config.minimapEnabled ? IM_COL32(64, 198, 255, 255)
                                          : IM_COL32(190, 200, 214, 255));
        Log("hotkey: minimap %s", g_config.minimapEnabled ? "on" : "off");
    }
    if (Pressed(g_config.hotkeyToggleStatus)) {
        g_config.showStatus = !g_config.showStatus;
        MarkConfigDirty();
        PushToast(g_config.showStatus ? "Compass Tape ON" : "Compass Tape OFF",
                  g_config.showStatus ? IM_COL32(64, 198, 255, 255)
                                      : IM_COL32(190, 200, 214, 255));
    }
    if (Pressed(g_config.hotkeyToggleQuest)) {
        g_config.showQuestPanel = !g_config.showQuestPanel;
        MarkConfigDirty();
        PushToast(g_config.showQuestPanel ? "Co-Driver & Cargo HUD ON"
                                          : "Co-Driver & Cargo HUD OFF",
                  g_config.showQuestPanel ? IM_COL32(64, 198, 255, 255)
                                          : IM_COL32(190, 200, 214, 255));
    }
    if (Pressed(g_config.hotkeyToggleNearby)) {
        g_config.showNearbyNeeds = !g_config.showNearbyNeeds;
        MarkConfigDirty();
        PushToast(g_config.showNearbyNeeds ? "Stopped Dispatch Drawer ON"
                                           : "Stopped Dispatch Drawer OFF",
                  g_config.showNearbyNeeds ? IM_COL32(64, 198, 255, 255)
                                           : IM_COL32(190, 200, 214, 255));
    }
    if (AltPressed(g_config.hotkeyBundleBridge)) {
        if (g_routePlanner.locked) {
            PushToast("Plan locked · Alt+L to unlock", IM_COL32(244, 184, 37, 255));
        } else if (!g_overlayFeedback.bridgeFirstKey.empty()) {
            const std::string& bKey = g_overlayFeedback.bridgeFirstKey;
            const std::string& bTitle = g_overlayFeedback.bridgeFirstTitle;
            if (g_routePlanner.selectedKeys.count(bKey)) {
                g_routePlanner.selectedKeys.erase(bKey);
                ++g_routePlanner.revision;
                PushToast("Removed bridge repair: " + bTitle, IM_COL32(190, 200, 214, 255));
            } else {
                g_routePlanner.selectedKeys.insert(bKey);
                ++g_routePlanner.revision;
                PushToast("Bundled Bridge-First: " + bTitle, IM_COL32(46, 213, 125, 255));
            }
            Log("route: bridge-first toggled (%s)", bKey.c_str());
        } else {
            PushToast("No Bridge-First detour active on route", IM_COL32(190, 200, 214, 255));
        }
    }
    if (Pressed(g_config.hotkeyDrawerPeek)) {
        const bool nextOpen = !g_hudState.drawer.stoppedOpen;
        g_hudState.drawer.stoppedOpen = nextOpen;
        g_hudState.drawer.manualPeek = nextOpen;
        g_hudState.drawer.belowThreshSec = 0.0f;
        PushToast(nextOpen ? "Dispatch Drawer OPEN" : "Dispatch Drawer CLOSED",
                  IM_COL32(64, 198, 255, 255), 1.6f);
    }
    if (Pressed(g_config.hotkeyToggleSettings)) {
        if (g_config.showLogisticsBoard && g_config.boardTab == kBoardTabSettings) {
            g_config.showLogisticsBoard = false;
            g_boardNav.settings.capturingHotkey = false;
        } else {
            g_config.showLogisticsBoard = true;
            OpenSettingsBoardTab(g_boardNav, g_config);
            g_boardPage = 0;
            PushToast("Board: Settings (Keyboard: Arrows · Enter · Esc)",
                      IM_COL32(236, 184, 52, 255));
        }
    }
    if (Pressed(g_config.hotkeyToggleBoard)) {
        g_config.showLogisticsBoard = !g_config.showLogisticsBoard;
        g_boardNav.settings.capturingHotkey = false;
        g_boardPage = 0;
        g_boardNav.boardPage = 0;
    }

    // Optional read-only XInput LB-chord controller actions
    if (g_config.gamepadChordsEnabled) {
        const GamepadChord chord =
            g_xinputPoller.PollChord(g_gamepadTracker, NowSteadySec(), true, 0);
        if (chord == GamepadChord::CycleMinimapZoom) {
            g_config.minimapZoomStep = (g_config.minimapZoomStep + 1) % 3;
            MarkConfigDirty();
            static constexpr const char* kZoomNames[3] = {
                "Cruising (Auto)", "Regional (520m)", "Full-Map Tactical"};
            PushToast(std::string("Minimap Zoom: ") + kZoomNames[g_config.minimapZoomStep]);
        } else if (chord == GamepadChord::CycleHudPreset) {
            g_config.hudPreset = (g_config.hudPreset + 1) % 4;
            MarkConfigDirty();
            static constexpr const char* kPresetNames[4] = {"Full", "Focused", "Minimal", "Hidden"};
            PushToast(std::string("HUD Preset: ") + kPresetNames[g_config.hudPreset]);
        } else if (chord == GamepadChord::ToggleDrawerPeek) {
            const bool nextOpen = !g_hudState.drawer.stoppedOpen;
            g_hudState.drawer.stoppedOpen = nextOpen;
            g_hudState.drawer.manualPeek = nextOpen;
            g_hudState.drawer.belowThreshSec = 0.0f;
            PushToast(nextOpen ? "Dispatch Drawer OPEN" : "Dispatch Drawer CLOSED");
        } else if (chord == GamepadChord::ToggleDispatchBoard) {
            g_config.showLogisticsBoard = !g_config.showLogisticsBoard;
            g_boardNav.settings.capturingHotkey = false;
            g_boardPage = 0;
        } else if (chord == GamepadChord::TogglePlanLock) {
            if (!g_routePlanner.locked) {
                if (g_frameLogiLevel == g_routePlanner.levelId && g_config.hudPreset != 3 &&
                    g_frameLogi.route.active && !g_frameLogi.route.stops.empty()) {
                    g_lockedPlan = CaptureLockedPlan(g_frameLogi, g_routePlanner.levelId);
                    g_routePlanner.locked = true;
                    g_lockedPlanApplied = false;
                    ++g_routePlanner.revision;
                    PushToast("Plan LOCKED (LB+Right)", IM_COL32(244, 184, 37, 255));
                }
            } else {
                g_routePlanner.locked = false;
                g_lockedPlan = LockedPlan{};
                g_lockedPlanApplied = false;
                ++g_routePlanner.revision;
                PushToast("Plan UNLOCKED (LB+Right)", IM_COL32(190, 200, 214, 255));
            }
        }
    }

    // Keyboard-only 5-tab Dispatch Board & Settings navigation (no mouse usage needed)
    if (g_config.showLogisticsBoard) {
                for (int vk = 0x08; vk <= 0xDF; ++vk) {
                    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
                    const bool edge = down && !g_captureDown[vk];
                    g_captureDown[vk] = down;
                    if (edge && IsBindableHotkeyVk(vk)) {
                        applyBoardAction(BoardKeyAction::CaptureKey, vk);
                        break;
                    }
        std::fill(std::begin(g_captureDown), std::end(g_captureDown), false);
        if (Pressed(VK_ESCAPE)) applyBoardAction(BoardKeyAction::Escape);
        if (g_config.showLogisticsBoard) {
            if (Pressed(g_config.hotkeyBoardNextTab) || Pressed(0xBF) || Pressed(VK_DIVIDE)) {
                applyBoardAction(BoardKeyAction::BoardNextTab);
            }
            if (Pressed(g_config.hotkeyBoardPrevTab)) {
                applyBoardAction(BoardKeyAction::BoardPrevTab);
            }
            if (Pressed(VK_TAB)) {
                const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                applyBoardAction(shift ? BoardKeyAction::TabPrev : BoardKeyAction::TabNext);
            }
            if (g_config.boardTab == kBoardTabSettings) {
                if (Pressed(VK_UP)) applyBoardAction(BoardKeyAction::Up);
                if (Pressed(VK_DOWN)) applyBoardAction(BoardKeyAction::Down);
                if (Pressed(VK_LEFT)) applyBoardAction(BoardKeyAction::Left);
                if (Pressed(VK_RIGHT)) applyBoardAction(BoardKeyAction::Right);
                if (Pressed(VK_RETURN)) applyBoardAction(BoardKeyAction::Enter);
                if (Pressed(VK_BACK)) applyBoardAction(BoardKeyAction::Backspace);
                if (Pressed(VK_DELETE)) applyBoardAction(BoardKeyAction::UnbindHotkey);
                for (int ci = 0; ci < 6; ++ci) {
                    if (Pressed('1' + ci)) {
                        applyBoardAction(static_cast<BoardKeyAction>(
                            static_cast<int>(BoardKeyAction::SelectCategory1) + ci));
                    }
                }
            } else {
                if (g_config.boardTab == kBoardTabCargoGrid) {
                    const int allocCount =
                        static_cast<int>(g_overlayFeedback.routeAllocKeys.size());
                    if (allocCount > 0) {
                        g_boardNav.routeAllocCursor =
                            std::clamp(g_boardNav.routeAllocCursor, 0, allocCount - 1);
                        if (Pressed(VK_UP)) {
                            g_boardNav.routeAllocCursor =
                                (g_boardNav.routeAllocCursor - 1 + allocCount) % allocCount;
                        }
                        if (Pressed(VK_DOWN)) {
                            g_boardNav.routeAllocCursor =
                                (g_boardNav.routeAllocCursor + 1) % allocCount;
                        }
                        if (Pressed(VK_RETURN) || Pressed(VK_SPACE)) {
                            if (g_routePlanner.locked) {
                                PushToast("Plan locked · Alt+L to unlock",
                                          IM_COL32(244, 184, 37, 255));
                            } else {
                                const size_t idx =
                                    static_cast<size_t>(g_boardNav.routeAllocCursor);
                                const std::string& key = g_overlayFeedback.routeAllocKeys[idx];
                                const std::string& title =
                                    idx < g_overlayFeedback.routeAllocTitles.size()
                                        ? g_overlayFeedback.routeAllocTitles[idx]
                                        : key;
                                const bool curSel =
                                    idx < g_overlayFeedback.routeAllocSelected.size() &&
                                    g_overlayFeedback.routeAllocSelected[idx];
                                const size_t nl = key.find('\n');
                                const std::string qid =
                                    (nl == std::string::npos) ? key : key.substr(0, nl);
                                const std::string wildKey =
                                    qid.empty() ? std::string{} : (qid + "\n*");
                                if (curSel) {
                                    g_routePlanner.selectedKeys.erase(key);
                                    if (!wildKey.empty()) {
                                        g_routePlanner.selectedKeys.erase(wildKey);
                                    }
                                    g_routePlanner.excludedKeys.insert(key);
                                    ++g_routePlanner.revision;
                                    PushToast("Route Builder: Excluded " + title,
                                              IM_COL32(190, 200, 214, 255));
                                } else {
                                    g_routePlanner.excludedKeys.erase(key);
                                    if (!wildKey.empty()) {
                                        g_routePlanner.excludedKeys.erase(wildKey);
                                    }
                                    g_routePlanner.selectedKeys.insert(key);
                                    ++g_routePlanner.revision;
                                    PushToast("Route Builder: Added " + title,
                                              IM_COL32(46, 213, 125, 255));
                                }
                            }
                        }
                    }
                    if (Pressed('H') || Pressed(VK_LEFT) || Pressed(VK_RIGHT)) {
                        if (g_routePlanner.locked) {
                            PushToast("Plan locked · Alt+L to unlock",
                                      IM_COL32(244, 184, 37, 255));
                        } else if (!g_overlayFeedback.bulkHubIds.empty()) {
                            const int nHubs =
                                static_cast<int>(g_overlayFeedback.bulkHubIds.size());
                            int curIdx = -1;  // -1 = Auto Best
                            if (!g_routePlanner.bulkHubOverrideZoneId.empty()) {
                                for (int hi = 0; hi < nHubs; ++hi) {
                                    if (g_overlayFeedback.bulkHubIds[static_cast<size_t>(hi)] ==
                                        g_routePlanner.bulkHubOverrideZoneId) {
                                        curIdx = hi;
                                        break;
                                    }
                                }
                            }
                            const int nextIdx = (curIdx + 1 >= nHubs) ? -1 : curIdx + 1;
                            if (nextIdx < 0) {
                                g_routePlanner.bulkHubOverrideZoneId.clear();
                                PushToast("Bulk Hub: Auto Best", IM_COL32(96, 210, 248, 255));
                            } else {
                                g_routePlanner.bulkHubOverrideZoneId =
                                    g_overlayFeedback.bulkHubIds[static_cast<size_t>(nextIdx)];
                                const std::string hubName =
                                    static_cast<size_t>(nextIdx) <
                                            g_overlayFeedback.bulkHubNames.size()
                                        ? g_overlayFeedback.bulkHubNames[static_cast<size_t>(nextIdx)]
                                        : g_routePlanner.bulkHubOverrideZoneId;
                                PushToast("Bulk Hub: " + hubName + " (Override)",
                                          IM_COL32(96, 210, 248, 255));
                            }
                            ++g_routePlanner.revision;
                        }
                    }
                    if (Pressed('S')) {
                        if (g_routePlanner.locked) {
                            PushToast("Plan locked · Alt+L to unlock",
                                      IM_COL32(244, 184, 37, 255));
                        } else {
                            g_config.haulScope = (std::clamp(g_config.haulScope, 0, 2) + 1) % 3;
                            g_routePlanner.haulScope = g_config.haulScope;
                            MarkConfigDirty();
                            ++g_routePlanner.revision;
                            static constexpr const char* kScopeNames[3] = {
                                "Open + Future Stages", "Open Missions Only",
                                "Include Locked Pre-Stage"};
                            PushToast(std::string("Hauling Scope: ") +
                                          kScopeNames[g_config.haulScope],
                                      IM_COL32(96, 210, 248, 255));
                        }
                    }
                } else if (g_config.boardTab == kBoardTabMissions) {
                    if (Pressed('F')) applyBoardAction(BoardKeyAction::CycleFilter);
                    if (Pressed(VK_BACK)) applyBoardAction(BoardKeyAction::Backspace);
                    const int mCount = static_cast<int>(g_overlayFeedback.missionRowQuestIds.size());
                    if (mCount > 0) {
                        g_boardNav.selectedRow = std::clamp(g_boardNav.selectedRow, 0, mCount - 1);
                        if (Pressed(VK_UP)) {
                            g_boardNav.selectedRow = (g_boardNav.selectedRow - 1 + mCount) % mCount;
                        }
                        if (Pressed(VK_DOWN)) {
                            g_boardNav.selectedRow = (g_boardNav.selectedRow + 1) % mCount;
                        }
                        if (Pressed(VK_RETURN) || Pressed(VK_SPACE)) {
                            if (g_routePlanner.locked) {
                                PushToast("Plan locked · Alt+L to unlock",
                                          IM_COL32(244, 184, 37, 255));
                            } else {
                                const size_t idx = static_cast<size_t>(g_boardNav.selectedRow);
                                const std::string& qid = g_overlayFeedback.missionRowQuestIds[idx];
                                const std::string& title =
                                    idx < g_overlayFeedback.missionRowTitles.size()
                                        ? g_overlayFeedback.missionRowTitles[idx]
                                        : qid;
                                const bool selectable =
                                    idx < g_overlayFeedback.missionRowSelectable.size() &&
                                    g_overlayFeedback.missionRowSelectable[idx];
                                const bool pinned =
                                    idx < g_overlayFeedback.missionRowPinned.size() &&
                                    g_overlayFeedback.missionRowPinned[idx];
                                if (!selectable) {
                                    PushToast("Locked mission · complete prerequisites first",
                                              IM_COL32(235, 132, 46, 255));
                                } else {
                                    const std::string prefix = qid + "\n";
                                    for (auto it = g_routePlanner.selectedKeys.begin();
                                         it != g_routePlanner.selectedKeys.end();) {
                                        if (it->rfind(prefix, 0) == 0) {
                                            it = g_routePlanner.selectedKeys.erase(it);
                                        } else {
                                            ++it;
                                        }
                                    }
                                    for (auto it = g_routePlanner.excludedKeys.begin();
                                         it != g_routePlanner.excludedKeys.end();) {
                                        if (it->rfind(prefix, 0) == 0) {
                                            it = g_routePlanner.excludedKeys.erase(it);
                                        } else {
                                            ++it;
                                        }
                                    }
                                    if (pinned) {
                                        g_routePlanner.excludedKeys.insert(qid + "\n*");
                                        ++g_routePlanner.revision;
                                        PushToast("Route: Unpinned " + title,
                                                  IM_COL32(190, 200, 214, 255));
                                        Log("route: mission picker unpinned (%s)", qid.c_str());
                                    } else {
                                        g_routePlanner.selectedKeys.insert(qid + "\n*");
                                        ++g_routePlanner.revision;
                                        PushToast("Route: Pinned " + title,
                                                  IM_COL32(46, 213, 125, 255));
                                        Log("route: mission picker pinned (%s)", qid.c_str());
                                    }
                                }
                            }
                        }
                    }
                    if (Pressed(VK_LEFT)) {
                        g_boardPage = std::max(0, g_boardPage - 1);
                        g_boardNav.selectedRow = 0;
                    }
                    if (Pressed(VK_RIGHT)) {
                        ++g_boardPage;
                        g_boardNav.selectedRow = 0;
                    }
                }
                if (Pressed(VK_NEXT)) {
                    ++g_boardPage;
                    if (g_config.boardTab == kBoardTabMissions) g_boardNav.selectedRow = 0;
                }
                if (Pressed(VK_PRIOR)) {
                    g_boardPage = std::max(0, g_boardPage - 1);
                    if (g_config.boardTab == kBoardTabMissions) g_boardNav.selectedRow = 0;
                }
                g_boardPage = std::clamp(g_boardPage, 0, g_overlayFeedback.maxBoardPage);
                g_boardNav.boardPage = g_boardPage;
            }
        }
    }
    if (Pressed(g_config.hotkeyCyclePreset)) {
        g_config.hudPreset = (g_config.hudPreset + 1) % 4;
        MarkConfigDirty();
        static constexpr const char* kPresetNames[4] = {"Full", "Focused", "Minimal", "Hidden"};
        PushToast(std::string("HUD Preset: ") + kPresetNames[g_config.hudPreset]);
        Log("hotkey: hud preset=%s", kPresetNames[g_config.hudPreset]);
    }
    if (Pressed(g_config.hotkeyCycleCorner)) {
        g_config.minimapCorner = (g_config.minimapCorner + 1) % 4;
        MarkConfigDirty();
        static constexpr const char* kCornerNames[4] = {"Top-Right", "Top-Left", "Bottom-Right",
                                                        "Bottom-Left"};
        PushToast(std::string("Minimap Corner: ") + kCornerNames[g_config.minimapCorner]);
        Log("hotkey: minimap corner=%d", g_config.minimapCorner);
    }
    if (Pressed(g_config.hotkeyToggleRotate)) {
        g_config.rotateWithPlayer = !g_config.rotateWithPlayer;
        MarkConfigDirty();
        PushToast(g_config.rotateWithPlayer ? "Minimap: Heading-Up" : "Minimap: North-Up");
        Log("hotkey: rotate %s", g_config.rotateWithPlayer ? "on" : "off");
    }
    if (Pressed(g_config.hotkeyToggleHud)) {
        g_config.showMinimapHud = !g_config.showMinimapHud;
        MarkConfigDirty();
        PushToast(g_config.showMinimapHud ? "Minimap Telemetry ON" : "Minimap Telemetry OFF",
                  g_config.showMinimapHud ? IM_COL32(64, 198, 255, 255)
                                          : IM_COL32(190, 200, 214, 255));
    }
    if (Pressed(g_config.hotkeyCycleZoom)) {
        g_config.minimapZoomStep = (g_config.minimapZoomStep + 1) % 3;
        MarkConfigDirty();
        static constexpr const char* kZoomNames[3] = {
            "Cruising (Auto)", "Regional (520m)", "Full-Map Tactical"};
        PushToast(std::string("Minimap Zoom: ") + kZoomNames[g_config.minimapZoomStep]);
        Log("hotkey: minimap zoom step=%d (%s)", g_config.minimapZoomStep,
            kZoomNames[g_config.minimapZoomStep]);
    }
    if (Pressed(g_config.hotkeyZoomIn) || Pressed(VK_ADD)) {
        if (g_config.minimapZoomStep > 0) {
            --g_config.minimapZoomStep;
            MarkConfigDirty();
            static constexpr const char* kZoomNames[3] = {
                "Cruising (Auto)", "Regional (520m)", "Full-Map Tactical"};
            PushToast(std::string("Minimap Zoom: ") + kZoomNames[g_config.minimapZoomStep]);
        } else {
            g_config.zoomMeters = std::clamp(g_config.zoomMeters * 0.8f, 40.0f, 1200.0f);
            MarkConfigDirty();
            const int zm = static_cast<int>(std::lround(g_config.zoomMeters));
            PushToast("Minimap Zoom: " + std::to_string(zm) + "m (manual · " +
                          FormatVirtualKeyName(g_config.hotkeyCycleZoom) + " auto)",
                      IM_COL32(64, 198, 255, 255), 1.8f);
        }
    }
    if (Pressed(g_config.hotkeyZoomOut) || Pressed(VK_SUBTRACT)) {
        if (g_config.minimapZoomStep == 0 && g_config.zoomMeters < 420.0f) {
            g_config.zoomMeters = std::clamp(g_config.zoomMeters * 1.25f, 40.0f, 1200.0f);
            MarkConfigDirty();
            const int zm = static_cast<int>(std::lround(g_config.zoomMeters));
            PushToast("Minimap Zoom: " + std::to_string(zm) + "m (manual · " +
                          FormatVirtualKeyName(g_config.hotkeyCycleZoom) + " auto)",
                      IM_COL32(64, 198, 255, 255), 1.8f);
        } else if (g_config.minimapZoomStep < 2) {
            ++g_config.minimapZoomStep;
            MarkConfigDirty();
            static constexpr const char* kZoomNames[3] = {
                "Cruising (Auto)", "Regional (520m)", "Full-Map Tactical"};
            PushToast(std::string("Minimap Zoom: ") + kZoomNames[g_config.minimapZoomStep]);
        }
    }
    if (Pressed(g_config.hotkeyReload)) {
        g_config = LoadConfig(g_modDir);
        ReplaceConfig(g_config);
        g_configAutoSaver.Clear();
        g_overpackRadiusMeters.store(g_config.overpackRadiusMeters, std::memory_order_relaxed);
        g_routePlanner.slotBudget = g_config.routeSlotBudget;
        g_routePlanner.slotBudgetManual = g_config.routeSlotBudgetManual;
        ++g_routePlanner.revision;
        g_logisticsQueue.Reset();
        g_frameLogiGen = 0;
        g_lockedPlanApplied = false;
        g_minimalSaveRev = ~0ULL;
        PushToast("Config reloaded · VXNQRQoL.ini", IM_COL32(46, 213, 125, 255));
        Log("hotkey: config reloaded");
    }
    static auto lastWinch = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    static bool winchLogged = false;
    if (g_config.winchAssistEnabled) {
        bool valid = false;
        {
            std::lock_guard<std::mutex> lock(g_gameMutex);
            valid = g_game.valid;
        }
        const bool held = (GetAsyncKeyState(g_config.winchAssistHoldKey) & 0x8000) != 0;
        if (valid && held) {
            const auto now = std::chrono::steady_clock::now();
            if (now - lastWinch >= std::chrono::milliseconds(g_config.winchAssistIntervalMs)) {
                lastWinch = now;
                INPUT inputs[2]{};
                inputs[0].type = INPUT_KEYBOARD;
                inputs[0].ki.wScan = static_cast<WORD>(g_config.winchQuickScan);
                inputs[0].ki.dwFlags = KEYEVENTF_SCANCODE;
                inputs[1] = inputs[0];
                inputs[1].ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
                SendInput(2, inputs, sizeof(INPUT));
                if (!winchLogged) {
                    winchLogged = true;
                    Log("winch: assist sending QuickWinch scan 0x%X",
                        g_config.winchQuickScan);
                }
            }
        } else {
            winchLogged = false;
        }
    }

    if (Pressed(g_config.hotkeyCapture)) {
        g_capturePending = true;
        g_captureLevel.clear();
        PushToast("Captured -> VXNQRQoL-capture.png", IM_COL32(64, 198, 255, 255));
    }
    if (Pressed(g_config.hotkeyDump)) {
        GameState gs;
        std::shared_ptr<const SaveState> svPtr;
        {
            std::lock_guard<std::mutex> lock(g_gameMutex);
            gs = g_game;
        }
        {
            std::lock_guard<std::mutex> lock(g_saveMutex);
            svPtr = g_savePtr;
        }
        if (gs.buildOk && gs.base && svPtr) {
            const StringTable* strPtr = &g_data.strings();
            std::thread([base = gs.base, gs, svPtr, strPtr]() {
                DumpLiveSslProbe(base, g_modDir, gs, *svPtr, strPtr);
            }).detach();
        }
        Log("dump: base=%p tc=%p vehicle=%p rb=%p addon=%p", reinterpret_cast<void*>(gs.base),
            reinterpret_cast<void*>(gs.truckControl), reinterpret_cast<void*>(gs.vehicle),
            reinterpret_cast<void*>(gs.rigidBody), reinterpret_cast<void*>(gs.addon));
        Log("dump: pos=%.3f %.3f %.3f rot=%.3f %.3f %.3f %.3f", gs.position.x, gs.position.y,
            gs.position.z, gs.rotation.x, gs.rotation.y, gs.rotation.z, gs.rotation.w);
        uint8_t block[0x120]{};
        SIZE_T got = 0;
        if (gs.addon &&
            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(gs.addon + 0x580),
                              block, sizeof(block), &got) &&
            got == sizeof(block)) {
            const auto* p = block;
            char line[256];
            for (int i = 0; i < 0x120; i += 16) {
                std::snprintf(line, sizeof(line),
                              "%04X: %02X %02X %02X %02X %02X %02X %02X %02X  %02X %02X %02X %02X %02X %02X %02X %02X",
                              0x580 + i, p[i], p[i + 1], p[i + 2], p[i + 3], p[i + 4], p[i + 5],
                              p[i + 6], p[i + 7], p[i + 8], p[i + 9], p[i + 10], p[i + 11],
                              p[i + 12], p[i + 13], p[i + 14], p[i + 15]);
                Log("addon %s", line);
            }
        }
    }
}

void DrawFrame() {
    GameState gs;
    std::shared_ptr<const SaveState> savePtr;
    {
        std::lock_guard<std::mutex> lock(g_gameMutex);
        gs = g_game;
    }
    {
        std::lock_guard<std::mutex> lock(g_saveMutex);
        savePtr = g_savePtr;
    }
    static const SaveState kEmptySave{};
    const SaveState& save = savePtr ? *savePtr : kEmptySave;

    const auto now = std::chrono::steady_clock::now();
    if (!gs.valid || gs.levelId.empty()) {
        g_haveValidSince = false;
    } else if (!g_haveValidSince || gs.levelId != g_validLevel) {
        g_validSince = now;
        g_validLevel = gs.levelId;
        g_haveValidSince = true;
    }
    const bool dataNeeded = g_config.minimapEnabled || g_config.showQuestPanel ||
                            g_config.showStatus || g_config.showNearbyNeeds ||
                            g_config.showLogisticsBoard || g_config.captureOnStart;
    const bool stable =
        g_initialDataReady ||
        (g_haveValidSince && (now - g_validSince >= std::chrono::milliseconds(g_config.dataDelayMs)));
    if (stable && gs.valid && !gs.levelId.empty()) g_initialDataReady = true;
    if (dataNeeded && stable && gs.valid && !gs.levelId.empty()) {
        g_data.EnsureLevel(gs.levelId);
    }
    std::shared_ptr<const LevelData> levelShared = g_data.levelShared();
    if (levelShared && levelShared->loaded && levelShared->id != gs.levelId) {
        levelShared.reset();
    }
    const LevelData* level = levelShared.get();
    if (g_config.captureOnStart && stable && gs.valid && !gs.inLoadingScreen &&
        !ShouldAutoHideHud(g_config, gs) && level && level->loaded && !gs.levelId.empty() &&
        gs.levelId != g_lastCapturedLevel) {
        g_capturePending = true;
        g_captureLevel = gs.levelId;
    }

    ImGuiIO& io = ImGui::GetIO();
    io.MouseDrawCursor = false;

    const float dtSec =
        std::clamp(std::chrono::duration<float>(now - g_lastToastTick).count(), 0.0f, 0.25f);
    g_lastToastTick = now;
    if (g_toast.remainingSec > 0.0f) {
        g_toast.remainingSec = std::max(0.0f, g_toast.remainingSec - dtSec);
    }
    FlushConfigIfDue();

    // Submit logistics computation to background worker (O(1) non-blocking, coalesced).
    // Gate submission on visible HUD consumers AND skip background scanning while Alt+L
    // plan lock is active; render thread only performs an O(N) spatial bearing/distance refresh.
    const bool hudVisible =
        g_config.showLogisticsBoard ||
        ((g_config.hudPreset != 3) &&
         (g_config.minimapEnabled || g_config.showQuestPanel || g_config.showStatus ||
          g_config.showNearbyNeeds || g_capturePending));
    const MapLogistics* frameLogiPtr = nullptr;
    const auto* worldVehicles = g_data.WorldVehiclesFor(gs.levelId);
    if (level && level->loaded) {
        if (g_routePlanner.levelId != level->id) {
            g_routePlanner.levelId = level->id;
            g_routePlanner.selectedKeys.clear();
            g_routePlanner.excludedKeys.clear();
            g_routePlanner.bulkHubOverrideZoneId.clear();
            g_routePlanner.visitedPickupKeys.clear();
            g_routePlanner.dwellKey.clear();
            g_routePlanner.dwellSeconds = 0.0f;
            g_routePlanner.locked = false;
            g_lockedPlan = LockedPlan{};
            g_lockedPlanApplied = false;
            ++g_routePlanner.revision;
        }
        // Switching trucks on the same map clears per-truck "already loaded" pickup flags
        // (while preserving pinned jobs and route mode) so a fresh empty truck never skips hubs.
        static uintptr_t s_lastPlannerVehicle = 0;
        if (gs.valid && gs.vehicle != 0) {
            if (s_lastPlannerVehicle != 0 && gs.vehicle != s_lastPlannerVehicle) {
                if (!g_routePlanner.visitedPickupKeys.empty() || !g_routePlanner.dwellKey.empty()) {
                    g_routePlanner.visitedPickupKeys.clear();
                    g_routePlanner.dwellKey.clear();
                    g_routePlanner.dwellSeconds = 0.0f;
                    ++g_routePlanner.revision;
                }
            }
            s_lastPlannerVehicle = gs.vehicle;
        }
        // Region vehicle list: current map first, then siblings, so mission trailers that
        // live on another map resolve by task id without pretending they are on this one.
        if (g_regionVehiclesKey != level->id || !g_regionVehicles) {
            auto merged = std::make_shared<std::vector<WorldVehicleEntry>>();
            if (worldVehicles) *merged = *worldVehicles;
            if (auto sibs = g_data.siblingsShared()) {
                for (const LevelInfo& sib : *sibs) {
                    if (const auto* v = g_data.WorldVehiclesFor(sib.id)) {
                        merged->insert(merged->end(), v->begin(), v->end());
                    }
                }
            }
            g_regionVehicles = std::move(merged);
            g_regionVehiclesKey = level->id;
        }

        const bool planLockedActive =
            g_routePlanner.locked && g_lockedPlan.valid && g_lockedPlan.levelId == level->id;

        if (hudVisible) {
            if (!planLockedActive) {
                g_lockedPlanApplied = false;
                static const auto kEmptySavePtr = std::make_shared<const SaveState>();
                AsyncLogisticsRequest req;
                req.level = levelShared;
                req.gs = gs;
                req.save = savePtr ? savePtr : kEmptySavePtr;
                req.cfg = g_config;
                req.strings = &g_data.strings();
                req.siblings = g_data.siblingsShared();
                req.planner = g_routePlanner;
                req.hasPlanner = true;
                req.worldVehicles = worldVehicles;
                req.regionVehicles = g_regionVehicles;
                g_logisticsQueue.Submit(std::move(req));

                if (auto latest = g_logisticsQueue.GetLatest(level->id)) {
                    if (latest->generation != g_frameLogiGen || g_frameLogiLevel != level->id) {
                        g_frameLogi = latest->logistics;
                        g_frameAdvisories = latest->advisories;
                        g_frameLogiGen = latest->generation;
                        g_frameLogiLevel = level->id;
                    }
                    RefreshLogisticsSpatial(g_frameLogi, gs, g_config);
                    frameLogiPtr = &g_frameLogi;
                } else {
                    if (g_frameLogiGen != 0 || g_minimalLevel != level->id ||
                        g_minimalSaveRev != save.revision) {
                        g_frameLogi = BuildMinimalLogistics(level, save, g_data.strings(), &gs);
                        g_frameAdvisories.reset();
                        g_frameLogiGen = 0;
                        g_frameLogiLevel.clear();
                        g_minimalLevel = level->id;
                        g_minimalSaveRev = save.revision;
                    }
                    frameLogiPtr = &g_frameLogi;
                }
            } else {
                // Locked plan: zero background scans, re-apply live pickup progress ONLY when
                // save or planner revision changes, and refresh compass bearings/distances in place.
                if (!g_lockedPlanApplied || g_lockedSaveRev != save.revision ||
                    g_lockedPlannerRev != g_routePlanner.revision ||
                    g_frameLogiLevel != level->id) {
                    ApplyLockedPlan(g_frameLogi, g_lockedPlan, save, &g_routePlanner, level,
                                    &g_data.strings(), &gs);
                    g_lockedPlanApplied = true;
                    g_lockedSaveRev = save.revision;
                    g_lockedPlannerRev = g_routePlanner.revision;
                    g_frameLogiLevel = level->id;
                }
                RefreshLogisticsSpatial(g_frameLogi, gs, g_config);
                frameLogiPtr = &g_frameLogi;
            }
        }
    } else if (hudVisible) {
        if (g_frameLogiGen != 0 || !g_minimalLevel.empty() || g_minimalSaveRev != save.revision) {
            g_frameLogi = BuildMinimalLogistics(nullptr, save, g_data.strings(), &gs);
            g_frameAdvisories.reset();
            g_frameLogiGen = 0;
            g_frameLogiLevel.clear();
            g_minimalLevel.clear();
            g_minimalSaveRev = save.revision;
        }
        frameLogiPtr = &g_frameLogi;
    }

    const ImTextureID mapTex =
        (level && level->mapSrv)
            ? static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(level->mapSrv))
            : 0;
    const ImTextureID hudAtlasTex =
        g_data.hudAtlasSrv()
            ? static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(g_data.hudAtlasSrv()))
            : 0;
    OverlayFrame frame;
    frame.gs = &gs;
    frame.save = &save;
    frame.cfg = &g_config;
    frame.level = level;
    frame.mapTex = mapTex;
    frame.strings = &g_data.strings();
    frame.fonts = &g_fonts;
    frame.siblings = &g_data.siblings();
    frame.planner = &g_routePlanner;
    frame.feedback = &g_overlayFeedback;
    frame.toast = g_toast.remainingSec > 0.0f ? &g_toast : nullptr;
    frame.worldVehicles = worldVehicles;
    frame.precomputedLogi = frameLogiPtr;
    frame.boardPage = g_boardPage;
    frame.blurTex = g_blurTex;
    frame.hudAtlasTex = hudAtlasTex;
    frame.state = &g_hudState;
    frame.boardNav = &g_boardNav;
    frame.mutableCfg = &g_config;
    frame.advisories = g_frameAdvisories.get();
    DrawOverlay(frame);
}

void CreateRenderTarget() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
    if (!g_swapchain || !g_device) return;
    if (FAILED(g_device->GetDeviceRemovedReason())) return;

    ID3D11Texture2D* backBuffer = nullptr;
    const HRESULT hrBuf = g_swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                                 reinterpret_cast<void**>(&backBuffer));
    if (SUCCEEDED(hrBuf) && backBuffer) {
        const HRESULT hrRtv = g_device->CreateRenderTargetView(backBuffer, nullptr, &g_rtv);
        backBuffer->Release();
        if (FAILED(hrRtv) && g_rtv) {
            g_rtv->Release();
            g_rtv = nullptr;
        }
    }
}

void ShutdownImGui() {
    UninstallBoardWndProcHook();
    g_logisticsQueue.Stop();
    g_xinputPoller.Shutdown();
    g_hudBlur.Shutdown();
    g_blurTex = 0;
    g_data.SetDevice(nullptr);
    g_frameLogiGen = 0;
    g_frameLogiLevel.clear();
    g_frameAdvisories.reset();
    g_minimalLevel.clear();
    g_minimalSaveRev = ~0ULL;
    g_lockedPlanApplied = false;
    g_hudState.Reset();
    if (g_imguiReady) {
        g_imguiReady = false;
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        if (ImGui::GetCurrentContext() != nullptr) {
            ImGui::DestroyContext();
        }
        g_fonts = {};
    }
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
    if (g_context) {
        g_context->Release();
        g_context = nullptr;
    }
    if (g_device) {
        g_device->Release();
        g_device = nullptr;
    }
    g_swapchain = nullptr;
    g_hwnd = nullptr;
}

void LoadUiFonts(ImGuiIO& io, float targetScale = 1.0f) {
    io.Fonts->Clear();
    g_fonts = {};
    const float s = std::clamp(targetScale, 0.65f, 2.50f);
    const float szReg = std::round(22.0f * s);
    const float szSmall = std::round(19.0f * s);
    const float szBold = std::round(26.0f * s);
    const std::wstring medPath = PathJoin(g_modDir, L"TTLakesCompressed-Medium.ttf");
    const std::wstring boldPath = PathJoin(g_modDir, L"TTLakesCompressed-DemiBold.ttf");
    if (FileExists(medPath)) {
        const std::string p = Narrow(medPath);
        g_fonts.regular = io.Fonts->AddFontFromFileTTF(p.c_str(), szReg);
        g_fonts.small = io.Fonts->AddFontFromFileTTF(p.c_str(), szSmall);
    }
    if (FileExists(boldPath)) {
        const std::string p = Narrow(boldPath);
        g_fonts.bold = io.Fonts->AddFontFromFileTTF(p.c_str(), szBold);
    }
    if (!g_fonts.regular) g_fonts.regular = io.Fonts->AddFontDefault();
    if (!g_fonts.small) g_fonts.small = g_fonts.regular;
    if (!g_fonts.bold) g_fonts.bold = g_fonts.regular;
    g_fonts.bakedScale = s;
    g_loadedFontScale = s;
}

void MaybeRebuildFontsForDisplay() {
    if (!g_imguiReady || !g_hwnd) return;
    RECT rc{};
    if (!GetClientRect(g_hwnd, &rc)) return;
    const float w = static_cast<float>(rc.right - rc.left);
    const float h = static_cast<float>(rc.bottom - rc.top);
    if (w < 100.0f || h < 100.0f) return;
    const UiMetrics m = ComputeUiMetrics(ImVec2(w, h), g_config);
    if (!NeedsFontRebuild(g_loadedFontScale, m.scale)) return;
    ImGuiIO& io = ImGui::GetIO();
    LoadUiFonts(io, m.scale);
    ImGui_ImplDX11_InvalidateDeviceObjects();
    Log("overlay: rebuilt DPI font atlas for %.0fx%.0f (scale=%.2f)", w, h, m.scale);
}

void InitImGui() {
    if (g_imguiReady || !g_device || !g_context || !g_hwnd) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.ConfigErrorRecovery = true;
    io.ConfigErrorRecoveryEnableAssert = false;
    io.ConfigErrorRecoveryEnableTooltip = false;
    float initScale = 1.0f;
    RECT rc{};
    if (GetClientRect(g_hwnd, &rc) && (rc.right - rc.left) > 100 && (rc.bottom - rc.top) > 100) {
        initScale = ComputeUiMetrics(
                        ImVec2(static_cast<float>(rc.right - rc.left),
                               static_cast<float>(rc.bottom - rc.top)),
                        g_config)
                        .scale;
    }
    LoadUiFonts(io, initScale);
    ApplyUiTheme();
    if (!ImGui_ImplWin32_Init(g_hwnd)) {
        ImGui::DestroyContext();
        g_fonts = {};
        return;
    }
    if (!ImGui_ImplDX11_Init(g_device, g_context)) {
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_fonts = {};
        return;
    }
    InstallBoardWndProcHook(g_hwnd);
    g_imguiReady = true;
    Log("overlay: ImGui ready on hwnd=%p device=%p", reinterpret_cast<void*>(g_hwnd),
        reinterpret_cast<void*>(g_device));
}

bool EnsureDevice(IDXGISwapChain* swapchain) {
    if (!swapchain) return false;
    ID3D11Device* device = nullptr;
    if (FAILED(swapchain->GetDevice(__uuidof(ID3D11Device),
                                    reinterpret_cast<void**>(&device))) ||
        !device) {
        return false;
    }
    if (FAILED(device->GetDeviceRemovedReason())) {
        device->Release();
        ShutdownImGui();
        return false;
    }
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapchain->GetDesc(&desc)) || !desc.OutputWindow) {
        device->Release();
        return false;
    }
    const HWND hwnd = desc.OutputWindow;

    if (device != g_device) {
        ShutdownImGui();
        g_device = device;  // keep the reference returned by GetDevice
        g_device->GetImmediateContext(&g_context);
        if (!g_context) {
            ShutdownImGui();
            return false;
        }
        g_data.SetDevice(g_device);
        g_swapchain = swapchain;
        g_hwnd = hwnd;
        CreateRenderTarget();
        InitImGui();
    } else {
        device->Release();
        if (hwnd != g_hwnd) {
            UninstallBoardWndProcHook();
            if (g_imguiReady) {
                ImGui_ImplWin32_Shutdown();
                g_hwnd = hwnd;
                if (!ImGui_ImplWin32_Init(g_hwnd)) {
                    ImGui_ImplDX11_Shutdown();
                    if (ImGui::GetCurrentContext() != nullptr) ImGui::DestroyContext();
                    g_imguiReady = false;
                    g_fonts = {};
                } else {
                    InstallBoardWndProcHook(g_hwnd);
                }
            } else {
                g_hwnd = hwnd;
            }
        }
        if (swapchain != g_swapchain) {
            g_swapchain = swapchain;
            CreateRenderTarget();
        }
        if (!g_imguiReady) InitImGui();
        if (!g_rtv) CreateRenderTarget();
    }
    return g_imguiReady && g_rtv != nullptr && g_context != nullptr;
}

float HalfToFloat(uint16_t h) {
    const uint32_t sign = (static_cast<uint32_t>(h & 0x8000u)) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t fBits = 0;
    if (exp == 0) {
        if (mant != 0) {
            uint32_t m = mant;
            int e = -14;
            while ((m & 0x0400u) == 0) {
                m <<= 1;
                --e;
            }
            m &= 0x03FFu;
            fBits = sign | (static_cast<uint32_t>(e + 127) << 23) | (m << 13);
        } else {
            fBits = sign;
        }
    } else if (exp == 31) {
        fBits = sign | 0x7F800000u | (mant << 13);
    } else {
        fBits = sign | (static_cast<uint32_t>(exp + 112) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &fBits, sizeof(out));
    return out;
}

uint8_t LinearToSrgbByte(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    const float s = (v <= 0.0031308f) ? (v * 12.92f) : (1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f);
    return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(s * 255.0f)), 0, 255));
}

void CaptureBackbuffer() {
    if (!g_swapchain || !g_device || !g_context) return;
    ID3D11Texture2D* back = nullptr;
    if (FAILED(g_swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                      reinterpret_cast<void**>(&back))) ||
        !back) {
        Log("capture: GetBuffer failed");
        return;
    }
    D3D11_TEXTURE2D_DESC desc{};
    back->GetDesc(&desc);

    ID3D11Texture2D* srcTex = back;
    ID3D11Texture2D* resolved = nullptr;
    if (desc.SampleDesc.Count > 1) {
        D3D11_TEXTURE2D_DESC resDesc = desc;
        resDesc.SampleDesc.Count = 1;
        resDesc.SampleDesc.Quality = 0;
        resDesc.BindFlags = 0;
        resDesc.MiscFlags = 0;
        if (SUCCEEDED(g_device->CreateTexture2D(&resDesc, nullptr, &resolved)) && resolved) {
            g_context->ResolveSubresource(resolved, 0, back, 0, desc.Format);
            srcTex = resolved;
        } else {
            Log("capture: MSAA resolve texture failed");
            back->Release();
            return;
        }
    }

    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.SampleDesc.Count = 1;
    stagingDesc.SampleDesc.Quality = 0;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(g_device->CreateTexture2D(&stagingDesc, nullptr, &staging)) || !staging) {
        Log("capture: staging texture failed");
        if (resolved) resolved->Release();
        back->Release();
        return;
    }
    g_context->CopyResource(staging, srcTex);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(g_context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
        const bool isFp16 = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                          desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        std::vector<uint8_t> rgba(static_cast<size_t>(desc.Width) * desc.Height * 4);
        for (UINT y = 0; y < desc.Height; ++y) {
            const auto* src = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
            auto* dst = rgba.data() + static_cast<size_t>(y) * desc.Width * 4;
            if (isFp16) {
                const auto* src16 = reinterpret_cast<const uint16_t*>(src);
                for (UINT x = 0; x < desc.Width; ++x) {
                    dst[x * 4 + 0] = LinearToSrgbByte(HalfToFloat(src16[x * 4 + 0]));
                    dst[x * 4 + 1] = LinearToSrgbByte(HalfToFloat(src16[x * 4 + 1]));
                    dst[x * 4 + 2] = LinearToSrgbByte(HalfToFloat(src16[x * 4 + 2]));
                    dst[x * 4 + 3] = 255;
                }
            } else {
                for (UINT x = 0; x < desc.Width; ++x) {
                    dst[x * 4 + 0] = bgra ? src[x * 4 + 2] : src[x * 4 + 0];
                    dst[x * 4 + 1] = src[x * 4 + 1];
                    dst[x * 4 + 2] = bgra ? src[x * 4 + 0] : src[x * 4 + 2];
                    dst[x * 4 + 3] = 255;
                }
            }
        }
        g_context->Unmap(staging, 0);
        const std::string path = Narrow(PathJoin(g_modDir, L"VXNQRQoL-capture.png"));
        if (stbi_write_png(path.c_str(), static_cast<int>(desc.Width),
                           static_cast<int>(desc.Height), 4, rgba.data(),
                           static_cast<int>(desc.Width * 4))) {
            Log("capture: %s (%ux%u)", path.c_str(), desc.Width, desc.Height);
        } else {
            Log("capture: write failed %s", path.c_str());
        }
    }
    staging->Release();
    if (resolved) resolved->Release();
    back->Release();
}

struct RenderTargetRestoreGuard {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11RenderTargetView* prevRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* prevDsv = nullptr;

    explicit RenderTargetRestoreGuard(ID3D11DeviceContext* context) : ctx(context) {
        if (ctx) {
            ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, prevRtvs, &prevDsv);
        }
    }

    ~RenderTargetRestoreGuard() {
        if (ctx) {
            ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, prevRtvs, prevDsv);
        }
        for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
            if (prevRtvs[i]) prevRtvs[i]->Release();
        }
        if (prevDsv) prevDsv->Release();
    }

    RenderTargetRestoreGuard(const RenderTargetRestoreGuard&) = delete;
    RenderTargetRestoreGuard& operator=(const RenderTargetRestoreGuard&) = delete;
};

HRESULT WINAPI ResizeBuffersHook(IDXGISwapChain* swapchain, UINT count, UINT width, UINT height,
                                  DXGI_FORMAT format, UINT flags) {
    const auto origResize = g_resizeBuffersHook.Original<ResizeBuffersFn>();
    if (!origResize) return E_FAIL;

    if (!g_overlayActive.load(std::memory_order_acquire) ||
        !g_running.load(std::memory_order_acquire)) {
        return origResize(swapchain, count, width, height, format, flags);
    }

    auto logErr = [](const std::string& msg) { Log("%s", msg.c_str()); };
    try {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        if (swapchain == g_swapchain) {
            g_hudBlur.ReleaseTargets();
            g_blurTex = 0;
            if (g_context) g_context->OMSetRenderTargets(0, nullptr, nullptr);
            if (g_rtv) {
                g_rtv->Release();
                g_rtv = nullptr;
            }
        }
    } catch (const std::exception& e) {
        g_resizeErrorGuard.Report("ResizeBuffersHook(pre)",
                                  e.what() ? e.what() : "(null what)", logErr);
    } catch (...) {
        g_resizeErrorGuard.Report("ResizeBuffersHook(pre)", "unknown non-std exception", logErr);
    }

    const HRESULT hr = origResize(swapchain, count, width, height, format, flags);

    try {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        if (IsDxgiDeviceLost(hr)) {
            ShutdownImGui();
        } else if (SUCCEEDED(hr) && swapchain == g_swapchain &&
                   g_overlayActive.load(std::memory_order_acquire)) {
            CreateRenderTarget();
        }
    } catch (const std::exception& e) {
        g_resizeErrorGuard.Report("ResizeBuffersHook(post)",
                                  e.what() ? e.what() : "(null what)", logErr);
    } catch (...) {
        g_resizeErrorGuard.Report("ResizeBuffersHook(post)", "unknown non-std exception", logErr);
    }
    return hr;
}

HRESULT WINAPI PresentHook(IDXGISwapChain* swapchain, UINT syncInterval, UINT flags) {
    const auto origPresent = g_presentHook.Original<PresentFn>();
    if (!origPresent) return E_FAIL;

    if (!g_overlayActive.load(std::memory_order_acquire) ||
        !g_running.load(std::memory_order_acquire)) {
        return origPresent(swapchain, syncInterval, flags);
    }

    auto logErr = [](const std::string& msg) { Log("%s", msg.c_str()); };
    try {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        if (g_overlayActive.load(std::memory_order_acquire) &&
            g_running.load(std::memory_order_acquire) && EnsureDevice(swapchain)) {
            HandleHotkeys();
            MaybeRebuildFontsForDisplay();
            // Stop-only DX11 blur: skip full-screen backbuffer downsample/blur passes while
            // driving (only run when F12 Dispatch Board or Stopped Dispatch Drawer is visible).
            const bool needBlur =
                g_config.frostedGlass &&
                (g_config.showLogisticsBoard || g_hudState.drawer.drawerAnim > 0.02f);
            g_blurTex = needBlur
                            ? g_hudBlur.CaptureAndBlur(g_device, g_context, g_swapchain)
                            : static_cast<ImTextureID>(0);
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();

            bool drawOk = false;
            try {
                DrawFrame();
                drawOk = true;
            } catch (const std::exception& e) {
                g_drawErrorGuard.Report("DrawFrame", e.what() ? e.what() : "(null what)", logErr);
            } catch (...) {
                g_drawErrorGuard.Report("DrawFrame", "unknown non-std exception", logErr);
            }

            if (drawOk) {
                ImGui::Render();
                {
                    RenderTargetRestoreGuard rtvGuard(g_context);
                    g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
                    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
                }
                if (g_capturePending) {
                    CaptureBackbuffer();
                    g_capturePending = false;
                    if (!g_captureLevel.empty()) g_lastCapturedLevel = g_captureLevel;
                }
            } else {
                ImGui::EndFrame();
            }
        }
    } catch (const std::exception& e) {
        g_presentErrorGuard.Report("PresentHook", e.what() ? e.what() : "(null what)", logErr);
    } catch (...) {
        g_presentErrorGuard.Report("PresentHook", "unknown non-std exception", logErr);
    }

    const HRESULT hr = origPresent(swapchain, syncInterval, flags);
    if (IsDxgiDeviceLost(hr)) {
        try {
            std::lock_guard<std::mutex> lock(g_renderMutex);
            ShutdownImGui();
        } catch (...) {
        }
    }
    return hr;
}

}  // namespace

bool InstallOverlay() {
    if (g_presentHook.IsInstalled() && g_resizeBuffersHook.IsInstalled()) {
        g_overlayActive.store(true, std::memory_order_release);
        return true;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"VXNQRDummyWindow";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"VXNQR", WS_OVERLAPPEDWINDOW, 0, 0, 8, 8,
                                nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        Log("overlay: dummy window creation failed");
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return false;
    }

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 8;
    sd.BufferDesc.Height = 8;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* dummySwap = nullptr;
    ID3D11Device* dummyDevice = nullptr;
    ID3D11DeviceContext* dummyContext = nullptr;
    D3D_FEATURE_LEVEL featureLevel{};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd,
        &dummySwap, &dummyDevice, &featureLevel, &dummyContext);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                           D3D11_SDK_VERSION, &sd, &dummySwap, &dummyDevice,
                                           &featureLevel, &dummyContext);
    }

    auto cleanupDummy = [&]() {
        if (dummySwap) {
            dummySwap->Release();
            dummySwap = nullptr;
        }
        if (dummyContext) {
            dummyContext->Release();
            dummyContext = nullptr;
        }
        if (dummyDevice) {
            dummyDevice->Release();
            dummyDevice = nullptr;
        }
        if (hwnd) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
    };

    if (FAILED(hr) || !dummySwap) {
        Log("overlay: dummy D3D11 device failed hr=0x%08lX", static_cast<unsigned long>(hr));
        cleanupDummy();
        return false;
    }

    void** vtable = *reinterpret_cast<void***>(dummySwap);
    if (!vtable) {
        Log("overlay: dummy swapchain has no vtable");
        cleanupDummy();
        return false;
    }

    const VtableHookStatus presentStatus =
        g_presentHook.Install(vtable, 8, reinterpret_cast<void*>(&PresentHook), &Win32PageProtect);
    if (presentStatus != VtableHookStatus::Ok &&
        presentStatus != VtableHookStatus::AlreadyInstalled) {
        Log("overlay: Present hook failed (%s)", VtableHookStatusToString(presentStatus));
        cleanupDummy();
        return false;
    }

    const VtableHookStatus resizeStatus = g_resizeBuffersHook.Install(
        vtable, 13, reinterpret_cast<void*>(&ResizeBuffersHook), &Win32PageProtect);
    if (resizeStatus != VtableHookStatus::Ok &&
        resizeStatus != VtableHookStatus::AlreadyInstalled) {
        Log("overlay: ResizeBuffers hook failed (%s); rolling back Present hook",
            VtableHookStatusToString(resizeStatus));
        g_presentHook.Uninstall();
        cleanupDummy();
        return false;
    }

    g_overlayActive.store(true, std::memory_order_release);
    cleanupDummy();

    Log("overlay: Present hooked original=%p ResizeBuffers=%p", g_presentHook.OriginalRaw(),
        g_resizeBuffersHook.OriginalRaw());
    return true;
}

void UninstallOverlay() {
    g_overlayActive.store(false, std::memory_order_release);

    const VtableHookStatus presentStatus = g_presentHook.Uninstall();
    const VtableHookStatus resizeStatus = g_resizeBuffersHook.Uninstall();
    if (presentStatus != VtableHookStatus::NotInstalled ||
        resizeStatus != VtableHookStatus::NotInstalled) {
        Log("overlay: uninstall Present=%s ResizeBuffers=%s",
            VtableHookStatusToString(presentStatus), VtableHookStatusToString(resizeStatus));
    }

    std::lock_guard<std::mutex> lock(g_renderMutex);
    ShutdownImGui();
}

void AbandonOverlayHooksOnExit() {
    g_overlayActive.store(false, std::memory_order_release);
    g_swallowBoardOpen.store(false, std::memory_order_release);
    g_swallowCapturing.store(false, std::memory_order_release);
    g_presentHook.Abandon();
    g_resizeBuffersHook.Abandon();
}
