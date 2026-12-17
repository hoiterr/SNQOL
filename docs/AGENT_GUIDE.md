# Working on VXNQR QoL without the game

This repo is a read-only memory overlay for SnowRunner (Windows x64). Agents without a
running game can still change routing, progression, UI, tests, data and documentation.
This guide says what is safe to touch, how to verify it, and where the game-only parts are.

Read `docs/MEMORY_MAPPINGS.md` first: it is the canonical map of every process structure,
offset and field the mod reads.

---

## 1. What runs where

| Path | Role | Game required to test? |
|---|---|---|
| `src/game.cpp` | Process memory readers (SSL VM, cargo, vehicle, save/objectives) | **Yes** for live verification; logic can be reviewed statically |
| `src/logistics.cpp/.h` | Pure route/load/cargo planning (no Win32) | No — covered by `tools/snapshot.cpp` |
| `src/logistics/*.cpp` | Supply index, onboard ledger, tracked solver, opportunities, route optimizer, campaign horizon planner | No — covered by `snapshot` + `test_horizon` |
| `src/progression.cpp/.h` | Mission graph, unlock inference, world vehicles | No — covered by snapshot + horizon tests |
| `src/road_graph.cpp/.h` | `.rnav` road grid, A* routing, LRU cache | No — covered by horizon test |
| `src/ui.cpp`, `src/overlay.cpp` | ImGui HUD, hotkeys, rendering | No — snapshot renders the real HUD offscreen |
| `src/text.cpp`, `src/data.cpp` | String table, level JSON/PNG loaders | No — `data/` is committed |
| `tools/snapshot.cpp` | Headless ImGui rasterizer + regression assertions | No |
| `tools/test_horizon.cpp` | Routing/progression benchmarks + visual checks | No (uses committed `data/`) |
| `data/` | 85 MB dataset: levels, contracts, maps, roads, names/strings | Committed |
| `tools/build_data.py` | Regenerates `data/` from maprunner + installed game | Only for data refresh |

The ASI is loaded into `SnowRunner.exe` and only ever calls `ReadProcessMemory`. It must never
write game memory.

---

## 2. Build and test

Host tests (Linux clang, no game): build everything through CMake/CTest so the split
`src/logistics/*.cpp` translation units stay linked correctly.

```bash
cmake -S . -B /tmp/vxnqr-cmake -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build /tmp/vxnqr-cmake --parallel
ctest --test-dir /tmp/vxnqr-cmake --output-on-failure   # expect 8/8 suites passing
```

Test binaries: `snapshot`, `test_horizon`, `test_safety`, `test_ui_theme`,
`test_config_keyboard`, `test_game_resolvers`, `test_copilot_advisors`, `test_invariants`.
`test_horizon` writes verification PNGs under `/tmp` and expects the repo root as cwd
(CTest sets this). `test_invariants` runs HUD session decisions, real 4-map region
determinism/invariant checks, and logistics phase timing budgets.

Windows ASI (needs llvm-mingw; `./build.sh` finds it in `~/.local/share/llvm-mingw` or
`tools/toolchain`):

```bash
./build.sh        # -> dist/VXNQRQoL.asi + dist/dinput8.dll
./install.sh      # copies into the local Steam install; not needed by other agents
```

Existing `VXNQRQoL.ini` files are preserved by `install.sh`; it migrates only the legacy
default `HotkeyCycleRouteMode=77` (Alt+M) to `75` (Alt+K) and keeps a backup.

`dist/` binaries are committed. Rebuild and re-commit them with source changes that affect
the ASI, so the repo is runnable without a toolchain.

---

## 3. Invariants for memory readers (`src/game.cpp`)

- **Read-only.** Only `ReadProcessMemory` / `ReadBytes`; no writes, no hooks that alter state.
- **Bounds everything.** Validate pointers (`IsUserPtr`), counts, bucket counts, chain lengths
  before following them. The SSL VM mutates concurrently; a bad read must fail, not crash.
- **Never cap heap region size.** Class descriptors were found in a 326 MB heap region.
  Stream regions in 4 MB chunks with a 0x200 overlap.
- **Distrust native objects.** `nativeSizeFn != 0` means the `sslVAL` fields are empty; use the
  documented native offsets (e.g. `SpawnedCargoData` at `+0x58`, `Transform3d` matrix scan).
