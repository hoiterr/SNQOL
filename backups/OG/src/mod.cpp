// SPDX-License-Identifier: MIT
#include "shared.h"

#include <algorithm>
#include <chrono>
#include <thread>

std::mutex g_gameMutex;
GameState g_game;
std::mutex g_saveMutex;
SaveState g_save;
DataManager g_data;
Config g_config;
std::wstring g_modDir;
std::atomic<bool> g_running{true};

bool InstallOverlay();

namespace {

void WorkerThread() {
    std::string lastLevel;
    std::string lastTracked;
    std::string lastProgress;
    size_t lastFinishedCount = 0;
    bool wasLive = false;
    std::string saveLevel;   // lastLoadedLevel of the active save
    uint64_t saveStamp = 0;  // disk save write time (fallback / waypoints bridge)
    int activeSlot = -1;
    bool saveOk = false;
    std::string stampLevel;  // level of the newest sts/fog state file
    uint64_t levelStamp = 0;
    bool stampOk = false;
    bool pendingCtrlRescan = false;
    bool lastHadLiveWaypoints = false;
    std::vector<Waypoint> diskWaypoints;
    auto lastLivePoll = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    auto lastDiskPoll = std::chrono::steady_clock::now() - std::chrono::seconds(10);

    GameState gs;
    {
        std::lock_guard<std::mutex> lock(g_gameMutex);
        gs = g_game;
    }

    while (g_running.load(std::memory_order_relaxed)) {
        RefreshGame(gs);

        const auto now = std::chrono::steady_clock::now();

        // Primary path: live in-memory SSL VM mission/save state (10 Hz, zero disk I/O).
        bool liveOk = false;
        if (gs.buildOk && gs.base != 0 &&
            (now - lastLivePoll >= std::chrono::milliseconds(100) || pendingCtrlRescan)) {
            lastLivePoll = now;
            const bool rescan = pendingCtrlRescan;
            pendingCtrlRescan = false;
            SaveState fresh;
            bool hasLiveWaypoints = false;
            if (ReadLiveSave(gs.base, fresh, &g_data.strings(), rescan, &hasLiveWaypoints)) {
                liveOk = true;
                lastHadLiveWaypoints = hasLiveWaypoints;
                saveOk = true;
                activeSlot = fresh.slotIndex;
                saveLevel = fresh.lastLevel;
                if (hasLiveWaypoints && !diskWaypoints.empty()) {
                    fresh.waypoints = diskWaypoints;
                }
                if (!gs.levelId.empty() && fresh.trackedMaps.count(gs.levelId)) {
                    fresh.trackedMap = gs.levelId;
                }
                std::lock_guard<std::mutex> lock(g_saveMutex);
                g_save = std::move(fresh);
                const SaveState& saved = g_save;
                if (!wasLive || saved.tracked != lastTracked ||
                    saved.trackedProgress != lastProgress ||
                    saved.finished.size() != lastFinishedCount) {
                    wasLive = true;
                    lastTracked = saved.tracked;
                    lastProgress = saved.trackedProgress;
                    lastFinishedCount = saved.finished.size();
                    Log("mission[live slot %d]: tracked=%s map=%s zones=%zu finished=%zu progress=%s",
                        saved.slotIndex,
                        saved.tracked.empty() ? "(none)" : saved.tracked.c_str(),
                        saved.trackedMap.empty() ? "-" : saved.trackedMap.c_str(),
                        saved.trackedZones.size(), saved.finished.size(),
                        saved.trackedProgress.empty() ? "-" : saved.trackedProgress.c_str());
                }
            }
        }

        // Fallback path: disk CompleteSave*.cfg when build mismatches, before SSL VM
        // roots attach, or lazily (every 2s) when live waypoints exist to bridge them.
        const auto diskInterval =
            wasLive ? std::chrono::milliseconds(2000) : std::chrono::milliseconds(250);
        if (now - lastDiskPoll >= diskInterval) {
            lastDiskPoll = now;
            if (!wasLive || lastHadLiveWaypoints) {
                SaveState diskFresh;
                if (ReadSaveIfChanged(diskFresh, saveStamp, &g_data.strings())) {
                    diskWaypoints = diskFresh.waypoints;
                    if (!wasLive && !liveOk) {
                        saveOk = true;
                        activeSlot = diskFresh.slotIndex;
                        saveLevel = diskFresh.lastLevel;
                        if (!gs.levelId.empty() && diskFresh.trackedMaps.count(gs.levelId)) {
                            diskFresh.trackedMap = gs.levelId;
                        }
                        std::lock_guard<std::mutex> lock(g_saveMutex);
                        g_save = std::move(diskFresh);
                        const SaveState& saved = g_save;
                        if (saved.tracked != lastTracked) {
                            lastTracked = saved.tracked;
                            Log("save[disk slot %d]: tracked=%s map=%s zones=%zu",
                                saved.slotIndex, saved.tracked.c_str(), saved.trackedMap.c_str(),
                                saved.trackedZones.size());
                        }
                    }
                }
            }
            if (!gs.buildOk) {
                std::string stamp;
                uint64_t stampTime = 0;
                if (ReadLevelStamp(stamp, stampTime, saveOk ? activeSlot : -1)) {
                    stampOk = true;
                    stampLevel = std::move(stamp);
                    levelStamp = stampTime;
                }
            }
        }

        // Preferred: the live level id in combine::GAME_LOGIC (exact, no lag).
        constexpr uint64_t kHalfSecFileTime = 5'000'000ULL;
        std::string liveLevel;
        std::string hint;
        if (gs.buildOk && ReadLiveLevel(gs.base, liveLevel)) hint = liveLevel;
        else if (stampOk && (!saveOk || levelStamp > saveStamp + kHalfSecFileTime)) hint = stampLevel;
        else if (saveOk) hint = saveLevel;

        std::string chosen;
        if (!hint.empty()) {
            if (g_data.knownLevels().count(hint)) chosen = hint;
        } else if (g_data.knownLevels().count(gs.levelId)) {
            chosen = gs.levelId;  // keep the last level while both sources are unreadable
        }

        if (!chosen.empty()) {
            std::lock_guard<std::mutex> lock(g_saveMutex);
            if (!g_save.tracked.empty() && g_save.trackedMaps.count(chosen) &&
                g_save.trackedMap != chosen) {
                g_save.trackedMap = chosen;
            }
        }

        gs.levelId = chosen;
        {
            std::lock_guard<std::mutex> lock(g_gameMutex);
            g_game = gs;
        }
        if (chosen != lastLevel) {
            lastLevel = chosen;
            if (!chosen.empty()) pendingCtrlRescan = true;
            Log("level: %s (live=%s stamp=%s save=%s truck=%s)",
                chosen.empty() ? "(none)" : chosen.c_str(),
                liveLevel.empty() ? "-" : liveLevel.c_str(),
                stampLevel.empty() ? "-" : stampLevel.c_str(),
                saveLevel.empty() ? "-" : saveLevel.c_str(), gs.valid ? "valid" : "waiting");
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
}

DWORD WINAPI InitThread(LPVOID self) {
    g_modDir = ModuleDir(static_cast<HMODULE>(self));
    LogInit(g_modDir);
    Log("=== VXNQR SnowRunner QoL ===");
    Log("module dir: %s", Narrow(g_modDir).c_str());

    g_config = LoadConfig(g_modDir);
    if (!g_data.Init(g_modDir)) {
        Log("data: no dataset beside the mod; minimap disabled");
    }

    std::string hash;
    const bool buildOk = InitGame(hash);
    {
        std::lock_guard<std::mutex> lock(g_gameMutex);
        g_game.buildOk = buildOk;
        g_game.hash = hash;
        g_game.error = buildOk ? "" : "build hash mismatch";
    }
    Log("build: %s sha256=%s", buildOk ? "match" : "MISMATCH", hash.c_str());
    if (!buildOk) g_config.showStatus = true;

    if (!InstallOverlay()) {
        Log("overlay: installation failed; the mod will not draw");
    }

    std::thread(WorkerThread).detach();
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        HANDLE thread = CreateThread(nullptr, 0, InitThread, instance, 0, nullptr);
        if (thread) CloseHandle(thread);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_running.store(false, std::memory_order_relaxed);
    }
    return TRUE;
}
