#!/usr/bin/env python3
"""Build compact road & terrain navigation graphs (.rnav) for all 66 SnowRunner levels.

Inputs:
  - tools/cache/<level>/map.png            2 px/m cartographic render (roads, trails, bridges, yards)
  - tools/cache/<level>/<level>.pak.bin    mapSize, heightMapList, zones, taggedModels, world trucks
  - data/levels/<level>.json + contracts   BRIDGE / ROADBLOCK quest hazard anchors
  - SnowRunner preload/paks/client/<level>.pak (optional automatic enrichment):
      *_height_map.pct, *_water_height_map.pct, *_snow_map.pct

Output:
  - data/roads/<level>.rnav   compact binary RLE cost grid + roadblock anchors (<35 KB/map)
  - data/roads/trucks.json    world vehicles & free fuel/cargo trailers across all 66 maps

Binary .rnav layout (little-endian). v1 is the prefix of v2:
  char     magic[4]       = "RNAV"
  uint32   version        = 2  (v1 loaders still parse the prefix)
  uint16   gridW, gridH
  float32  cellMeters, mapX, mapZ
  uint16   blockerCount
  uint32   rleByteLen
  [blockerCount entries]:
    float32 x, z, radius
    uint16  questIdLen
    char    questId[questIdLen]
  [rleByteLen bytes]: base terrain cost RLE
    pairs of (uint8 runLen [1..255], uint8 costCode)
    where costCode == 0 => impassable (deep water / cliff),
          costCode >= 10 => traversal cost * 10 (10 = 1.0x paved, 14 = 1.4x dirt, 105+ = offroad).
  --- v2 extension (present when version >= 2) ---
  uint32   snowRleLen, waterRleLen, mudRleLen
  [snowRleLen bytes]:  RLE of real snow depth per cell (level pak *snow_map.pct)
       value 0 = none, 1 = light (<64), 2 = medium (<128), 3 = deep (>=128)
  [waterRleLen bytes]: RLE of real water depth per cell (water_height - height)
       value 0 = none, 1 = ford shallow (<=1.6 m), 2 = deep water (>1.6 m)
  [mudRleLen bytes]:   RLE of real extrude/mud depth (level pak *extrude_map.pct)
       value 0 = none/hard (paved road, rock, water), 1 = light/shallow, 2 = deep mud
  Missing layer (no *_map.pct) => empty RLE (len 0) => all zero.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import math
import struct
import time
import zipfile
import zlib
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
CACHE = ROOT / "tools" / "cache"
DATA = ROOT / "data"
ROADS_OUT = DATA / "roads"
DEFAULT_PAK_DIR = Path.home() / ".steam/steam/steamapps/common/SnowRunner/preload/paks/client"
XOR_KEY = b"UI_TUNING_RELIANT_NAME"


def box_blur(arr: np.ndarray, r: int) -> np.ndarray:
    if r <= 0:
        return arr.astype(np.float32, copy=False)
    k = 2 * r + 1
    p1 = np.pad(arr, ((0, 0), (r, r)), mode="edge")
    cs1 = np.pad(np.cumsum(p1, axis=1, dtype=np.float64), ((0, 0), (1, 0)))
    h = (cs1[:, k:] - cs1[:, :-k]) / k
    p2 = np.pad(h, ((r, r), (0, 0)), mode="edge")
    cs2 = np.pad(np.cumsum(p2, axis=0, dtype=np.float64), ((1, 0), (0, 0)))
    return ((cs2[k:, :] - cs2[:-k, :]) / k).astype(np.float32)


def morph_close_roads(mask: np.ndarray, r: int = 1) -> np.ndarray:
    if r <= 0:
        return mask
    cur = mask.astype(bool, copy=True)
    for _ in range(r):
        p = np.pad(cur, 1, mode="edge")
        cur = (
            p[:-2, :-2] | p[:-2, 1:-1] | p[:-2, 2:] |
            p[1:-1, :-2] | p[1:-1, 1:-1] | p[1:-1, 2:] |
            p[2:, :-2] | p[2:, 1:-1] | p[2:, 2:]
        )
    for _ in range(r):
        p = np.pad(cur, 1, mode="edge")
        cur = (
            p[:-2, :-2] & p[:-2, 1:-1] & p[:-2, 2:] &
            p[1:-1, :-2] & p[1:-1, 1:-1] & p[1:-1, 2:] &
            p[2:, :-2] & p[2:, 1:-1] & p[2:, 2:]
        )
    return cur


def decrypt_level_bin(bin_path: Path) -> dict:
    raw = bin_path.read_bytes()
    dec = bytes(b ^ XOR_KEY[i % len(XOR_KEY)] for i, b in enumerate(raw))
    return json.loads(zlib.decompress(dec, 31))


def rle_encode_u8(flat: np.ndarray) -> bytes:
    if flat.size == 0:
        return b""
    # Vectorized run-boundary detection + chunking to <=255 run lengths
    changes = np.flatnonzero(flat[1:] != flat[:-1]) + 1
    starts = np.concatenate(([0], changes))
    ends = np.concatenate((changes, [flat.size]))
    vals = flat[starts]
    lengths = ends - starts

    out = bytearray()
    for val, length in zip(vals.tolist(), lengths.tolist()):
        while length > 255:
            out.append(255)
            out.append(val)
            length -= 255
        if length > 0:
            out.append(length)
            out.append(val)
    return bytes(out)


def load_pak_rasters(
    pak_path: Path, level: str, map_height: float
) -> tuple[np.ndarray | None, np.ndarray | None, np.ndarray | None, np.ndarray | None]:
    """Read real terrain-physics rasters from the level .pak (0.5 m/texel .pct textures).

    Returns (height_m, water_height_m, snow_u8, extrude_u8).
    - snow_u8:     R8 snow depth (0..255, game units)
    - extrude_u8:  R8 mud/extrude mask (0 = none/reserved, 128 = light, 255 = deep/ground)
    """
    if not pak_path.exists():
        return None, None, None, None
    hm = wm = sm = em = None
    try:
        with zipfile.ZipFile(pak_path) as zf:
            names = set(zf.namelist())
            hp = f"[textures]\\pct\\{level}_height_map.pct"
            hh = hp + "_header"
            if hp in names and hh in names:
                hdr = zf.read(hh)
                raw = zf.read(hp)
                w, h = struct.unpack_from("<II", hdr, 16)
                bpp = (len(raw) - 88) // max(1, w * h)
                if bpp == 2 and len(raw) >= 82 + w * h * 2:
                    hm = (
                        np.frombuffer(raw, dtype="<u2", count=w * h, offset=82)
                        .reshape(h, w)
                        .astype(np.float32)
                        * (map_height / 65535.0)
                    )
                elif bpp == 4 and len(raw) >= 82 + w * h * 4:
                    hm = (
                        np.frombuffer(raw, dtype="<f4", count=w * h, offset=82)
                        .reshape(h, w)
                        .copy()
                    )

            wp = f"[textures]\\pct\\{level}_water_height_map.pct"
            wh = wp + "_header"
            if wp in names and wh in names:
                hdr = zf.read(wh)
                raw = zf.read(wp)
                w, h = struct.unpack_from("<II", hdr, 16)
                if len(raw) >= 82 + w * h * 4:
                    wm = (
                        np.frombuffer(raw, dtype="<f4", count=w * h, offset=82)
                        .reshape(h, w)
                        .copy()
                    )

            sp = f"[textures]/pct/{level}_snow_map.pct"
            sp = sp.replace("/", "\\")
            sh = sp + "_header"
            if sp in names and sh in names:
                hdr = zf.read(sh)
                raw = zf.read(sp)
                w, h = struct.unpack_from("<II", hdr, 16)
                if len(raw) >= 82 + w * h:
                    sm = (
                        np.frombuffer(raw, dtype=np.uint8, count=w * h, offset=82)
                        .reshape(h, w)
                        .astype(np.float32)
                    )

            ep = f"[textures]\\pct\\{level}_extrude_map.pct"
            eh = ep + "_header"
            if ep in names and eh in names:
                hdr = zf.read(eh)
                raw = zf.read(ep)
                w, h = struct.unpack_from("<II", hdr, 16)
                if len(raw) >= 82 + w * h:
                    em = (
                        np.frombuffer(raw, dtype=np.uint8, count=w * h, offset=82)
                        .reshape(h, w)
                        .astype(np.float32)
                    )
    except Exception:
        pass
    return hm, wm, sm, em


def collect_blockers(level: str, level_data_path: Path, contracts_dir: Path) -> list[tuple[str, float, float, float]]:
    if not level_data_path.exists():
        return []
    try:
        ld = json.loads(level_data_path.read_text())
    except Exception:
        return []

    zones_by_name = {z["n"]: z for z in ld.get("zones", []) if isinstance(z, dict) and "n" in z}
    quests = list(ld.get("tasks", []))
    region = ld.get("region") or ""
    if region and (contracts_dir / f"{region}.json").exists():
        try:
            quests.extend(json.loads((contracts_dir / f"{region}.json").read_text()))
        except Exception:
            pass

    seen: set[tuple[str, str]] = set()
    blockers: list[tuple[str, float, float, float]] = []
    for q in quests:
        if not isinstance(q, dict):
            continue
        infra = q.get("infra") or ""
        qid = str(q.get("id") or "")
        qname = str(q.get("name") or "")
        is_tunnel_block = (infra == "UNLOCKS GATEWAY") and any(
            k in (qid + " " + qname).upper()
            for k in ("BLOCKED_TUNNEL", "BLOCKED_GATE", "TUNNELBLOCK")
        )
        if infra not in ("BRIDGE", "ROADBLOCK") and not is_tunnel_block:
            continue
        if not qid:
            continue
        # Delivery/action zones on this map represent the actual bridge/roadblock span
        target_zones: list[str] = []
        for st in q.get("stages", []) or []:
            for d in st.get("deliveries", []) or []:
                if (not d.get("m") or d.get("m") == level) and d.get("z"):
                    target_zones.append(str(d["z"]))
            for a in st.get("actions", []) or []:
                if (not a.get("m") or a.get("m") == level) and a.get("z"):
                    target_zones.append(str(a["z"]))
        for zn in target_zones:
            if (qid, zn) in seen or zn not in zones_by_name:
                continue
            seen.add((qid, zn))
            zobj = zones_by_name[zn]
            zx = float(zobj.get("x", 0.0))
            zz = float(zobj.get("z", 0.0))
            rad = max(18.0, min(42.0, max(float(zobj.get("sx") or 0), float(zobj.get("sz") or 0)) * 0.8 + 16.0))
            blockers.append((qid, zx, zz, rad))
    return blockers


def extract_world_trucks(level: str, lj: dict) -> list[dict]:
    out = []
    for t in lj.get("trucks", []) or []:
        if not isinstance(t, dict):
            continue
        name = str(t.get("name") or "")
        if not name:
            continue
        try:
            x = round(float(t.get("x", 0.0)), 2)
            z = round(float(t.get("z", 0.0)), 2)
        except (TypeError, ValueError):
            continue
        is_trailer = "trailer" in name.lower()
        is_fuel = any(k in name.lower() for k in ("fuel", "cistern", "tank"))
        is_service = any(k in name.lower() for k in ("service", "repair", "maint"))
        entry: dict = {
            "id": name,
            "x": x,
            "z": z,
            "kind": "fuel_trailer"
            if (is_trailer and is_fuel)
            else ("service_trailer" if (is_trailer and is_service) else ("trailer" if is_trailer else "truck")),
            "task": str(t.get("task") or ""),
            "fuel": float(t.get("fuel") or 0.0),
        }
        linked = str(t.get("linkedObj") or t.get("uTask") or t.get("uContract") or "")
        if linked:
            entry["linkedObj"] = linked
        cargo = [str(c) for c in (t.get("cargo") or []) if isinstance(c, str) and c]
        if cargo:
            entry["cargo"] = cargo
        out.append(entry)
    return out


def build_one_level(level: str, pak_dir: Path, cell_meters: float = 4.0) -> tuple[str, int, int, list[dict]]:
    cache_dir = CACHE / level
    bin_path = cache_dir / f"{level}.pak.bin"
    map_png = cache_dir / "map.png"
    if not map_png.exists():
        map_png = DATA / "maps" / f"{level}.png"
    if not bin_path.exists() or not map_png.exists():
        raise FileNotFoundError(f"Missing cache inputs for {level}")

    lj = decrypt_level_bin(bin_path)
    ms = lj.get("mapSize", {}) or {}
    map_x = float(ms.get("mapX", 0.0) or 0.0)
    map_z = float(ms.get("mapZ", 0.0) or 0.0)
    map_h = float(ms.get("mapHeight", 100.0) or 100.0)
    if map_x <= 0.0 or map_z <= 0.0:
        raise ValueError(f"Invalid mapSize for {level}")

    im_full = np.array(Image.open(map_png).convert("RGB"), dtype=np.float32)
    h_full, w_full, _ = im_full.shape
    # Normalize to ~1 px/m working raster for uniform spatial filtering across all maps
    if w_full >= int(map_x * 1.6) and h_full >= int(map_z * 1.6) and w_full % 2 == 0 and h_full % 2 == 0:
        im1 = im_full.reshape(h_full // 2, 2, w_full // 2, 2, 3).mean(axis=(1, 3))
    else:
        im1 = im_full
    h1, w1, _ = im1.shape

    hm, wm, sm, em = load_pak_rasters(pak_dir / f"{level}.pak", level, map_h)
    if hm is None:
        # Fallback to heightMapList from pak.bin
        pts_x = int(ms.get("pointsX") or 0)
        pts_z = int(ms.get("pointsZ") or 0)
        hlist = lj.get("heightMapList") or []
        if pts_x > 0 and pts_z > 0 and len(hlist) == pts_x * pts_z:
            hm = np.array(hlist, dtype=np.float32).reshape(pts_z, pts_x)

    # 1m-scale slope helper to reject bright rocky mountain ridges on summer maps
    if hm is not None:
        hm1 = hm[
            np.ix_(
                np.linspace(0, hm.shape[0] - 1, h1).astype(int),
                np.linspace(0, hm.shape[1] - 1, w1).astype(int),
            )
        ]
        gy1, gx1 = np.gradient(hm1, map_x / max(1.0, float(w1)))
        grade1 = np.hypot(gx1, gy1)
    else:
        grade1 = np.zeros((h1, w1), dtype=np.float32)

    r, g, b = im1[:, :, 0], im1[:, :, 1], im1[:, :, 2]
    lum = 0.299 * r + 0.587 * g + 0.114 * b
    mean3 = box_blur(lum, 1)
    std3 = np.sqrt(np.maximum(0.0, box_blur(lum * lum, 1) - mean3 * mean3))
    bg35 = box_blur(lum, 24)

    is_snow = float(np.median(lum)) > 125.0
    if is_snow:
        paved = (lum >= 58.0) & (lum <= 122.0) & (std3 < 9.0) & (np.abs(r - b) < 18.0)
        dirt = (lum >= 62.0) & (lum <= 156.0) & (bg35 - lum > 14.0) & (std3 < 13.0) & (grade1 < 0.36)
        water_vis = (lum < 50.0) & (std3 < 6.0)
    else:
        paved = (lum >= 82.0) & (np.abs(r - b) < 20.0) & (b >= g - 6.0) & (std3 < 9.0) & (grade1 < 0.34)
        dirt = (lum - bg35 > 13.0) & (lum >= 74.0) & (std3 < 12.5) & (grade1 < 0.30)
        water_vis = (lum < 52.0) & (b >= r - 4.0) & (std3 < 6.0)

    gw = max(16, int(round(map_x / cell_meters)))
    gh = max(16, int(round(map_z / cell_meters)))
    ys = np.linspace(0, h1 - 1, gh).astype(int)
    xs = np.linspace(0, w1 - 1, gw).astype(int)

    paved_f = morph_close_roads(box_blur(paved.astype(np.float32), 2)[np.ix_(ys, xs)] > 0.18, r=1)
    dirt_f = morph_close_roads(box_blur((paved | dirt).astype(np.float32), 2)[np.ix_(ys, xs)] > 0.16, r=1)
    wvis_f = box_blur(water_vis.astype(np.float32), 1)[np.ix_(ys, xs)] > 0.55

    if hm is not None:
        elev = hm[
            np.ix_(
                np.linspace(0, hm.shape[0] - 1, gh).astype(int),
                np.linspace(0, hm.shape[1] - 1, gw).astype(int),
            )
        ]
        gy, gx = np.gradient(elev, cell_meters)
        grade = np.hypot(gx, gy)
    else:
        elev = np.zeros((gh, gw), dtype=np.float32)
        grade = np.zeros((gh, gw), dtype=np.float32)

    if wm is not None:
        wsurf = wm[
            np.ix_(
                np.linspace(0, wm.shape[0] - 1, gh).astype(int),
                np.linspace(0, wm.shape[1] - 1, gw).astype(int),
            )
        ]
        wdepth = np.where(np.isfinite(wsurf) & (np.abs(wsurf) < 2000.0), wsurf - elev, 0.0)
    else:
        wdepth = np.where(wvis_f, 2.0, 0.0)

    if sm is not None:
        snow_d = sm[
            np.ix_(
                np.linspace(0, sm.shape[0] - 1, gh).astype(int),
                np.linspace(0, sm.shape[1] - 1, gw).astype(int),
            )
        ]
    else:
        snow_d = np.zeros((gh, gw), dtype=np.float32)

    # ---- Real terrain-physics layers (level pak *_map.pct, 0.5 m/texel) ----
    # snow: 0 none / 1 light (<64) / 2 medium (<128) / 3 deep (>=128)
    snow_cls = np.zeros((gh, gw), dtype=np.uint8)
    if sm is not None:
        # 0 = no snow, 1 = light (1..63), 2 = medium (64..127), 3 = deep (>=128)
        snow_cls = np.digitize(snow_d, [1.0, 64.0, 128.0]).astype(np.uint8)
    # mud (extrude depth): 0 = none/hard (paved road, rock, water), 1 = shallow/light (128),
    # 2 = deep deformable mud (255). On summer maps (no snow_map) extrude_map is the real mud
    # depth; on winter maps it is a soft-deformable-ground mask (snow bog).
    mud_cls = np.zeros((gh, gw), dtype=np.uint8)
    if em is not None:
        em_ds = em[
            np.ix_(
                np.linspace(0, em.shape[0] - 1, gh).astype(int),
                np.linspace(0, em.shape[1] - 1, gw).astype(int),
            )
        ]
        mud_cls = np.digitize(em_ds, [1.0, 200.0]).astype(np.uint8)  # 0 / 1 (mid) / 2 (deep)
    # water depth: 0 none / 1 shallow ford (<=1.6 m) / 2 deep water (>1.6 m).
    # Real depth = water_height_map - height_map (both in metres); a negative depth is dry land.
    water_cls = np.zeros((gh, gw), dtype=np.uint8)
    if wm is not None and hm is not None:
        water_cls = np.where(wdepth > 1.6, 2, np.where(wdepth > 0.25, 1, 0)).astype(np.uint8)

    # Bridges are painted as solid road strokes across water on map.png
    deep_water = ((wdepth > 1.35) | wvis_f) & (~paved_f) & (~dirt_f)

    # Off-road cost = 10.5x (+ deep snow/slope penalty) so routes faithfully follow roads/trails
    cost = np.full((gh, gw), 10.5, dtype=np.float32)
    cost += np.clip(grade - 0.10, 0.0, 2.0) * 22.0
    cost += np.clip(snow_d / 255.0, 0.0, 1.0) * 2.5
    cost = np.where(dirt_f, np.minimum(1.35 + np.clip(grade - 0.15, 0.0, 1.0) * 4.0, 3.0), cost)
    cost = np.where(paved_f, np.minimum(1.00 + np.clip(grade - 0.15, 0.0, 1.0) * 3.0, 3.0), cost)
    cost = np.where((wdepth > 0.25) & (~paved_f) & (~dirt_f), cost + wdepth * 8.0, cost)

    # Ensure zone centers themselves are passable yard cells so warehouse/dropoff entry is smooth
    for z in lj.get("zones", []) or []:
        try:
            zx = int(np.clip((float(z["x"]) + map_x * 0.5) / cell_meters, 0, gw - 1))
            zz = int(np.clip((float(z["z"]) + map_z * 0.5) / cell_meters, 0, gh - 1))
            y0, y1 = max(0, zz - 1), min(gh, zz + 2)
            x0, x1 = max(0, zx - 1), min(gw, zx + 2)
            deep_water[y0:y1, x0:x1] = False
            cost[y0:y1, x0:x1] = np.minimum(cost[y0:y1, x0:x1], 2.2)
        except (KeyError, TypeError, ValueError):
            continue

    raw_codes = np.clip(np.round(cost * 10.0), 10.0, 250.0).astype(np.uint8)
    # Quantize high-cost offroad cells (>3.0x) to steps of 10 so RLE compresses ~4x smaller
    # without affecting road/trail weights (10..30 stay exact).
    codes = np.where(raw_codes > 30, ((raw_codes + 5) // 10) * 10, raw_codes).astype(np.uint8)
    codes = np.where(deep_water | (grade > 0.72), np.uint8(0), codes)

    rle_bytes = rle_encode_u8(codes.ravel())
    snow_rle = rle_encode_u8(snow_cls.ravel())
    water_rle = rle_encode_u8(water_cls.ravel())
    mud_rle = rle_encode_u8(mud_cls.ravel())
    blockers = collect_blockers(level, DATA / "levels" / f"{level}.json", DATA / "contracts")

    buf = bytearray()
    buf.extend(b"RNAV")
    buf.extend(struct.pack("<IHHfffHI", 2, gw, gh, cell_meters, map_x, map_z, len(blockers), len(rle_bytes)))
    for qid, bx, bz, brad in blockers:
        qb = qid.encode("utf-8")
        buf.extend(struct.pack("<fffH", bx, bz, brad, len(qb)))
        buf.extend(qb)
    buf.extend(rle_bytes)
    buf.extend(struct.pack("<III", len(snow_rle), len(water_rle), len(mud_rle)))
    buf.extend(snow_rle)
    buf.extend(water_rle)
    buf.extend(mud_rle)

    ROADS_OUT.mkdir(parents=True, exist_ok=True)
    out_file = ROADS_OUT / f"{level}.rnav"
    out_file.write_bytes(buf)

    trucks = extract_world_trucks(level, lj)
    road_pct = int(round(float((paved_f | dirt_f).mean()) * 100.0))
    return level, len(buf), road_pct, trucks


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--levels", default=str(ROOT / "tools" / "levels.txt"))
    ap.add_argument("--paks", default=str(DEFAULT_PAK_DIR))
    ap.add_argument("--cell", type=float, default=4.0)
    ap.add_argument("--jobs", type=int, default=8)
    args = ap.parse_args()

    levels = [x.strip() for x in Path(args.levels).read_text().splitlines() if x.strip()]
    pak_dir = Path(args.paks)
    t0 = time.time()

    ROADS_OUT.mkdir(parents=True, exist_ok=True)
    total_bytes = 0
    world_trucks: dict[str, list[dict]] = {}
    failed: list[str] = []

    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
        futs = {ex.submit(build_one_level, lv, pak_dir, args.cell): lv for lv in levels}
        for fut in concurrent.futures.as_completed(futs):
            lv = futs[fut]
            try:
                _, nbytes, road_pct, trucks = fut.result()
                total_bytes += nbytes
                if trucks:
                    world_trucks[lv] = trucks
            except Exception as e:  # noqa: BLE001
                print(f"  FAILED {lv}: {e}", flush=True)
                failed.append(lv)

    (ROADS_OUT / "trucks.json").write_text(
        json.dumps(dict(sorted(world_trucks.items())), separators=(",", ":"), ensure_ascii=False)
    )
    dt = time.time() - t0
    print(
        f"Built {len(levels) - len(failed)}/{len(levels)} road graphs in {dt:.1f}s "
        f"(total={total_bytes / 1024:.0f} KB, avg={total_bytes / max(1, len(levels) - len(failed)) / 1024:.1f} KB/map, "
        f"maps_with_trucks={len(world_trucks)})"
    )
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
