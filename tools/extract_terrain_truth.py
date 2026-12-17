#!/usr/bin/env python3
"""Extract ground-truth terrain layers (mud/snow/water/height) + overlay classes from SnowRunner
level .pak archives. Read-only; writes decoded PNG/raw/JSON into --out.

Usage:
  python3 tools/extract_terrain_truth.py --pak-dir <paks/client> --level level_us_02_04_new --out /tmp/terrain_truth
  python3 tools/extract_terrain_truth.py --pak-dir <paks/client> --overlay-classes --out /tmp/terrain_truth
  python3 tools/extract_terrain_truth.py --pak-dir <paks/client> --all --out /tmp/terrain_truth

Outputs per level: extrude_map.png (mud depth), snow_map.png, height_map.png,
water_height_map.raw (+ .json), summary.json, overlay_classes.json.
--overlay-classes writes overlay_class_table.json from initial.pak overlay XML classes
(run it first so per-level overlay_classes.json is intersected with real overlay classes).
See docs/research/2026-12-17-terrain-mud-road-data.md for the format evidence.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import struct
import sys
import zipfile
from pathlib import Path

FORMAT_BYTES = {0x03: 1, 0x37: 2, 0x2A: 4, 0x35: 4, 0x00: 4, 0x16: 4}

# In data.stg section A, overlay brand names are u16-length-prefixed C strings:
#   16 00 "us_asphalt_road_snowy" 00  (length includes the NUL terminator).
OVERLAY_RE = re.compile(rb"([\x00-\xff]{2})([a-z0-9_]{3,48})\x00")


def pak_entries(pak: Path) -> dict[str, zipfile.ZipInfo]:
    z = zipfile.ZipFile(pak)
    return {i.filename.replace("\\", "/"): i for i in z.infolist()}


def read_entry(pak: Path, suffix: str) -> bytes:
    # Entry names use backslashes and are NOT folder-qualified by our suffix form:
    # base is "[textures]/pct/<level>_extrude_map.pct", zip name is
    # "[textures]\\pct\\level_..._extrude_map.pct". Match on the basename.
    entries = pak_entries(pak)
    want = suffix.replace("\\", "/").rsplit("/", 1)[-1]
    for name, info in entries.items():
        if name.rsplit("/", 1)[-1] == want:
            with zipfile.ZipFile(pak) as z:
                return z.read(info)
    raise KeyError(suffix)


def pct_dims(pak: Path, base: str) -> tuple[int, int, int]:
    h = read_entry(pak, base + "_header")
    w, hh = struct.unpack_from("<II", h, 0x10)
    fmt = struct.unpack_from("<I", h, 0x26)[0]
    return w, hh, fmt


def pct_payload(data: bytes) -> bytes:
    if len(data) < 0x52 or data[0x06:0x0A] != b"TCIP":
        raise ValueError("not a PCT texture")
    table_end = struct.unpack_from("<Q", data, 0x36)[0]
    marker = struct.unpack_from("<H", data, table_end)[0]
    if marker == 0x0104:
        terminal = struct.unpack_from("<Q", data, table_end + 2)[0]
    elif marker == 0x00FF:
        terminal = table_end
    else:
        raise ValueError(f"unknown PCT marker 0x{marker:04x}")
    start, end = terminal + 6, len(data) - 6
    if not (0 < start < end):
        raise ValueError("bad PCT payload offsets")
    return data[start:end]


def read_pct(pak: Path, level: str, layer: str):
    base = f"[textures]/pct/{level}_{layer}.pct"
    w, hh, fmt = pct_dims(pak, base)
    payload = pct_payload(read_entry(pak, base))
    need = w * hh * FORMAT_BYTES.get(fmt, 1)
    if len(payload) < need:
        raise ValueError(f"{layer}: short payload {len(payload)} < {need}")
    return w, hh, fmt, payload[:need]


def extract_level(pak: Path, level: str, out_root: Path) -> dict:
    out = out_root / level
    out.mkdir(parents=True, exist_ok=True)
    info: dict = {"level": level, "layers": {}}

    try:
        from PIL import Image
        import numpy as np
    except Exception:  # pragma: no cover
        Image = None
        np = None

    for layer, dtype_name, kind in (
        ("extrude_map", "<u1", "image"),
        ("snow_map", "<u1", "image"),
        ("height_map", "<u2", "image"),
        ("water_height_map", "<f4", "raw"),
    ):
        try:
            w, hh, fmt, payload = read_pct(pak, level, layer)
        except KeyError:
            info["layers"][layer] = {"present": False}
            continue
        rec = {"present": True, "width": w, "height": hh, "format": hex(fmt),
               "bytes": len(payload)}
        info["layers"][layer] = rec
        if kind == "raw":
            (out / f"{layer}.raw").write_bytes(payload)
            (out / f"{layer}.json").write_text(json.dumps({"width": w, "height": hh}))
            continue
        if np is None or Image is None:
            continue
        arr = np.frombuffer(payload, dtype=dtype_name, count=w * hh).reshape(hh, w)
        if dtype_name == "<u2":
            Image.fromarray(arr).save(out / f"{layer}.png")
        else:
            Image.fromarray(arr.astype(np.uint8)).save(out / f"{layer}.png")
        rec["min"] = int(arr.min())
        rec["max"] = int(arr.max())
        if dtype_name == "<u1":
            uniq, counts = np.unique(arr, return_counts=True)
            rec["distinct"] = int(uniq.size)
            rec["frac_top"] = {str(int(u)): round(float(c) / arr.size, 4)
                               for u, c in zip(uniq[:6], counts[:6])}
    # mesh/objects + overlay brand names from data.stg
    try:
        stg = read_entry(pak, "[scene]/data.stg")
    except KeyError:
        stg = b""
    offs = struct.unpack_from("<4I", stg, 0) if len(stg) >= 16 else (0, 0, 0, 0)
    info["data_stg"] = {"size": len(stg), "header_tag": offs[0], "sections": list(offs[1:])}
    head = stg[:min(len(stg), offs[1] if len(offs) > 1 and offs[1] else len(stg))]
    brands = set()
    for m in OVERLAY_RE.finditer(head):
        name = m.group(2).decode("latin1")
        if not re.search(r"(asphalt|road|path|trail|snow)", name):
            continue
        declared = struct.unpack_from("<H", m.group(1))[0]
        if declared == len(name) + 1:      # valid length-prefixed string
            brands.add(name)
    # Only keep names that are real overlay classes in initial.pak (excludes models like
    # road_blocker_01 / sign_*.xml). If the table is missing, keep the filtered set.
    table_path = out_root / "overlay_class_table.json"
    if table_path.exists():
        try:
            table = json.loads(table_path.read_text())
            brands = [b for b in brands if b in table]
        except Exception:  # noqa: BLE001
            pass
    brands = sorted(brands)
    info["overlay_classes"] = brands
    (out / "overlay_classes.json").write_text(json.dumps(brands, indent=1))
    (out / "summary.json").write_text(json.dumps(info, indent=1))
    return info


def attr(xml: str, key: str):
    m = re.search(rf'\b{re.escape(key)}="([^"]*)"', xml)
    return m.group(1) if m else None


def extract_overlay_classes(pak_dir: Path, out_root: Path) -> dict:
    out_root.mkdir(parents=True, exist_ok=True)
    table: dict[str, dict] = {}
    for pak_name in ("initial.pak",):
        pak = pak_dir / pak_name
        if not pak.exists():
            continue
        with zipfile.ZipFile(pak) as z:
            for name in z.namelist():
                if "\\classes\\overlays\\" not in name.lower() or not name.lower().endswith(".xml"):
                    continue
                brand = name.replace("\\", "/").rsplit("/", 1)[-1][:-4]
                xml = z.read(name).decode("latin1", "replace")
                table[brand] = {
                    "isAsphalt": (attr(xml, "IsAsphalt") or "").lower() == "true",
                    "isExtrudable": attr(xml, "IsExtrudable"),
                    "generateDust": attr(xml, "GenerateDust"),
                    "defaultWidth": attr(xml, "DefaultWidth"),
                    "layer": attr(xml, "Layer"),
                    "overlayType": attr(xml, "OverlayType"),
                    "landmarkColor": attr(xml, "LandmarkColor"),
                }
    (out_root / "overlay_class_table.json").write_text(json.dumps(table, indent=1, sort_keys=True))
    return table


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pak-dir", default=str(Path.home() / ".steam/steam/steamapps/common/"
                                             "SnowRunner/preload/paks/client"))
    ap.add_argument("--level", action="append", default=[])
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--overlay-classes", action="store_true")
    ap.add_argument("--out", default="/tmp/terrain_truth")
    args = ap.parse_args()
    pak_dir = Path(args.pak_dir)
    out = Path(args.out)
    if args.overlay_classes:
        t = extract_overlay_classes(pak_dir, out)
        print(f"overlay classes: {len(t)} -> {out/'overlay_class_table.json'}")
    levels = list(args.level)
    if args.all:
        levels += sorted(p.name[len("level_"):-len(".pak")] for p in pak_dir.glob("level_*.pak"))
    if not levels and not args.overlay_classes:
        ap.error("pass --level, --all or --overlay-classes")
    for lv in levels:
        pak = pak_dir / f"{lv}.pak"
        if not pak.exists():
            print(f"[skip] {lv}: {pak} not found")
            continue
        info = extract_level(pak, lv, out)
        layers = {k: v for k, v in info["layers"].items() if v.get("present")}
        print(f"[ok] {lv}: layers={list(layers)} overlay_classes={info['overlay_classes']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
