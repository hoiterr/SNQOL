# SnowRunner QoL — Full-Project Audit & Horizon Roadmap

This document captures a full-stack review of **VXNQR SnowRunner QoL** across **runtime efficiency**, **gameplay/UI ergonomics**, **new SnowRunner features**, and the **Horizon Phase 1 foundation** (`tools/build_roads.py`, `src/road_graph.*`, `src/progression.*`, `data/roads/`) built to unlock road-following navigation, tactical map zoom, and clear mission progression without conflicting with concurrent HUD/routing work.

---

## 1. Current Baseline ("What We Have Right Now")

- **Zero-Write ASI + Proxy Architecture** (`src/dinput8_proxy.cpp`, `src/mod.cpp`, `src/overlay.cpp`):
  - Hooks DXGI `Present` / `ResizeBuffers`, renders with SnowRunner's native `TTLakesCompressed` fonts, and never mutates game memory, `.pak` archives, or save files.
- **10 Hz Live SSL VM Reader** (`src/game.cpp`, `docs/MEMORY_MAPPINGS.md`):
  - Reads `combine::TRUCK_CONTROL` (Havok `hkpRigidBody` position, quaternion, velocity, roll/pitch, `TRUCK_ADDON_MODEL` live fuel & L/min burn rate), `combine::GAME_LOGIC` (immediate level ID), and SSL VM roots (`SaveSystem -> SaveObject` + `TrackedObjectivesController -> ObjectiveStatusStorage`) with zero save-flush lag.
- **66-Level Dataset** (`tools/build_data.py`, `data/`):
  - Pre-indexed zones, tasks, regional contracts, crafting recipes, dynamic zone unlocks, cargo slot counts, and localized strings (`data/strings.json`).
- **Spatial Logistics & Multi-Stop Bundler** (`src/logistics.cpp`, `src/ui.cpp`):
  - Tracked cargo sourcing (local warehouses, crafting hints, sibling-map gateways), proximity callouts (`WarehouseAlert`, `GatewayAlert`), precedence-constrained TSP stop ordering (`K <= 10`), UV-clipped 72-gon rotating minimap, and `F12` cargo manifest.

---

## 2. Efficiency & Performance Audit (Concrete Bottlenecks & Fixes)

### 2.1 `[CRITICAL]` Per-Frame `BuildMapLogistics` Execution on the DXGI Render Thread
- **Where**: `src/ui.cpp:2485-2487` inside `DrawOverlay()` (`PresentHook`).
- **Issue**: Rebuilds the entire regional supply index (`IndexLevelSources` across the active map + all sibling maps), iterates every quest/stage for future regional demand (`src/logistics.cpp:1004-1068`), allocates hundreds of `std::string` / `std::set` / `std::unordered_map` nodes, and runs branch-and-bound TSP **on every single rendered frame (60–144+ FPS)** even when zero mission or inventory state changed.
- **Fix**: Split `MapLogistics` into:
  1. **Event-Driven Mission/Supply Snapshot** — recomputed *only* when `(levelId, saveRevision, plannerRevision)` changes (`0 Hz` while driving steadily).
  2. **Lightweight Spatial Frame Pass** — updates player-relative distances, bearings, and O(1)-cached `RoadRouteCache` polylines. Reduces `PresentHook` CPU and heap churn by **>90%**.

### 2.2 `[HIGH]` Per-Frame Deep Copy of `SaveState` Under Mutex (x2)
- **Where**: `src/overlay.cpp:299-302` (`save = g_save;`) and `src/ui.cpp:2483` (`SaveState adjusted = save;`).
- **Issue**: Deep-copies `finished` (hundreds of IDs), `discovered`, `active`, and `cargoStock` (~505 nested `unordered_map` buckets) every frame while holding `g_saveMutex`, and copies it a *second* time on multi-map contracts.
- **Fix**: Publish immutable `std::shared_ptr<const SaveState>` with a monotonic `uint64_t revision` from `WorkerThread`; pass `effectiveTrackedMap` as a parameter to `BuildMapLogistics` instead of cloning `SaveState`. Zero deep copies on the render thread.

