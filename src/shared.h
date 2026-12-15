// SPDX-License-Identifier: MIT
#pragma once

#include <memory>
#include <utility>

#include "common.h"
#include "data.h"
#include "game.h"
#include "runtime_safety.h"

extern std::mutex g_gameMutex;
extern GameState g_game;

extern std::mutex g_saveMutex;
extern std::shared_ptr<const SaveState> g_savePtr;

extern DataManager g_data;
extern Config g_config;
extern ConfigStore g_configStore;
extern std::atomic<float> g_overpackRadiusMeters;
extern std::wstring g_modDir;
extern std::atomic<bool> g_running;

inline Config GetConfigSnapshot() { return g_configStore.GetSnapshot(); }

inline std::shared_ptr<const Config> GetConfigSharedSnapshot() {
    return g_configStore.GetSharedSnapshot();
}

inline uint64_t ReplaceConfig(const Config& cfg) {
    const uint64_t rev = g_configStore.Replace(cfg);
    g_overpackRadiusMeters.store(cfg.overpackRadiusMeters, std::memory_order_relaxed);
    return rev;
}

template <typename Fn>
inline Config UpdateConfig(Fn&& fn) {
    const Config updated = g_configStore.Update(std::forward<Fn>(fn));
    g_overpackRadiusMeters.store(updated.overpackRadiusMeters, std::memory_order_relaxed);
    return updated;
}

bool InstallOverlay();
void UninstallOverlay();
void AbandonOverlayHooksOnExit();
