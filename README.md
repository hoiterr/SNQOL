# VXNQR SnowRunner QoL

Client-side quality-of-life mod for **SnowRunner** (Steam app `1465360`,
build `26218478`, `SnowRunner.exe` SHA-256
`D46623B23808D19A40F7EBEEC15332D11F97317637EC4D4E072A501BC78A77C8`).

It is an ASI plugin plus a `dinput8.dll` proxy. It does not edit paks, saves,
or game files, and it performs **no game-memory writes**.

## Features

- **Correct map handedness**: `MirrorMapX=1` flips the game-world x axis so a
  landmark on your right in-game appears on your right on the rotating map.
  Set to `0` only if your build/image source proves otherwise.
- **Live level id**: the current level is read from the `combine::GAME_LOGIC`
  singleton (`*(base+0x2A62730)` → level id at `+0x698`/`+0x6A0`), so it is
  exact and immediate. Fallbacks are the game-written files: the newest
  `sts_level_<id>.cfg` / `fog_level_<id>.cfg`, then `lastLoadedLevel` in the
  newest `CompleteSave*.cfg`. The save alone lagged a map transition until the
  next autosave, so the minimap kept drawing the map the player had just left
  (measured: `level_us_02_01` shown while the game was on Pedro Bay,
  `level_us_02_04_new`). The in-memory level-name registry holds all 66 names,
  so scanning it cannot discriminate, and position scoring against per-level
  zones picked a random map every few seconds.
- **Smooth rotating circular minimap** (`DrawTexturedMapPoly`): renders the
  real terrain image for all 66 installed levels as a single UV-clipped 72-gon
  disc fan (eliminating the horizontal scanline tears and stair-step edges of
  slice-clipping), with a high-contrast North badge, dynamic scale bar, player
  halo chevron, and configurable top clearance (`TopClearance=28`) so
  top-corner overlays never collide with FPS/telemetry bars.
