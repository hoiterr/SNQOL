// SPDX-License-Identifier: MIT
#include "shared.h"
#include "ui.h"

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
PresentFn g_originalPresent = nullptr;
ResizeBuffersFn g_originalResizeBuffers = nullptr;
std::mutex g_renderMutex;
UiFonts g_fonts{};

bool g_keyDown[256]{};
bool g_altKeyDown[256]{};
bool g_capturePending = false;
RoutePlannerState g_routePlanner{};
bool g_routePlannerInit = false;
std::vector<std::string> g_lastQuickWinKeys;
std::string g_captureLevel;
std::string g_lastCapturedLevel;
std::string g_validLevel;
std::chrono::steady_clock::time_point g_validSince{};
bool g_haveValidSince = false;

// Hotkeys and the winch assist must only act while the game owns the
// foreground window: GetAsyncKeyState is global, so otherwise typing "x" in
// another application would toggle the minimap and inject QuickWinch presses.
bool GameFocused() {
    const HWND foreground = GetForegroundWindow();
    if (!foreground) return true;
    DWORD pid = 0;
    GetWindowThreadProcessId(foreground, &pid);
    return pid == GetCurrentProcessId();
}

bool Pressed(int vk) {
    if (vk <= 0 || vk > 255) return false;
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool pressed = down && !g_keyDown[vk];
    g_keyDown[vk] = down;
    return pressed;
}

bool AltPressed(int vk) {
    if (vk <= 0 || vk > 255) return false;
    const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    const bool down = alt && ((GetAsyncKeyState(vk) & 0x8000) != 0);
    const bool pressed = down && !g_altKeyDown[vk];
    g_altKeyDown[vk] = down;
    return pressed;
}

