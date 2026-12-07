# SnowRunner Memory Address Mappings (Steam Build `26218478`)

This document records all verified static RVAs, native C++ singletons, Saber Scripting Language (SSL) VM structures, container layouts, and SSL mission/save class schemas for **SnowRunner** (Steam `appmanifest` build `26218478`, version string `1.907887.SNOW_DLC_19`).

> **Target Binary Identity**
> - File: `Sources/Bin/SnowRunner.exe` (`46,810,152` bytes, PE32+ x64, `ImageBase = 0x140000000`)
> - SHA-256: `D46623B23808D19A40F7EBEEC15332D11F97317637EC4D4E072A501BC78A77C8`
> - **Steam-DRM note**: On disk, `.text` (`0x1000..0x21BF17F`) and `.bind` (`0x2DCD000..0x2E06248`) are encrypted (entropy `8.000`). Only `.rdata` (`0x21C0000..0x29A6A30`) and `.data` (`0x29A7000..0x2BB92C0`) are plaintext on disk. All `.text` RVAs, container layouts, and SSL object offsets below were live-verified against the decrypted runtime process (`VXNQRQoL-probe.txt` v2/v3) and cross-checked against `initial.pak -> [ssl_cache]\initial_release.sslbundle`.

---

## 1. Native C++ Singletons & Gameplay Objects

All RVAs are relative to `base = GetModuleHandleW(nullptr)` (typically `0x140000000`).

### 1.1 `combine::TRUCK_CONTROL` (Active Vehicle & Havok Physics)

| Symbol / Field | Address / Offset | Type | Verification |
|---|---|---|---|
| Singleton slot | `base + 0x2A93BF8` | `TRUCK_CONTROL*` | Getter `0x09DE7A0` (`lea rax,[0x142A93BF8]; ret`), ctor `0x0ADFEE0`, dtor `0x0AE0010` |
| Vtable | `base + 0x2230400` | `void**` | Verified in `.rdata` RTTI `.?AVTRUCK_CONTROL@combine@@` & live |
| Active vehicle ptr | `tc + 0x08` | `void*` | Runtime-generated vtable (no static RTTI); null in menu |
| Addon model ptr | `veh + 0x60` | `combine::TRUCK_ADDON_MODEL*` | Vtable `base + 0x225BC98` (`.?AVTRUCK_ADDON_MODEL@combine@@`), verified live |
| Fuel current | `addon + 0x5E8` | `float` | Litres, verified live |
| Fuel capacity | `addon + 0x5EC`, `+0x5F0` | `float` | Max fuel capacity (litres), verified live |
| Winch length / strength | `addon + 0x610`, `+0x614` | `float` | Verified from `SnowRunnerTrainer` |
| Chassis rigid body | `veh + 0x5D0` | `hkpRigidBody*` | Vtable `base + 0x23CC6A8`, verified live |
| Forward axis (local +X) | `rb + 0x170` | `Vec3` (`hkRotation` col 0) | SnowRunner truck convention: +X forward, +Y up, +Z left |
| Up axis (local +Y) | `rb + 0x180` | `Vec3` (`hkRotation` col 1) | Verified live |
| Right/left axis (local +Z) | `rb + 0x190` | `Vec3` (`hkRotation` col 2) | Verified live |
| World position | `rb + 0x1A0` | `Vec3` (`x, y, z`) | World metres, verified live |
| Rotation quaternion | `rb + 0x1D0` | `Quat` (`x, y, z, w`) | Unit quaternion, verified live |
| Linear velocity | `rb + 0x230` | `Vec3` | m/s, verified live |
| Angular velocity | `rb + 0x240` | `Vec3` | rad/s (Havok world space), verified live |

### 1.2 `combine::GAME_LOGIC` (Live Level ID)

