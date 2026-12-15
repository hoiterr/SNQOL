# SnowRunner Memory Address Mappings (Steam Build `26218478`)

This document records all verified static RVAs, native C++ singletons, Saber Scripting Language (SSL) VM structures, container layouts, and SSL mission/save class schemas for **SnowRunner** (Steam `appmanifest` build `26218478`, version string `1.907887.SNOW_DLC_19`).

> **Working without the game?** Read `docs/AGENT_GUIDE.md` for the test harness, safe-change checklist and evidence protocol. Sections 5-11 below cover the live gameplay objects (GameSession, cargo, transforms, vehicle) added after the original SSL/save map.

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

---

## 5. Live Gameplay Runtime Objects (`GameSession` and below)

Everything in this section was live-verified on the build above while the game was running. **Addresses are examples from single sessions and change every launch; field indices are stable.**

### 5.1 Class discovery without static offsets

`src/game.cpp` never hardcodes SSL object addresses. It scans readable committed regions (`VirtualQuery`) in 4 MB chunks with a `0x200` overlap, 8-byte aligned, and recognizes an `sslCLASS_INFO` by:

| Offset | Check |
|---|---|
| `+0x00` | `int32 refCount` in `1..1_000_000` |
| `+0x18` | `uint32 namePoolOffset` == byte offset of the class name in `g_sslStringPool` |
| `+0x38` | `uint64 vm` is a user pointer |
| `+0x90` | `int32 numFields` == the class's expected count |
| `+0x160` | `uint64 nativeSizeFn` == 0 for pure script classes |

Instances are found by scanning for 8-byte values equal to the descriptor address, then validating the object header (`refCount >= 1`, `flags & 4 == 0`, `classInfo` at `+0x18` == descriptor) plus class-specific invariants. Roots are cached and re-validated in O(1) per tick; a rescan is throttled to once every 2 s.

**Do not cap heap region size.** The `GameSession` descriptor was found inside a **326 MB** heap region. An earlier reader skipped regions larger than 256 MB and therefore never found the root. Chunked streaming (4 MB reads) is required.

Observed example from one session: `clsGameSession` at `0x26cdfda0`, live `GameSession` at `0x27c4ed00`, `GameSession[59]` null.

### 5.2 `GameSession` (100 fields)

| Index | Field | Type / class | Notes |
|---|---|---|---|
| `8` | `levelStatesController` | `LevelStatesController` | required for validity |
| `19` | `trucksManager` | `TrucksManager` | required |
| `22` | `ingameMarkersProvider` | `IngameMarkersProvider` (22 fields) | `[10]` back-pointer to the live `ObjectiveStatusStorage`; used to disambiguate the real session from data blobs |
| `48` | `hudStateManagerMr` | HUD tree root | packed-cargo source, see 6.3 |
| `59` | `netEntityManager` | `MrNetEntityManager` (23 fields) | **null in single-player**; co-op cargo source |
| `69` | `truckCollisionController` | `TruckCollisionController` | single-player world-cargo source |

Validity: class name `GameSession`, `numFields == 100`, `nativeSizeFn == 0`, fields 8 and 19 resolve to the right classes. Field 59 is optional: requiring it rejected every single-player session.

### 5.3 `TruckCollisionController`

| Index | Field | Notes |
|---|---|---|
| `30` | `levelSpawnedCargoById` | `dict` of cargo currently existing in the level; keys observed as integer entity ids, values `SpawnedCargoData` |
| `1`, `2` | arrays | observed `Color` / null entries, not cargo |
| `6`, `15`, `16`, `17` | dicts | empty in the observed single-player session |

The dict contains cargo that is **free in the level**. Packing a unit into a bed slot removes its entry; grabbing it with a crane also removes it (see 6.6).

---

## 6. Cargo Runtime Objects

### 6.1 Single-player world cargo (`SpawnedCargoData`)

Path: `GameSession[69] -> TruckCollisionController[30] -> dict -> SpawnedCargoData`.

`SpawnedCargoData` is **native-backed** (`numFields == 10`, `nativeSizeFn != 0`), so its `sslVAL` fields are empty. Verified native layout:

| Offset | Field | Type |
|---|---|---|
| `+0x40` | `physName` | `s3d::string` |
| `+0x58` | `type` | `s3d::string` cargo id, e.g. `CargoServiceSpareParts` |
| `+0x70` | `landmark` | `s3d::string` |
| `+0x88` | `transform` | `Transform3d*` (position, see 7.2) |
| `+0x90` | `terrainModel` | `TerrainModel*` (fallback position) |

Script-path fallback (when `nativeSizeFn == 0`): `[2] type`, `[4] transformRef`, `[5] terrainModel`, `[9] cargoSlotName`.

`cargoSlotName` is non-empty when the unit is packed into a slot; for level cargo it is empty.

### 6.2 Co-op network cargo (`NetPhysicsEntity`)

Path: `GameSession[59] -> MrNetEntityManager[8] -> dict -> NetPhysicsEntity`.

- `MrNetEntityManager` has 23 fields; field 8 is the cargo dict and may be string- or int-keyed.
- `NetPhysicsEntity` has 15 fields:

| Index | Field | Notes |
|---|---|---|
| `4` | `PhysicsModel` | native model wrapper |
| `10` | entity id | `int` |
| `11` | cargo id | `string` |
| `12` | flag | |
| `13` | `SpawnedCargoData` | same native layout as 6.1 |

Older builds shift these by one; the reader falls back to `[3]`/`[10]`/`[12]`.

Co-op rule: use the network dict only when it produced cargo; otherwise fall back to the level dict. Mixing both double-counts.

### 6.3 Packed cargo (authoritative bed/trailer count)

The HUD slot views are the only reliable packed source. Chain:

```
GameSession[48] -> [2] HudStateIngame -> [4] HudControllersManagerMr
  -> [5] dict["CargoSlots"] -> HudCargoSlotsUiController
  -> [7] CargoTypesDescsStorage -> [3] dict<cargoId, desc>   (desc[2..4] = icon names)
  -> [4] HudCargoSlotsUiView -> [4] CargoSlotPool
  -> [4] array<CargoSlotView> (active slots)
  -> [4] UiModOrLegacyImageHolder -> [1] icon name
```

Each active slot view (`CargoSlotView`: `[0] emptySlotColorTransform`, `[1] cargoWidth`,
`[2] cargoShift`, `[3] uiObject`, `[4] iconHolder`) whose icon resolves to a **unique,
specific** cargo id is one packed unit. Icons containing `Universal`/`Placeholder` are
skipped, and icons shared by several cargo ids are dropped: live, `CargoFertilizer` and
`CargoBarrels` share `cargoTypeBarrel20/40/Barrels`, and the generic
`cargoLoadTypeUniversal20` was being resolved as Fertilizer while the truck carried fuel
barrels. When no icon resolves, the read is unavailable and the world-transition tracker is
used instead.

Verified live: 5 views with `cargoTypeBigBox20` == 5 x `CargoCrateLarge` on the truck. Empty truck = 1 placeholder view.

### 6.4 Cargo type configuration per truck

Class `TruckAddonCargoSettings`:

```
[0] dict<string truckId, TruckCargoDesc>
TruckCargoDesc[0] = array<TruckAvailableCargoDesc>
TruckAvailableCargoDesc[0] = cargoId (string)
TruckAvailableCargoDesc[1] = native array of addon entries (count + pointers)
```

Observed truck keys: `ws_6900xd_twin`, `trailer_sideboard_2`, `tayga_6436`, `semitrailer_sideboard_4`, `semitrailer_flatbed_4`. Each listed 9 cargo types (spare parts, barrels, bricks, concrete blocks, slab, metal planks, ...).

`TruckAvailableCargoDesc[1]` is **not** a slot count. It is a native array of addon references (observed: count 1, one addon pointer). Decoding it to an addon name and then the addon definition's `cargoSlots` is the open path to real per-truck capacity (see 9.1).

### 6.5 Cargo identity validation

A cargo id is accepted only if it exists in `StringTable::cargos` (built from `data/names.json`/`strings.json`). Before the table loads, the prefix rule `Cargo*` / `Consumable*` applies. This stops random native memory from injecting phantom cargo.

### 6.6 Attached cargo (crane hook / winch)

When a unit is attached to the crane or winch it **leaves `levelSpawnedCargoById`** and never appears in the HUD bed slots, so both sources lose it. Live evidence (single-player, driving):

```
17:26:21  world cargo=7 nearby=1 on-truck=1 loose=1   carried=3 [2p+1l]
17:26:30  hud packed [CargoServiceSpareParts:3]        carried=4 [3p+1l]
17:26:39  world cargo=6 nearby=0 on-truck=1 loose=0   carried=3 [3p+0l]
```