void HandleHotkeys() {
    if (!GameFocused()) return;
    if (!g_routePlannerInit) {
        g_routePlanner.slotBudget = g_config.routeSlotBudget;
        g_routePlannerInit = true;
    }

    // Route planner hotkeys (Alt+1..4 toggle suggestions, Alt+A auto-bundle,
    // Alt+S cycle slot budget, Alt+R reset loaded pickups, Alt+C clear route).
    for (int i = 0; i < 4; ++i) {
        if (AltPressed('1' + i) && static_cast<size_t>(i) < g_lastQuickWinKeys.size()) {
            const std::string& key = g_lastQuickWinKeys[static_cast<size_t>(i)];
            if (!key.empty()) {
                if (g_routePlanner.selectedKeys.count(key)) {
                    g_routePlanner.selectedKeys.erase(key);
                    Log("route: removed suggestion #%d (%s)", i + 1, key.c_str());
                } else {
                    g_routePlanner.selectedKeys.insert(key);
                    Log("route: added suggestion #%d (%s)", i + 1, key.c_str());
                }
            }
        }
    }
    if (AltPressed('A')) {
        g_routePlanner.autoBundle = !g_routePlanner.autoBundle;
        Log("route: auto-bundle %s (budget=%d)", g_routePlanner.autoBundle ? "ON" : "OFF",
            g_routePlanner.slotBudget);
    }
    if (AltPressed('C')) {
        g_routePlanner.selectedKeys.clear();
        g_routePlanner.visitedPickupZones.clear();
        g_routePlanner.autoBundle = false;
        Log("route: cleared bundled stops");
    }
    if (AltPressed('R')) {
        g_routePlanner.visitedPickupZones.clear();
        Log("route: reset visited pickup flags");
    }
    if (AltPressed('S')) {
        static constexpr int kBudgets[] = {2, 4, 6, 8, 0};
        int next = 4;
        for (size_t bi = 0; bi < std::size(kBudgets); ++bi) {
            if (g_routePlanner.slotBudget == kBudgets[bi]) {
                next = kBudgets[(bi + 1) % std::size(kBudgets)];
                break;
            }
        }
        g_routePlanner.slotBudget = next;
        g_config.routeSlotBudget = next;
        Log("route: slot budget=%d", next);
    }
    if (Pressed(g_config.hotkeyToggleMinimap)) {
        g_config.minimapEnabled = !g_config.minimapEnabled;
        Log("hotkey: minimap %s", g_config.minimapEnabled ? "on" : "off");
    }
    if (Pressed(g_config.hotkeyToggleStatus)) {
        g_config.showStatus = !g_config.showStatus;
    }
    if (Pressed(g_config.hotkeyToggleQuest)) {
        g_config.showQuestPanel = !g_config.showQuestPanel;
    }
    if (Pressed(g_config.hotkeyToggleNearby)) {
        g_config.showNearbyNeeds = !g_config.showNearbyNeeds;
    }
    if (Pressed(g_config.hotkeyToggleBoard)) {
        g_config.showLogisticsBoard = !g_config.showLogisticsBoard;
    }
    if (Pressed(g_config.hotkeyCyclePreset)) {
        g_config.hudPreset = (g_config.hudPreset + 1) % 4;
        static constexpr const char* kPresetNames[4] = {"Full", "Focused", "Minimal", "Hidden"};
        Log("hotkey: hud preset=%s", kPresetNames[g_config.hudPreset]);
    }
    if (Pressed(g_config.hotkeyCycleCorner)) {
        g_config.minimapCorner = (g_config.minimapCorner + 1) % 4;
        Log("hotkey: minimap corner=%d", g_config.minimapCorner);
    }
    if (Pressed(g_config.hotkeyToggleRotate)) {
        g_config.rotateWithPlayer = !g_config.rotateWithPlayer;
        Log("hotkey: rotate %s", g_config.rotateWithPlayer ? "on" : "off");
    }
    if (Pressed(g_config.hotkeyToggleHud)) {
        g_config.showMinimapHud = !g_config.showMinimapHud;
    }
    if (Pressed(g_config.hotkeyZoomIn)) {
        g_config.zoomMeters = std::clamp(g_config.zoomMeters * 0.8f, 40.0f, 1200.0f);
    }
    if (Pressed(g_config.hotkeyZoomOut)) {
        g_config.zoomMeters = std::clamp(g_config.zoomMeters * 1.25f, 40.0f, 1200.0f);
    }
    if (Pressed(g_config.hotkeyReload)) {
        g_config = LoadConfig(g_modDir);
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
    }
    if (Pressed(g_config.hotkeyDump)) {
        GameState gs;
        SaveState sv;
        {
            std::lock_guard<std::mutex> lock(g_gameMutex);
            gs = g_game;
        }
        {
            std::lock_guard<std::mutex> lock(g_saveMutex);
            sv = g_save;
        }
        if (gs.buildOk && gs.base) {
            std::thread([base = gs.base, sv = std::move(sv)]() {
                DumpLiveSslProbe(base, g_modDir, sv);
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
    SaveState save;
    {
        std::lock_guard<std::mutex> lock(g_gameMutex);
        gs = g_game;
    }
    {
        std::lock_guard<std::mutex> lock(g_saveMutex);
        save = g_save;
    }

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
    const bool stable = g_haveValidSince &&
                        (now - g_validSince >= std::chrono::milliseconds(g_config.dataDelayMs));
    if (dataNeeded && stable && gs.valid && !gs.levelId.empty()) {
        g_data.EnsureLevel(gs.levelId);
    }
    LevelData* level = g_data.level();
    if (level && level->loaded && level->id != gs.levelId) level = nullptr;
    if (g_config.captureOnStart && stable && gs.valid && level && level->loaded &&
        !gs.levelId.empty() && gs.levelId != g_lastCapturedLevel) {
        g_capturePending = true;
        g_captureLevel = gs.levelId;
    }

    ImGuiIO& io = ImGui::GetIO();
    io.MouseDrawCursor = false;

    const ImTextureID mapTex =
        (level && level->mapSrv)
            ? static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(level->mapSrv))
            : 0;
    DrawOverlay(gs, save, g_config, level, mapTex, g_data.strings(), g_fonts, g_data.siblings(),
                &g_routePlanner, &g_lastQuickWinKeys);
}

void CreateRenderTarget() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
    ID3D11Texture2D* backBuffer = nullptr;
    if (SUCCEEDED(g_swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                         reinterpret_cast<void**>(&backBuffer))) &&
        backBuffer) {
        g_device->CreateRenderTargetView(backBuffer, nullptr, &g_rtv);
        backBuffer->Release();
    }
}

void ShutdownImGui() {
    if (g_imguiReady) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_imguiReady = false;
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
}

void LoadUiFonts(ImGuiIO& io) {
    g_fonts = {};
    const std::wstring medPath = PathJoin(g_modDir, L"TTLakesCompressed-Medium.ttf");
    const std::wstring boldPath = PathJoin(g_modDir, L"TTLakesCompressed-DemiBold.ttf");
    if (FileExists(medPath)) {
        const std::string p = Narrow(medPath);
        g_fonts.regular = io.Fonts->AddFontFromFileTTF(p.c_str(), 22.0f);
        g_fonts.small = io.Fonts->AddFontFromFileTTF(p.c_str(), 19.0f);
    }
    if (FileExists(boldPath)) {
        const std::string p = Narrow(boldPath);
        g_fonts.bold = io.Fonts->AddFontFromFileTTF(p.c_str(), 26.0f);
    }
    if (!g_fonts.regular) g_fonts.regular = io.Fonts->AddFontDefault();
    if (!g_fonts.small) g_fonts.small = g_fonts.regular;
    if (!g_fonts.bold) g_fonts.bold = g_fonts.regular;
}

void InitImGui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    LoadUiFonts(io);
    ApplyUiTheme();
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);
    g_imguiReady = true;
    Log("overlay: ImGui ready on hwnd=%p device=%p", reinterpret_cast<void*>(g_hwnd),
        reinterpret_cast<void*>(g_device));
}