- **Verify identity, not just shape.** A class name + field count is not enough; check
  back-pointers (`ObjectiveStatusStorage[49] == controller`, `IngameMarkersProvider[10]`),
  child classes (`LevelStatesController`, `TrucksManager`) and value ranges.
- **Cache roots, re-validate in O(1).** Rescan at most every 2 s, or on level change.
- **Prefer authoritative sources.** Packed units come from HUD slot views, not from
  world-count deltas. Network cargo wins in co-op; the level dict is the SP source.
- **Validate cargo ids** against `StringTable::cargos` (`Cargo*`/`Consumable*` prefix before
  the table loads) so native misreads cannot inject phantom cargo.

When you add a field, add it to `docs/MEMORY_MAPPINGS.md` with its verification status:
*live-verified*, *inferred*, or *unknown*. Do not present a guess as a fact.

---

## 4. Evidence protocol

Live facts come from two files next to the ASI in the game's `Sources/Bin`:

- `VXNQRQoL.log` — rolling log. Grep the lines listed in `MEMORY_MAPPINGS.md` §11.
- `VXNQRQoL-probe.txt` — written by `F6`; contains roots, truck state, HUD cargo state and the
  **Spawned Cargo Diagnostics** section (dict class/size, per-entry cargo id, slot, position,
  raw fields 0..9).

If a behaviour depends on memory, describe the exact log lines that prove it in the commit
message. If the proof needs a live game, say so explicitly and leave the code path
fail-safe (fallback + log, never a silent wrong value).

---

## 5. Class schema database

`docs/memory/ssl_classes.json` contains every SSL class found live (2922 classes, 2779 with
field names/types), keyed by class name:

```json
{"TrucksManager": {"nf": 24, "native": 0,
  "fields": [[0, "levelsNeedClearTrucks", "array"], [9, "curTruck", "Truck"], ...]}}
```

Use it to find the field index for anything before writing a reader. Query with `jq`:

```bash
jq '.TruckCollisionController.fields' docs/memory/ssl_classes.json
jq -r 'to_entries[] | select(.value.nf>0) | .key' docs/memory/ssl_classes.json | sort
```

It was extracted from the live class descriptors; see `MEMORY_MAPPINGS.md` §12 for the
member-table/field-table layout and how to re-extract it after a game update. Native classes
use a different class-info signature (`0x1006`) and their instance fields are not at `+0x30`;
`TruckAddonsManager` is included with `"fields_offset": 64` and the rule is in §12.4.

## 6. What can be improved without the game

These are pure-logic or data changes and fully testable here:

- Route ordering, bundling, slot budgets, overpack, reload hints (`logistics.cpp`).
- Cargo demand/load-plan derivation, quick wins, warehouse/gateway alerts.
- Mission progression, unlock inference, sibling-map handling (`progression.cpp`).
- Road graph routing, A* heuristics, cache eviction, `.rnav` parsing (`road_graph.cpp`).
- HUD layout, labels, colours, zoom levels, minimap projection (`ui.cpp`).
- Data pipeline and level metadata (`tools/build_data.py`, `data/`).

Add assertions to `tools/snapshot.cpp` for every behaviour change: construct a `SaveState`,
a `GameState` and a `LevelInfo` fixture, call the pure function, assert. The harness renders
the real HUD, so layout changes are visually verifiable too.

## 7. What needs a live game

- New/changed offsets or field indices.
- Anything in `game.cpp` that reads the SSL VM.
- Per-truck slot capacity (open, see `MEMORY_MAPPINGS.md` §9.1).
- Crane-held cargo reference (§9.2).
- Truck addon lists (§9.3).

For these, change the code so it degrades safely, add diagnostics (log/probe), and hand the
user one command to run (`F6`) plus the exact lines to send back. Never guess an offset into
production without a probe.

---

## 8. Commit conventions

- Subject: `feat:`, `fix:`, `perf:`, `docs:`, `test:`.
- Body: what changed, the invariant/risk, and the checks run (test names + PASS counts).
- Do not commit generated screenshots (`horizon_preview.png`, `/tmp` artefacts).
- Keep `docs/MEMORY_MAPPINGS.md` in sync with any memory change in the same commit.