### 2.3 `[HIGH]` Render-Thread File I/O, PNG Decoding & Texture Aliasing at Wide Zoom
- **Where**: `src/overlay.cpp:318` -> `DataManager::EnsureLevel` (`src/data.cpp:366-397`) and `LoadLevel` (`src/data.cpp:237-266`).
- **Issue**: Reads level/contract JSON, decodes `2048x2048` PNGs via `stbi_load`, and parses all sibling level JSONs synchronously inside `PresentHook`. In addition, textures are created with `MipLevels = 1` (`src/data.cpp:243`), which causes pixel shimmering when zooming the minimap out to full-map scales (`600m–1500m`).
- **Fix**: Decode JSON, `stbi_load` RGBA pixels, sibling `LevelInfo`, and `.rnav` `RoadNavGrid` asynchronously on `WorkerThread`; upload D3D11 textures with `D3D11_RESOURCE_MISC_GENERATE_MIPS` (`GenerateMips`) on `PresentHook`.

### 2.4 `[HIGH]` 10–25 Hz `ReadProcessMemory` Syscall Volume Under Wine/Proton
- **Where**: `RefreshGame` (`src/game.cpp:361-495`) and `ReadLiveSave` (`src/game.cpp:863-1995`).
- **Issue**:
  - `RefreshGame` performs 11 separate `ReadProcessMemory` calls on adjacent `hkpRigidBody` fields within a `0xE0`-byte span (`+0x170..+0x24C`).
  - `ReadLiveSave` at 10 Hz walks `cargoLoadingCounts` (`505` outer + `505` inner SSL dicts) and calls `ReadPoolString` on every `sslOBJECT` header (~15,000–25,000 syscalls/sec under Proton `NtReadVirtualMemory`).
- **Fix**:
  1. Read `rb + 0x170..0x24C` in a single `0xE0`-byte `ReadBytes` call and `addon + 0x5E8..0x5F4` in a single `12`-byte read.
  2. Cache immutable `sslCLASS_INFO* -> {className, numFields, nativeSizeFn}` per `poolBase`.
  3. Poll `TrackedObjectivesController` + `ObjectiveStatusStorage.objStatus` at **10 Hz**, while polling `cargoLoadingCounts` / `watchPointsData` / `upgradesGiverData` at **1 Hz** (or only for `currentLevel`). Cuts syscalls by **>95%**.

### 2.5 `[MEDIUM]` String-Linear Zone Type Lookups & Parser Duplication
- **Where**: `HasType(z, ...)` (`src/ui.cpp:33`, `src/logistics.cpp:13`) and duplicated JSON loaders in `src/data.cpp` + `tools/snapshot.cpp`.
- **Fix**: Precompute a `uint32_t Zone::typeMask` bitfield on load (`O(1)` bitwise check instead of up to 10 `std::find` string scans per zone per frame), and unify level JSON parsing into a shared pure-C++ translation unit.

---

## 3. Gameplay, UI Clarity & Routing Improvements