`HeldCargoTracker` (logistics.cpp) infers the held units: a world-count drop while the truck moves faster than 4 km/h, minus units packed or delivered in the same tick. A held unit is cancelled when the object reappears in the world, is placed into a bed (packed gain), is delivered (objective `cur` gain), or after 90 s. Transitions log `live-save: held cargo [+1 CargoX]`.

---

## 7. Position and Transform Extraction

### 7.1 Havok rigid body (active vehicle)

`rb` is validated by vtable `base + 0x23CC6A8`. The reader batches `rb + 0x170 .. rb + 0x24F` in one `ReadProcessMemory` call (7 fields, 0xE0 bytes):

| Offset | Field | Type |
|---|---|---|
| `+0x170` | forward (local +X) | `Vec3` |
| `+0x180` | up (local +Y) | `Vec3` |
| `+0x190` | right (local +Z) | `Vec3` |
| `+0x1A0` | world position | `Vec3` metres |
| `+0x1D0` | rotation | `Quat (x,y,z,w)` |
| `+0x230` | linear velocity | `Vec3` m/s |
| `+0x240` | angular velocity | `Vec3` rad/s |

### 7.2 `Transform3d` (cargo objects)

The matrix is stored at `xform + 0x20 + off`, and the matrix **often starts on a 4-byte, not 8-byte, boundary** (verified `off = 0x1C` for live cargo). The reader scans `off` in `[0x08, 0x48)` step 4 and accepts a row-major 4x4 `m[16]` when:

- all entries finite;
- last row `m[3] == m[7] == m[11] == 0` and `m[15] == 1` (within `1e-3`);
- row norms in `[0.5, 1.5]`;
- translation `m[12..14]` passes `IsPlausibleWorldCoord` (finite, `|x|,|y|,|z| < 100_000`).

Fallback: follow one pointer in the `0xA0` buffer at `xform+0x20` (`+0x30 .. +0x58`).

### 7.3 Model wrapper scan (when only a model object is known)

Read `model + 0x28`, `0x140` bytes. For every 8-byte aligned pointer whose first qword equals the rigid-body vtable, read `cand + 0x1A0` and accept a plausible coordinate. If none, scan inline matrices in the buffer. Optionally follow 1-hop wrappers (up to `0x680` bytes; `combine::VEHICLE` keeps `hkpRigidBody*` at `+0x5D0`) and a bounded 2nd hop (max 8 candidates). This is the fallback for cargo whose direct transform is stale.

---

## 8. Active Vehicle, Addon, Fuel

```
TRUCK_CONTROL  = *(base + 0x2A93BF8)      vtable base + 0x2230400
vehicle        = *(tc + 0x08)             (null in menus)
addon          = *(vehicle + 0x60)        TRUCK_ADDON_MODEL
rigidBody      = *(vehicle + 0x5D0)       hkpRigidBody, vtable base + 0x23CC6A8
```

Addon fields:

| Offset | Field | Notes |
|---|---|---|
| `+0x588` | truck id | MSVC `std::string` (SSO): `+0x10` length, `+0x18` capacity; capacity 15 = inline chars at `+0x00`, else pointer at `+0x00` |
| `+0x5E8` | fuel current | float litres |
| `+0x5F0` | fuel capacity | float litres |

Fuel rate (L/min) and range are **computed** by the mod from a 15 s window; there is no live rate field.

---

## 9. Known Unknowns — Do Not Invent

1. **Per-truck/trailer cargo slot capacity.** Closer. `CargoSlotPool` is a generic **UI object pool** (`maxCapacity = 120`), not bed slots. The save's addon entries have no slot counts. The `TruckAddonsManager` native object is now mapped (§12.4): `[14] addonsGameData` is a 14,425-entry dict of **`XmlNode`** addon definitions, `[15] trucksGameData` 120 truck XML nodes, `[21] trailersCache` 394, `[22] cargoesCache` 113 `Cargo` objects. The remaining step is parsing the addon `XmlNode` for its `<CargoSlots>`/slot count, validated against a known bed (sideboard = 5). Until then the HUD uses the `Alt+S` slot budget.
2. **Crane-held cargo reference.** Still not a direct pointer. The object leaves the level dict on attach. `WinchController` is now mapped (§12.5): `[12..14]` pull/push/rotate, `[15] currTruck`, `[16] winchTruck`, `[17] currTrailer`, and `TruckInputController[71] cachedTruckInputState[5] isCraneMode` flags crane mode. Neither exposes the grabbed cargo object, so the reference is probably on the crane addon. Until found, `HeldCargoTracker` infers it.
3. **Installed addon list.** `TruckAddonsManager` catalogs are mapped (addons/trucks XML, trailers, cargoes), but the *installed* addon list on the active `Truck` (58 native fields) is still not decoded. `TruckAddonsManager[11] truckAddonsByCategories` and `[12] truckAddonsOriginals` are the definition side, not the installed side.
4. **Level dict key type.** Keys are observed as integers, but the reader treats keys as opaque and must not assume string keys.
5. ~~`TruckAvailableCargoDesc[1]` semantics.~~ **Solved by the class schema:** it is `requiredAddons` (an `array`). `TruckAvailableCargoDesc = { cargoType: string, requiredAddons: array }`, so a truck/trailer can carry a cargo only when the listed addons are installed. It is not a slot count.
6. **Native classes have no SSL member names.** `Truck` (live header: 58 fields) and `TruckAddonsManager` (40 fields) are native-backed; their class descriptors have no member/field tables, so the schema dump lists them as missing. Their layout is the native vehicle/addon map in §1 and §8, not `sslVAL` slots.

---

## 10. Memory → Feature Map

| Memory object | Used for |
|---|---|
| `TRUCK_CONTROL` / rigid body | HUD speed, heading, pitch/roll, grade, breadcrumbs |
| addon fuel fields | fuel gauge, range estimate, low-fuel route warning |
| `GameSession[8]` level states, `GAME_LOGIC` | current level id, level-scoped routing |
| `TrackedObjectivesController` + `ObjectiveStatusStorage` | tracked mission, progress, stage, cargo needs, truck delivery/repair |
| `SaveObject` (via `SaveSystem`) | save slot, discovered/finished missions, waypoints, upgrades, cargo stock, metric units |
| `GameSession[69] -> [30]` level dict | world cargo positions, loose/overpacked units |
| `GameSession[59] -> [8]` net dict | co-op cargo (authoritative when non-empty) |
| HUD cargo slot views | authoritative packed count per cargo type |
| `TruckAddonCargoSettings` | which cargo types each truck/trailer can carry |
| `Transform3d` / model wrappers | cargo distance, "nearby" filtering, route ordering |

---

## 11. Evidence Log Lines (grep these to validate a live session)

```
live-save: GameSession attached (... NetEntityMgr=0000000000000000 ...)
live-save: world cargo=8 nearby=2 on-truck=2 loose=2
live-save: hud packed [CargoServiceSpareParts:3]
live-save: held cargo [+1 CargoServiceSpareParts]
live-save: spawned-cargo entries=... resolved=... nearby=... packed=... loose=...
mission[live slot 0]: tracked=... carried=3(loose=0) [CargoServiceSpareParts:3p+0l]
```

`F6` writes `VXNQRQoL-probe.txt` next to the ASI: base/pool, roots (SaveSystem, TrackedCtrl, GameSession, NetEntityMgr), truck pos, carried cargo, HUD slot state, **Spawned Cargo Diagnostics** (dict class/size, per-entry cargo id/slot/pos/raw fields 0..9), `combine::TRUCK_CARGOES`, tracked objective detail, first live waypoint.

---

## 12. Class Inventory and Member/Field Schemas (extracted live)

The game's SSL VM exposes **2922 class descriptors** with field names and types (2921 script
classes after false-positive filtering, plus the native `TruckAddonsManager`). The full
machine-readable dump is `docs/memory/ssl_classes.json`:

```json
{"ClassName": {"nf": 24, "native": 0,
  "fields": [[0, "levelsNeedClearTrucks", "array"], [1, "OnTruckAdded", "array"], ...]}}
```

`nf` is the class's instance field count, `native` is 1 for native-backed classes (no SSL
member table), and `fields[i]` is `[slot, name, type]` in instance order.

### 12.1 How to read a class descriptor

`sslCLASS_INFO` (see §2.5):

| Offset | Field | Notes |
|---|---|---|
| `+0x18` | `namePoolOffset` | class name in `g_sslStringPool` |
| `+0x58` | `MemberDesc* members` | all members (methods, events, consts, fields) |
| `+0x60` | `int32 memberCount` | |
| `+0x64` | `int32 memberCap` | |
| `+0x88` | `uint32* fieldTable` | instance field list |
| `+0x90` | `int32 numFields` | |

