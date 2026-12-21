<div align="center">

# SNQOL — SnowRunner Quality of Life

**A save-safe in-game HUD, multi-stop cargo co-pilot, and 66-map tactical route planner for SnowRunner.**

[![Platform](https://img.shields.io/badge/SnowRunner-PC%20%2F%20Steam%20%26%20Proton-1e293b?style=flat-square&logo=steam&logoColor=38bdf8)](#quick-install)
[![Save Safe](https://img.shields.io/badge/Memory%20Writes-Zero%20(Read--Only)-14532d?style=flat-square&labelColor=0f172a)](#highlights)
[![Maps](https://img.shields.io/badge/Maps%20Included-66%20Levels-0c4a6e?style=flat-square&labelColor=0f172a)](#companion-web-tactical-planner)
[![Controls](https://img.shields.io/badge/Controls-100%25%20Keyboard%20%26%20Gamepad-78350f?style=flat-square&labelColor=0f172a)](#controls)

[Features](#highlights) · [Screenshots](#in-game-showcase) · [Web Planner](#companion-web-tactical-planner) · [Quick Install](#quick-install) · [Controls](#controls) · [Build & Technical Docs](#technical--developer-notes)

<br />

<img src="docs/screenshots/hud-driving.jpg" alt="SNQOL in-game driving HUD over Pedro Bay, Alaska showing the rotating terrain minimap, hazard warnings, top compass bar, and bottom cargo bay" width="100%" />

<sub><em>In-game Driving HUD on Pedro Bay, Alaska — rotating terrain minimap with route guidance &amp; hazard pins, live tilt &amp; fuel-range gauges, top compass bar, and active cargo bay.</em></sub>

</div>

---

## Highlights

SNQOL eliminates menu-hopping and wasted trips without changing how SnowRunner plays. It runs as a lightweight read-only overlay—**no save edits, no `.pak` modifications, and zero game-memory writes.**

<table>
  <tr>
    <td width="50%" valign="top">
      <h3>🧭 Live Rotating Minimap &amp; Hazard Radar</h3>
      Real terrain imagery across all <strong>66 SnowRunner maps</strong> with road-following routes, 3 zoom modes (Cruising, Regional, Full-Map Tactical), breadcrumb trails, and live warnings for deep water, heavy mud, snow, and steep slopes.
    </td>
    <td width="50%" valign="top">
      <h3>📦 Zero-Backtrack Cargo Co-Pilot</h3>
      Reads your truck &amp; trailer bed live—including loose or overpacked crates—finds the nearest stocked warehouse (or sibling-map gateway), and bundles along-the-way pickups into one optimized multi-stop trip.
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <h3>📋 Keyboard-Driven Dispatch Board (<code>F12</code>)</h3>
      See map-wide cargo demand, priority <code>BRIDGE</code> and <code>ROADBLOCK</code> repairs, locked mission prerequisites, nearby fuel/service vehicles, and live settings—all without ever needing a mouse cursor.
    </td>
    <td width="50%" valign="top">
      <h3>⛽ Off-Road Telemetry &amp; Clean Ergonomics</h3>
      Glanceable roll/pitch inclinometer, rolling fuel-range computer (synced to your metric/imperial save setting), native SnowRunner typography, 4 HUD density presets (<code>F2</code>), and optional gamepad chords.
    </td>
  </tr>
</table>

---

## In-Game Showcase

<table>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/screenshots/hud-stopped-dispatch.jpg" alt="Stopped En-Route Dispatch drawer showing along-the-way job suggestions and next route stops" width="100%" />
      <p align="center"><strong>En-Route Dispatch Drawer (Auto-Opens When Parked)</strong><br /><sub>Bundle nearby &amp; along-the-way jobs with <code>Alt+1</code>–<code>Alt+4</code> and preview upcoming stops at a glance.</sub></p>
    </td>
    <td width="50%" valign="top">
      <img src="docs/screenshots/dispatch-board-cargo.jpg" alt="F12 Dispatch Board Route and Cargo tab showing regional supply sources and prioritized open jobs" width="100%" />
      <p align="center"><strong>Dispatch Board — Route &amp; Cargo Grid (<code>F12</code>)</strong><br /><sub>Total map demand, local vs. sibling-map supply hubs, suggested loads, and bridge/unlock priority tags.</sub></p>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <img src="docs/screenshots/dispatch-board-missions.jpg" alt="F12 Dispatch Board Missions tab showing in-progress, ready, at-giver, and locked missions" width="100%" />
      <p align="center"><strong>Dispatch Board — Mission Progression Lifecycle</strong><br /><sub>Instantly see what is active, ready from the menu, waiting at a task giver, or locked—and how many jobs each quest unlocks.</sub></p>
    </td>
    <td width="50%" valign="top">
      <img src="docs/screenshots/web-tactical-map.png" alt="Companion Web Tactical Map showing Black River road-following A* route detouring around Wooden Bridge" width="100%" />
      <p align="center"><strong>Companion Web Tactical Map &amp; Route Planner</strong><br /><sub>Explore all 66 maps in your browser with road-following A* routes, bridge-blocker toggles, and cargo zone lookup.</sub></p>
    </td>
  </tr>
</table>

---

## Companion Web Tactical Planner

Plan complex multi-map hauls on a second monitor or before launching the game. The bundled web app uses the exact same `.rnav` road network and mission dataset as the in-game mod:

- **Road-Following A\* Routing**: Click any two points or zones to compute true road routes, automatically detouring around unbuilt bridges and roadblocks until you mark them built.
- **Parallel Mission Planning**: Filter contracts, tasks, and infrastructure repairs, check slot counts and prerequisites, and jump straight to any task giver on the map.
- **Live Probe Inspector**: Paste or open an in-game `F6` diagnostic dump to inspect live truck position, packed/loose cargo, and bridge states on the map.

<details>
<summary><strong>Preview the Missions &amp; Parallel Operations view &amp; launch instructions</strong></summary>

<br />

<img src="docs/screenshots/web-missions.png" alt="Web Tactical Inspector Missions and Parallel Operations table for Black River" width="100%" />

```bash
npm install
npm run dev
# Open http://localhost:3000
```

</details>

---

## Quick Install

1. **Run the installer** (uses your default Steam path, or pass your game folder):
   ```bash
   ./install.sh
   # or specify a custom path:
   ./install.sh "/path/to/SnowRunner/Sources/Bin"
   ```
2. **Launch or restart SnowRunner.**
3. **Press `F12`** to open the Dispatch Board or **`F1`** to customize layout, colors, and keybinds (saved live to `SNQOL.ini`).

> **Already using another ASI loader?** The installer backs up any existing `dinput8.dll` to `dinput8.dll.snqol-backup`. If you prefer to keep your existing loader, copy only `SNQOL.asi` and the `data/` folder into `Sources/Bin`.
>
> **Uninstall:** Remove `dinput8.dll`, `SNQOL.asi`, `data/`, `SNQOL.ini`, and restore `dinput8.dll.snqol-backup` if present.

---

## Controls

Every HUD feature is **100% keyboard-driven** (zero mouse capture) and only listens while SnowRunner is the active foreground window.

### Everyday Shortcuts

| Key | Action |
| :--- | :--- |
| **`F12`** | Open / close the 5-tab **Dispatch Board** (`Route & Cargo`, `Missions`, `Fleet`, `Legend`, `Settings`) |
| **`F1`** | Jump directly to in-game **Settings** (live-saves `SNQOL.ini`) |
| **`F2`** | Cycle HUD density: `Full` → `Focused` → `Minimal` → `Hidden` |
| **`0`** / **`+`** / **`-`** | Cycle 3-level minimap zoom (`Cruising` → `Regional` → `Full-Map`) or adjust zoom |
| **`Home`** | Peek the **En-Route Dispatch** drawer anytime (also opens automatically when stopped) |
| **`Alt+1`–`Alt+4`** | Bundle an along-the-way job into your active multi-stop route |
| **`Alt+A`** / **`Alt+L`** | Auto-bundle optimal pickups within your slot budget / Lock or unlock the active plan |

> **Gamepad support (optional):** Hold **`LB`** + **`D-Pad`** (`Up` zoom, `Down` HUD density, `Left` drawer peek, `Right` lock plan) or **`LB` + `Back`** to toggle the Dispatch Board (`GamepadChordsEnabled=1`).

<details>
<summary><strong>Full Keyboard, Route Planner &amp; Board Reference</strong></summary>

| Key | Action |
| :--- | :--- |
| `F3` / `F4` | Toggle minimap HUD strip / Toggle rotate-with-player vs. north-up |
| `F5` / `F6` / `F7` | Capture diagnostic screenshot / Dump live telemetry log / Reload `SNQOL.ini` |
| `F8` / `F9` / `F10` / `F11` | Individually toggle Minimap / Telemetry strip / Tracked job card / Nearby & gateway radar |
| `Insert` | Move minimap across all 4 screen corners |
| `Alt+B` | Bundle the recommended **Repair Bridge / Roadblock First** job |
| `Alt+K` | Switch planner mode: **Mission Focus** vs. **Bulk Hauling** |
| `Alt+O` | Toggle overpack allowance for route bundling |
| `Alt+S` / `Alt+N` / `Alt+R` / `Alt+C` | Cycle slot budget (`Auto / 2 / 4 / 5 / 6 / 8 / Unlimited`) / Mark loaded / Reset loaded / Clear bundle |
| `[` / `]` (board open) | Switch Dispatch Board tabs (`↑`/`↓`/`←`/`→`/`Enter` navigate or edit, `F` filters Missions, `H`/`S` cycle Bulk Hub & Scope, `Esc` closes) |

</details>

---

## Technical & Developer Notes

<details>
<summary><strong>Supported Build &amp; Limitations</strong></summary>

- **Verified build:** SnowRunner Steam (`1465360`, build `26218478`, `SnowRunner.exe` SHA-256 `D46623B23808D19A40F7EBEEC15332D11F97317637EC4D4E072A501BC78A77C8`) on Windows and Linux Steam/Proton.
- **Patch safety:** Live memory telemetry is automatically disabled if the executable hash changes, cleanly falling back to `CompleteSave*.cfg` / `sts_level_*.cfg` rather than reading stale addresses.
- **Strictly read-only:** SNQOL never writes to game memory or save files, so it does not auto-accept contracts or alter mission state.
- **Experimental Winch Assist (off by default):** Set `WinchAssistEnabled=1` in [`SNQOL.ini.example`](SNQOL.ini.example) to repeat the game's native `Truck.QuickWinch` key while holding `WinchAssistHoldKey` (default `X`). It does not write winch state or override crosshair targeting.
- **Calibration:** `MirrorMapX`, `MapOffsetX`, `MapOffsetZ`, `HeadingOffsetDeg`, `TopClearance`, and `WaypointScale` are configurable in `SNQOL.ini` (or via `F1`).

</details>

<details>
<summary><strong>Building from Source &amp; Running Tests</strong></summary>

**Windows Mod Binaries (`dist/SNQOL.asi` + `dist/dinput8.dll`)**

Cross-compiles via `llvm-mingw` (preferred when `LLVM_MINGW` is set) or falls back to `x86_64-w64-mingw32-g++-posix`:

```bash
./build.sh
# or with llvm-mingw:
LLVM_MINGW=/path/to/llvm-mingw/bin ./build.sh
```

**Host Unit &amp; Layout Regression Tests (Linux/macOS)**

```bash
cmake -S . -B build-host -G Ninja -DCMAKE_CXX_COMPILER=clang++
cmake --build build-host --parallel
ctest --test-dir build-host --output-on-failure
```

**Dataset Regeneration (66 Maps + Localization)**

```bash
python3 tools/build_data.py --jobs 8
```

</details>

<details>
<summary><strong>Architecture, Memory Mappings &amp; Provenance</strong></summary>

- **Core C++20 Mod (`src/`)**: Modular ImGui DX11 overlay (`src/ui/*.cpp`, `src/ui_theme.*`, `src/board_nav.*`), binary `.rnav` A\* road router (`src/road_graph.*`), spatial multi-stop logistics &amp; horizon planner (`src/logistics/*.cpp`, `src/progression.*`, `src/copilot_advisors.*`), declarative 90-field INI schema (`src/config_schema.*`), and read-only SSL/Havok telemetry (`src/game.*`, `src/game/ssl_schema.*`, `src/game/sig_scan.*`).
- **Companion Web App (`web/`, `server/`, `server.ts`)**: React + TypeScript + Express tactical map inspector sharing the exact `data/` JSON/PNG/RNAV assets.
- **Memory &amp; SSL Documentation**: Full verified RVAs, SSL container layouts, and class schemas live in [`docs/MEMORY_MAPPINGS.md`](docs/MEMORY_MAPPINGS.md).
- **Data Provenance**: Map imagery, zones, tasks, and contracts sourced from `maprunner.info` CDN (`20.3.0`); localized English cargo, zone, and quest names extracted from SnowRunner's `strings_english.str` (`data/strings.json`, user-editable map names in `data/names.json`).

</details>