| Symbol / Field | Address / Offset | Type | Verification |
|---|---|---|---|
| Singleton slot | `base + 0x2A62730` | `GAME_LOGIC*` | Getter `0x09DE6A0`, ctor `0x0A90BCB`, dtor `0x0A912D6` |
| Vtable | `base + 0x2228548` | `void**` | `.?AVGAME_LOGIC@combine@@` |
| Level ID length | `gameLogic + 0x698` | `uint64_t` | Exact byte length (e.g. `18` for `"level_us_02_04_new"`), verified live |
| Level ID pointer | `gameLogic + 0x6A0` | `const char*` | Immediate current level ID (`"level_us_02_02_new"`, `"level_main_menu_us19"`), verified live |
| Map points | `gameLogic + 0x6B8` | `int32_t[2]` | Level grid points (e.g. `393, 323` for Pedro Bay), verified live |

### 1.3 Other Native Singletons

| Singleton | Slot RVA | Getter RVA | Vtable RVA | Notes |
|---|---|---|---|---|
| `combine::MINIMAP_NAVIGATION` | `base + 0x2A93BB0` | `0x09DE6D0` | `base + 0x22042B8` | Null unless map navigation overlay is open (`Clear` @ `0x08D5160`) |
| `combine::TRUCK_CARGOES` | `base + 0x2A93B78` | `0x09DE790` | `base + 0x2205540` | Holds an `sslVAL` (`sslOBJECT*`) at `+0x10`; ctor `0x08EE470` |
| `GlobalRuntime` (logger/cfg) | `base + 0x2B2B800` | `0x177E0A0` | — | Thread-safe init guard at `base + 0x2B2B9E0` |

---

## 2. Saber Scripting Language (SSL) VM Internals

All mission, objective, contract, task, delivery progress, watchpoint, upgrade, cargo stock, and save state in SnowRunner runs inside the **SSL VM** (`preload/paks/client/initial.pak -> [ssl_cache]\initial_release.sslbundle`, an `S3DB` archive of `2,284` `SSLB` protobuf modules).

