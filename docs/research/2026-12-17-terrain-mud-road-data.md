# Ground-truth mud & road data: where SnowRunner actually stores it

Date: 2026-12-17. Build: Steam `26218478` (`SnowRunner.exe` SHA-256
`D46623B23808D19A40F7EBEEC15332D11F97317637EC4D4E072A501BC78A77C8`, `.text` encrypted).
Question answered: what file/raster does the game use for *mud depth*, *wetness*, *snow depth*,
and *road type*, and what must be extracted to replace the current image-based guess.
Decision fed: replace `tools/build_roads.py`'s luminance heuristic (`paved`/`dirt`/`water_vis`,
lines 315-328) and `copilot_advisors.cpp` `AnalyzeRouteHazards` (lines 655-850) with real
terrain layers + overlay splines.

Status legend: **Fact** = observed on this machine's install or quoted from a primary doc;
**Inference** = conclusion; **Open** = not yet decoded.

## Answer in three lines

1. **Mud depth, wetness, snow depth, water height are real 8/16-bit rasters inside
   `preload/paks/client/level_<id>.pak`** under `[textures]\pct\level_<id>_*_map.pct`
   (`extrude_map`, `snow_map`, `height_map`, `water_height_map`). They are *not* derived from the
   map screenshot. The game's editor paints them with brushes and the pak ships them as `R8` /
   `R16` / `BC7` / `R32F` `.pct` textures at 0.5 m/texel, 2689x2209 for a 1344x1104 m map.
2. **Road type is a separate object system: "Overlay" splines**, stored in the level's
   `[scene]\data.stg` and defined by 92 XML classes in `initial.pak` under
   `[media]\classes\overlays\` (`IsAsphalt="true"` → asphalt; dirt/gravel classes; `IsExtrudable`,
   `Layer` priority, `DefaultWidth`). The per-map list of overlay classes used is inside
   `data.stg` (e.g. `level_us_02_04_new` uses 3: `us_asphalt_road_snowy`, `dirt_road_snowy`,
   `asphalt_road_snowy_small`). The spline point records themselves were **not yet fully
   decoded** — see §5.
3. **Snow depth**, **water height** are `snow_map.pct` (R8) and `water_height_map.pct` (R32F,
   NaN/`-3.4e38` = no water). Water depth = `water_height - height_map` (0.5 m texels).

## 1. What is in a level `.pak` (Fact, verified by listing the archive)

`~/.steam/steam/steamapps/common/SnowRunner/preload/paks/client/level_us_02_04_new.pak`
is a plain ZIP (entry names use backslashes):

| Entry | Size | Meaning |
|---|---|---|
| `[textures]\pct\level_<id>_height_map.pct` (+`_header`) | 11,880,090 | `R16_UNORM` (pct format `0x37`), 2689x2209, 0.5 m/texel, `mapHeight` scaled |
| `[textures]\pct\level_<id>_extrude_map.pct` (+`_header`) | 5,940,089 | `R8_UNORM` (fmt `0x03`), 2689x2209 — **mud depth ("extrudes")** |
| `[textures]\pct\level_<id>_snow_map.pct` (+`_header`) | 5,940,089 | `R8_UNORM`, 2689x2209 — **snow depth / bog** |
| `[textures]\pct\level_<id>_water_height_map.pct` (+`_header`) | 166,588 | `R32_FLOAT` (fmt `0x2a`), 225x185 — **water surface height**, `-3.4e38` = none |
| `[textures]\pct\level_<id>_blend_map__cmp.pct` | 5,954,792 | `BC7` (fmt `0x34`), 2692x2212 — terrain material blend |
| `[textures]\pct\level_<id>_tint_map__cmp.pct` | 5,954,792 | `BC7`, 2692x2212 — terrain tint |
| `[textures]\pct\level_<id>_fog_height.pct` | 127,027 | `R8`, 393x323 — fog height |
| `[scene]\data.stg` | 60,236,996 | scene: materials, objects, overlay classes, block records |
| `[scene]\data_for_ssl.bin` | 1,516,817 | zone/marker metadata for SSL |
| `level_<id>_brands.desc_block`, `pak.load_list` | | class catalogs |

`level_ru_02_01_crop.pak` and all other `level_*.pak` carry the same `*_map.pct` set except some
maps have no `snow_map` (e.g. `level_ru_02_01_crop.pak`, `level_ru_02_02.pak`).

## 2. `.pct` container (Fact, verified against the install; same algorithm as
   `skibidius/SnowrunnerMapConverter` MIT `parse_pct`)

```text
+0x00 u32  0x000AF0F0 (header magic)
+0x06 char[4] "TCIP"
+0x10 u32 width, u32 height, u32 depth, u32 faces
+0x26 u32 format_id   (0x03=R8, 0x37=R16, 0x2a=R32F, 0x34=BC7, 0x0f=BC3/DXT5, ...)
+0x30 u32 mip_count
+0x36 u64 table_end (offset)
   at table_end: u16 marker 0x0104 -> u64 terminal = table_end+2 payload starts terminal+6
                 0x00FF -> payload starts table_end+6
