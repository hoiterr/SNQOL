// SPDX-License-Identifier: MIT
#pragma once

#include <memory>

#include "common.h"
#include "data.h"
#include "game.h"

extern std::mutex g_gameMutex;
extern GameState g_game;

extern std::mutex g_saveMutex;
extern std::shared_ptr<const SaveState> g_savePtr;

extern DataManager g_data;
extern Config g_config;
extern std::atomic<float> g_overpackRadiusMeters;
extern std::wstring g_modDir;
extern std::atomic<bool> g_running;
