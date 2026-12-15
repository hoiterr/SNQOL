// SPDX-License-Identifier: MIT
#pragma once

#include "common.h"
#include "game/ssl_schema.h"

#include <string>

// Resolve the module and validate the build hash. Safe to call repeatedly.
bool InitGame(std::string& hashOut);

// Read TRUCK_CONTROL -> vehicle -> rigid body, live transform, UI state, and driving state.
// When the executable SHA-256 differs from build 26218478, attempts strict PE64/RTTI fallback.
void RefreshGame(GameState& gs);

// Read live game UI / menu state (MINIMAP_NAVIGATION + HudStateManagerMr + GameStatesManager)
// into gs. Leaves gs.uiStateKnown = false (fail-safe: HUD visible) if unreadable.
void ReadGameUiState(GameState& gs);

// Read live truck driving & integrity telemetry (TruckInputState, TruckState,
// TruckInfoPanelViewData) into gs. Leaves gs.truckStateKnown = false if unreadable.
void ReadTruckLiveState(GameState& gs);

// Locate and parse the active Steam Cloud CompleteSave*.cfg.
bool ReadSave(SaveState& out, const StringTable* strings = nullptr);

// Fast-path save check: returns true only when save files changed and the active slot parsed.
bool ReadSaveIfChanged(SaveState& out, uint64_t& lastMtime, const StringTable* strings = nullptr,
                       int preferredSlot = -1);

// Live in-memory mission/save state read directly from the SSL VM
// (SaveSystem -> saves[currentSaveNum] SaveObject + TrackedObjectivesController ->
// ObjectiveStatusStorage). Instantaneous (zero save-file lag, read-only).
// Build-specific: callers must check GameState::buildOk first.
bool ReadLiveSave(uintptr_t base, SaveState& out, const StringTable* strings = nullptr,
                  bool forceRescanCtrl = false, bool* hasLiveWaypoints = nullptr,
                  const GameState* gs = nullptr, float overpackRadiusMeters = 26.0f,
                  bool readOnlyProbe = false);

// Read-only diagnostic dump of cached SSL VM roots and live mission state to
// VXNQRQoL-probe.txt (triggered via F6).
bool DumpLiveSslProbe(uintptr_t base, const std::wstring& modDir, const GameState& gsSnapshot,
                      const SaveState& save, const StringTable* strings = nullptr);

// Newest <slotPrefix>sts_level_<id>.cfg / <slotPrefix>fog_level_<id>.cfg in the save
// directory for the active save slot (slotIndex 0="", 1="1_", 2="2_", 3="3_", or -1=any).
bool ReadLevelStamp(std::string& levelId, uint64_t& stamp, int slotIndex = -1);

// Live current level id from the combine::GAME_LOGIC singleton. Exact and
// immediate (no file or save lag); build-specific, so callers must check
// GameState::buildOk first. Returns false when the singleton or its level id
// is not readable.
bool ReadLiveLevel(uintptr_t base, std::string& levelId);
