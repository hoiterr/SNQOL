// SPDX-License-Identifier: MIT
#pragma once

#include "common.h"
#include "data.h"
#include "game.h"

extern std::mutex g_gameMutex;
extern GameState g_game;

extern std::mutex g_saveMutex;
extern SaveState g_save;

extern DataManager g_data;
extern Config g_config;
extern std::wstring g_modDir;
extern std::atomic<bool> g_running;