- **SnowRunner-native HUD & typography**: automatically loads the game's own
  `TTLakesCompressed-Medium.ttf` and `TTLakesCompressed-DemiBold.ttf` fonts
  from `Sources\Bin` (falling back cleanly to ImGui's default font if absent),
  styled with dark-slate cards, vector bearing chevrons, progress bars, and
  non-redundant layout.
- **Official English display names** (`data/strings.json`): resolves all 79
  cargo IDs (`CargoCrateLarge` → `Consumables`, `CargoMetalPlanks` →
  `Metal Beams`, `CargoBags` → `Cement`), 1,563 quest titles
  (`US_02_04_LOST_CARGO_TSK` → `The Lost Tools`), and 3,596 zone labels directly
  from SnowRunner's `strings_english.str`, with a multi-suffix `PrettifyName`
  fallback (`US_02_04_SERVICE_HUB_REACTIVATION_CNT_DESC` → `Service Hub
  Reactivation`).
- **Spatial Quest & Cargo Logistics Awareness**:
  - **Tracked Job Cargo Sourcing (`F10`)**: shows progress bars per cargo plus
    the nearest local loading/crafting zone (filtering out depleted stock from
    `cargoLoadingCounts`) or flags off-map items, alongside a badge showing how
    many other open jobs on the map need that same cargo.
  - **Along Route & Nearby Radar (`F11`)**: ranks non-tracked open tasks and
    unlocked contracts by shared cargo (`MATCH`), proximity to the route
    corridor toward your tracked objective (`ON ROUTE` + detour metres), and
    distance (`NearbyRadiusMeters=480`), even when `FocusTrackedJob=1`.
  - **Warehouse / Supply Proximity Callout**: approaching any loading or
    crafting zone (`WarehouseAlertMeters=240`) displays an emerald supply card
    listing every open job on the map that uses its cargo, with quantities and
    directional bearing arrows.
  - **3-Tier Minimap Pins & Micro-Labels**: distinguishes same-cargo matches
    (emerald), active jobs (amber), unlocked contracts/tasks (cyan), and
    tracked objectives (gold numbered rings), with collision-free micro-labels
    (`ShowMinimapLabels=1`) and completed watchpoint/upgrade hiding
    (`HideCompletedMarkers=1`).
  - **3-Level Minimap Zoom (`0`, `+`/`-`)**: cycles Cruising (`ZoomMeters`) ->
    Regional (520m road view) -> Full-Map Tactical (north-up whole-map overview
    with the active road route and zoom-aware POI decluttering), with a toast
    and an on-map level badge.
  - **Onboard Cargo Lock**: live packed bed/trailer slots plus loose/overpacked crates
    within `OverpackRadiusMeters=26` are read from the game's network entities.
    Pickup stops top up only the missing units (`5 packed + 1 loose` satisfies a
    6-unit delivery), the tracked card shows `+N` on the truck, and Quick Wins
    switch to delivery-only legs for the carried cargo while all unrelated
    pickup/accept suggestions are paused until it is dropped off.
  - **Map Cargo Manifest, Mission Progression & World Vehicles Board
    (`F12`, `[`/`]`)**: full-map summary of total cargo demand, local vs.
    regional sources, slot counts, completion stats (`WT`, `UPG`, `TASKS`),
    all open jobs sorted by relevance, the 5-state mission lifecycle
    (`TRACKED`, `PICKED UP`, `READY (MENU)`, `AT GIVER`/`UNDISCOVERED`,
    `LOCKED` with exact missing prerequisites and `UNLOCKS N JOBS`), and
    indexed world trucks / fuel / service trailers nearest-first.
- **Cross-Map Region Sourcing, Gateways & Crafting (Pass 4)**:
  - Loads sibling maps in the active region so cargo unavailable locally resolves
    to exact sibling-map warehouses (preferring 1-hop gateway neighbors), or
    shows which unfinished quest on the current map unlocks that supply.
  - **Gateway "Don't Go Empty-Handed" Alert**: approaching a map gateway
    (`GatewayAlertMeters=260`) lists cargo needed by open jobs on the
    destination map that isn't stocked there, highlighting `[HERE]` when
    available on your current map.
  - Shows crafting recipe inputs, remaining limited-stock counts, and
    dynamically merges unlocked supply zones from finished quests.
- **Cargo Slots, Trip Bundling & Infrastructure Tags (Pass 5)**:
  - Displays per-cargo slot sizes (`[1s]`, `[2s]`, `[4s]`, `[LOG]`), tracked
    job slot totals (`4 SLOTS`), and `[Combo Ns]` hints when a nearby job fits
    alongside your tracked load (`<= 6` slots).
  - Tags quests that repair bridges (`BRIDGE`), clear landslides/pipelines
    (`ROADBLOCK`), or open garages/supply/hubs (`UNLOCKS *`), plus nearby
    uncollected upgrade alerts.
- **Off-Road Instrumentation & HUD Ergonomics (Pass 6)**:
  - **Live Roll/Pitch Horizon & Fuel Range Computer** (`ShowInstruments=1`):
    reads `hkpRigidBody` tilt (`R`/`G%`) and `TRUCK_ADDON_MODEL` live fuel +
    rolling L/min burn rate to estimate remaining range, synced to your save's
    `metricSystem` (`km/m/L` or `mi/ft/gal`).
  - **Minimap Breadcrumb Trail** (`ShowBreadcrumbs=1`): draws a fading path
    behind your truck to retrace scouted trails.
  - **HUD Preset & Corner Cycling**: `F2` cycles `Full -> Focused -> Minimal ->
    Hidden`, and `Insert` cycles the minimap across all 4 screen corners.
- **Focus-safe hotkeys**: hotkeys and the winch assist only act while the game
  owns the foreground window. Previously typing the hold key in another
  application could inject QuickWinch presses and toggle the minimap.
- **Colored markers** so cargo roles are distinct:
  - pickup / manual loading: green
  - dropoff / objective cargo: orange
  - quest objective: magenta
  - garage: blue
  - fuel/refuel: yellow
  - trailer attach: purple
  - watchpoint: cyan
  - upgrade: gold
  - task/contract givers: white/blue rings
- **Instant live memory mission tracking**: reads tracked mission, active stage
  progress, cargo delivery counts, truck repair/delivery states, visit zones,
  finished/discovered missions, watchpoints, upgrades, and cargo loading stock
  directly from the game's live SSL VM objects (`SaveSystem -> saves[currentSaveNum]`
  and `TrackedObjectivesController -> ObjectiveStatusStorage`) at 10 Hz with zero
  disk I/O and zero save-flush lag. Disk `CompleteSave*.cfg` parsing remains as
  an automatic fallback. Full verified RVAs, SSL container layouts, and class
  schemas are documented in [docs/MEMORY_MAPPINGS.md](docs/MEMORY_MAPPINGS.md).
