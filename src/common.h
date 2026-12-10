// SPDX-License-Identifier: MIT
// VXNQR SnowRunner QoL mod - Win32 paths, logging, config, SHA-256, safe reads.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <mutex>
#include <string>

#include "types.h"

void LogInit(const std::wstring& dir);
void Log(const char* fmt, ...);

template <typename T>
bool ReadAt(uintptr_t addr, T& out) {
    if (addr == 0) return false;
    SIZE_T read = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), &out,
                             sizeof(T), &read) == TRUE &&
           read == sizeof(T);
}

std::wstring ModuleDir(HMODULE module);
std::wstring PathJoin(const std::wstring& a, const std::wstring& b);
std::string Narrow(const std::wstring& s);
std::wstring Widen(const std::string& s);
bool FileExists(const std::wstring& path);
uint64_t FileWriteTime(const std::wstring& path);

std::string Trim(std::string s);
bool ParseBool(const std::string& s, bool fallback);
int ParseInt(const std::string& s, int fallback);
float ParseFloat(const std::string& s, float fallback);

Config LoadConfig(const std::wstring& dir);
void SaveConfig(const std::wstring& dir, const Config& cfg);

bool Sha256File(const std::wstring& path, std::string& outHex);

extern std::atomic<bool> g_processExiting;