**`MemberDesc` (0x20 bytes):**

| Offset | Field | Notes |
|---|---|---|
| `+0x00` | `uint32 namePoolOffset` | member name |
| `+0x04` | `uint32 flags` | `0x101` builtin, `0x02` method, `0x03` event, `0x05` field/property, `0x06` static const |
| `+0x08` | `void* desc` | property descriptor |
| `+0x10` | `void* getter` | native accessor |
| `+0x18` | `uint32 extra` | |

**Property descriptor** (pointed to by `MemberDesc + 0x08`):

| Offset | Field | Notes |
|---|---|---|
| `+0x10` | `uint32` | flags/kind |
| `+0x18` | `uint32 typePoolOffset` | **type name** in the pool (`string`, `int`, `bool`, `float`, `array`, `dict`, or a class name) |

**`fieldTable`**: `numFields` × `uint32`, each entry is an index into `members`. The instance
field `i` is `members[fieldTable[i]]`, i.e. the name/type come from that member. This was
verified exactly on `TruckState` (61/61 fields) and `CargoStorage` (5/5).

Reproduce with: enumerate readable `rw` regions, find class-info signatures (refCount 1..1e6,
`[+0x08] == 0`, `[+0x10] == 6`, `numFields` 0..512, `nativeSizeFn` 0 or inside the module),
read the name from the pool, then the two tables above.

### 12.2 Newly mapped objects and what they unlock

| Object | Key fields | Use |
|---|---|---|
| `TrucksManager` (24) | `[9] curTruck: Truck`, `[8] trucks`, `[13] allTrucks`, `[11] trucksByUid`, `[12] trucksByGlobald`, `[10] truckInputController`, `[17] saveSystem`, `[18] collisionController` | truck list, current truck, addon/cargo access |
| `TruckCollisionController` (32) | `[30] levelSpawnedCargoById`, `[20] zoneManager`, `[21] zoneDescStorage`, `[22] trucksManager`, `[17] phantomUnits`, `[6] restrictedZones`, `[16] groupsToCheck`, `[19] engine`, `[23] gameStatesManager`, `[24] connection` | SP world cargo + zones + phantom (co-op) cargo |
| `LevelStatesController` (12) | `[9] levelName`, `[5] zoneDescStorage`, `[6] ingameMarkerMgr`, `[11] truckAddonManager` (native, 40), `[2] garageCtrl`, `[3] exploringController` | current level, zone definitions, addon manager |
| `CargoStorage` (5) | `[1] zoneName`, `[2] transferZoneName`, `[3] cargoPacks: dict`, `[4] isWaiting` | **live limited cargo stock per loading zone** |
| `ZonePropertyCargoLoading` (10) | `[9] cargoStorage: CargoStorage`, `[3] cargosSettings: array<CargoLoadingSettings>`, `[6] transferZoneName` | links a zone to its stock; `CargoLoadingSettings = {name, count, patchedName}` |
| `CargoUnloadingZoneSettings` (8) | `[1] globalZoneId`, `[4] cargo: CargoPack`, `[3] truckUid`, `[2] manualSettings` | unloading/dropoff zone definitions |
| `CargoProximityChecker` (3) | `[0] trackedTrucks`, `[2] netEntityManager` | proximity-based cargo hints |
| `SpawnedCargoWrapper` (3) | `[0] id`, `[1] cargo: SpawnedCargoData`, `[2] levelName` | wrapper around a spawned cargo unit |
| `CargoPhantomUnit` (5) | `[0] id`, `[1] type`, `[3] phantom: SpawnedCargoData`, `[4] engine` | co-op phantom cargo |
| `TruckAddonCargoSettings` (1) | `[0] descs: dict<truckId, TruckCargoDesc>` | per-truck/trailer cargo config |
| `TruckCargoDesc` (1) | `[0] availableCargos: array<TruckAvailableCargoDesc>` | |
| `TruckAvailableCargoDesc` (2) | `[0] cargoType: string`, `[1] requiredAddons: array` | **not slots** — addons required to carry that cargo |
| `WinchController` (24) | `[12] isWinchPulling`, `[13] isWinchPushing`, `[14] isWinchRotating`, `[15] currTruck`, `[16] winchTruck`, `[17] currTrailer`, `[18] isWinchSyncing` | winch/crane state (candidate for held-cargo detection) |
| `FuelController` (7) | `[1] targetAddon`, `[2] sourceAddon`, `[3] amount`, `[4] price`, `[5] gameSession`, `[6] truckIdsForCheck` | refuel events/cost |
| `TruckState` (61) | `[0] isSubmerged`, `[1] prevGear`, `[2] prevPedalBrake`, `[3] prevPedalAccelerate`, `[4] chassisPrevLinVel`, `[6] prevSteeringAngle`, `[7] wasHandbrake`, `[8] wasDifferentialLocked`, `[9] wasAllWheelDrive`, `[10] wasHeadLight`, `[23] isSteaming`, `[54] isEngineIgnited` | engine/gear/ignition/water state |
| `TruckInputState` (7) | `[3] handBrake`, `[5] isCraneMode`, `[6] isAdvancedMode` | crane mode detection |
| `TruckInfoPanelViewData` (25) | `[0] truckName`, `[7] awdState`, `[8] diffLockState`, `[9..14] log/towing compatibility`, `[15] torque`, `[16] mass`, `[17] integrity`, `[18..21] damage capacities` | truck info panel data |
| `TruckAndTrailersInfoManager` (7) | `[0] truckInfoDict`, `[1] truckAddonInfoDict`, `[2] trailerInfoDict`, `[3] trailerNames`, `[6] truckNamesByType` | catalogs of truck/trailer info |
| `TruckChanger` (14) | `[12] nearbyUnlockedTrucks`, `[4] changeTruckRange`, `[10] isActive` | nearby truck switching |
| `TrailerStatController` (8) | `[3] truckManager`, `[4] currentTrailerName`, `[6] distance` | trailer stats |
| `TruckDamageHandler` (16) | `[1] truck`, `[5] damageVisualData`, `[13] damageMarkersPool`, `[14] damageMarkers` | damage markers/visuals |
| `HudStateManagerMr` (5) | `[2] currentState`, `[4] statesStack` | HUD state machine |
| `HudStateIngame` (6) | `[4] hudControllersManager`, `[5] isEnabled` | ingame HUD root |
| `HudControllersManagerMr` (6) | `[5] controllers: dict` | all HUD controllers (CargoSlots, fuel, speed, …) |
| `HudCargoSlotsUiController` (11) | `[4] view`, `[5] currentTruck`, `[7] cargoTypesDescStorage`, `[8] truckAddonsManager` | packed-cargo source |
| `IngameMarkersProvider` (22) | `[9] trucksMng`, `[10] objStorage`, `[11] zoneStorage`, `[12] currTruck`, `[14] currTrailer`, `[18] markers: dict` | map markers |
| `ZoneManager` (5) | `[1] zones: array`, `[2] zonesByLocalId`, `[3] zonesByGlobalId` | live zone objects |
| `ZoneDescStorageContainerBase` (15) | `[1] data: dict`, `[2] regions`, `[9] gateways`, `[10] groupZones`, `[13] levelZones` | zone definitions per level |
| `ZonePropertyTrailerAttach` (2) | `[0] id`, `[1] colorOverride` | trailer attach points |
| `ZonePropertyFuelStation` (3) | `[2] pricePerLiter` | fuel price |
| `ZonePropertyWatchpoint` (13) | `[2] range`, `[3] position`, `[4] isActivated`, `[12] isActive` | watchtower state |
| `ZonePropertyGateway` (13) | `[7] levelZoneLink`, `[9] objectiveId`, `[12] price` | gateways |
| `GameModeSingle` (16) | `[4] objManager`, `[3] settings`, `[15] singleLogic`, `[13] commonLogic` | single-player mode |
| `GameGlobalEventManager` (54) | `[7] OnCargoDelivered`, `[18] OnRefuel`, `[21] OnAnyTruckRepaired`, `[22] OnGetUpgrade` | gameplay events (observable, not writable) |
| `UserProfile` (14) | `[5] recentPlayers`, `[6] blockedPlayers`, `[9] userManager` | profile (money/XP are in `UserManager`) |

`Truck` and `TruckAddonsManager` are native classes (live headers: 58 and 40 fields) with no
SSL member names; use the native vehicle/addon map in §1 and §8.

### 12.3 Curated field tables

### Session and world