payload ends at len-6 (engine trailer: 01 00 + u32 file size)
```

The `_header` file is 82 bytes; dims at `+0x10` (`<II`), format at `+0x26` (`<I`).

### Raster statistics observed on `level_us_02_04_new` (Fact)

- `extrude_map`: unique values `{0: 38.3%, 128: 4.4%, 255: 57.3%}` — quantized to 3 levels by the
  editor's terrain compiler. **It is the mud "extrudes" depth layer**: on a summer map
  (`level_us_01_02`, Black River) the 255/128 mask shows exactly the known mud fields (the farm
  swamp, the central diagonal mud band, the quarry rings on `level_ru_13_01`); 0 = no
  extrudable mud. On a winter map (`level_us_02_04_new`) the same layer is the
  *deformable-ground* mask: 255 = soft snow-covered ground, 0 = hard/non-extrudable surfaces,
  **which is exactly the asphalt/rock/water (the paved roads appear as thin black lines
  through the white)** — so on winter maps 0 ⇒ hard surface (paved), 255 ⇒ soft. `snow_map`
  is the snow **depth** on winter maps.
- `snow_map`: min 0, max 248, median 14, mean 29.9 — snow depth.
- `height_map`: u16 0..65534, scale = `mapHeight` (150 m on this map) / 65535.
- `water_height_map`: 225x185 floats; `-3.4028e38` (`NODATA`) where there is no water.
- `blend_map__cmp` and `tint_map__cmp` are BC7 (decode with any BC7 decoder; PIL/ImageMagick
  here cannot read BC7 DDS, so a decoder like `texture2ddecoder` / D3D11 is needed).

### Coordinate mapping (Fact — same as `tools/build_data.py` docstring)

`i = x + mapX/2`, `a = z + mapZ/2`, `pixel = (i/mapX * width, a/mapZ * height)`. Verified: zone
world positions land on plausible `extrude_map` texels (`US_02_04_BOAT_STATION (120,-265)` ->
ext 255; gateway at the shoreline -> ext 0). Texel size = 0.5 m (2689 texels / 1344 m).

### 2.1 Verified on the extraction script (2026-12-17)

`tools/extract_terrain_truth.py` run against the install decoded every layer successfully:

| level | layers present | overlay brands found |
|---|---|---|
| `level_us_02_04_new` | extrude, snow, height, water | `asphalt_border`, `asphalt_road_snowy_small`, `dirt_road_snowy`, `us_asphalt_road_snowy` |
| `level_us_04_02` | extrude, snow, height, water | `asphalt_border`, `asphalt_road_snowy_small`, `dirt_road_can`, `dirt_road_snowy`, `grass_road_can`, `iron_road`, `iron_road_single`, `us_asphalt_road_double`, `us_asphalt_road_snowy` |
| `level_ru_02_02` | extrude, height, water (no snow) | `asphalt_border`, `asphalt_road_old`, `dirt_path_01`, `dirt_road_pbr`, `dirt_road_rus_pbr`, `grass_road_rus`, `iron_road`, `iron_road_single`, `log_road` |
| `level_trial_01_01` | extrude, height, water | (none) |

`extrude_map` viewed for us_04_02 (`/tmp/terrain_truth/level_us_04_02/extrude_map.png`): roads are
cut as dark lines through the white ground, lakes/water are black, and deep-mud basins are
solid black patches — this is the real mud layer, not derived from `map.png`.

## 3. Terrain material layers (ground truth for "is this asphalt, dirt, mud, snow")

`initial.pak` -> `[media]\classes\terrain_layers\*.xml` (68 classes). Attributes that matter
(Fact, read from the XMLs):

| Attribute | Meaning (Editor guide §7.1, §8.1) |
|---|---|
| `IsAsphalt="true"` | friction equals paved road |
| `IsExtrudable="false"` | no ruts/clods → hard surface |
| `MinViscosity` | soil viscosity ("coefficient of soil viscosity") |
| `AllowHiddenExtrudes` | max depth of extruded ruts |
| `IsWetnessAsIce`, `IsSnowParticles`, `Sound`, `SkidSound` | surface response |

Observed: every `asphalt_*`, `us_asphalt_*`, `us_concrete*`, `pavers_*` layer has
`IsAsphalt="true" IsExtrudable="false"`; `gravel_*`, `ground_*` have `MinViscosity` 2–10
(`ground_spring_01` 10, mud 4); `mud`, `mud_flat`, `sand_pbr_*` `MinViscosity` 4;
`ice_02` `IsExtrudable="true"` (breakable ice). These XMLs give the physical meaning of the
per-map PBR material list in `data.stg` §4.

## 4. What is inside `[scene]\data.stg` (Fact + partial open)

Header = `u32 0x013415BE` (observed `20190654`; constant across all maps, `20190655` on the
main-menu map) followed by 3 section offsets `u32[3]` (not sorted; on us_02_04:
`(5437354, 7237088, 60236996)`, i.e. A `<` B `<` C):

- **A: `[16, off0)` — object/class catalog.** Starts `01 00 00 01 ... 0008 default 0008 default
  0008 default`, then u32 count-prefixed lists of strings: `actors/...` with float params
  (inline u16-length strings, e.g. `16 00 "us_asphalt_road_snowy" 10 00 "dirt_road_snowy"
  19 00 "asphalt_road_snowy_small"` at offset 17470). **This is the per-map overlay class
  list** — count 3 for us_02_04, count 5 for us_01_01/us_04_02, 7 for ru_02_02 (verified by
  regex over `[0, off0)` for `(us_|ru_|dirt_|gravel_|asphalt_|snow_)…(road|asphalt|path|trail)`).
  The tail of section A is a dense stream of **32-byte object placement records**:
  `<f32 x, y, z, a, 2.0, u32?, u32 flags>` in long runs (4096-record blocks, ~167k records on
  us_02_04, e.g. `522.1, 27.1, 209.65, 0.5, 2.0, 25.0, 0`), with 1.0f/2.0f sentinels between.
  Trees, props, plants and (Inference) overlay control points are interleaved here.
- **B: `[off0, off1)` — PBR materials + "extruded" per-texel tables.** Starts
  `u32 count(14)` then repeated `{float, float, u32 flags, ...}` blocks; material names
  `ground_snowy`, `stone_snowy`, `snow_layer`, `ice_01`, `gravel_pbr_test`, `us_snow_asphalt`,
  `gravel_road`, `snow_layer`, `ground_snowy`, ... with per-layer floats. Then a dense 1.7 MB
  varint/delta-coded block (not yet decoded; includes `leaves_winter`, `grass_autumn_b`, … —
  vegetation/distribution density).
- **C: `[off1, end)` — block records** `u32 len` + payload of `len` bytes:
  - payload `u32 tag` ∈ `{0x108000, 0x108001}` = **baked map tiles**: `tag`, 4 bytes,
    then one or more `DDS ` 64x64 BC3 (DXT5) records (`DDS ` at payload+5, header `124, 0x1007,
    64, 64`). 502 + 142 = 644 tile records, 2289 DDS total. `0x108001` records are multi-tile
    (90 KB); `0x108000` single (20.7 KB). This is the source of `map.png`.
  - payload `u32 tag` = `N * 256` (0, 256, 512, … 3328): per 24 m terrain block. Full header
    field layout is **Open** (n>=1 coordinate words + two `24.0f` sizes were observed but the
    coordinate encoding is not yet pinned; not needed for layer extraction).

Evidence: the above offsets/fields were printed from the real archive on 2026-12-17; see the
`tools/extract_terrain_truth.py` script in this repo, which re-derives them.

## 5. Road overlays: class definitions found, spline instance record still Open

- **Class side (ground truth) — done.** `initial.pak` has 92 XML files in
  `[media]\classes\overlays\` (plus DLC ones under `[media]\_dlc\*\classes\overlays\`) with:
  `IsAsphalt="true"` (37 brands incl. `us_asphalt_road_*`, `asphalt_road_*`,
  `snow_road_large`, `rus_asphalt_road_snowy`), `IsExtrudable`, `GenerateDust`, `WheelTracks`,
  `DefaultWidth` (5–9 m), `FlattenPart`, `Layer` (priority 2 or 4), `SnowmapMask`,
  `HeightmapOffset`. Geometric overlays have `<Prebuild OverlayType="Geometric|GeometricConform|
  GeometricWire">` (wires, pipes, borders — not roads). The brand names appear in `data.stg`
  section A for every map (verified across 5 maps). So **road type per brand is known**.
