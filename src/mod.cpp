// SPDX-License-Identifier: MIT
#include "shared.h"

#include <algorithm>
#include <chrono>
#include <thread>

std::mutex g_gameMutex;
GameState g_game;
std::mutex g_saveMutex;
std::shared_ptr<const SaveState> g_savePtr = std::make_shared<SaveState>();
DataManager g_data;
Config g_config;
ConfigStore g_configStore;
std::atomic<float> g_overpackRadiusMeters{26.0f};
std::wstring g_modDir;
std::atomic<bool> g_running{true};

namespace {

uint64_t HashBytes(uint64_t h, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t HashStr(uint64_t h, const std::string& s) {
    h = HashBytes(h, s.data(), s.size());
    const uint8_t sep = 0xFF;
    return HashBytes(h, &sep, 1);
}

uint64_t HashU64(uint64_t h, uint64_t v) { return HashBytes(h, &v, sizeof(v)); }

uint64_t ComputeSaveFingerprint(const SaveState& s) {
    uint64_t h = 1469598103934665603ULL;
    h = HashU64(h, static_cast<uint64_t>(s.slotIndex));
    h = HashU64(h, s.fromLiveMemory ? 1ULL : 0ULL);
    h = HashU64(h, s.cargoTelemetryValid ? 1ULL : 0ULL);
    h = HashU64(h, s.metricSystem ? 1ULL : 0ULL);
    h = HashStr(h, s.lastLevel);
    h = HashStr(h, s.tracked);
    h = HashStr(h, s.trackedMap);
    h = HashStr(h, s.trackedProgress);
    h = HashU64(h, s.trackedZones.size());
    for (const auto& z : s.trackedZones) h = HashStr(h, z);
    h = HashU64(h, s.finished.size());
    for (const auto& f : s.finished) h = HashStr(h, f);
    h = HashU64(h, s.discovered.size());
    for (const auto& d : s.discovered) h = HashStr(h, d);
    h = HashU64(h, s.waypoints.size());
    for (const auto& w : s.waypoints) {
        h = HashStr(h, w.map);
        h = HashBytes(h, &w.x, sizeof(float));
        h = HashBytes(h, &w.z, sizeof(float));
    }
    // Order-independent combine for active objectives so SSL dict rehashing never bumps revision.
    h = HashU64(h, s.active.size());
    uint64_t activeXor = 0, activeSum = 0;
    for (const auto& o : s.active) {
        uint64_t oh = 1469598103934665603ULL;
        oh = HashStr(oh, o.id);
        oh = HashU64(oh, o.finished ? 1ULL : 0ULL);
        oh = HashU64(oh, o.hasRepair ? 1ULL : 0ULL);
        oh = HashU64(oh, static_cast<uint64_t>(o.stageIndex));
        oh = HashStr(oh, o.map);
        oh = HashStr(oh, o.progress);
        oh = HashU64(oh, o.activeMaps.size());
        for (const auto& am : o.activeMaps) oh = HashStr(oh, am);
        oh = HashU64(oh, o.zones.size());
        for (const auto& z : o.zones) oh = HashStr(oh, z);
        oh = HashU64(oh, o.cargos.size());
        for (const auto& c : o.cargos) {
            oh = HashStr(oh, c.map);
            oh = HashStr(oh, c.zone);
            oh = HashStr(oh, c.cargo);
            oh = HashU64(oh, static_cast<uint64_t>(c.cur));
            oh = HashU64(oh, static_cast<uint64_t>(c.aim));
            oh = HashU64(oh, static_cast<uint64_t>(c.actionId));
        }
        oh = HashU64(oh, o.trucks.size());
        for (const auto& t : o.trucks) {
            oh = HashStr(oh, t.map);
            oh = HashStr(oh, t.zone);
            oh = HashStr(oh, t.truckId);
            oh = HashU64(oh, t.delivered ? 1ULL : 0ULL);
        }
        oh = HashU64(oh, o.visits.size());
        for (const auto& v : o.visits) {
            oh = HashStr(oh, v.map);
            oh = HashStr(oh, v.zone);
            oh = HashU64(oh, v.visited ? 1ULL : 0ULL);
        }
        oh = HashU64(oh, o.repairs.size());
        for (const auto& r : o.repairs) {
            oh = HashStr(oh, r.truckId);
            oh = HashU64(oh, (r.repaired ? 1ULL : 0ULL) | (r.refueled ? 2ULL : 0ULL));
        }
        activeXor ^= oh;
        activeSum += oh;
    }
    h = HashU64(HashU64(h, activeXor), activeSum);

    if (s.slowDataHashValid) {
        h = HashU64(h, s.slowDataHash);
    } else {
        // Order-independent combine for unordered_maps so bucket rehashing never bumps revision.
        uint64_t stockXor = 0, stockSum = 0;
        for (const auto& [zKey, bucket] : s.CargoStock()) {
            for (const auto& [cid, cnt] : bucket) {
                uint64_t eh = HashStr(1469598103934665603ULL, zKey);
                eh = HashStr(eh, cid);
                eh = HashU64(eh, static_cast<uint64_t>(cnt));
                stockXor ^= eh;
                stockSum += eh;
            }
        }
        h = HashU64(HashU64(h, stockXor), stockSum);

        uint64_t wpXor = 0, upgXor = 0;
        for (const auto& [lvl, wps] : s.DiscoveredWatchpoints()) {
            uint64_t lh = HashStr(1469598103934665603ULL, lvl);
            lh = HashU64(lh, wps.size());
            for (const auto& wid : wps) lh = HashStr(lh, wid);
            wpXor ^= lh;
        }
        for (const auto& [lvl, upgs] : s.CollectedUpgrades()) {
            uint64_t lh = HashStr(1469598103934665603ULL, lvl);
            lh = HashU64(lh, upgs.size());
            for (const auto& uid : upgs) lh = HashStr(lh, uid);
            upgXor ^= lh;
        }
        h = HashU64(HashU64(h, wpXor), upgXor);
    }

    h = HashU64(h, static_cast<uint64_t>(s.truckCargoCapacity));
    h = HashU64(h, static_cast<uint64_t>(s.trailerCargoCapacity));
    h = HashU64(h, s.trailerAttached ? 1ULL : 0ULL);
    h = HashU64(h, s.cargoCapacityValid ? 1ULL : 0ULL);
    h = HashU64(h, s.cargoTelemetryRead ? 1ULL : 0ULL);
    h = HashU64(h, static_cast<uint64_t>(s.packedSlotWidth));
    h = HashU64(h, s.hasLiveTrailerPtr ? 1ULL : 0ULL);
    h = HashStr(h, s.attachedTrailerName);
    h = HashU64(h, static_cast<uint64_t>(s.liveCurrStageIdx));
    h = HashStr(h, s.liveCurrObjId);
    h = HashU64(h, s.liveObjectivePositions.size());
    uint64_t lpXor = 0, lpSum = 0;
    for (const auto& [oid, pos] : s.liveObjectivePositions) {
        uint64_t lh = HashStr(1469598103934665603ULL, oid);
        lh = HashU64(lh, static_cast<uint64_t>(std::lround(pos.x)));
        lh = HashU64(lh, static_cast<uint64_t>(std::lround(pos.z)));
        lpXor ^= lh;
        lpSum += lh;
    }
    h = HashU64(HashU64(h, lpXor), lpSum);
    h = HashU64(h, static_cast<uint64_t>(s.totalCarriedUnits));
    h = HashU64(h, static_cast<uint64_t>(s.totalLooseUnits));
    uint64_t carriedXor = 0, carriedSum = 0;
    for (const auto& [cid, cc] : s.carriedCargos) {
        uint64_t ch = HashStr(1469598103934665603ULL, cid);
        ch = HashU64(ch, static_cast<uint64_t>(cc.packedCount));
        ch = HashU64(ch, static_cast<uint64_t>(cc.looseCount));
        carriedXor ^= ch;
        carriedSum += ch;
    }
    h = HashU64(HashU64(h, carriedXor), carriedSum);
    h = HashU64(h, s.worldCargoPositionsValid ? 1ULL : 0ULL);
    uint64_t wcpXor = 0, wcpSum = 0;
    for (const auto& [cid, pts] : s.worldCargoPositions) {
        const uint64_t baseH = HashU64(HashStr(1469598103934665603ULL, cid), pts.size());
        wcpXor ^= baseH;
        wcpSum += baseH;
        for (const Vec3& p : pts) {
            const int64_t bx = static_cast<int64_t>(std::floor(p.x / 16.0f));
            const int64_t bz = static_cast<int64_t>(std::floor(p.z / 16.0f));
            uint64_t ph = HashU64(HashStr(1469598103934665603ULL, cid), static_cast<uint64_t>(bx));
            ph = HashU64(ph, static_cast<uint64_t>(bz));
            wcpXor ^= ph;
            wcpSum += ph;
        }
    }
    h = HashU64(HashU64(h, wcpXor), wcpSum);
    h = HashU64(h, s.liveObjectiveTruckLevels.size());
    uint64_t ltlXor = 0, ltlSum = 0;
    for (const auto& [tid, lvl] : s.liveObjectiveTruckLevels) {
        uint64_t th = HashStr(1469598103934665603ULL, tid);
        th = HashStr(th, lvl);
        ltlXor ^= th;
        ltlSum += th;
    }
    h = HashU64(HashU64(h, ltlXor), ltlSum);
    h = HashU64(h, s.livePhasedBuildings.size());
    uint64_t pbXor = 0, pbSum = 0;
    for (const auto& [tag, st] : s.livePhasedBuildings) {
        uint64_t ph = HashStr(1469598103934665603ULL, tag);
        ph = HashStr(ph, st);
        pbXor ^= ph;
        pbSum += ph;
    }
    h = HashU64(HashU64(h, pbXor), pbSum);
    return h;
}

void WorkerThread() {
    ThrottledErrorGuard errorGuard(5.0);
    auto logError = [](const std::string& msg) { Log("%s", msg.c_str()); };

    try {
    std::string lastLevel;
    std::string lastTracked;
    std::string lastProgress;
    size_t lastFinishedCount = 0;
    int lastCarriedTotal = -1;
    int lastLooseTotal = -1;
    uint64_t lastFingerprint = 0;
    uint64_t saveRevision = 1;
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
    SaveState diskCached;
    bool hasDiskCached = false;
    std::unordered_map<std::string, std::vector<Waypoint>> diskWaypointsByLevel;
    auto lastLivePoll = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    auto lastDiskPoll = std::chrono::steady_clock::now() - std::chrono::seconds(10);

    GameState gs;
    {
        std::lock_guard<std::mutex> lock(g_gameMutex);
        gs = g_game;
    }

    while (g_running.load(std::memory_order_acquire)) {
        const bool iterOk = errorGuard.RunGuarded(
            "WorkerThread",
            [&]() {
        RefreshGame(gs);

        // Resolve live level BEFORE ReadLiveSave so gateway transitions immediately feed the
        // matching levelId into ReadLiveSpawnedCargos / ObservePackedCargo.
        constexpr uint64_t kHalfSecFileTime = 5'000'000ULL;
        std::string preLiveLevel;
        if (gs.buildOk && gs.base != 0 && ReadLiveLevel(gs.base, preLiveLevel) &&
            g_data.knownLevels().count(preLiveLevel)) {
            gs.levelId = preLiveLevel;
        }

        const auto now = std::chrono::steady_clock::now();

        // Primary path: live in-memory SSL VM mission/save state (1 Hz while driving, 4 Hz
        // while stopped/loading, zero disk I/O).
        const auto liveInterval =
            (gs.speedKmh > 5.0f && wasLive) ? std::chrono::milliseconds(1000)
                                            : std::chrono::milliseconds(250);
        bool liveOk = false;
        if (gs.buildOk && gs.base != 0 &&
            (now - lastLivePoll >= liveInterval || pendingCtrlRescan)) {
            lastLivePoll = now;
            const bool rescan = pendingCtrlRescan;
            pendingCtrlRescan = false;
            SaveState fresh;
            bool hasLiveWaypoints = false;
            if (ReadLiveSave(gs.base, fresh, &g_data.strings(), rescan, &hasLiveWaypoints, &gs,
                             g_overpackRadiusMeters.load(std::memory_order_relaxed))) {
                liveOk = true;
                lastHadLiveWaypoints = hasLiveWaypoints;
                saveOk = true;
                activeSlot = fresh.slotIndex;
                if (fresh.lastLevel != saveLevel) {
                    saveLevel = fresh.lastLevel;
                }
                if (hasLiveWaypoints) {
                    const std::string& wpLvl = !gs.levelId.empty() ? gs.levelId : fresh.lastLevel;
                    if (const auto wit = diskWaypointsByLevel.find(wpLvl);
                        wit != diskWaypointsByLevel.end()) {
                        fresh.waypoints = wit->second;
                    }
                }
                if (!gs.levelId.empty() && fresh.trackedMaps.count(gs.levelId)) {
                    fresh.trackedMap = gs.levelId;
                }
                const uint64_t fp = ComputeSaveFingerprint(fresh);
                const bool changed = (fp != lastFingerprint) || !wasLive;
                if (fp != lastFingerprint) {
                    lastFingerprint = fp;
                    ++saveRevision;
                }
                if (changed) {
                    fresh.revision = saveRevision;
                    auto freshPtr = std::make_shared<const SaveState>(std::move(fresh));
                    {
                        std::lock_guard<std::mutex> lock(g_saveMutex);
                        g_savePtr = freshPtr;
                    }
                    const SaveState& saved = *freshPtr;
                    if (!wasLive || saved.tracked != lastTracked ||
                        saved.trackedProgress != lastProgress ||
                        saved.finished.size() != lastFinishedCount ||
                        saved.totalCarriedUnits != lastCarriedTotal ||
                        saved.totalLooseUnits != lastLooseTotal) {
                        wasLive = true;
                        lastTracked = saved.tracked;
                        lastProgress = saved.trackedProgress;
                        lastFinishedCount = saved.finished.size();
                        lastCarriedTotal = saved.totalCarriedUnits;
                        lastLooseTotal = saved.totalLooseUnits;
                        std::string carriedDetail;
                        for (const auto& [cid, cc] : saved.carriedCargos) {
                            if (cc.total() <= 0) continue;
                            if (!carriedDetail.empty()) carriedDetail += ",";
                            carriedDetail += cid + ":" + std::to_string(cc.packedCount) + "p+" +
                                             std::to_string(cc.looseCount) + "l";
                        }
                        Log("mission[live slot %d]: tracked=%s map=%s zones=%zu finished=%zu "
                            "carried=%d(loose=%d) [%s] progress=%s",
                            saved.slotIndex,
                            saved.tracked.empty() ? "(none)" : saved.tracked.c_str(),
                            saved.trackedMap.empty() ? "-" : saved.trackedMap.c_str(),
                            saved.trackedZones.size(), saved.finished.size(),
                            saved.totalCarriedUnits, saved.totalLooseUnits,
                            carriedDetail.empty() ? "-" : carriedDetail.c_str(),
                            saved.trackedProgress.empty() ? "-" : saved.trackedProgress.c_str());
                    }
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
                const bool diskUpdated =
                    ReadSaveIfChanged(diskCached, saveStamp, &g_data.strings(), activeSlot);
                if (diskUpdated) {
                    hasDiskCached = true;
                    diskWaypointsByLevel.clear();
                    for (const auto& wp : diskCached.waypoints) {
                        diskWaypointsByLevel[wp.map].push_back(wp);
                    }
                }
                if (!wasLive && !liveOk && hasDiskCached && (diskUpdated || !saveOk)) {
                    SaveState diskFresh = diskCached;
                    saveOk = true;
                    activeSlot = diskFresh.slotIndex;
                    saveLevel = diskFresh.lastLevel;
                    if (!gs.levelId.empty() && diskFresh.trackedMaps.count(gs.levelId)) {
                        diskFresh.trackedMap = gs.levelId;
                    }
                    const uint64_t fp = ComputeSaveFingerprint(diskFresh);
                    if (fp != lastFingerprint) {
                        lastFingerprint = fp;
                        ++saveRevision;
                    }
                    diskFresh.revision = saveRevision;
                    auto diskPtr = std::make_shared<const SaveState>(std::move(diskFresh));
                    {
                        std::lock_guard<std::mutex> lock(g_saveMutex);
                        g_savePtr = diskPtr;
                    }
                    const SaveState& saved = *diskPtr;
                    if (saved.tracked != lastTracked) {
                        lastTracked = saved.tracked;
                        Log("save[disk slot %d]: tracked=%s map=%s zones=%zu",
                            saved.slotIndex, saved.tracked.c_str(), saved.trackedMap.c_str(),
                            saved.trackedZones.size());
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
        std::string liveLevel = preLiveLevel;
        std::string hint;
        if (!liveLevel.empty()) hint = liveLevel;
        else if (gs.buildOk && ReadLiveLevel(gs.base, liveLevel)) hint = liveLevel;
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
            if (g_savePtr && !g_savePtr->tracked.empty() && g_savePtr->trackedMaps.count(chosen) &&
                g_savePtr->trackedMap != chosen) {
                auto updated = std::make_shared<SaveState>(*g_savePtr);
                updated->trackedMap = chosen;
                updated->revision = ++saveRevision;
                lastFingerprint = ComputeSaveFingerprint(*updated);
                g_savePtr = std::move(updated);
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
            },
            logError);

        std::this_thread::sleep_for(std::chrono::milliseconds(iterOk ? 40 : 250));
    }
    } catch (const std::exception& e) {
        errorGuard.Report("WorkerThread(outer)", e.what() ? e.what() : "(null what)", logError);
    } catch (...) {
        errorGuard.Report("WorkerThread(outer)", "unknown non-std exception", logError);
    }
}

std::mutex g_workerMutex;
std::thread g_workerThread;

DWORD WINAPI InitThread(LPVOID self) {
    try {
        g_modDir = ModuleDir(static_cast<HMODULE>(self));
        LogInit(g_modDir);
        Log("=== VXNQR SnowRunner QoL ===");
        Log("module dir: %s", Narrow(g_modDir).c_str());

        Config initialCfg = LoadConfig(g_modDir);
        g_config = initialCfg;
        ReplaceConfig(initialCfg);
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
        if (!buildOk) {
            g_config.showStatus = true;
            UpdateConfig([](Config& cfg) { cfg.showStatus = true; });
        }

        if (!g_running.load(std::memory_order_acquire)) return 0;

        if (!InstallOverlay()) {
            Log("overlay: installation failed; the mod will not draw");
        }
        if (!g_running.load(std::memory_order_acquire)) {
            UninstallOverlay();
            return 0;
        }

        {
            std::lock_guard<std::mutex> lock(g_workerMutex);
            if (g_running.load(std::memory_order_acquire)) {
                g_workerThread = std::thread(WorkerThread);
            }
        }
    } catch (const std::exception& e) {
        Log("[safety] InitThread exception: %s", e.what() ? e.what() : "(null what)");
    } catch (...) {
        Log("[safety] InitThread exception: unknown non-std exception");
    }
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        HANDLE thread = CreateThread(nullptr, 0, InitThread, instance, 0, nullptr);
        if (thread) CloseHandle(thread);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_running.store(false, std::memory_order_release);
        if (reserved != nullptr) {
            g_processExiting.store(true, std::memory_order_release);
            AbandonOverlayHooksOnExit();
            std::unique_lock<std::mutex> lock(g_workerMutex, std::try_to_lock);
            if (lock.owns_lock() && g_workerThread.joinable()) {
                g_workerThread.detach();
            }
        } else {
            UninstallOverlay();
            {
                std::lock_guard<std::mutex> lock(g_workerMutex);
                if (g_workerThread.joinable()) {
                    g_workerThread.join();
                }
            }
            g_data.Shutdown();
        }
    }
    return TRUE;
}