- **Multi-Stop Route Optimizer, Bundled Suggestions & Minimap Guidance**:
  - **Select along-the-way pickups & quick wins**: press `Alt+1`..`Alt+4` to
    toggle Quick Win / On-Route suggestions into your active route, `Alt+A` to
    auto-bundle optimal pickups within your slot budget, `Alt+N` to mark the
    current pickup as loaded, `Alt+S` to cycle slot budget (`2 / 4 / 5 / 6 / 8 /
    Unlimited`), `Alt+R` to reset loaded pickups, `Alt+C` to clear bundled stops,
    `Alt+K` to toggle Mission Completion vs Bulk Hauling, `Alt+O` to toggle
    overpack allowance, and `Alt+L` to lock/unlock the active route plan.
    Every hotkey shows a crisp fading top-center confirmation toast.
  - **Precedence-constrained route optimization**: merges shared pickup/dropoff
    zones, automatically inserts task-giver `ACCEPT` prerequisites before dropoff
    for unaccepted tasks, orders stops to minimize total haul distance (displaying
    `SAVED Xm` vs. separate trips) while ensuring every pickup precedes its
    dropoff, and warns (`Low fuel for full route`) + points to fuel if remaining
    range is shorter than the route.
  - **Minimap route polyline & next-stop cue**: draws a glowing guided polyline
    with directional arrowheads from your truck through numbered color-coded
    stops (`1`, `2`, `3`...), declutters already-bundled Quick Win legs, and
    shows a 2-line next-stop pill (stop + cargo) beside the minimap; dwelling at
    a pickup (`<= 6.5 km/h` for `1.5 s`) auto-advances to the next stop, and
    deliveries cross off live from SSL memory.
  - **Future stage & regional demand**: shows how much more of each cargo will
    be needed in later stages, locked contracts, and sibling maps (`+N LATER`,
    `R+N`) across the Tracked card, Nearby Supply alerts, and `F12` manifest.
  - **Campaign horizon planner**: forecasts open/future/locked quest stages and
    regional gateway paths (including locked-gateway prerequisites), and feeds
    the Bulk Hauling hub selector, load banner, and planned route stops.
- **Save waypoints** from `waypoints` in `CompleteSave*.cfg`, drawn as flags on
  the current map. `WaypointScale` maps the save's small units to metres
  (default 100; adjust if the flags do not align).
- **Winch assist** (experimental, off by default): while the hold key is down,
  it sends the game's own `Truck.QuickWinch` scan code on a cooldown. The game
  chooses the point at its crosshair. This is **not** an independent mouse-ray
  target picker and it does not write the winch state.
- Status/config overlay, hotkeys, log, and an optional in-process backbuffer
  capture for diagnostics.

## Verified

Against the live Steam/Proton game:

- Proxy loaded, ASI loaded, build hash matched.
- DXGI `Present` and `ResizeBuffers` hooked; ImGui initialized on the game's
  device and window.
- Level detection and truck chain resolved:
  `TRUCK_CONTROL -> +0x8 vehicle -> +0x5D0 rigid body`.
- Save parsed: tracked objective `US_02_03_CRATES_OF_CONSUMABLES_OBJ`.
- Level detection reads the live singleton. Verified on a loaded save:
  `*(base+0x2A62730)` → `combine::GAME_LOGIC` at `0x18e5fbd0`, `+0x698` = 18,
  `+0x6A0` → `"level_us_02_04_new"`, and `+0x6B8` = map points `(393, 323)`
  matching the dataset. The file stamps remain as fallbacks (measured:
  `sts_level_us_02_04_new.cfg` written the second Pedro Bay became active,
  while the save still reported the map the player had just left).