- **Instance side (Open).** The per-map overlay spline control points (x, z, width per point)
  are stored in `data.stg`; a known fact is that overlays are curves with `DefaultWidth`
  and `x/y/z/width` per point (Editor guide §5.8). No public parser exists. Candidates tested
  and ruled out on us_02_04:
  - overlay names do not appear in `data_for_ssl.bin` or the pct rasters;
  - the 32-byte placement records are trees/models/plants (no width field);
  - `[u32 n][n*(x,z)]` float runs in section A are only 2 small lists (not the road net).
  Next step (§7): load the editor's own **unpacked map** (`Media\prebuild\level_<id>\*.xml`,
  human-readable control points) for one map to obtain exact curve coordinates, then find the
  same sequence as delta/quantized floats in `data.stg` and lock the record format. Until then,
  road type can still be recovered from `extrude_map` = 255 vs 128/0 and from the overlay
  brand mask in section A; the spline geometry remains image-derived.

## 6. What the current mod does instead (Fact)

- `tools/build_roads.py:315-328`: classifies roads by luminance/colour of `map.png` (map
  screenshot) — `paved`, `dirt`, `water_vis` by thresholds; cost 1.0/1.35/10.5.
- `src/copilot_advisors.cpp:655-850` `AnalyzeRouteHazards`: hazard = any `.rnav` cell with
  cost > 3.2 ("off-road / mud"), DeepMud if `baseCost` 3.2–18, DeepWater if cost 0 and next to
  water; the `.rnav` cost itself is the luminance guess. So the "big mud pile" notification is
  a dark-pixel artifact — confirmed by reading the code.
