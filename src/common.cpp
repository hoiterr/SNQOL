// SPDX-License-Identifier: MIT
#include "common.h"
#include "config_schema.h"

#include <bcrypt.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>

std::atomic<bool> g_processExiting{false};

namespace {

std::mutex g_logMutex;
std::ofstream g_logFile;
std::wstring g_logPath;

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

void LogInit(const std::wstring& dir) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logPath = PathJoin(dir, L"VXNQRQoL.log");
    g_logFile.open(std::filesystem::path(g_logPath), std::ios::out | std::ios::app);
}

void Log(const char* fmt, ...) {
    char message[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logFile.is_open()) return;
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) %
                    1000;
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    if (const std::tm* local = std::localtime(&t)) tm = *local;
    g_logFile << '[' << std::put_time(&tm, "%H:%M:%S") << '.' << std::setw(3)
              << std::setfill('0') << ms.count() << "] " << message << '\n';
    g_logFile.flush();
}

std::wstring ModuleDir(HMODULE module) {
    wchar_t path[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
    if (n == 0) return L".";
    std::wstring s(path, n);
    const size_t slash = s.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L".";
    return s.substr(0, slash);
}

std::wstring PathJoin(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}

std::string Narrow(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0,
                                      nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr,
                        nullptr);
    return out;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

bool FileExists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

uint64_t FileWriteTime(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    return (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
           data.ftLastWriteTime.dwLowDateTime;
}

std::string Trim(std::string s) {
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
    s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
    return s;
}

bool ParseBool(const std::string& s, bool fallback) {
    const std::string v = Lower(Trim(s));
    if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
    if (v == "0" || v == "false" || v == "no" || v == "off") return false;
    return fallback;
}

int ParseInt(const std::string& s, int fallback) {
    try {
        return std::stoi(Trim(s), nullptr, 0);
    } catch (...) {
        return fallback;
    }
}

float ParseFloat(const std::string& s, float fallback) {
    try {
        const std::string t = Trim(s);
        if (t.empty()) return fallback;
        size_t pos = 0;
        const float v = std::stof(t, &pos);
        return (pos == t.size() && std::isfinite(v)) ? v : fallback;
    } catch (...) {
        return fallback;
    }
}

namespace {

std::filesystem::path ConfigPath(const std::wstring& dir) {
    return std::filesystem::path(PathJoin(dir, L"VXNQRQoL.ini"));
}

}  // namespace

Config LoadConfig(const std::wstring& dir) {
    const auto path = ConfigPath(dir);
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        Config cfg;
        SaveConfig(dir, cfg);
        return cfg;
    }

    const std::string iniText((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
    return ParseConfigIniText(iniText);
}

void SaveConfig(const std::wstring& dir, const Config& cfg) {
    const auto path = ConfigPath(dir);
    std::filesystem::path tmpPath = path;
    tmpPath += L".tmp";
    std::ofstream out(tmpPath, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!out.is_open()) return;

    const std::string serialized = SerializeConfigIniText(cfg);
    out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
    out.flush();
    const bool writeOk = out.good();
    out.close();
    if (writeOk) {
        if (!MoveFileExW(tmpPath.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmpPath.c_str());
        }
    } else {
        DeleteFileW(tmpPath.c_str());
    }
}

bool Sha256File(const std::wstring& path, std::string& outHex) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objLen = 0, hashLen = 0, cb = 0;
    bool ok = false;
    std::vector<UCHAR> object, digest;

    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen),
                          sizeof(objLen), &cb, 0) < 0)
        goto done;
    if (BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen),
                          sizeof(hashLen), &cb, 0) < 0)
        goto done;
    object.resize(objLen);
    digest.resize(hashLen);
    if (BCryptCreateHash(alg, &hash, object.data(), objLen, nullptr, 0, 0) < 0) goto done;

    {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) goto done;
        std::vector<UCHAR> buffer(1 << 20);
        DWORD read = 0;
        while (ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) &&
               read > 0) {
            if (BCryptHashData(hash, buffer.data(), read, 0) < 0) {
                CloseHandle(file);
                goto done;
            }
        }
        CloseHandle(file);
    }

    if (BCryptFinishHash(hash, digest.data(), hashLen, 0) < 0) goto done;
    outHex.clear();
    outHex.reserve(hashLen * 2);
    static const char* hex = "0123456789ABCDEF";
    for (UCHAR b : digest) {
        outHex.push_back(hex[b >> 4]);
        outHex.push_back(hex[b & 0xF]);
    }
    ok = true;

done:
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}