bool EnsureDevice(IDXGISwapChain* swapchain) {
    ID3D11Device* device = nullptr;
    if (FAILED(swapchain->GetDevice(__uuidof(ID3D11Device),
                                    reinterpret_cast<void**>(&device))) ||
        !device) {
        return false;
    }
    DXGI_SWAP_CHAIN_DESC desc{};
    swapchain->GetDesc(&desc);
    const HWND hwnd = desc.OutputWindow;

    if (device != g_device) {
        ShutdownImGui();
        g_device = device;  // keep the reference returned by GetDevice
        g_device->GetImmediateContext(&g_context);
        g_data.SetDevice(g_device);
        g_swapchain = swapchain;
        g_hwnd = hwnd;
        CreateRenderTarget();
        InitImGui();
    } else {
        device->Release();
        if (hwnd != g_hwnd) {
            ImGui_ImplWin32_Shutdown();
            g_hwnd = hwnd;
            ImGui_ImplWin32_Init(g_hwnd);
        }
        if (swapchain != g_swapchain) {
            g_swapchain = swapchain;
            CreateRenderTarget();
        }
        if (!g_rtv) CreateRenderTarget();
    }
    return g_imguiReady && g_rtv != nullptr;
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
    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(g_device->CreateTexture2D(&stagingDesc, nullptr, &staging)) || !staging) {
        Log("capture: staging texture failed");
        back->Release();
        return;
    }
    g_context->CopyResource(staging, back);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(g_context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
        const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                          desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        std::vector<uint8_t> rgba(static_cast<size_t>(desc.Width) * desc.Height * 4);
        for (UINT y = 0; y < desc.Height; ++y) {
            const auto* src = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
            auto* dst = rgba.data() + static_cast<size_t>(y) * desc.Width * 4;
            for (UINT x = 0; x < desc.Width; ++x) {
                dst[x * 4 + 0] = bgra ? src[x * 4 + 2] : src[x * 4 + 0];
                dst[x * 4 + 1] = src[x * 4 + 1];
                dst[x * 4 + 2] = bgra ? src[x * 4 + 0] : src[x * 4 + 2];
                dst[x * 4 + 3] = 255;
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
    back->Release();
}

HRESULT WINAPI ResizeBuffersHook(IDXGISwapChain* swapchain, UINT count, UINT width, UINT height,
                                  DXGI_FORMAT format, UINT flags) {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
    const HRESULT hr = g_originalResizeBuffers(swapchain, count, width, height, format, flags);
    if (SUCCEEDED(hr) && swapchain == g_swapchain) CreateRenderTarget();
    return hr;
}

HRESULT WINAPI PresentHook(IDXGISwapChain* swapchain, UINT syncInterval, UINT flags) {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (!EnsureDevice(swapchain)) return g_originalPresent(swapchain, syncInterval, flags);

    HandleHotkeys();
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    DrawFrame();
    ImGui::Render();
    g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    if (g_capturePending) {
        CaptureBackbuffer();
        g_capturePending = false;
        if (!g_captureLevel.empty()) g_lastCapturedLevel = g_captureLevel;
    }
    return g_originalPresent(swapchain, syncInterval, flags);
}

}  // namespace

bool InstallOverlay() {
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
    if (FAILED(hr) || !dummySwap) {
        Log("overlay: dummy D3D11 device failed hr=0x%08lX", static_cast<unsigned long>(hr));
        DestroyWindow(hwnd);
        return false;
    }

    void** vtable = *reinterpret_cast<void***>(dummySwap);
    if (!vtable) {
        Log("overlay: dummy swapchain has no vtable");
        dummySwap->Release();
        if (dummyContext) dummyContext->Release();
        if (dummyDevice) dummyDevice->Release();
        DestroyWindow(hwnd);
        return false;
    }

    DWORD oldProtect = 0;
    if (!VirtualProtect(&vtable[8], (13 - 8 + 1) * sizeof(void*), PAGE_EXECUTE_READWRITE,
                        &oldProtect)) {
        Log("overlay: VirtualProtect failed");
        dummySwap->Release();
        if (dummyContext) dummyContext->Release();
        if (dummyDevice) dummyDevice->Release();
        DestroyWindow(hwnd);
        return false;
    }
    g_originalPresent = reinterpret_cast<PresentFn>(vtable[8]);
    g_originalResizeBuffers = reinterpret_cast<ResizeBuffersFn>(vtable[13]);
    vtable[8] = reinterpret_cast<void*>(&PresentHook);
    vtable[13] = reinterpret_cast<void*>(&ResizeBuffersHook);
    VirtualProtect(&vtable[8], (13 - 8 + 1) * sizeof(void*), oldProtect, &oldProtect);

    dummySwap->Release();
    if (dummyContext) dummyContext->Release();
    if (dummyDevice) dummyDevice->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    Log("overlay: Present hooked original=%p", reinterpret_cast<void*>(g_originalPresent));
    return true;
}