**GameSession** (100 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnClearCurrentLevelData` | array |
| 1 | `OnPlayableLevelProcessed` | array |
| 2 | `OnGameSessionStarted` | array |
| 3 | `host` | MrNetworkConnectionManager |
| 4 | `client` | MrNetDebugClient |
| 5 | `server` | MrNetDebugServer |
| 6 | `gameMode` | GameModeBase |
| 7 | `effectsController` | TruckEffectsController |
| 8 | `levelStatesCtrl` | LevelStatesController |
| 9 | `fogOfWarController` | FogOfWarController |
| 10 | `garageStatusContoller` | GarageStatusController |
| 11 | `truckFogUpdater` | TruckFogUpdater |
| 12 | `unlockUpdater` | UnlockUpdater |
| 13 | `unlockManager` | UnlockManager |
| 14 | `itemGiverSaveLoader` | ItemGiverSaveLoader |
| 15 | `curTruckPlacementMgr` | CurrentTruckPlacementListener |
| 16 | `curTruckStatusMgr` | CurrentTruckStatusListener |
| 17 | `modelsBuildingManager` | ModelsPhaseBuildingManager |
| 18 | `cinematicListener` | CinematicListener |
| 19 | `trucksManager` | TrucksManager |
| 20 | `trucksPlacementMgr` | TrucksPlacementListener |
| 21 | `globalEventManager` | GameGlobalEventManager |
| 22 | `markersProvider` | IngameMarkersProvider |
| 23 | `cargoEffectsCtrl` | CargoEffectsController |
| 24 | `zoneDescStorage` | ZoneDescStorageContainerBase |
| 25 | `timeListener` | TimeListener |
| 26 | `objectiveTruckResolver` | ObjectiveTruckResolver |
| 27 | `truckDistanceUtil` | CurrentTruckDistanceUtil |
| 28 | `cargoRemover` | CargoRemover |
| 29 | `truckChanger` | TruckChanger |
| 30 | `trailerDeleter` | TrailerDeleter |
| 31 | `playerStatisticCreator` | PlayerStatisticCreator |
| 32 | `fuelController` | FuelController |
| 33 | `damageController` | DamageController |
| 34 | `netFuelController` | NetFuelController |
| 35 | `netHealthController` | NetHealthController |
| 36 | `truckStatController` | TruckStatController |
| 37 | `trailerStatController` | TrailerStatController |
| 38 | `netDayTimeInfoController` | NetDayTimeInfoController |
| 39 | `livingAreaController` | LivingAreaController |
| 40 | `farmingController` | FarmingController |
| 41 | `waterController` | WaterController |
| 42 | `netWaterController` | NetWaterController |
| 43 | `truckUnlockChecker` | TruckUnlockChecker |
| 44 | `newGameFinalizer` | NewGameFinalizer |
| 45 | `gameState` | GameState |
| 46 | `gameLogController` | GameLogController |
| 47 | `checkSystem` | CheckSystem |
| 48 | `hudMngr` | HudStateManagerMr |
| 49 | `cinematicMngr` | MrCinematicManager |
| 50 | `minimapInfoProvider` | MinimapInfoProvider |
| 51 | `garageDataStorage` | GarageInterLevelDataStorage |
| 52 | `gameSystemsProvider` | GameSystemsProvider |
| 53 | `gameStateManager` | GameStatesManager |
| 54 | `playerProfileController` | PlayerProfileController |
| 55 | `gameSessionProfileUtil` | GameSessionProfileUtil |
| 56 | `zoneVisibilityUpdater` | ZoneVisibilityUpdater |
| 57 | `scheduler` | AsyncScheduler |
| 58 | `cachedCurrentTruck` | Truck |
| 59 | `netEntityManager` | MrNetEntityManager |
| 60 | `rewardManager` | ObjectiveRewardsManager |
| 61 | `rewardListener` | ObjectiveRewardListener |
| 62 | `popupRewardDispenser` | PopupRewardDispenser |
| 63 | `raceViewComponent` | RaceViewComponent |
| 64 | `netTruckEffectsManager` | NetTruckEffectsManager |
| 65 | `loadingCargoManager` | LoadingCargoManager |
| 66 | `cargoStorageUtil` | CargoStorageUtil |
| 67 | `dbgAllContentUnlocked` | bool |
| 68 | `jingleSounds` | JingleSounds |
| 69 | `truckCollisionController` | TruckCollisionController |
| 70 | `cargoProximityChecker` | CargoProximityChecker |
| 71 | `truckProximityChecker` | TruckProximityChecker |
| 72 | `justDiscoveredObjectsManager` | JustDiscoveredObjectsManager |
| 73 | `discoveredObjectsManager` | DiscoveredObjectsManager |
| 74 | `contestTimeController` | ContestTimeController |
| 75 | `truckDlcListener` | TruckDlcListener |
| 76 | `gameEngine` | Game |
| 77 | `levelLoadManager` | MrLevelLoadManager |
| 78 | `isGuest` | bool |
| 79 | `firstGarageEnterListener` | FirstGarageEntranceListener |
| 80 | `pauseOnSystemEventsManager` | PauseOnSystemEventsManager |
| 81 | `isGameSessionLevelInitReady` | bool |
| 82 | `isLeaveNotified` | bool |
| 83 | `gameModeType` | GameModeType |
| 84 | `sessionMods` | array |
| 85 | `mapTransitionsAllowed` | bool |
| 86 | `isMapTransitionInProgress` | bool |
| 87 | `worldCfg` | WorldConfiguration |
| 88 | `worldId` | string |
| 89 | `scenarioIsInvalid` | bool |
| 90 | `necessaryDlcs` | array |
| 91 | `gameDifficultyManager` | GameDifficultyManager |
| 92 | `cachedGateWayProp` | ZonePropertyGateway |
| 93 | `employersSettings` | EmployersSettings |
| 94 | `gameSessionModIconsBuffer` | GameSessionModIconsBuffer |
| 95 | `postLoadModDataManager` | PostLoadModDataManager |
| 96 | `deliveryListener` | ObjectiveDeliveryListener |
| 97 | `truckRestrictionManager` | TruckRestrictionManager |
| 98 | `isSaveValidated` | bool |
| 99 | `isNewGame` | bool |

**LevelStatesController** (12 fields)

| idx | field | type |
|---|---|---|
| 0 | `gameSession` | GameSession |
| 1 | `netClient` | MrNetDebugClient |
| 2 | `garageCtrl` | GarageController |
| 3 | `exploringController` | ExploringController |
| 4 | `truckManager` | TrucksManager |
| 5 | `zoneDescStorage` | ZoneDescStorageContainerBase |
| 6 | `ingameMarkerMgr` | IngameMarkersController |
| 7 | `garageOuterController` | GarageOuterController |
| 8 | `interLevelGarageDataCtrl` | GarageInterLevelDataStorage |
| 9 | `levelName` | string |
| 10 | `soundSystem` | MRSoundSystem |
| 11 | `truckAddonManager` | TruckAddonsManager |

**TrucksManager** (24 fields)

| idx | field | type |
|---|---|---|
| 0 | `levelsNeedClearTrucks` | array |
| 1 | `OnTruckAdded` | array |
| 2 | `OnCurrentTruckChanged` | array |
| 3 | `OnCurrentTruckChangedFrom` | array |
| 4 | `OnTruckPreDispose` | array |
| 5 | `OnLeaveTruck` | array |
| 6 | `OnTruckTrailerAttached` | array |
| 7 | `dbgTruckGUID` | dict |
| 8 | `trucks` | array |
| 9 | `curTruck` | Truck |
| 10 | `truckInputController` | TruckInputController |
| 11 | `trucksByUid` | dict |
| 12 | `trucksByGlobald` | dict |
| 13 | `allTrucks` | array |
| 14 | `nearTruckSchedule` | AsyncMultithreadScheduler |
| 15 | `isNeedUpdateNearTrucks` | bool |
| 16 | `globalEventManager` | GameGlobalEventManager |
| 17 | `saveSystem` | SaveSystem |
| 18 | `collisionController` | TruckCollisionController |
| 19 | `levelDataCache` | LevelDataCache |
| 20 | `isNonNativeCreate` | bool |
| 21 | `ignoreNextChangeTruckEvent` | bool |
| 22 | `ignoreNextCreateTruckEvent` | bool |
| 23 | `isTrucksInited` | bool |

**TruckCollisionController** (32 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnLevelLoadDelayExpired` | array |
| 1 | `colors` | array |
| 2 | `enabledGameStates` | array |
| 3 | `independentPhantomGroup` | IndependentPhantomGroup |
| 4 | `networkPhantomGroup` | NetworkPhantomGroup |
| 5 | `generalPhantomGroupColor` | Color |
| 6 | `restrictedZones` | dict |
| 7 | `isLevelLoaded` | bool |
| 8 | `isLevelLoadedDelayed` | bool |
| 9 | `currentLevel` | string |
| 10 | `isCheckEnabled` | bool |
| 11 | `peerId` | int |
| 12 | `framesFromLevelLoaded` | int |
| 13 | `currentGatewayZone` | string |
| 14 | `currentGatewayZoneGroup` | PhantomGroup |
| 15 | `isolatedPhantomGroups` | dict |
| 16 | `groupsToCheck` | dict |
| 17 | `phantomUnits` | dict |
| 18 | `scheduler` | AsyncScheduler |
| 19 | `engine` | Game |
| 20 | `zoneManager` | ZoneManager |
| 21 | `zoneDescStorage` | ZoneDescStorageContainerBase |
| 22 | `trucksManager` | TrucksManager |
| 23 | `gameStatesManager` | GameStatesManager |
| 24 | `connection` | MrNetworkConnectionManager |
| 25 | `globalEventManager` | GameGlobalEventManager |
| 26 | `isMultiplayer` | bool |
| 27 | `levelDataCache` | LevelDataCache |
| 28 | `entitiesManager` | MrNetEntityManager |
| 29 | `lastPhantomModeParentPart` | SerializedInt |
| 30 | `levelSpawnedCargoById` | dict |
| 31 | `dbgVisualizer` | DbgPhantomVisualizer |

**GameModeSingle** (16 fields)

| idx | field | type |
|---|---|---|
| 0 | `saveObjs` | bool |
| 1 | `setting` | GameSystemsSetting |
| 2 | `tutorialSys` | TutorialSystem |
| 3 | `settings` | GameSessionSettingsBase |
| 4 | `objManager` | ObjectiveManager |
| 5 | `racesController` | RacesFsmBase |
| 6 | `server` | MrNetDebugServer |
| 7 | `client` | MrNetDebugClient |
| 8 | `objSys` | ClientProxyFake |
| 9 | `objFromServUpdater` | ObjectiveHostClientsMultiplayerUpdater |
| 10 | `customScenarioTutorial` | TutorialSystem |
| 11 | `enableDevMenu` | bool |
| 12 | `polygonMenu` | PolygonMenuController |
| 13 | `commonLogic` | CoopSingleCommonLogic |
| 14 | `coopSingleLogic` | CoopSingleMasterLogic |
| 15 | `singleLogic` | SingleLogic |

**GameGlobalEventManager** (54 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnMinimapToggleRequested` | array |
| 1 | `OnDisabledMinimapRequested` | array |
| 2 | `OnMinimapToggleRequestedWithObjectId` | array |
| 3 | `OnZonePropertiesUpdate` | array |
| 4 | `OnZonePropertyRemoved` | array |
| 5 | `OnTruckDiscovered` | array |
| 6 | `OnShowTaskTruckWarning` | array |
| 7 | `OnCargoDelivered` | array |
| 8 | `OnConsumableDelivered` | array |
| 9 | `OnFailedToAttachTrailer` | array |
| 10 | `OnGarageActivated` | array |
| 11 | `OnEnterGarageWithTruck` | array |
| 12 | `OnEnteredGarageWithNewTruck` | array |
| 13 | `OnEnterGarageWithoutTruck` | array |
| 14 | `OnExitGarageWithTruck` | array |
| 15 | `OnExitGarageToTruckOnMinimap` | array |
| 16 | `OnLevelLoadedWithWinchedTruck` | array |
| 17 | `OnLevelLoadedWithTrucks` | array |
| 18 | `OnRefuel` | array |
| 19 | `OnRefuelAddon` | array |
| 20 | `OnRefuelTruck` | array |
| 21 | `OnAnyTruckRepaired` | array |
| 22 | `OnGetUpgrade` | array |
| 23 | `OnUpgradesChanged` | array |
| 24 | `OnPackCargo` | array |
| 25 | `OnCargoRemoved` | array |
| 26 | `OnCargoUnloadingOpened` | array |
| 27 | `OnTruckRetain` | array |
| 28 | `OnTruckDeployed` | array |
| 29 | `OnOutOfFuel` | array |
| 30 | `OnWinchAttached` | array |
| 31 | `OnPopupActionActivated` | array |
| 32 | `OnWindowChangedVisibleState` | array |
| 33 | `OnHealthChanged` | array |
| 34 | `OnAttachedTrailer` | array |
| 35 | `OnDetachedTrailer` | array |
| 36 | `OnGearChanged` | array |
| 37 | `OnWinchWillRelease` | array |
| 38 | `OnBoughtUpgrade` | array |
| 39 | `OnSoldUpgrade` | array |
| 40 | `OnGameStateChanged` | array |
| 41 | `OnItemUnlocked` | array |
| 42 | `OnChangeMap` | array |
| 43 | `OnSkipTutorial` | array |
| 44 | `OnObjectiveAssist` | array |
| 45 | `OnOutOfFuelIndicationRequest` | array |
| 46 | `OnIngameMenuSwitch` | array |
| 47 | `OnRacesCountdownTick` | array |
| 48 | `OnEmptyFuelTrailerDeclined` | array |
| 49 | `OnDelayedEvent` | array |
| 50 | `OnFillWater` | array |
| 51 | `OnFillWaterAddon` | array |
| 52 | `OnFillWaterTruck` | array |
| 53 | `OnCurrentTruckRepairedInGarage` | array |

**WorldConfiguration** (10 fields)

| idx | field | type |
|---|---|---|
| 0 | `id` | string |
| 1 | `zoneDescStorage` | ZoneDescStorageContainerBase |
| 2 | `objSettings` | ObjectiveSettingsContainer |
| 3 | `enableDevTools` | bool |
| 4 | `levelsForMods` | array |
| 5 | `ignoreCountryForMods` | bool |
| 6 | `customPrices` | dict |
| 7 | `contentLockedByMod` | dict |
| 8 | `startingLevel` | int |
| 9 | `startingMoney` | int |

**UserProfile** (14 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnLoaded` | array |
| 1 | `OnLoadingFailed` | array |
| 2 | `configsCount` | int |
| 3 | `configsLoaded` | int |
| 4 | `configsFailed` | int |
| 5 | `recentPlayers` | RecentPlayersStorage |
| 6 | `blockedPlayers` | BlockedPlayersStorage |
| 7 | `reportsStorage` | ReportsStorage |
| 8 | `loadSocialDataFuture` | Future |
| 9 | `userManager` | UserManager |
| 10 | `showGameCenterSyncMsg` | bool |
| 11 | `isFullyLoaded` | bool |
| 12 | `gamecenterClient` | GameCenterClient |
| 13 | `syncFuture` | Future |

**SessionMembers** (12 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnMembersChanged` | array |
| 1 | `OnMembersListUpdated` | array |
| 2 | `OnReplicatedMembersUpdated` | array |
| 3 | `OnMemberJoined` | array |
| 4 | `OnMemberLeft` | array |
| 5 | `session` | MatchmakingGameSession |
| 6 | `mmClient` | MatchmakingClient |
| 7 | `rawMembers` | array |
| 8 | `previousActualMembers` | array |
| 9 | `members` | array |
| 10 | `authorityMember` | GameSessionMember |
| 11 | `isProcessingMembersUpdate` | bool |

### Cargo and deliveries

**CargoStorage** (5 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnCargoAmountChanged` | array |
| 1 | `zoneName` | string |
| 2 | `transferZoneName` | string |
| 3 | `cargoPacks` | dict |
| 4 | `isWaiting` | bool |

**ZonePropertyCargoLoading** (10 fields)

| idx | field | type |
|---|---|---|
| 0 | `id` | ZoneGlobalIdentificator |
| 1 | `colorOverride` | Color |
| 2 | `isInteractive` | bool |
| 3 | `cargosSettings` | array |
| 4 | `platformId` | string |
| 5 | `modelBuildingSetting` | ZoneModelBuildingSettings |
| 6 | `transferZoneName` | string |
| 7 | `transferMapId` | string |
| 8 | `isHiddenArea` | bool |
| 9 | `cargoStorage` | CargoStorage |

**CargoLoadingSettings** (3 fields)

| idx | field | type |
|---|---|---|
| 0 | `name` | string |
| 1 | `count` | int |
| 2 | `patchedName` | string |

**CargoUnloadingZoneSettings** (8 fields)

| idx | field | type |
|---|---|---|
| 0 | `uiDesc` | string |
| 1 | `globalZoneId` | ZoneGlobalIdentificator |
| 2 | `manualSettings` | CargoManualUnloadingSettings |
| 3 | `truckUid` | string |
| 4 | `cargo` | CargoPack |
| 5 | `model` | ModelBuildingSettings |
| 6 | `additionalUnloadZones` | array |
| 7 | `zoneColorOverride` | Color |

**CargoProximityChecker** (3 fields)

| idx | field | type |
|---|---|---|
| 0 | `trackedTrucks` | array |
| 1 | `scheduler` | AsyncScheduler |
| 2 | `netEntityManager` | MrNetEntityManager |

**SpawnedCargoWrapper** (3 fields)

| idx | field | type |
|---|---|---|
| 0 | `id` | string |
| 1 | `cargo` | SpawnedCargoData |
| 2 | `levelName` | string |

**CargoPhantomUnit** (5 fields)

| idx | field | type |
|---|---|---|
| 0 | `id` | string |
| 1 | `type` | string |
| 2 | `color` | Color |
| 3 | `phantom` | SpawnedCargoData |
| 4 | `engine` | Game |

**CargoSlotPool** (12 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnNewAvailableObjectAdded` | array |
| 1 | `objectDesc` | ObjectDesc |
| 2 | `availableObjects` | array |
| 3 | `maxCapacity` | int |
| 4 | `takenObjects` | array |
| 5 | `isPoolReady` | bool |
| 6 | `cbTerminatePoolObject` | __class__void__object |
| 7 | `takenSequence` | PoolTakenSequence |
| 8 | `dbgObjectClassName` | string |
| 9 | `editorObjectDesc` | ObjectDesc |
| 10 | `initialCapacity` | int |
| 11 | `editorMaxCapacity` | int |

**CargoTypesDescsStorage** (4 fields)

| idx | field | type |
|---|---|---|
| 0 | `rootNodeName` | string |
| 1 | `classType` | string |
| 2 | `uiDescNodeName` | string |
| 3 | `uiDescs` | dict |

**TruckAddonCargoSettings** (1 fields)

| idx | field | type |
|---|---|---|
| 0 | `descs` | dict |

**TruckCargoDesc** (1 fields)

| idx | field | type |
|---|---|---|
| 0 | `availableCargos` | array |

**TruckAvailableCargoDesc** (2 fields)

| idx | field | type |
|---|---|---|
| 0 | `cargoType` | string |
| 1 | `requiredAddons` | array |

**MrNetEntityManager** (23 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnTruckNetEntityCreated` | array |
| 1 | `OnTruckNetEntityDestroyed` | array |
| 2 | `OnCargoUpdated` | array |
| 3 | `ownershipTable` | dict |
| 4 | `client` | MrNetDebugClient |
| 5 | `entityPools` | dict |
| 6 | `guidToNetNetruck` | dict |
| 7 | `editorIdToNetTruck` | dict |
| 8 | `loadedCargoIdToNetCargo` | dict |
| 9 | `spawnEnabled` | bool |
| 10 | `asyncLoadingTask` | AsyncSchedulerTask |
| 11 | `visitedLevels` | array |
| 12 | `isLoadingCurrentRegion` | bool |
| 13 | `isMaster` | bool |
| 14 | `ownershipSyncObject` | TruckOwnershipSyncObject |
| 15 | `cbSuccess` | __class__void_ |
| 16 | `zoneDescStorage` | ZoneDescStorageContainerBase |
| 17 | `currentRegion` | string |
| 18 | `preloadedTrucks` | array |
| 19 | `preloadedTrucksHandles` | array |
| 20 | `dbgShowTrackedTrucksTask` | AsyncSchedulerTask |
| 21 | `allInitialEntitiesLoaded` | bool |
| 22 | `allDescsObtained` | bool |

### Truck and addons

**TruckState** (61 fields)

| idx | field | type |
|---|---|---|
| 0 | `isSubmerged` | bool |
| 1 | `prevGear` | int |
| 2 | `prevPedalBrake` | float |
| 3 | `prevPedalAccelerate` | float |
| 4 | `chassisPrevLinVel` | Vector3d |
| 5 | `chassisPrevAngVel` | Vector3d |
| 6 | `prevSteeringAngle` | float |
| 7 | `wasHandbrake` | bool |
| 8 | `wasDifferentialLocked` | bool |
| 9 | `wasAllWheelDrive` | bool |
| 10 | `wasHeadLight` | bool |
| 11 | `intakeSubmergedTime` | array |
| 12 | `wheelsSteamFactors` | array |
| 13 | `wheelsHeatFactors` | array |
| 14 | `wheelsSteaming` | array |
| 15 | `suspStressFactors` | array |
| 16 | `engineTension` | float |
| 17 | `exhaustStartFactor` | float |
| 18 | `exhaustCoolFactor` | float |
| 19 | `elapsedStartTime` | float |
| 20 | `exhaustLargeSmokeCooldown` | float |
| 21 | `engineTensionFadeInTime` | float |
| 22 | `accelRevving` | float |
| 23 | `isSteaming` | bool |
| 24 | `steamFactor` | float |
| 25 | `exhaustSmokeFogTimer` | float |
| 26 | `exhaustSmokeFogTensionSumm` | float |
| 27 | `isBreakPulled` | bool |
| 28 | `breaksAirTime` | float |
| 29 | `turbo` | float |
| 30 | `trans` | float |
| 31 | `transReverse` | float |
| 32 | `heavy` | float |
| 33 | `isCockpitView` | bool |
| 34 | `timeSpentOnGear` | float |
| 35 | `idleVolume` | float |
| 36 | `lowVolume` | float |
| 37 | `lowPitch` | float |
| 38 | `highVolume` | float |
| 39 | `highPitch` | float |
| 40 | `isBrakesSqueal` | bool |
| 41 | `wasEngineIgnited` | bool |
| 42 | `wasReverse` | bool |
| 43 | `wasEngineAccel` | bool |
| 44 | `isGasolineLeaking` | bool |
| 45 | `isSpinningSoundPlaying` | bool |
| 46 | `isWheelMudSoundPlaying` | bool |
| 47 | `isWheelExtrudeSoundPlaying` | bool |
| 48 | `isWheelWaterSoundPlaying` | bool |
| 49 | `isWheelChainsSoundPlaying` | bool |
| 50 | `isWheelSteerSoundPlaying` | bool |
| 51 | `isExaustGurgleSoundPlaying` | bool |
| 52 | `isWaterDroppingSoundPlaying` | bool |
| 53 | `isSpecialMoveSoundPlaying` | bool |
| 54 | `isEngineIgnited` | bool |
| 55 | `engineStartDelay` | float |
| 56 | `exhaustStartTime` | float |
| 57 | `airHissInterval` | float |
| 58 | `disableReversePitch` | bool |
| 59 | `engineHeavyVolume` | float |
| 60 | `engineWantEnable` | int |

**TruckInputState** (7 fields)

| idx | field | type |
|---|---|---|
| 0 | `commonIsAwake` | bool |
| 1 | `functionsIsAwake` | bool |
| 2 | `pcInputScreen` | bool |
| 3 | `handBrake` | bool |
| 4 | `inputAllowed` | bool |
| 5 | `isCraneMode` | bool |
| 6 | `isAdvancedMode` | bool |

**TruckInfoPanelViewData** (25 fields)

| idx | field | type |
|---|---|---|
| 0 | `truckName` | string |
| 1 | `truckUiName` | string |
| 2 | `truckUiDesc` | string |
| 3 | `subHeader` | string |
| 4 | `suspensionTypeUiName` | string |
| 5 | `tireTypeUiName` | string |
| 6 | `diametr` | float |
| 7 | `awdState` | TruckInfoPanelState |
| 8 | `diffLockState` | TruckInfoPanelState |
| 9 | `isSeismicCompatible` | bool |
| 10 | `isMetallodetectorCompatible` | bool |
| 11 | `isTowingPlatformCompatible` | bool |
| 12 | `isShortLogCompatible` | bool |
| 13 | `isMediumLogCompatible` | bool |
| 14 | `isLongLogCompatible` | bool |
| 15 | `torque` | TruckInfoPanelValueViewData |
| 16 | `mass` | TruckInfoPanelValueViewData |
| 17 | `integrity` | TruckInfoPanelValueViewData |
| 18 | `engineDamageCapacity` | TruckInfoPanelValueViewData |
| 19 | `gearboxDamageCapacity` | TruckInfoPanelValueViewData |
| 20 | `suspensionDamageCapacity` | TruckInfoPanelValueViewData |
| 21 | `wheelDamageCapacity` | TruckInfoPanelValueViewData |
| 22 | `fuelConsumption` | TruckInfoPanelValueViewData |
| 23 | `fuelCapacity` | float |
| 24 | `type` | TruckType |

**TruckAndTrailersInfoManager** (7 fields)

| idx | field | type |
|---|---|---|
| 0 | `truckInfoDict` | dict |
| 1 | `truckAddonInfoDict` | dict |
| 2 | `trailerInfoDict` | dict |
| 3 | `trailerNames` | dict |
| 4 | `truckAndTrailerNames` | dict |
| 5 | `truckAddonMngr` | TruckAddonsManager |
| 6 | `truckNamesByType` | dict |

**TruckChanger** (14 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnActivate` | array |
| 1 | `OnDeactivate` | array |
| 2 | `truckSelectSound` | string |
| 3 | `truckChangeSound` | string |
| 4 | `changeTruckRange` | int |
| 5 | `inputScreen` | SslUiInputScreenMr |
| 6 | `session` | GameSession |
| 7 | `addonManager` | TruckAddonsManager |
| 8 | `markers` | array |
| 9 | `btns` | array |
| 10 | `isActive` | bool |
| 11 | `uiSounds` | UiSounds |
| 12 | `nearbyUnlockedTrucks` | array |
| 13 | `scheduler` | AsyncMultithreadScheduler |

**TrailerStatController** (8 fields)

| idx | field | type |
|---|---|---|
| 0 | `currentTruckDistanceUtil` | CurrentTruckDistanceUtil |
| 1 | `globalEventManager` | GameGlobalEventManager |
| 2 | `timeManager` | TimeManager |
| 3 | `truckManager` | TrucksManager |
| 4 | `currentTrailerName` | string |
| 5 | `startTrailerTime` | float |
| 6 | `distance` | float |
| 7 | `startDistance` | float |

**TruckDamageHandler** (16 fields)

| idx | field | type |
|---|---|---|
| 0 | `tireFrictionDamageTask` | AsyncSchedulerTask |
| 1 | `truck` | Truck |
| 2 | `gameSession` | GameSession |
| 3 | `ingameMarkersController` | IngameMarkersController |
| 4 | `scheduler` | AsyncMultithreadScheduler |
| 5 | `damageVisualData` | array |
| 6 | `dbgDrawScheduler` | AsyncScheduler |
| 7 | `dbgDrawImpactDuration` | int |
| 8 | `dbgDrawImpactRadius` | float |
| 9 | `dbgMaxStoredImpactsCount` | int |
| 10 | `dbgMaxStoredDamagesCount` | int |
| 11 | `dbgStoredImpacts` | array |
| 12 | `dbgStoredDamages` | array |
| 13 | `damageMarkersPool` | DamageMarkersPool |
| 14 | `damageMarkers` | dict |
| 15 | `markersOffsets` | dict |

**DamageController** (6 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnRepairDone` | array |
| 1 | `repairedTruck` | Truck |
| 2 | `targetRepair` | TruckRepairParts |
| 3 | `rapairTotalValue` | int |
| 4 | `gameSession` | GameSession |
| 5 | `truckIdsForCheck` | array |

**FuelController** (7 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnRefuelDone` | array |
| 1 | `targetAddon` | RefueledAddon |
| 2 | `sourceAddon` | RefueledAddon |
| 3 | `amount` | float |
| 4 | `price` | int |
| 5 | `gameSession` | GameSession |
| 6 | `truckIdsForCheck` | array |

**WinchController** (24 fields)

| idx | field | type |
|---|---|---|
| 0 | `changeWinchPointSoundName` | string |
| 1 | `OnWinchStatusChanged` | array |
| 2 | `OnPullWinchStatusChanged` | array |
| 3 | `OnEnteredWinchMode` | array |
| 4 | `OnLeftWinchMode` | array |
| 5 | `OnCraneWinchModeChanged` | array |
| 6 | `OnStartPullWinch` | array |
| 7 | `OnStartPushWinch` | array |
| 8 | `OnStartRotateWinch` | array |
| 9 | `OnStopPullWinch` | array |
| 10 | `OnStopPushWinch` | array |
| 11 | `OnStopRotateWinch` | array |
| 12 | `isWinchPulling` | bool |
| 13 | `isWinchPushing` | bool |
| 14 | `isWinchRotating` | bool |
| 15 | `currTruck` | Truck |
| 16 | `winchTruck` | Truck |
| 17 | `currTrailer` | Truck |
| 18 | `isWinchSyncing` | bool |
| 19 | `truckWinchPointsSelector` | TruckWinchPointsSelector |
| 20 | `mouseTruckWinchPointsSelector` | MouseTruckWinchPointsSelector |
| 21 | `effectsController` | TruckEffectsController |
| 22 | `uiSounds` | UiSounds |
| 23 | `globalEventManager` | GameGlobalEventManager |

### HUD and markers

**HudStateManagerMr** (5 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnStateChanged` | array |
| 1 | `states` | array |
| 2 | `currentState` | HudStateBase |
| 3 | `scheduler` | AsyncScheduler |
| 4 | `statesStack` | array |

**HudStateIngame** (6 fields)

| idx | field | type |
|---|---|---|
| 0 | `screenDesc` | UiContainerDesc |
| 1 | `uid` | string |
| 2 | `attach` | UiDisplayObject |
| 3 | `screen` | UiContainer |
| 4 | `hudControllersManager` | HudControllersManagerMr |
| 5 | `isEnabled` | bool |

**HudControllersManagerMr** (6 fields)

| idx | field | type |
|---|---|---|
| 0 | `layerType` | UiLayerType |
| 1 | `uiLayout` | UiContainer |
| 2 | `controllersDescs` | dict |
| 3 | `attachPointsDict` | dict |
| 4 | `usedAttachPointsDict` | dict |
| 5 | `controllers` | dict |

**HudCargoSlotsUiController** (11 fields)

| idx | field | type |
|---|---|---|
| 0 | `isEnabled` | bool |
| 1 | `isHideMode` | bool |
| 2 | `attachPoint` | UiDisplayObject |
| 3 | `truckInputController` | TruckInputController |
| 4 | `view` | HudCargoSlotsUiView |
| 5 | `currentTruck` | Truck |
| 6 | `navigationPanel` | HudNavigationPanelController |
| 7 | `cargoTypesDescStorage` | CargoTypesDescsStorage |
| 8 | `truckAddonsManager` | TruckAddonsManager |
| 9 | `scheduler` | AsyncSystemScheduler |
| 10 | `changed` | bool |

**IngameMarkersProvider** (22 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnUpdate` | array |
| 1 | `OnUpdateEachFrameMarkers` | array |
| 2 | `manualLoagingIcon` | string |
| 3 | `energyIcon` | string |
| 4 | `livingAreaIcon` | string |
| 5 | `blockedGatewayIcon` | string |
| 6 | `session` | GameSession |
| 7 | `levelData` | LevelData |
| 8 | `minimapInfo` | MinimapInfoProvider |
| 9 | `trucksMng` | TrucksManager |
| 10 | `objStorage` | ObjectiveStatusStorage |
| 11 | `zoneStorage` | ZoneDescStorageContainerBase |
| 12 | `currTruck` | Truck |
| 13 | `currTruckWaterAddons` | array |
| 14 | `currTrailer` | Truck |
| 15 | `scheduler` | AsyncMultithreadScheduler |
| 16 | `cargoUtils` | TruckCargoUtils |
| 17 | `wpNotifier` | MinimapWaypointsNotifier |
| 18 | `markers` | dict |
| 19 | `currStageIdx` | int |
| 20 | `currObjId` | string |
| 21 | `currStageState` | ObjectiveStageState |

### Zones and map

**ZoneManager** (5 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnAdd` | array |
| 1 | `zones` | array |
| 2 | `zonesByLocalId` | dict |
| 3 | `zonesByGlobalId` | dict |
| 4 | `dbgRenderer` | DbgRenderer |

**ZoneDescStorageContainerBase** (15 fields)

| idx | field | type |
|---|---|---|
| 0 | `OnDiscoverUpgradeGiverZone` | array |
| 1 | `data` | dict |
| 2 | `regions` | array |
| 3 | `countries` | dict |
| 4 | `startingLevel` | string |
| 5 | `isVanilla` | bool |
| 6 | `colorEmpty` | Color |
| 7 | `globalEventManager` | GameGlobalEventManager |
| 8 | `regionDLCListener` | RegionDLCListener |
| 9 | `gateways` | dict |
| 10 | `groupZones` | dict |
| 11 | `allBasicLevels` | dict |
| 12 | `upgradableGarageStates` | dict |
| 13 | `levelZones` | dict |
| 14 | `cachedMapRegions` | dict |

**ZonePropertyTrailerAttach** (2 fields)

| idx | field | type |
|---|---|---|
| 0 | `id` | ZoneGlobalIdentificator |
| 1 | `colorOverride` | Color |

**ZonePropertyFuelStation** (3 fields)

| idx | field | type |
|---|---|---|
| 0 | `id` | ZoneGlobalIdentificator |
| 1 | `colorOverride` | Color |
| 2 | `pricePerLiter` | int |

**ZonePropertyWatchpoint** (13 fields)

| idx | field | type |
|---|---|---|
| 0 | `id` | ZoneGlobalIdentificator |
| 1 | `colorOverride` | Color |
| 2 | `range` | int |
| 3 | `position` | Vector2d |
| 4 | `isActivated` | bool |
| 5 | `cameraPosStart` | Vector3d |
| 6 | `cameraDirStart` | Vector3d |
| 7 | `cameraPosEnd` | Vector3d |
| 8 | `cameraDirEnd` | Vector3d |
| 9 | `animationTime` | int |
| 10 | `startDelayTime` | int |
| 11 | `finishDelayTime` | int |
| 12 | `isActive` | bool |

**ZonePropertyGateway** (13 fields)

| idx | field | type |
|---|---|---|
| 0 | `id` | ZoneGlobalIdentificator |
| 1 | `colorOverride` | Color |
| 2 | `cameraPos` | Vector3d |
| 3 | `cameraDir` | Vector3d |
| 4 | `animationTime` | int |
| 5 | `startDelayTime` | int |
| 6 | `finishDelayTime` | int |
| 7 | `levelZoneLink` | string |
| 8 | `isActive` | bool |
| 9 | `objectiveId` | string |
| 10 | `extraZoneToPlaceTrucks` | string |
| 11 | `extraZoneToPlaceWinch` | string |
| 12 | `price` | int |

### 12.4 Native classes and their field offset

Native classes (`nativeSizeFn != 0`) are a separate population: their class info uses flags
**`0x1006`** at `+0x10` (script classes use `0x0006`) and a non-null `+0x08`, so a scan for the
script signature misses them. Scan for `0x1006` as well. They still have a member table, so
field names and types are readable; only the instance field offset differs.

**`TruckAddonsManager`** (live class info `0x26e62dd0`, 210 members, 40 instance fields):

- Instance SSL fields start at **`+0x40`**, not `+0x30` (the native payload adds a 0x10 prefix).
- Verified by `[37] worldId` reading `"vanilla"` at `0x40 + 37*8`.
- Live catalogs: `[11] truckAddonsByCategories` (120), `[12] truckAddonsOriginals` (11),
  `[14] addonsGameData` (**14,425 `XmlNode`**), `[15] trucksGameData` (120 `XmlNode`),
  `[16] uiDescs` (751 `TruckUiDesc`), `[21] trailersCache` (394), `[22] cargoesCache`
  (113 `Cargo`), `[33] cargosByType` (27), `[38] modPrices` (166).
- `XmlNode` and `Cargo` are native classes. Addon XML holds the cargo/slot configuration;
  parsing it is the path to real bed capacity.

**How to find a native class's field offset:** read the object and scan for `numFields`
consecutive 8-byte values whose tag byte is in `{0x00,0x01,0x02,0x03,0x10,0x20}` (pointers
in user range). Pick the candidate where a known string/int field matches its declared name
(e.g. `worldId`). Do not assume `0x30` for native classes.

### 12.5 Live-verified values (single-player, `level_us_01_02`)

| Object | Observed |
|---|---|
| `PlayerInfoPanelViewData` | 4 instances; `[1] rank = 24`; `[2] money` = 416620 / 224620 / 224620 / 274620 (per save/UI context); `[3] isNewProfile = false` |
| `CargoStorage` | zone names are `"<levelId> \|\| <ZONE_ID>"`, e.g. `level_us_01_01 \|\| US_01_01_LUMBER_MILL`, `level_us_01_01 \|\| US_01_01_TOWN_STORAGE`, `level_us_01_01 \|\| US_01_01_FARM`, `level_us_01_02 \|\| US_01_02_DRILLING`. The first instance is a template with an empty zone. `cargoPacks` is a dict; it is empty for unlimited zones (drilling = 0 entries), so warehouses are the ones with limited stock. |
| `WinchController` | one instance; `[12..14]` pulling/pushing/rotating and `[18] syncing` are false when idle; `[15] currTruck` and `[17] currTrailer` are `Truck` (58 fields) |
| `TruckInputController` | `[10]` in `TrucksManager`; `[56] currTruck`, `[64] truckAddonManager`, `[66] winchController`, `[71] cachedTruckInputState` (null outside a truck) |
| `TruckInputState` | not a standalone object; reach it via `TruckInputController[71]`; `[5] isCraneMode`, `[3] handBrake` |

`PlayerInfoPanelViewData` has several instances because the HUD keeps per-context snapshots;
use the one referenced by the active HUD controller rather than the first match.

---

## 13. HUD v3 Patch-Resilient Resolvers & Newly Wired Readers (`src/game/`)

### 13.1 Dynamic SSL Field-Name Resolution (`src/game/ssl_schema.h/.cpp`)
- **Status:** *schema-verified / unit-tested (offline synthetic buffers); live-audit via `F6` probe*.
- Parses `sslCLASS_INFO` (`+0x58` `members`, `+0x60` `memberCount`, `+0x88` `fieldTable`, `+0x90` `numFields`) against `g_sslStringPool` once per class pointer and caches `fieldName -> fieldIndex` in `SslFieldCache`.
- Every SSL read in `src/game.cpp` queries `SslFieldCache` by canonical field name (`SslFields::*`) and falls back to the live-verified Steam build `26218478` index if a descriptor is unreadable.
- `F6` writes `--- Dynamic Field-Name Resolution Audit ---` to `VXNQRQoL-probe.txt` showing `live` vs `fallback` hits and any `SHIFTED` index deltas after a game patch.

### 13.2 PE64 / MSVC x64 RTTI Patch Fallback (`src/game/sig_scan.h/.cpp`)
- **Status:** *unit-tested on synthetic PE64 images; dormant on build `26218478` (hash match uses exact verified RVAs)*.
- Activates only when `SnowRunner.exe` SHA-256 differs from `D46623B23808D19A40F7EBEEC15332D11F97317637EC4D4E072A501BC78A77C8`.
- Walks PE64 `.rdata`/`.data` sections for MSVC x64 RTTI `TypeDescriptor` -> `CompleteObjectLocator` (`signature==1`, `pSelf` check) -> `vtable[-1]` for `combine::TRUCK_CONTROL`, `combine::GAME_LOGIC`, `combine::MINIMAP_NAVIGATION`, `combine::TRUCK_CARGOES`, `combine::TRUCK_ADDON_MODEL`, and `hkpRigidBody`, then validates `.data` singleton slots and `g_sslStringPool` (`"array\0dict\0"` + `"SaveSystem"` + `"TrackedObjectivesController"`).
- Strict gating: `gs.patchFallbackActive` is set only when `(HasTruckControl() || HasGameLogic()) && HasSslStringPool()` validates; otherwise degrades cleanly to disk `CompleteSave*.cfg`.

### 13.3 Newly Wired UI & Driving State Readers (`ReadGameUiState` / `ReadTruckLiveState`)
| Target | Path | Fields Read | Verification Status |
|---|---|---|---|
| Map screen open | `combine::MINIMAP_NAVIGATION` (`base + 0x2A93BB0`) | Non-null instance pointer -> `gs.inMapScreen` | *live-verified* (§1.3) |
| Active HUD state | `GameSession[48] hudMngr -> [2] currentState` | Class name (`HudStateIngame`, `ConnectFsmStatePhotoMode`, etc.), `HudStateIngame[5] isEnabled` -> `gs.hudVisibleInGame`, `gs.inMenuOrGarage`, `gs.inPhotoMode` | *schema-verified / probe-ready* (`F6` dumps `UI & Driving State Diagnostics`) |
| Crane & Handbrake input | `GameSession[19] trucksManager -> [10] truckInputController -> [71] cachedTruckInputState` | `[3] handBrake`, `[5] isCraneMode` | *live-verified* (§12.5) |
| Truck driving telemetry | `TruckState` (via `TruckEffectsController -> TruckEffectsHandler`) | `[0] isSubmerged`, `[7] wasHandbrake`, `[8] wasDifferentialLocked`, `[9] wasAllWheelDrive`, `[23] isSteaming`, `[54] isEngineIgnited` | *schema-verified / probe-ready* |
| Rig integrity | `HudControllersManagerMr["TruckStats"] -> TruckInfoPanelViewData` | `[17] integrity` -> `TruckInfoPanelValueViewData[0..2]` (`value/min/max`) -> `gs.truckIntegrity` | *schema-verified / probe-ready* |
| Addon/Cargo catalog probe | `LevelStatesController[11] truckAddonManager` (`+0x40` native fields) | `F6` diagnostic inspection of `[14] addonsGameData`, `[21] trailersCache`, `[22] cargoesCache` for §9.1/§9.3 | *probe-only (read-only diagnostics)* |

Fail-safe guarantee: whenever `ReadGameUiState` cannot validate the HUD state chain, `gs.uiStateKnown` stays `false` and `ShouldAutoHideHud()` returns `false` so the overlay never silently disappears.