- What ground truth we can already use without new decoding:
  `extrude_map` (mud/extrude depth; hard-surface mask on winter maps) texel → world via §2;
  `snow_map` for HeavySnow; `height_map` + `water_height_map` for water depth
  (`water_height - height`, negative = dry); `tint_map/blend_map` (BC7) for PBR material masks.
  `blend_map__cmp` alpha channel on `level_us_02_04_new` is a crisp road-overlay mask for the
  overlay layer in use (aligned to the map image roads) — but the channel meaning (which
  PBR layer) differs per map: `level_ru_02_02` / `level_us_01_02` have alpha saturated ~99 %,
  so blend alpha is NOT a generic road mask.
- Integration done on 2026-12-17: `.rnav` v2 carries three real per-cell RLE layers —
  snow class (`snow_map`, 0..3), water class (`water_height - height`: 0 dry / 1 shallow
  <=1.6 m / 2 deep), mud class (`extrude_map`, 0..2). `tools/build_roads.py` builds them from the
  level paks; `RoadNavGrid::SampleSnowClassAt / SampleWaterClassAt / SampleMudClassAt` expose
  them; `AnalyzeRouteHazards` uses them so **only real deep water (>1.6 m), real deep snow
  (class 3) and real deep mud (extrude class 2, summer maps only) are alerted** — the old
  luminance/cost DeepMud guess is gone (legacy v1 grids keep the old behaviour).

## 7. Instructions: exact extraction to run (Linux or Windows)

Prereqs: Python 3.10+, `numpy`, `Pillow`. Python's `zipfile` reads SnowRunner `.pak` directly
(it is a ZIP; names use backslashes — normalize). Run from the repo root:

```bash
# 1. Pull the true terrain physics layers for one map (or all 66):
python3 tools/extract_terrain_truth.py --pak-dir "$HOME/.steam/steam/steamapps/common/SnowRunner/preload/paks/client" \
    --level level_us_02_04_new --out /tmp/terrain_truth
# On Windows: --pak-dir "S:\steamapps\common\SnowRunner\preload\paks\client"
```

Run `--overlay-classes` first if you want `overlay_classes.json` intersected with the real
overlay-class table (otherwise it lists every road/asphalt-like name in `data.stg`, including
signs).

Outputs per level (`/tmp/terrain_truth/<level>/`):
`extrude_map.png` (mud depth 0..255), `snow_map.png` (snow depth), `height_map.png` (u16),
`water_height_map.raw` + `water_height_map.json` (width/height; f32 little-endian), `summary.json`
(dims, format, distributions), `overlay_classes.json` (per-map overlay brand names).