### 3.1 Road-Following Minimap Routes & Road-True Logistics Math
- **Problem**: Euclidean straight lines cut across impassable lakes, rivers, and cliffs (e.g., Pedro Bay's central lake: `440m` crow-flies vs. `1,450m+` actual road drive), making minimap lines hard to read and distorting "nearest warehouse", "on-route detour", TSP stop order, and fuel-sufficiency math.
- **Solution (Built in Phase 1)**:
  - `tools/build_roads.py` fuses `map.png` road/trail strokes + `height_map.pct` slope + `water_height_map.pct` water depth + `snow_map.pct` sinkage + `BRIDGE`/`ROADBLOCK` zones into compact RLE `.rnav` grids (`~220 KB/map` across all 66 maps).
  - `RoadNavGrid` + `RoadRouteCache` (`src/road_graph.*`) computes smooth, corner-refined, RDP-simplified road polylines in `~4 ms` cold and **`~0.4 us` (`418 ns`) cached**, automatically detouring around unfinished `BRIDGE` / `ROADBLOCK` tasks!
  - `EvalPolylineProximity` measures job/warehouse detours against the **actual road corridor** rather than a straight line across water.

### 3.2 Multi-Stage Minimap Zoom-Out & Full-Map Tactical Overview
- **Problem**: Default `ZoomMeters=180` shows `<3%` of a `2016x2016m` map; Numpad `+`/`-` (`VK_ADD`/`VK_SUBTRACT`) are unbound; zooming out floods small icons without LOD filtering; and there is no instant whole-map tactical peek.
- **Solution**:
  - Support both main-row `=`/`-` and Numpad `+`/`-` with zoom toast feedback (`150m`..`2200m`), plus a single-key **3-Stage Zoom Cycle** (`Cruising 200m` -> `Wide 550m` -> **Full-Map Tactical Mode**: North-up full map fit with road polylines, numbered `[PICKUP]` / `[DROP]` cargo pills, and zoom-aware POI LOD decluttering).

### 3.3 Unambiguous Mission Lifecycle ("Picked Up" vs. "Ready" vs. "Yet to Unlock")
- **Problem**:
  1. `QuestBlocked(q, save)` (`src/logistics.cpp:599`) silently drops **all** locked (`Yet to Unlock`) quests, hiding prerequisite chains completely.
  2. `StatusBadgeLabel` (`src/ui.cpp:1489`) overwrites `Active` ("Picked Up") with `"MATCH"` / `"ON ROUTE"`, and `Quick Wins` hides whether a mission is already accepted, startable from the menu (`Contract`), or requires driving to a physical task-giver first.
- **Solution (Built in Phase 1 — `src/progression.*`)**:
  - Explicit 5-state `MissionLifecycle`: `TRACKED`, `PICKED UP` (accepted/in-progress with live `delivered/required`), `READY (MENU)` (unlocked contract), `AT GIVER` / `UNDISCOVERED` (world task), and `LOCKED` ("Yet to Unlock" with exact missing blocker titles & cross-map hints).
  - Computes **Reverse Dependency DAG** (`transitiveUnlocksQuests` + `unlockedFacilityLabels`) so bottleneck missions display `[UNLOCKS 4 JOBS]` or `[OPENS Factory Loading]`.

---

## 4. High-Value New SnowRunner Features (Next Horizon Phases)

1. **Live Truck & Trailer Bed Cargo Reader (`combine::TRUCK_CARGOES` @ `base + 0x2A93B78`)**:
   - Read packed/unpacked cargo items and free bed/trailer slot capacity directly from `TRUCK_CARGOES` (`docs/MEMORY_MAPPINGS.md` §1.3). Eliminates manual `Alt+S` slot-budget guessing and `1.5s` dwell heuristics, auto-checks off `[PICKUP]` stops the instant cargo is packed, and warns if you drive away with **unpacked cargo** or the **wrong cargo type**.
2. **"Repair Bridge First" Smart Route Advisor**:
   - Using `RoadPathResult::detouredAroundBlocker` + `avoidedBlockerQuestId` (already implemented in `RoadNavGrid::FindPath`!), compare `blockedPath.roadMeters` vs. `unblockedPath.roadMeters`: when an unfinished bridge adds `>450m` detour, surface a 1-key prompt to bundle the bridge's repair materials first (`Saves 1.2 km on this haul + future trips`).
3. **World Vehicles & Free Fuel/Service Trailers Radar (`data/roads/trucks.json`)**:
   - Extracted for all 66 maps in `tools/build_roads.py` and indexed in `src/progression.*`: highlights free fuel semi-trailers, maintenance trailers, pre-loaded mission trailers, and collectible world trucks—critical on no-garage / no-fuel-station maps like Pedro Bay or Imandra.
4. **Route Hazard & Steep-Grade / Deep-Water Callouts**:
   - Emit slope (`>25%` grade) and shallow-ford (`0.5m–1.2m` water depth) markers along active polylines so players know before leaving the garage whether a snorkel, chains, or high-saddle clearance is needed.
5. **Optional Interactive Cursor / `F12` Filter Tabs**:
   - Allow `F12` tabs (`Active / Picked Up`, `Available`, `Yet to Unlock`, `Cargo Manifest`, `Map Vehicles`) cycled via `[` / `]` or mouse click when the game map/pause menu is open.

---

## 5. Turnkey Integration Plan (After Concurrent HUD/Routing Audit Completes)

1. **`build.sh`**: Append `src/road_graph.cpp src/progression.cpp` to `VXNQRQoL.asi` sources.
2. **`DataManager` (`src/data.*`)**: Load `data/roads/<level>.rnav` into `LevelData::roadGrid` and `data/roads/trucks.json` into `DataManager::worldVehicles_`; add `D3D11_RESOURCE_MISC_GENERATE_MIPS` for crisp zoomed-out minimap rendering.
3. **`BuildMapLogistics` (`src/logistics.cpp`)**:
   - Replace Euclidean `Dist2D` warehouse/route-corridor/TSP leg costs with `roadCache.GetOrCompute(level.roadGrid, ..., &save.finished)` `roadMeters` + `EvalPolylineProximity`.
   - Attach smoothed `std::vector<Vec2> roadPolyline` to each `RouteStop` leg (`Truck -> Stop 1 -> Stop 2 ...`) and each `TripSuggestion` (`Pickup -> Dropoff`).
4. **`DrawMinimap` & `DrawLogisticsBoard` (`src/ui.cpp`, `src/overlay.cpp`)**:
   - Render `RouteStop::roadPolyline` via `WorldToMap` + `dl->AddPolyline` (with `[P] Cargo` pickup pills along the road).
   - Bind Numpad `+`/`-` (`VK_ADD`/`VK_SUBTRACT`) + `0` (`Full-Map Tactical Zoom` toggle).
   - Add the `YET TO UNLOCK` & `PICKED UP` view powered by `BuildMapProgression(...)` in `F12`.

---

## 6. Re-Audit Status & Newly Implemented Optimizations

### 6.1 Roadmap Validation Against Updated Repository
Most of the original Section 2–5 items have now been implemented across the repo:
- **Shipped prior to this audit**:
  - Immutable `std::shared_ptr<const SaveState>` + monotonic `revision` (`src/mod.cpp`, `src/overlay.cpp`).
  - Batched `ReadProcessMemory` reads in `RefreshGame` (`rb + 0x170..+0x24F`, `addon + 0x588..+0x5F7`) and `g_classMetaCache` + 1 Hz slow-poll for watchpoints/upgrades/warehouse stock (`src/game.cpp`).
  - `Zone::typeMask` O(1) bitfield checks (`src/types.h`, `src/data.cpp`, `src/logistics.cpp`).
  - Mipmapped D3D11 minimap textures (`D3D11_RESOURCE_MISC_GENERATE_MIPS` in `src/data.cpp`).
  - Horizon Phase 1 (`road_graph.*`, `progression.*`, `trucks.json`, 3-level zoom, `ReadLiveCarriedCargos`).

### 6.2 Implemented in This Optimization Pass
1. **4-Tier Terrain Cost & Route Memoization (`src/road_graph.h`, `src/road_graph.cpp`)**:
   - **L1 Static LUTs**: Precomputed `cellCostLut_[256]`, `edgeHalfScale_[8]`, and decoded float `baseCosts_` built once at `LoadFromMemory`.
   - **L2 Thread-Safe Blocker-Cost Layers & Snap Memoization**: Pre-fused `effectiveCosts` grids keyed by exact 64-bit `blockerMask` (LRU-bounded to 16 layers), plus collision-free `SnapKey{blockerMask, rawCell}` memoization for impassable terrain snaps.
   - **L3 Zero-Alloc A* & Ellipse Culling**: Thread-local generation-stamped `AStarScratch` buffers (O(1) reset, no per-query heap allocations, no heuristic recomputation on stale heap pops) plus triangle-inequality blocker-ellipse culling to skip unnecessary secondary unblocked A* passes.
   - **L4 Upgraded `RoadRouteCache`**: Exact `uint64_t blockerMask` keys (eliminating `finishedCount` cache aliasing), O(1) true-LRU eviction (512 entries instead of full cache wipe at 192), and symmetric static-endpoint reuse (`B -> A` reverses cached `A -> B` polyline in O(P)).
2. **Cargo Pickup & Logistics Engine Optimizations (`src/logistics.h`, `src/logistics.cpp`)**:
   - Eliminated per-frame `SaveState adjusted = save;` deep copy by resolving multi-map `trackedMaps` directly inside `BuildMapLogistics`.
   - Depleted warehouses (`stock == 0` with no crafts) are skipped *before* calling road A* in `IndexLevelSources`.
   - Static zone-to-zone legs (`pickup -> dropoff`, TSP stop matrix, static route segments) use `staticEndpoints = true`, and the TSP stop-to-stop cost matrix only computes the upper triangle (`j > i`), halving matrix A* calls.
   - Event-driven `thread_local` memoization caches `siblingSources`, `futureMapDemand`, and `regionFutureDemand` by `(level.id, save.revision, siblings.size())`.
   - Top-8 Quick Wins re-rank using actual road-vs-Euclidean trip delta so cross-lake/bridge detours do not outrank genuinely closer road jobs.
3. **Asynchronous Logistics Processing Queue (`src/logistics.*`, `src/data.*`, `src/ui.*`, `src/overlay.cpp`)**:
   - Added `AsyncLogisticsQueue` (coalescing latest-wins background worker thread + 6m spatial dirty-key deduplication + `RoutePlannerState::revision`).
   - Upgraded `DataManager` (`level_`, `siblings_`) to `std::shared_ptr` for safe zero-copy handoff across level transitions (while releasing `ID3D11ShaderResourceView* mapSrv` on the render thread).
   - Added `RefreshLogisticsSpatial` for zero-allocation per-frame compass bearing and close-range dwell distance updates in `PresentHook`, reducing render-thread logistics overhead on the 4-map Alaska dataset from **~13–171 ms** synchronous spikes down to **~2.6 µs average** (`>5,000x` less main-thread frame work).

### 6.3 Remaining Practical Improvements (Next High-ROI Items)
1. **Asynchronous `DataManager::EnsureLevel` I/O & PNG Decode** (`src/data.cpp`, `src/overlay.cpp`): Move level/sibling JSON parsing, `.rnav` loading, and `stbi_load` PNG decoding to a background load task so level transitions only upload the ready RGBA buffer to D3D11 on `PresentHook`.
2. **Missing Road Grid Dataset (`data/roads/level_us_15_02.rnav`)**: Only 65 of 66 levels currently have `.rnav` files; regenerating `level_us_15_02.rnav` restores road-following routing on that map and fixes `tools/test_horizon.cpp:270`.
3. **Minor 10 Hz SSL Poller Cleanups (`src/game.cpp`, `src/mod.cpp`)**:
   - Avoid copying the 505-entry `cachedCargoStock` map into `fresh` at 10 Hz when `slowDue == false` (wrap slow-poll tables in `std::shared_ptr` or retain previous revision).
   - ~~Avoid re-hashing unchanged `cargoStock` at 10 Hz in `ComputeSaveFingerprint`~~ — **Done** (1 Hz `slowDataHash` fast path + skip unchanged `g_savePtr` publish).
   - ~~Cache the `zonesArr` lookup once per action in `AddSslStage`~~ — **Done** (`ReadSslZonePairs`).

---

## 7. Completed Audit Fixes & Optimizations

- **Onboard / Nearby Cargo Visibility & Telemetry (`src/game.cpp`, `src/logistics.cpp`, `src/ui.cpp`)**:
  - Fixed `DrawNearbyPanel` returning early when `nearbyItems`/warehouse/gateway/upgrade were empty even while `logi.onboardHold` was true, and added a compact stealth `CARGO:` strip fallback when `showNearbyNeeds` is off (e.g., Focused HUD preset).
  - Enriched `onboardSummary` (and `BuildMinimalLogistics`) to explicitly distinguish packed vs `(N loose)` vs `(nearby)` units.
  - Raised `ScanForSslRoots` to 4 MB streaming chunks with 256 MB region / 8 GB total budget so `GameSession` allocated past 2 GB is always found.
  - Added `ReadSslDictValues` (handles `dict<string, V>`, `dict<int/uint64, V>`, and `array<V>`), expanded `TryExtractModelRigidBodyPos` (`0x680` wrapper scan + bounded 2-hop + inline transform) and `TryExtractTransform3dPos` (Havok `hkTransform` + 1-hop pointer), widened packed trailer radius to 38 m, and added `MrNetEntityManager[8]` + `combine::TRUCK_CARGOES` diagnostics to the `F6` probe dump.
- **Logistics & Route Planner Logic (`src/logistics.h`, `src/logistics.cpp`)**:
  - Fixed unaccepted multi-dropoff quests under-counting duplicate cargo deliveries (`nextSyntheticActionId++`).
  - Filtered foreign-map cargo rows out of multi-map tracked jobs on the current map.
  - Preserved per-row `dropoffZoneId` so duplicate tracked cargos at two dropoff zones emit both stops in `RoutePlan`.
  - Replaced duplicate per-row `onTruck` counts with decremented packed/loose pools across tracked rows, `sameCargoSource`, and bundled legs; fixed onboard bundled stops using `RouteStopKind::Dropoff`.
- **Pathfinding, Progression, Save Hashing & Async Loading (`src/road_graph.*`, `src/progression.cpp`, `src/data.*`, `src/overlay.cpp`, `src/mod.cpp`, `data/roads/level_us_15_02.rnav`)**:
  - Generated missing `data/roads/level_us_15_02.rnav` (restoring 66/66 map coverage).
  - Fixed `RoadNavGrid` cost-layer cache to true O(1) LRU (`std::list::splice`) and added admissible branch-and-bound `costCutoff` on the secondary unblocked A* pass.
  - Added deterministic sorting/deduplication and revision-keyed memoization (~4.5x faster) in `BuildMapProgression`, plus per-frame vehicle distance refresh in `RefreshLogisticsSpatial`.
  - Moved `DataManager::EnsureLevel` JSON/sibling/`.rnav`/PNG decoding onto a background thread (GPU upload only on render thread) with clean `SetDevice` / `ShutdownImGui` SRV release and revision-gated loose-cargo delivery checks.
  - Completed `ComputeSaveFingerprint` coverage (`zones`, `activeMaps`, `cargos`, `trucks`, `visits`, `trackedZones`, `metricSystem`) with 1 Hz `slowDataHash` caching.