**Why save-file polling lagged**: `SaveSystem` (`game.saves.save_system`) keeps timers `criticalSaveDelay = 30s`, `batchSaveTimer = 300s`, and `autoSaveTimer = 600s` before flushing `SaveObject` to `CompleteSave*.cfg`. Meanwhile, the live in-memory **`TrackedObjectivesController` / `ObjectiveStatusStorage`** (the exact objects SnowRunner's own HUD reads) and **`SaveSystem.saves[currentSaveNum]` (`SaveObject`)** mutate instantaneously on every gameplay event.

### 2.1 Global String Pool (`g_sslStringPool`)

| Symbol | Address | Type | Details |
|---|---|---|---|
| `g_sslStringPool` | `base + 0x2B38E58` | `const char*` | Contiguous null-terminated string pool. Every SSL class name, field name, and identifier is referenced by a `uint32_t` byte offset into this pool. |

Observed live offsets (resolved dynamically at runtime by scanning `g_sslStringPool` so offsets remain resilient across game updates):
- Builtins: `array` (`+0x210`), `dict` (`+0x216`)
- Core classes: `ApplicationMode` (`+0x15C4F2`), `SaveSystem` (`+0x15C502`), `SaveObject` (`+0x15C50D`), `ObjectiveStageState` (`+0x164B83`), `CargoAction` (`+0x164B97`), `TrackedObjectivesController` (`+0x168ED3`), `ObjectiveState` (`+0x168F13`), `CargoPackState` (`+0x168F77`)

### 2.2 `sslVAL` (8-Byte Tagged Value)

Verified from decrypted `sslTYPE::FromVal` (`0x16592A0`), `sslVAL::ToString` (`0x16597D0`), and `SerializeSslVal` (`0x15909A0`):

- Size: **8 bytes** (`uint64_t raw`)
- **Tag byte**: `uint8_t tag = (raw >> 48) & 0xFF` (byte offset `+6`)
- **Pointer mask**: `uintptr_t ptr = raw & 0xFF00FFFFFFFFFFFFULL`

| Tag (`byte[6]`) | Type | Payload |
|---|---|---|
| `0x00` | `void` / `null` | — |
| `0x01` | `int32` | `*(int32_t*)&raw` |
| `0x02` | `bool` | `*(uint8_t*)&raw != 0` |
| `0x03` | `float` | `*(float*)&raw` |
| `0x10` | `sslSTRING*` | `raw & 0xFF00FFFFFFFFFFFFULL` |
| `0x20` | `sslOBJECT*` | `raw & 0xFF00FFFFFFFFFFFFULL` |
| `0x30` | weak/delegate ref | handled by `0x1651E20` |

### 2.3 `s3d::string` (24 Bytes) & `sslSTRING` (Tag `0x10`)

Verified live in `sslSTRING` objects and `sslDICT` string keys (`0x1659898`, `0x157F79F`, Probe v3 dumps):

**`s3d::string` (24 bytes)**:
| Offset | Size | Field | Notes |
|---|---|---|---|
| `+0x00` | 4 | `uint32_t length` | Byte length excluding NUL |
| `+0x04` | 4 | `uint32_t isInline` | Nonzero (`1`) → inline SSO `char[16]` at `+0x08`; zero (`0`) → heap `const char*` at `+0x08`, `uint32_t capacity` at `+0x10` |
| `+0x08` | 16 | `char inlineBuf[16]` / `{ const char* ptr; uint32_t cap; }` | Null-terminated UTF-8/ASCII string |

**`sslSTRING` (32 bytes, tag `0x10`)**:
| Offset | Size | Field |
|---|---|---|
| `+0x00` | 4 | `int32_t refCount` (atomic `lock xadd`) |
| `+0x08` | 24 | `s3d::string value` (`+0x08` len, `+0x0C` isInline, `+0x10` inline chars or heap `const char*`) |

### 2.4 `sslOBJECT` Layout (Tag `0x20`)

Verified from `sslOBJECT::sslOBJECT` (`0x1652210`), `sslOBJECT::Destroy` (`0x16523A0`), `GetFieldsOffset` (`0x1666570`), and live Probe v3 object dumps:

| Offset | Size | Field | Notes |
|---|---|---|---|
| `+0x00` | 4 | `int32_t refCount` | Atomic `lock xadd`; live objects have `refCount >= 1` |
| `+0x08` | 8 | `uint64_t gcLink` | Allocator / GC metadata (0 for non-container script objects) |
| `+0x10` | 2 | `uint16_t flags` | Bit 2 (`0x04`) = destroyed/deleted, bit 3 (`0x08`) = no-destroy |
| `+0x18` | 8 | `sslCLASS_INFO* classInfo` | Class metadata pointer |
| `+0x20` | 8 | `sslTYPE* genericArg` | Generic type descriptor for `array`/`dict`; 0 for non-generic classes |
| `+0x28` | 8 | `uint64_t gcMeta` | GC tracking slot (nonzero on GC-tracked roots like `SaveSystem`, `TrackedObjectivesController`) |
| `+0x30` | `8 * numFields` | `sslVAL fields[]` | **Proven by `GetFieldsOffset` (`0x1666570`)**: when `*(uint64_t*)(classInfo + 0x160) == 0` (pure SSL script class, no native C++ payload), fields always start at `+0x30`. |

### 2.5 `sslCLASS_INFO` Layout

Verified from `0x1652140`, `0x1666570`, `0x1590130`, and live `clsSaveSystem` (`0x26261930`) dump:

| Offset | Size | Field | Notes |
|---|---|---|---|
| `+0x00` | 4 | `int32_t refCount` | Atomic refcount |
| `+0x10` | 4 | `uint32_t flags` | Bit 6 (`0x40`) = generic/template, bit 7 (`0x80`) = builtin |
| `+0x14` | 2 | `uint16_t defaultObjFlags` | Copied into `sslOBJECT + 0x10` |
| `+0x18` | 4 | `uint32_t namePoolOffset` | `g_sslStringPool + namePoolOffset` = class name C-string |
| `+0x1C` | 4 | `uint32_t modulePoolOffset` | Module name offset |
| `+0x38` | 8 | `sslVM* vm` | Owning VM pointer (`0x0E012950` in probe v3) |
| `+0x58` | 16 | `MemberDesc* members; int32_t count, cap;` | Full member table (properties, fields, methods; iterated by `SerializeSslObject` @ `0x1590130`) |
| `+0x88` | 16 | `FieldDesc* fields; int32_t numFields, cap;` | Instance `sslVAL` field count (`+0x90`): `SaveSystem=33`, `SaveObject=44`, `TrackedObjectivesController=4`, `ObjectiveStatusStorage=70`, `ObjectiveState=7`, `ObjectiveStageState=9`, `CargoAction=12`, `CargoPackState=3`, `TruckDeliveryState=4`, `TruckRepairState=3`, `VisitAllZonesState=2`, `ZoneVisitState=5`, `SpawnPhysicalCargoSettings=5`, `ZoneGlobalIdentificator=4`, `WatchpointsOpenedStatus=1`, `CargoPack=3` |
| `+0x160` | 8 | `void* nativeSizeFn` | Null for pure SSL script classes (`GetFieldsOffset` returns `0x30`) |
| `+0x180` | 8 | `void* nativeAlignFn` | Null for pure SSL script classes |

### 2.6 `sslARRAY` (`array<T>`) — Live-Verified

Native-backed SSL container (`classInfo` name = `"array"`, vtable `base + 0x23739A0` at `+0x30`). Verified live on `SaveObject.finishedObjs` (`@ 0x281C88B0`, `count = 58`):

| Offset | Size | Field | Notes |
|---|---|---|---|
| `+0x00..+0x2F` | 48 | `sslOBJECT` header | `classInfo` name == `"array"` |
| `+0x30` | 8 | `void** vtable` | `base + 0x23739A0` |
| `+0x38` | 8 | `void* gcNode` | GC link |
| `+0x40` | 8 | `sslVAL* data` | Contiguous buffer of `count` 8-byte `sslVAL` elements |
| `+0x48` | 4 | `uint32_t count` | Current element count (`at(i)` = `data[i]`, verified in `0x1590A13`) |
| `+0x4C` | 4 | `uint32_t capacity` | Allocated slot capacity |

### 2.7 `sslDICT` (`dict<string, V>`) — Live-Verified

Native-backed SSL hash table (`classInfo` name = `"dict"`, vtable `base + 0x238BB58` at `+0x30`). Verified live on `objectiveStates` (`count=75`, `buckets=293`), `waypoints` (`count=5`, `buckets=17`), `cargoLoadingCounts` (`count=505`, `buckets=1181`), `upgradesGiverData` (`count=58`, `buckets=293`), and `watchPointsData` inner dicts:

| Offset | Size | Field | Notes |
|---|---|---|---|
| `+0x00..+0x2F` | 48 | `sslOBJECT` header | `classInfo` name == `"dict"` |
| `+0x30` | 8 | `void** vtable` | `base + 0x238BB58` |
| `+0x38` | 8 | `void* gcNode` | GC link |
| `+0x40` | 4 | `uint32_t count` | Live entry count |
| `+0x48` | 8 | `DictNode** buckets` | Array of `bucketCount` singly-linked chain heads |
| `+0x50` | 4 | `uint32_t bucketCount` | Prime bucket array length (e.g. `17`, `293`, `1181`) |
| `+0x54` | 4 | `uint32_t bucketCap` | Bucket array capacity |
| `+0x58` | 4 | `uint32_t chunkSize` | Node pool chunk size (`16`) |
| `+0x60` | 16 | `DictNode** chunks; uint32_t numChunks, cap;` | Backing node pool |
| `+0x70` | 8 | `DictNode* freeList` | Pool allocator free list |

**`DictNode` (string-keyed dict, `0x28` bytes)**:
| Offset | Size | Field | Notes |
|---|---|---|---|
| `+0x00` | 8 | `DictNode* next` | Next node in bucket chain (`0` = end) |
| `+0x08` | 24 | `s3d::string key` | `+0x08` len, `+0x0C` isInline, `+0x10` inline chars or heap `const char*` |
| `+0x20` | 8 | `sslVAL value` | 8-byte tagged `sslVAL` (e.g. `tag=0x20` `ObjectiveState*`, `tag=0x02` `bool`, `tag=0x01` `int32`) |

### 2.8 Verified SSL VM Functions (`.text` RVAs)

| RVA | Role |
|---|---|
| `0x157F680` | `SslObjectToJson` — serializes an `sslOBJECT` to `{"SslType": ..., "SslValue": ...}` via `0x15909A0` |
| `0x157F800` | `JsonToSslObject` — deserializes `{"SslType": ..., "SslValue": ...}` into an `sslOBJECT` |
| `0x15808C0` | `GenericSslObjectToJson` — emits `"SslSubtype"`, `"SslType"`, `"SslValue"` via `0x15909A0` |
| `0x1590130` | `SerializeSslObject` — walks `cls + 0x58` (`count = [cls + 0x60]`) for serializable properties |
| `0x15909A0` | `SerializeSslValToAbstractData` — recursive walker for `sslOBJECT`, `array` (`+0x2B23764`), and `dict` (`+0x2B23768`) |
| `0x1652140` | `sslCLASS_INFO::GetNameId` (`*(uint32_t*)(*rcx + 0x18)`) |
| `0x1652190` | `GetNativePayloadOffset` |
| `0x1652210` | `sslOBJECT::sslOBJECT` constructor |
| `0x16523A0` | `sslOBJECT::Destroy` |
| `0x1654150` | `GetClassInfoFromVal` |
| `0x16592A0` | `sslTYPE::FromVal` |
| `0x16597D0` | `sslVAL::ToString` |
| `0x1666570` | `GetFieldsOffset(sslCLASS_INFO*)` (returns `0x30` when `[cls+0x160] == 0`) |

---

## 3. SSL Mission & Save Class Schemas (Live-Verified + `initial_release.sslbundle`)

All pure SSL script classes store `sslVAL fields[i]` at `obj + 0x30 + i * 8`. For subclasses, inherited base-class instance fields occupy indices `0..baseFields-1` and subclass fields follow immediately after. Static/const fields (e.g., `SaveObject.VERSION`, `ZoneGlobalIdentificator.CUTTER`) do not occupy instance slots.

### 3.1 `SaveSystem` (`game.saves.save_system`, 33 fields) — Session Root

Live-verified at `0x2ED778A0`. Persists across level transitions and save-slot switches:

| Index | Field Name | Type / Tag | Live Notes |
|---|---|---|---|
| `0` | `saveCheckInterval` | `float` (`0x03`) | `5.0f` |
| `6` | `saves` | `array<SaveObject>` (`0x20`) | Save slots `0..3`; `saves[currentSaveNum]` is the active `SaveObject` |
| `10` | `currentSaveNum` | `int32` (`0x01`) | Active save slot index (`0..3`) |
| `12` | `autoSaveTimer` | `int32` (`0x01`) | `600` (seconds) |
| `13` | `batchSaveTimer` | `int32` (`0x01`) | `300` (seconds) |
| `14` | `criticalSaveDelay` | `int32` (`0x01`) | `30` (seconds) |
| `28` | `emptySave` | `SaveObject` (`0x20`) | Template empty save |

### 3.2 `SaveObject` (`game.saves.save_system`, 44 fields)

Live-verified at `0x491D1550` (`SaveSystem.saves[currentSaveNum]`):

| Index | Field Name | Type / Tag | Used By Mod |
|---|---|---|---|
| `5` | `lastLoadedLevel` | `string` (`0x10`) | Fallback level ID |
| `7` | `gameTime` | `float` (`0x03`) | Time of day |
| `13` | `metricSystem` | `int32` (`0x01`) | `MetricSystems`: `0 = SI` (metric), `1 = AMERICAN` (imperial) |
| `17` | `objectiveStates` | `dict<string, ObjectiveState>` (`0x20`) | Baseline/fallback mission states |
| `18` | `finishedObjs` | `array<string>` (`0x20`) | Completed mission IDs |
| `20` | `discoveredObjectives` | `array<string>` (`0x20`) | Discovered task/contest IDs |
| `21` | `trackedObjective` | `string` (`0x10`) | Tracked mission ID |
| `25` | `watchPointsData` | `WatchpointsOpenedStatus` (`0x20`) | `[0] data`: `dict<string, dict<string, bool>>` |
| `26` | `upgradesGiverData` | `dict<string, dict<string, int32>>` (`0x20`) | `0`=undiscovered, `1`=revealed, `>=2`=collected |
| `29` | `cargoLoadingCounts` | `dict<string, dict<string, int32>>` (`0x20`) | Remaining limited cargo stock per `"map \|\| zone"` |
| `31` | `waypoints` | `dict<string, array<MinimapPointInfo>>` (`0x20`) | User map waypoints (`MinimapPointInfo` is a native-backed C++ class) |
| `43` | `saveTime` | `DateTime` (`0x20`) | Last save timestamp |

### 3.3 `TrackedObjectivesController` (4 fields) & `ObjectiveStatusStorage` (70 fields) — Live Gameplay Authority

Live-verified at `0x6CA02170` (`TrackedObjectivesController`) -> `0x6D438E50` (`ObjectiveStatusStorage`). These are the live gameplay objects directly read by SnowRunner's own HUD (`current_objective_ui_controller`, `minimap_ui_sidepanel_controller`, `ingame_markers_provider`), mutated synchronously the instant a mission is tracked, untracked, accepted, progressed, or completed:

**`TrackedObjectivesController` (4 fields)**:
| Index | Field Name | Type / Tag |
|---|---|---|
| `0` | `OnChanged` | `array` (`0x20`) |
| `1` | `isEnabled` | `bool` (`0x02`) |
| `2` | `mng` | `ObjectiveStatusStorage` (`0x20`) |
| `3` | `trackedObjective` | `string` (`0x10`) |

**`ObjectiveStatusStorage` (70 fields, key live fields)**:
| Index | Field Name | Type / Tag | Notes |
|---|---|---|---|
| `40` | `objStatus` | `dict<string, ObjectiveState>` (`0x20`) | Live active/in-progress mission states |
| `41` | `objFinished` | `dict<string, bool>` (`0x20`) | Live completed mission map (`val == true`) |
| `45` | `discoveredObj` | `array<string>` (`0x20`) | Live discovered objectives |
| `49` | `trackedObjectiveCtrl` | `TrackedObjectivesController` (`0x20`) | Back-pointer to controller |
| `69` | `currentLevel` | `string` (`0x10`) | Current gameplay level ID |

### 3.4 `ObjectiveState` (7 fields) & `ObjectiveStageState` (9 fields)

**`ObjectiveState` (`game.missions.objective_state`, 7 fields)**:
| Index | Field Name | Type / Tag |
|---|---|---|
| `0` | `id` | `string` (`0x10`) |
| `1` | `spentTime` | `float` (`0x03`) |
| `2` | `isFinished` | `bool` (`0x02`) |
| `3` | `stagesState` | `array<ObjectiveStageState>` (`0x20`) |
| `4` | `failReasons` | `dict` (`0x20`) |
| `5` | `isTimerStarted` | `bool` (`0x02`) |
| `6` | `wasCompletedAtLeastOnce` | `bool` (`0x02`) |

**`ObjectiveStageState` (`game.missions.objective_state`, 9 fields)**:
| Index | Field Name | Type / Tag |
|---|---|---|
| `0` | `cargoDeliveryActions` | `array<CargoAction>` (`0x20`) |
| `1` | `truckDeliveryStates` | `array<TruckDeliveryState>` (`0x20`) |
| `2` | `truckRepairStates` | `array<TruckRepairState>` (`0x20`) |
| `3` | `cargoSpawnState` | `array<SpawnPhysicalCargoSettings>` (`0x20`) |
| `4` | `visitAllZonesState` | `VisitAllZonesState` (`0x20`) |
| `5` | `makeActionInZone` | `VisitAllZonesState` (`0x20`) |
| `6` | `changeTruckState` | `ChangeTruckState` (`0x20`) |
| `7` | `livingAreaState` | `LivingAreaState` (`0x20`) |
| `8` | `farmingState` | `FarmingState` (`0x20`) |

### 3.5 Mission Action Sub-Objects

| Class | Total Fields | Layout (`obj + 0x30 + idx * 8`) |
|---|---|---|
| `CargoAction` | 12 | `[0] cargoState` (`CargoPackState`), `[1] map` (`string`), `[2] zones` (`array<string>`) |
| `CargoPackState` | 3 | `[0] type` (`string`), `[1] curValue` (`int32`), `[2] aimValue` (`int32`) |
| `TruckObjectiveStateBase` | 1 | `[0] truckId` (`string`) |
| `TruckDeliveryState` | 4 | `[0] truckId` (inherited), `[1] deliveryZones` (`array<string>`), `[2] mapDelivery` (`string`), `[3] isDelivered` (`bool`) |
| `TruckRepairState` | 3 | `[0] truckId` (inherited), `[1] isRepaired` (`bool`), `[2] isRefueled` (`bool`) |
| `VisitAllZonesState` | 2 | `[0] map` (`string`), `[1] zoneStates` (`array<ZoneVisitState>`) |
| `ZoneVisitState` | 5 | `[0] zone` (`string`), `[1] isVisited` (`bool`), `[4] hideZone` (`bool`) |
| `SpawnPhysicalCargoSettings` | 5 | `[2] zone` (`ZoneGlobalIdentificator`), `[3] cargos` (`array<CargoPack>`), `[4] spawned` (`bool`) |
| `ZoneGlobalIdentificator` | 4 | `[0] globalZoneId` (`string`), `[1] map` (`string`), `[2] zoneLocal` (`string`), `[3] cached` (`bool`) |
| `CargoPack` | 3 | `[0] name` (`string`), `[1] count` (`int32`), `[2] patchedName` (`string`) |
| `WatchpointsOpenedStatus` | 1 | `[0] data` (`dict<string, dict<string, bool>>`) |

---

## 4. Runtime Resolution Strategy (`src/game.cpp`)

1. **String Pool Anchor**: Read `g_sslStringPool = *(uintptr_t*)(base + 0x2B38E58)` and resolve `"SaveSystem"` and `"TrackedObjectivesController"` byte offsets once (bounded scan of the pool).
2. **Cached Root Discovery**:
   - Locate `clsSaveSystem` (`nameOff == "SaveSystem"`, `numFields == 33`, `nativeSizeFn == 0`) and the unique live `SaveSystem` object (`field[0]` float `> 0`, `field[6]` `array<SaveObject>`, `field[10]` int `0..15`, `field[28]` `SaveObject`).
   - Locate `clsTrackedObjectivesController` (`nameOff == "TrackedObjectivesController"`, `numFields == 4`, `nativeSizeFn == 0`) and the live `TrackedObjectivesController` object (`field[1]` bool `isEnabled == true`, `field[2]` `ObjectiveStatusStorage` with `numFields == 70`, `field[3]` `string`).
   - Cache both root pointers. On every worker tick, re-validate in O(1) (~microseconds) by checking `refCount`, `flags & 4 == 0`, and `classInfo`. Rescan only when missing or invalidated (throttled to at most once every 2 seconds, or immediately on level change).
3. **Instant Read Path**:
   - Read `SaveSystem.saves[currentSaveNum]` (`SaveObject`) for `slotIndex`, `lastLevel`, `gameTime`, `metricSystem`, `watchPointsData`, `upgradesGiverData`, `cargoLoadingCounts`, plus baseline mission state.
   - Overlay live mission state directly from `TrackedObjectivesController.trackedObjective` and `ObjectiveStatusStorage` (`objStatus`, `objFinished`, `discoveredObj`) when active in gameplay.
   - All reads use `ReadProcessMemory` (`ReadAt`) with strict pointer, count, bucket, and chain-length bounds so concurrent SSL VM writes can never crash the game.
   - Disk `CompleteSave*.cfg` parsing (`ReadSaveIfChanged`) remains solely as a fallback when `buildOk == false` or before the SSL VM roots initialize.