- Pointer chain and offsets confirmed with exact RTTI class names from the
  decrypted image: `combine::TRUCK_CONTROL` (vtable `0x2230400`, singleton
  `0x2A93BF8`, set/cleared by ctor `0xadfee0` / dtor `0xae0010`),
  `vehicle+0x60` = `combine::TRUCK_ADDON_MODEL`, `vehicle+0x5D0` =
  `hkpRigidBody`; the rigid-body transform/velocity were checked against the
  live position and heading.
- Map data loaded after the gameplay-stability delay:
  `data: level_us_02_02_new region=us_02 zones=62 quests=41 map=1008x1008`.
- No new crash dump after the fix; the F8 minimap toggle was observed in the
  mod log while the game stayed alive.

Not verified in-game: the winch assist's injected key reaching the game's
DirectInput handler, and the visual map/heading alignment on every level.
`MapOffsetX`, `MapOffsetZ`, and `HeadingOffsetDeg` exist for calibration. The
save-waypoint unit scale is inferred (default 100) and is calibratable with
`WaypointScale`.

## Why it crashed before

Two independent defects were found and fixed:

1. The dataset generator wrote `null` for missing `giver`, `money`, `exp`,
   `sx`, and `sz`. `LevelData::Load` used `json::value()`, which throws
   `type_error` when a key exists with `null`. That exception was uncaught on
   the render thread during the delayed map load, so the game died at the
   loading-screen -> gameplay transition.
   - Fixed with type-checked getters, a catch-all guard around the loader, and
     regenerated data with no null fields.
2. The save parser used `json::value()` for `lastLoadedLevel`,
   `trackedObjective`, `isFinished`, `isDelivered` and the cargo fields, which
   throws `type_error` when a key exists as `null`; that exception on the
   worker thread terminates the game. Every save read is now type-checked and
   the parse is wrapped in a catch-all. The level-name scanner was removed
   entirely: it over-read with a 63-byte `memcpy`, and its 384 MB memory sweep
   found all 66 level names, so it never identified the current map.

The map texture is also loaded only after the active vehicle has been valid for
`DataDelayMs` (default 5000 ms), not during the level transition.

## Install

```bash
./install.sh                 # default Steam path
./install.sh "/path/to/SnowRunner/Sources/Bin"
```

The installer copies `dinput8.dll`, `VXNQRQoL.asi`, and `data/`, and writes a
default `VXNQRQoL.ini` if one does not exist. Restart SnowRunner afterwards.

If you already use another ASI loader as `dinput8.dll`, do not replace it: copy
only `VXNQRQoL.asi` and `data/`, and let your loader load the ASI. The installer
backs up an existing `dinput8.dll` to `dinput8.dll.vxnqr-backup`.

Uninstall: remove `dinput8.dll`, `VXNQRQoL.asi`, `data/`, `VXNQRQoL.ini`, the
logs, and restore the backup if present.

## Build

The native Windows binaries cross-compile with `llvm-mingw` (preferred when
`LLVM_MINGW` is set) or automatically fall back to `x86_64-w64-mingw32-g++-posix`:

```bash
./build.sh                   # auto-detects llvm-mingw or MinGW-w64 GCC
LLVM_MINGW=/path/to/llvm-mingw/bin ./build.sh
```

Outputs: `dist/VXNQRQoL.asi` and `dist/dinput8.dll`.

Host unit & regression tests (7 CTest suites, Linux/macOS):

```bash
cmake -S . -B build-host -G Ninja -DCMAKE_CXX_COMPILER=clang++
cmake --build build-host --parallel
ctest --test-dir build-host --output-on-failure
```

The dataset is generated by:

```bash
python3 tools/build_data.py --jobs 8
```

It reads `tools/levels.txt` (66 installed level IDs) and `tools/regions.json`,
downloads the map/zone/task/contract/level data from maprunner.info (cached in
`tools/cache`), and writes `data/levels`, `data/contracts`, `data/maps`, and
`data/index.json`.

## Controls

All HUD controls are **100% keyboard-driven** (zero mouse capture or cursor
required), with optional read-only XInput gamepad `LB` chords
(`GamepadChordsEnabled=1`).