```bash
# 2. Classify each overlay brand (asphalt vs dirt/gravel vs geometric) from initial.pak:
python3 tools/extract_terrain_truth.py --overlay-classes \
    --pak-dir "$HOME/.steam/steam/steamapps/common/SnowRunner/preload/paks/client" \
    --out /tmp/terrain_truth
# writes overlay_class_table.json: {brand: {isAsphalt, isExtrudable, defaultWidth, layer, ...}}
```

```bash
# 3. Decode tint/blend BC7 if needed (needs a BC7 decoder; ImageMagick in this env lacks BC7):
pip install texture2ddecoder
# script exports tint/blend as DDS; wrapper decodes with texture2ddecoder.
```

### What to map into the mod when the data is ready

- `.rnav` cost model: replace luminance thresholds with `extrude_map` value (mud resistance),
  `snow_map` (snow bog), `water_height - height` (ford depth), overlay spline brand
  (`IsAsphalt` → 1.0, dirt/gravel → 1.35, off-road → 10.5).
- `AnalyzeRouteHazards` (copilot_advisors.cpp): switch from `cost>3.2` to
  `extrude > threshold` (DeepMud when `extrude >= 128`, heavy/mud when `>= 64`), water depth
  from `water_height - height`, snow from `snow_map`.
- Surface classification: overlay spline brand, not cost buckets.

### If you have the SnowRunner Editor (Windows only, not installed here)

The Editor can open a level in human-readable form and packs `.pak` from it:
`Documents\My Games\SnowRunner\Media\prebuild\level_<id>\level_<id>.xml` (overlays section:
point lists with x/z/width per control point) and `...\Media\levels\level_<id>\data.stg`
(binary, all level data incl. mud). Exporting one map from the Editor gives the plaintext
overlay points to diff against `data.stg` → decodes the spline record format (§5). The
"Restore version 'mud' from 'data.stg'" menu command documents that mud data lives inside
`data.stg` and is mirrored into the source `mud` file (Editor guide §5.2.0.4).

To get the plaintext points without the Editor, use a published custom map `.pak`/`.zip` from
mod.io (its `Media\levels\level_<id>\level_<id>.xml` is plaintext) and diff with its packed
`.pak` `data.stg`.

## 8. Sources

- `kim:Skibidius/SnowrunnerMapConverter` (MIT) — `.pct` parser + `data.stg` header/sections and
  block layout; verified against this install's bytes (`parse_pct`, `read_stg_header`,
  `extract_section1_vertices`).
- `mjoelge/snowrunner-minimap-companion` — `.pct` dims (`pct_dims`), `data.stg` section table
  and DDS block records; `docs/coordinate_calibration.md`.
- SnowRunner Editor Guide (Focus, v0.9.45 2023-06-07) §5.2.0.4 "Restore version 'mud' from
  'data.stg'"; §5.2.3 Mud (marks, Automatic vs Extrudes, values 0.54–0.7); §5.2.4 QuickMud;
  §5.2.7 Snow ("1 pixel equals 50 cm"); §5.8 Overlays; §7.1 `<OverlayBrand>`; §8.1
  `<MaterialType>` (MinViscosity, AllowHiddenExtrudes, IsAsphalt, IsExtrudable, Layer,
  DefaultWidth, FlattenPart).
- `expeditions-guides.saber.games` (Saber docs mirror): Terrain Properties, Mud, Snow,
  Adding Overlays, One Road Type per Terrain Block, Assigning PBR Materials.
- `skibidius/SnowrunnerMapConverter/README.en.md`: grass/foliage from `data.stg` not imported.
- Observed on this machine 2026-12-17 (facts in §1–§4) and the `maptoplay.com` docs (mud
  raster 2 px/m = 0.5 m texel, 8-bit; wetness 8-bit; QuickMud ~0.29 px/m) — secondary,
  consistent with the `.pct` texel size.

## 9. Open questions / what changes the answer

- Exact record format of the overlay splines in `data.stg` (§5) and whether the game reads
  `extrude_map.pct` directly or a copy inside `data.stg` (the editor guide's "Restore version
  'mud' from 'data.stg'" implies `data.stg` is authoritative for mud and the `.pct` is what
  the texture pipeline feeds the GPU; both must exist for rendering; for routing either is
  fine — the `.pct` is trivially available).
- `tint_map`/`blend_map` (BC7) decode for PBR-layer masks: needs a BC7 library.
- Are `extrude_map` values re-quantized at runtime into 0/128/255 or is that only what the
  shipped texture stores (sampled linearly)? Code review of the material shader would settle
  it; for routing, thresholds on 128/255 are safe.
