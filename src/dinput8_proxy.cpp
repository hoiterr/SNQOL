// SPDX-License-Identifier: MIT
// Minimal dinput8 proxy: forwards the real DirectInput8 exports and loads
// VXNQRQoL.asi from the game directory. SnowRunner imports DINPUT8.dll, so the
// loader picks this file up before the system copy.
#include <windows.h>
#include <dinput.h>

#include <iterator>
#include <string>

namespace {

typedef HRESULT(WINAPI* PFN_DirectInput8Create)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

HMODULE g_real = nullptr;
PFN_DirectInput8Create g_directInput8Create = nullptr;
HRESULT(WINAPI* g_dllCanUnloadNow)() = nullptr;
HRESULT(WINAPI* g_dllGetClassObject)(REFCLSID, REFIID, LPVOID*) = nullptr;
HRESULT(WINAPI* g_dllRegisterServer)() = nullptr;
HRESULT(WINAPI* g_dllUnregisterServer)() = nullptr;
HRESULT(WINAPI* g_dllInstall)(BOOL, LPCWSTR) = nullptr;
LPCDIDATAFORMAT(WINAPI* g_getdfDIJoystick)() = nullptr;

HMODULE RealModule() {
    static HMODULE module = []() -> HMODULE {
        wchar_t systemDir[MAX_PATH]{};
        if (GetSystemDirectoryW(systemDir, MAX_PATH) == 0) return nullptr;
        std::wstring path(systemDir);
        path += L"\\dinput8.dll";
        HMODULE real = LoadLibraryW(path.c_str());
        if (!real) return nullptr;
        g_directInput8Create =
            reinterpret_cast<PFN_DirectInput8Create>(GetProcAddress(real, "DirectInput8Create"));
        g_dllCanUnloadNow =
            reinterpret_cast<HRESULT(WINAPI*)()>(GetProcAddress(real, "DllCanUnloadNow"));
        g_dllGetClassObject = reinterpret_cast<HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*)>(
            GetProcAddress(real, "DllGetClassObject"));
        g_dllRegisterServer =
            reinterpret_cast<HRESULT(WINAPI*)()>(GetProcAddress(real, "DllRegisterServer"));
        g_dllUnregisterServer =
            reinterpret_cast<HRESULT(WINAPI*)()>(GetProcAddress(real, "DllUnregisterServer"));
        g_dllInstall = reinterpret_cast<HRESULT(WINAPI*)(BOOL, LPCWSTR)>(
            GetProcAddress(real, "DllInstall"));
        g_getdfDIJoystick =
            reinterpret_cast<LPCDIDATAFORMAT(WINAPI*)()>(GetProcAddress(real, "GetdfDIJoystick"));
        return real;
    }();
    return module;
}

void ProxyLog(const char* text, DWORD error) {
    wchar_t path[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    std::wstring log(path);
    const size_t slash = log.find_last_of(L"\\/");
    if (slash != std::wstring::npos) log.resize(slash);
    log += L"\\VXNQRQoL-proxy.log";

    HANDLE file = CreateFileW(log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    char buffer[512];
    const int n = std::snprintf(buffer, sizeof(buffer), "%s (error %lu)\r\n", text,
                                static_cast<unsigned long>(error));
    DWORD written = 0;
    WriteFile(file, buffer, static_cast<DWORD>(n), &written, nullptr);
    CloseHandle(file);
}

DWORD WINAPI LoaderThread(LPVOID instance) {
    wchar_t path[MAX_PATH * 2]{};
    GetModuleFileNameW(static_cast<HMODULE>(instance), path, static_cast<DWORD>(std::size(path)));
    std::wstring asi(path);
    const size_t slash = asi.find_last_of(L"\\/");
    if (slash != std::wstring::npos) asi.resize(slash + 1);
    else asi.clear();
    asi += L"VXNQRQoL.asi";

    HMODULE mod = LoadLibraryW(asi.c_str());
    if (!mod) {
        ProxyLog("LoadLibraryW(VXNQRQoL.asi) failed", GetLastError());
    } else {
        ProxyLog("VXNQRQoL.asi loaded", 0);
    }
    return 0;
}

}  // namespace

extern "C" {

HRESULT WINAPI DirectInput8Create(HINSTANCE hinst, DWORD dwVersion, REFIID riidltf,
                                  LPVOID* ppvOut, LPUNKNOWN punkOuter) {
    RealModule();
    if (!g_directInput8Create) return E_FAIL;
    return g_directInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}

HRESULT WINAPI DllCanUnloadNow() {
    RealModule();
    return g_dllCanUnloadNow ? g_dllCanUnloadNow() : S_FALSE;
}

HRESULT WINAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    RealModule();
    return g_dllGetClassObject ? g_dllGetClassObject(rclsid, riid, ppv) : CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllRegisterServer() {
    RealModule();
    return g_dllRegisterServer ? g_dllRegisterServer() : E_FAIL;
}

HRESULT WINAPI DllUnregisterServer() {
    RealModule();
    return g_dllUnregisterServer ? g_dllUnregisterServer() : E_FAIL;
}

HRESULT WINAPI DllInstall(BOOL install, LPCWSTR cmdline) {
    RealModule();
    return g_dllInstall ? g_dllInstall(install, cmdline) : E_FAIL;
}

LPCDIDATAFORMAT WINAPI GetdfDIJoystick() {
    RealModule();
    return g_getdfDIJoystick ? g_getdfDIJoystick() : nullptr;
}

}  // extern "C"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        HANDLE thread = CreateThread(nullptr, 0, LoaderThread, instance, 0, nullptr);
        if (thread) CloseHandle(thread);
    }
    return TRUE;
}