| Key | Action |
|---|---|
| `F1` | open Dispatch Board directly on the keyboard-driven **Settings** tab (live-saves `VXNQRQoL.ini`) |
| `F2` | cycle HUD density (`Full` → `Focused` → `Minimal` → `Hidden`) |
| `F3` | toggle the minimap HUD strip |
| `F4` | toggle rotate-with-player / north-up |
| `F5` | capture the backbuffer to `VXNQRQoL-capture.png` |
| `F6` | dump live pointers, SSL field-name audit, UI/driving telemetry, and addon probe to the log |
| `F7` | reload `VXNQRQoL.ini` |
| `F8` | toggle minimap |
| `F9` | toggle telemetry status strip |
| `F10` | toggle tracked job card |
| `F11` | toggle nearby / on-route, gateway & supply radar card |
| `F12` | toggle 5-tab Dispatch Board (`Cargo Grid` / `Missions` / `Fleet` / `Legend & Keys` / `Settings`) |
| `Home` | toggle Stopped Drawer peek on demand (also auto-shows on handbrake/stop) |
| `Insert` | cycle minimap corner (top-right / top-left / bottom-right / bottom-left) |
| `0` / `+` / `-` | cycle 3-level minimap zoom / zoom in / zoom out |
| `Alt+1`..`Alt+4` | toggle Quick Win / On-Route suggestion into the active route |
| `Alt+B` | bundle the recommended **Repair Bridge / Roadblock First** job into the route |
| `Alt+K` | toggle routing mode: Mission Completion vs Bulk Hauling |
| `Alt+L` | lock / unlock the active route plan |
| `Alt+O` | toggle overpack allowance for route bundling |
| `Alt+A` / `Alt+N` / `Alt+S` / `Alt+R` / `Alt+C` | auto-bundle / mark loaded / cycle slot budget (`Auto / 2 / 4 / 5 / 6 / 8 / Unlimited`) / reset loaded / clear bundle |
| `[` / `]` (board open) | cycle Dispatch Board tabs (`Tab` / `1`–`6` jump Settings categories; `↑`/`↓`/`←`/`→`/`Enter`/`Backspace`/`Delete` adjust or rebind keys; `F` cycles Mission filters; `Esc` closes) |
| Cargo Grid board keys | `H` / `←`/`→` cycle Auto → each Bulk Hub → Auto, `S` cycles haul scope, `↑`/`↓` + `Enter` toggle a load leg; `RouteSlotBudgetManual=1` keeps a fixed `RouteSlotBudget` across restarts |
| `LB` + `D-Pad` / `Back` (optional gamepad) | `D-Up` cycle minimap zoom, `D-Down` cycle HUD density, `D-Left` toggle drawer peek, `D-Right` toggle plan lock, `Back` toggle Dispatch Board |

Hotkeys and the winch assist are ignored while another application has the
foreground window.

The winch assist is off by default. Enable `WinchAssistEnabled=1`, then hold
`WinchAssistHoldKey` (default `X`, VK 88) while aiming. The default
`WinchQuickScan=33` is the game's `Truck.QuickWinch` binding (F) read from
`user_settings.cfg`.

## Design rationale

The layout changes target repeated player complaints rather than adding a large
UI: players call out missing information and an awkward interface, repetitive
backtracking, and grind/contract friction in community discussions
([Steam discussion](https://steamcommunity.com/app/1465360/discussions/0/6770657417427133586/?ctp=2)).
Tracking a mission is also a known precondition for cargo pickup/dropoff icons
to appear ([r/snowrunner](https://www.reddit.com/r/snowrunner/comments/yd12u8/mission_question/)).
The mod therefore keeps only one small map, one status block, and one job card:
the active job is always visible, its destination is highlighted, and map
clutter is suppressed without changing save data or contract state.

## Files

```
src/types.h                pure C++20 shared structs & StringTable interface
src/text.cpp               PrettifyName + data/strings.json & data/names.json lookup
src/config_schema.*        declarative 90-field INI schema, validation & hotkey conflict checks
src/level_loader.*         unified pure C++20 level/quest/world-vehicle JSON loader
src/runtime_safety.h       atomic ConfigStore, ThrottledErrorGuard, SafeVtableHook
src/common.*               Win32 paths, atomic INI save, logging, SHA-256
src/game.*                 live SSL/Havok telemetry, UI/driving state, save fallback
src/game/ssl_schema.*      runtime sslCLASS_INFO field-name resolver & HUD auto-hide logic
src/game/sig_scan.*        PE64 MSVC x64 RTTI vtable & singleton patch-fallback scanner
src/data.*                 Windows data coordinator & PNG -> D3D11 texture loader
src/road_graph.*           binary .rnav road-network A* router & blocker layers
src/progression.*          5-state mission dependency DAG & unlock-impact solver
src/copilot_advisors.*     Bridge-First detour advisor, Route Hazard scanner & Recovery advisor
src/logistics.* +          modular spatial logistics engine (supply_index, onboard_ledger,
  src/logistics/*.cpp        tracked_solver, opportunities, route_optimizer, campaign_planner)
src/ui_theme.*             DPI/ultrawide UiMetrics, 3 WCAG colorblind/snow themes, text cache
src/board_nav.*            keyboard-only 5-tab Dispatch Board & Settings controller/renderer
src/hud_session.h          pure HUD session decisions (slot budget, hub cycle, lock, peek)
src/gamepad_input.*        read-only XInput LB-chord tracker & dynamic DLL poller
src/ui.* + src/ui/*.cpp    modular ImGui HUD (primitives, minimap, compass_bar, cargo_bay,
                             stopped_drawer, dispatch_board, toasts)
src/blur_dx11.h            DX11 state-guarded frosted glass blur (HDR/SRGB/MSAA safe)
src/overlay.cpp            DXGI Present/ResizeBuffers hooks, dynamic DPI fonts, hotkeys
src/mod.cpp                ASI entry, worker loop, clean unload handling
src/dinput8_proxy.cpp, dinput8.def   proxy + ASI loader
CMakeLists.txt             host CMake/CTest build for all 7 test suites
tools/build_data.py        dataset + strings.json builder
tools/snapshot.cpp         headless Linux ImGui rasterizer & layout regression suite
tools/test_*.cpp           horizon, invariants, safety, ui_theme, config_keyboard, game_resolvers, copilot_advisors
data/                      66 levels (maps + enriched JSON + strings.json)
data/names.json            level id -> display name ("Pedro Bay"), user-editable
```

## Planner constraints and itinerary

`RoutePlannerState` constraint keys are `questId + "\n" + cargoId` for one cargo leg or
`questId + "\n*"` for every cargo of a quest. Exclusions outrank selections and apply to
campaign planning, tracked routes, and all auto-fill paths; selections are planned when
feasible and may span multiple trips. `CampaignHorizonPlan::trips` is the ordered
rest-of-itinerary in both Mission and Hauling modes: the first trip is concrete, later
trips/stops are marked `tentative = true` and are replanned after each state change.

## Provenance

- Map imagery, zone types, tasks, and contracts: `maprunner.info` CDN
  (`terrainimages`, `mapZones`, `taskFiles`, `contractFiles`, `leveljsonb`),
  version `20.3.0`.
- Build offsets cross-checked against the local `snowrunner-trainer` (live
  verified) and the public SnowRunner Noclip/head-tracking RE notes.
- The map transform matches the maprunner bundle:
  `px = pointsX * (x + mapX/2) / mapX`, same for z.

## Limits

- **Level detection needs a matching build.** The live read is disabled on a
  hash mismatch; it then falls back to `CompleteSave*.cfg` /
  `sts_level_*.cfg`, and without those (no Steam `userdata`) or on a level that
  is not in the dataset, the minimap hides rather than drawing a guessed map.
- **Auto-accept / automatic quest chaining is not implemented.** The panel
  displays the chain and the save's tracked objective; it does not write the
  game's contract state or drive its menus.
- **Independent mouse-ray winch targeting is not implemented.** The winch
  action ABI was not resolved, and the trainer's earlier manual-winch write
  crashed the game, so no winch-state writes are attempted. The optional assist
  only forwards the game's own QuickWinch action.
- A game patch changes the executable hash and offsets; the mod then disables
  memory features and reports the mismatch instead of using stale addresses.
