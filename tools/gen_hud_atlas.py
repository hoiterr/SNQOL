#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate a 1024x1024 RGBA HUD sprite & material atlas for SnowRunner QoL HUD.

Renders at 2x supersampling (2048x2048) via Pycairo + Pillow, then LANCZOS-downsamples
to 1024x1024 for crisp anti-aliased 3D isometric cargo icons, tactical UI sprites,
beveled WRC pace-note arrows, lighting overlays, and matte carbon/topo surfaces.
"""

from __future__ import annotations

import math
import os
import random
from pathlib import Path

import cairo
from PIL import Image, ImageFilter


CANVAS_SS = 2048
FINAL_SIZE = 1024
CELL_SS = 256  # 8 columns x 8 rows at 2x supersample (each final cell is 128x128)


def surface_to_pil(surf: cairo.ImageSurface) -> Image.Image:
    w, h = surf.get_width(), surf.get_height()
    data = bytes(surf.get_data())
    # Cairo ARGB32 on little-endian is premultiplied BGRA. Convert cleanly to straight RGBA.
    img = Image.frombuffer("RGBA", (w, h), data, "raw", "BGRA", 0, 1).copy()
    # Unpremultiply alpha accurately via RGB / A LUT or per-pixel if needed; Pycairo
    # colors with alpha < 1 look clean when drawn over transparent with straight/premul handling.
    # Let's properly unpremultiply BGRA->RGBA so PIL alpha masks & bilinear sampling never darken edges!
    px = img.load()
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                px[x, y] = (0, 0, 0, 0)
            elif a < 255:
                inv = 255.0 / a
                px[x, y] = (
                    min(255, int(r * inv + 0.5)),
                    min(255, int(g * inv + 0.5)),
                    min(255, int(b * inv + 0.5)),
                    a,
                )
    return img


def surface_to_pil_fast(surf: cairo.ImageSurface) -> Image.Image:
    """Fast unpremultiply using Pillow split/eval or pointwise lookup if numpy unavailable."""
    w, h = surf.get_width(), surf.get_height()
    img = Image.frombuffer("RGBA", (w, h), bytes(surf.get_data()), "raw", "BGRA", 0, 1).copy()
    # Check if numpy is installed for fast unpremultiply; fall back to LUT
    try:
        import numpy as np  # type: ignore

        arr = np.frombuffer(surf.get_data(), dtype=np.uint8).reshape((h, w, 4)).copy()
        # BGRA -> RGBA
        rgba = arr[:, :, [2, 1, 0, 3]].astype(np.float32)
        alpha = rgba[:, :, 3:4]
        mask = (alpha > 0) & (alpha < 255)
        scale = np.where(mask, 255.0 / np.maximum(alpha, 1.0), 1.0)
        rgba[:, :, :3] = np.where(alpha == 0, 0.0, np.clip(rgba[:, :, :3] * scale, 0.0, 255.0))
        return Image.fromarray(rgba.astype(np.uint8), "RGBA").copy()
    except ImportError:
        return surface_to_pil(surf)


def iso_project(x: float, y: float, z: float, ox: float, oy: float, scale: float = 1.0):
    """Project 3D right-handed isometric coordinates to 2D cell coordinates.
    +x goes down-right, +y goes down-left, +z goes straight up.
    """
    cos30 = 0.8660254
    sin30 = 0.5
    sx = ox + (x - y) * cos30 * scale
    sy = oy + (x + y) * sin30 * scale - z * scale
    return sx, sy


def draw_poly(ctx: cairo.Context, pts):
    ctx.new_path()
    ctx.move_to(*pts[0])
    for p in pts[1:]:
        ctx.line_to(*p)
    ctx.close_path()


def draw_iso_box(
    ctx: cairo.Context,
    ox: float,
    oy: float,
    scale: float,
    x0: float,
    y0: float,
    z0: float,
    x1: float,
    y1: float,
    z1: float,
    col_top,
    col_left,
    col_right,
    outline=(0.05, 0.06, 0.08, 0.92),
    outline_w: float = 2.2,
    rim_highlight=True,
):
    """Draw a 3D isometric axis-aligned box [x0..x1] x [y0..y1] x [z0..z1] with directional lighting."""
    # Vertices
    # Front-most corner is (x1, y1, *)
    p_top = [
        iso_project(x0, y0, z1, ox, oy, scale),
        iso_project(x1, y0, z1, ox, oy, scale),
        iso_project(x1, y1, z1, ox, oy, scale),
        iso_project(x0, y1, z1, ox, oy, scale),
    ]
    # Left visible face: y = y1 (facing down-left toward camera)
    p_left = [
        iso_project(x0, y1, z1, ox, oy, scale),
        iso_project(x1, y1, z1, ox, oy, scale),
        iso_project(x1, y1, z0, ox, oy, scale),
        iso_project(x0, y1, z0, ox, oy, scale),
    ]
    # Right visible face: x = x1 (facing down-right toward camera, more shaded)
    p_right = [
        iso_project(x1, y1, z1, ox, oy, scale),
        iso_project(x1, y0, z1, ox, oy, scale),
        iso_project(x1, y0, z0, ox, oy, scale),
        iso_project(x1, y1, z0, ox, oy, scale),
    ]

    # Left face (mid light)
    draw_poly(ctx, p_left)
    pat_l = cairo.LinearGradient(p_left[0][0], p_left[0][1], p_left[2][0], p_left[2][1])
    pat_l.add_color_stop_rgba(0.0, col_left[0], col_left[1], col_left[2], col_left[3] if len(col_left) > 3 else 1.0)
    pat_l.add_color_stop_rgba(
        1.0, col_left[0] * 0.78, col_left[1] * 0.78, col_left[2] * 0.80, col_left[3] if len(col_left) > 3 else 1.0
    )
    ctx.set_source(pat_l)
    ctx.fill_preserve()
    ctx.set_source_rgba(*outline)
    ctx.set_line_width(outline_w)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.stroke()

    # Right face (shadowed)
    draw_poly(ctx, p_right)
    pat_r = cairo.LinearGradient(p_right[0][0], p_right[0][1], p_right[2][0], p_right[2][1])
    pat_r.add_color_stop_rgba(0.0, col_right[0], col_right[1], col_right[2], col_right[3] if len(col_right) > 3 else 1.0)
    pat_r.add_color_stop_rgba(
        1.0, col_right[0] * 0.76, col_right[1] * 0.76, col_right[2] * 0.78, col_right[3] if len(col_right) > 3 else 1.0
    )
    ctx.set_source(pat_r)
    ctx.fill_preserve()
    ctx.set_source_rgba(*outline)
    ctx.set_line_width(outline_w)
    ctx.stroke()

    # Top face (brightest key-lit face)
    draw_poly(ctx, p_top)
    pat_t = cairo.LinearGradient(p_top[0][0], p_top[0][1], p_top[2][0], p_top[2][1])
    pat_t.add_color_stop_rgba(
        0.0, min(1.0, col_top[0] * 1.12), min(1.0, col_top[1] * 1.12), min(1.0, col_top[2] * 1.12), col_top[3] if len(col_top) > 3 else 1.0
    )
    pat_t.add_color_stop_rgba(1.0, col_top[0] * 0.92, col_top[1] * 0.92, col_top[2] * 0.92, col_top[3] if len(col_top) > 3 else 1.0)
    ctx.set_source(pat_t)
    ctx.fill_preserve()
    ctx.set_source_rgba(*outline)
    ctx.set_line_width(outline_w)
    ctx.stroke()

    if rim_highlight:
        # Subtle specular top-front chamfer highlight along top-left & top-right ridges
        ctx.save()
        ctx.new_path()
        ctx.move_to(*p_top[0])
        ctx.line_to(*p_top[1])
        ctx.line_to(*p_top[2])
        ctx.line_to(*p_top[3])
        ctx.close_path()
        ctx.set_source_rgba(1.0, 1.0, 1.0, 0.22)
        ctx.set_line_width(1.6)
        ctx.stroke()
        ctx.restore()

    return p_top, p_left, p_right


def draw_ground_shadow(ctx: cairo.Context, cx: float, cy: float, rx: float, ry: float, strength: float = 0.52):
    ctx.save()
    ctx.translate(cx, cy)
    ctx.scale(1.0, ry / max(1.0, rx))
    pat = cairo.RadialGradient(0, 0, rx * 0.15, 0, 0, rx)
    pat.add_color_stop_rgba(0.0, 0.02, 0.03, 0.04, strength)
    pat.add_color_stop_rgba(0.65, 0.02, 0.03, 0.04, strength * 0.55)
    pat.add_color_stop_rgba(1.0, 0.02, 0.03, 0.04, 0.0)
    ctx.set_source(pat)
    ctx.arc(0, 0, rx, 0, math.tau)
    ctx.fill()
    ctx.restore()


def cell_origin(col: int, row: int):
    return col * CELL_SS, row * CELL_SS


def clip_cell(ctx: cairo.Context, col: int, row: int, pad: int = 8):
    x0, y0 = cell_origin(col, row)
    ctx.rectangle(x0 + pad, y0 + pad, CELL_SS - 2 * pad, CELL_SS - 2 * pad)
    ctx.clip()


# ==============================================================================
# ROW 0 & 1: 11 3D ISOMETRIC CARGO ICONS
# ==============================================================================


def draw_cargo_beams(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 150
    draw_ground_shadow(ctx, cx + 4, cy + 36, 98, 42, 0.55)
    s = 46.0

    # Timber sleepers beneath
    for y_pos in (-1.05, 0.85):
        draw_iso_box(
            ctx, cx, cy, s,
            -1.15, y_pos, -0.35, 1.15, y_pos + 0.3, -0.15,
            (0.68, 0.50, 0.28), (0.50, 0.35, 0.18), (0.36, 0.24, 0.12),
            outline_w=1.8,
        )

    def draw_ibeam(bx0, by0, bz0, bx1, by1, bz1):
        h = bz1 - bz0
        fh = h * 0.24
        # Bottom flange
        draw_iso_box(
            ctx, cx, cy, s, bx0, by0, bz0, bx1, by1, bz0 + fh,
            (0.60, 0.67, 0.76), (0.40, 0.46, 0.55), (0.28, 0.33, 0.41),
            outline_w=1.8,
        )
        # Recessed center web
        inset_x = (bx1 - bx0) * 0.28
        draw_iso_box(
            ctx, cx, cy, s, bx0 + inset_x, by0 + 0.04, bz0 + fh * 0.8, bx1 - inset_x, by1 - 0.04, bz1 - fh * 0.8,
            (0.32, 0.38, 0.46), (0.22, 0.27, 0.35), (0.48, 0.55, 0.65),
            outline_w=1.6, rim_highlight=False,
        )
        # Web stiffener ribs on x1 face
        for ry in (-0.85, -0.1, 0.65):
            draw_iso_box(
                ctx, cx, cy, s, bx1 - inset_x, ry, bz0 + fh, bx1 - 0.02, ry + 0.10, bz1 - fh,
                (0.56, 0.63, 0.72), (0.40, 0.47, 0.56), (0.25, 0.30, 0.38),
                outline_w=1.2, rim_highlight=False,
            )
        # Top flange (crisp bright steel)
        draw_iso_box(
            ctx, cx, cy, s, bx0, by0, bz1 - fh, bx1, by1, bz1,
            (0.76, 0.83, 0.90), (0.50, 0.58, 0.67), (0.34, 0.40, 0.49),
            outline_w=1.9,
        )

    # Twin bottom beams + 1 upper centered beam (back-to-front painter's order!)
    draw_ibeam(-0.85, -1.45, -0.15, -0.05, 1.45, 0.52)
    draw_ibeam(0.08, -1.45, -0.15, 0.88, 1.45, 0.52)
    draw_ibeam(-0.40, -1.38, 0.52, 0.42, 1.38, 1.18)

    # Dark ratchet tie-down strap around bundle
    for sy in (-0.65, 0.55):
        p = [
            iso_project(-0.90, sy, 0.54, cx, cy, s),
            iso_project(-0.42, sy, 1.21, cx, cy, s),
            iso_project(0.45, sy, 1.21, cx, cy, s),
            iso_project(0.92, sy, 0.54, cx, cy, s),
        ]
        ctx.new_path()
        ctx.move_to(*p[0])
        for pt in p[1:]:
            ctx.line_to(*pt)
        ctx.set_source_rgba(0.11, 0.12, 0.14, 0.95)
        ctx.set_line_width(4.5)
        ctx.stroke()
        # Gold ratchet buckle on top
        b0 = iso_project(-0.08, sy - 0.04, 1.21, cx, cy, s)
        b1 = iso_project(0.12, sy + 0.06, 1.23, cx, cy, s)
        ctx.set_source_rgba(0.96, 0.72, 0.22, 1.0)
        ctx.set_line_width(5.5)
        ctx.move_to(*b0)
        ctx.line_to(*b1)
        ctx.stroke()
    ctx.restore()


def draw_cargo_planks(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 150
    draw_ground_shadow(ctx, cx + 2, cy + 36, 98, 42, 0.54)
    s = 46.0

    # Pallet skids
    for ys in (-0.95, 0.70):
        draw_iso_box(
            ctx, cx, cy, s, -1.05, ys, -0.34, 1.05, ys + 0.24, -0.14,
            (0.62, 0.44, 0.24), (0.45, 0.30, 0.15), (0.34, 0.22, 0.10),
            outline_w=1.5,
        )

    # 3 tiers x 3 plank rows stacked neatly (back-to-front)
    tones = [
        ((0.88, 0.66, 0.35), (0.69, 0.47, 0.21), (0.52, 0.34, 0.13)),
        ((0.82, 0.59, 0.30), (0.63, 0.42, 0.18), (0.47, 0.30, 0.11)),
        ((0.92, 0.71, 0.40), (0.72, 0.50, 0.23), (0.54, 0.36, 0.14)),
    ]
    for tier in range(3):
        z0 = -0.14 + tier * 0.34
        z1 = z0 + 0.31
        for col_i in range(3):
            x0 = -0.98 + col_i * 0.66
            x1 = x0 + 0.62
            ct, cl, cr = tones[(tier + col_i) % len(tones)]
            p_top, p_left, _ = draw_iso_box(
                ctx, cx, cy, s, x0, -1.35, z0, x1, 1.35, z1,
                ct, cl, cr, outline_w=1.6,
            )
            # Subtle wood-grain streaks along top face
            if tier == 2:
                ctx.set_source_rgba(0.45, 0.27, 0.08, 0.32)
                ctx.set_line_width(1.2)
                for frac in (0.35, 0.68):
                    g0 = iso_project(x0 + (x1 - x0) * frac, -1.25, z1 + 0.01, cx, cy, s)
                    g1 = iso_project(x0 + (x1 - x0) * frac, 1.25, z1 + 0.01, cx, cy, s)
                    ctx.move_to(*g0)
                    ctx.line_to(*g1)
                    ctx.stroke()

    # Dark steel banding straps
    for sy in (-0.75, 0.65):
        p = [
            iso_project(-1.00, sy, -0.16, cx, cy, s),
            iso_project(-1.00, sy, 0.89, cx, cy, s),
            iso_project(0.99, sy, 0.89, cx, cy, s),
            iso_project(0.99, sy, -0.16, cx, cy, s),
        ]
        ctx.new_path()
        ctx.move_to(*p[0])
        for pt in p[1:]:
            ctx.line_to(*pt)
        ctx.set_source_rgba(0.14, 0.16, 0.19, 0.94)
        ctx.set_line_width(4.2)
        ctx.stroke()
    ctx.restore()


def draw_iso_cylinder_along_y(
    ctx: cairo.Context,
    cx: float,
    cy: float,
    scale: float,
    xc: float,
    zc: float,
    y_back: float,
    y_front: float,
    rad: float,
    body_cols,
    end_outer,
    end_inner=None,
):
    """Draw a 3D isometric cylinder running along the Y axis (front cap faces down-left)."""
    # Tangent perpendicular to Y projection axis in screen space
    dx_y, dy_y = -0.8660254, 0.5  # unit direction of +y
    # Normal perpendicular to projected cylinder axis
    nx, ny = -dy_y, dx_y  # roughly (-0.5, -0.866)
    rx = rad * scale
    ry = rad * scale * 0.92

    fbx, fby = iso_project(xc, y_back, zc, cx, cy, scale)
    ffx, ffy = iso_project(xc, y_front, zc, cx, cy, scale)

    # Cylindrical body polygon
    p0 = (fbx + nx * rx, fby + ny * ry)
    p1 = (ffx + nx * rx, ffy + ny * ry)
    p2 = (ffx - nx * rx, ffy - ny * ry)
    p3 = (fbx - nx * rx, fby - ny * ry)

    draw_poly(ctx, [p0, p1, p2, p3])
    # Cross-cylinder cylindrical shading gradient (bright upper ridge -> mid -> dark underside)
    pat = cairo.LinearGradient(ffx + nx * rx, ffy + ny * ry, ffx - nx * rx, ffy - ny * ry)
    pat.add_color_stop_rgba(0.0, *body_cols[0], 1.0)
    pat.add_color_stop_rgba(0.28, *body_cols[1], 1.0)
    pat.add_color_stop_rgba(0.72, *body_cols[2], 1.0)
    pat.add_color_stop_rgba(1.0, *body_cols[3], 1.0)
    ctx.set_source(pat)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.05, 0.06, 0.08, 0.92)
    ctx.set_line_width(2.0)
    ctx.stroke()

    # Back cap arc hint
    ctx.save()
    ctx.translate(ffx, ffy)
    ctx.rotate(math.radians(-18))
    ctx.scale(0.84, 1.0)
    ctx.arc(0, 0, rad * scale, 0, math.tau)
    ctx.set_source_rgba(*end_outer, 1.0)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.05, 0.06, 0.08, 0.95)
    ctx.set_line_width(2.2)
    ctx.stroke()

    if end_inner is not None:
        ctx.arc(0, 0, rad * scale * 0.64, 0, math.tau)
        ctx.set_source_rgba(*end_inner, 1.0)
        ctx.fill_preserve()
        ctx.set_source_rgba(0.86, 0.56, 0.28, 0.65)
        ctx.set_line_width(1.8)
        ctx.stroke()
    ctx.restore()


def draw_cargo_pipes(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 148
    draw_ground_shadow(ctx, cx, cy + 40, 102, 42, 0.55)
    s = 46.0

    # Timber cradle chocks
    draw_iso_box(
        ctx, cx, cy, s, -1.10, 0.65, -0.35, 1.10, 0.98, -0.10,
        (0.68, 0.49, 0.27), (0.50, 0.34, 0.16), (0.35, 0.23, 0.11),
        outline_w=1.6,
    )

    pipe_body = [
        (0.66, 0.77, 0.87),
        (0.43, 0.56, 0.69),
        (0.24, 0.34, 0.45),
        (0.14, 0.20, 0.28),
    ]
    # Back-to-front + bottom-to-top pyramid of 3 large pipes
    for px_c, pz_c in [(-0.48, 0.26), (0.48, 0.26), (0.0, 1.02)]:
        draw_iso_cylinder_along_y(
            ctx, cx, cy, s, px_c, pz_c, -1.35, 1.35, 0.44,
            pipe_body, (0.54, 0.64, 0.74), (0.09, 0.11, 0.14),
        )
    ctx.restore()


def draw_cargo_parts(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 150
    draw_ground_shadow(ctx, cx + 2, cy + 36, 94, 42, 0.54)
    s = 50.0

    # Rugged steel-blue service parts case
    draw_iso_box(
        ctx, cx, cy, s, -1.0, -0.90, -0.20, 1.0, 0.90, 0.95,
        (0.38, 0.53, 0.68), (0.25, 0.38, 0.52), (0.17, 0.26, 0.37),
        outline_w=2.2,
    )
    # Lid overhanging rim
    draw_iso_box(
        ctx, cx, cy, s, -1.06, -0.96, 0.82, 1.06, 0.96, 1.06,
        (0.56, 0.69, 0.81), (0.36, 0.49, 0.62), (0.24, 0.35, 0.47),
        outline_w=2.0,
    )
    # Brushed steel corner clasp latches on front-left & front-right
    for lx in (-0.60, 0.42):
        draw_iso_box(
            ctx, cx, cy, s, lx, 0.90, 0.62, lx + 0.24, 1.02, 0.96,
            (0.84, 0.88, 0.93), (0.64, 0.69, 0.76), (0.44, 0.49, 0.56),
            outline_w=1.5,
        )
    # Gold/Amber precision gear emblem centered cleanly on front-left face (y = 0.90)
    ex, ey = iso_project(0.0, 0.92, 0.34, cx, cy, s)
    ctx.save()
    ctx.translate(ex, ey)
    ctx.transform(cairo.Matrix(0.866, -0.5, 0.0, 1.0, 0, 0))
    # Dark outer ring halo for high contrast
    ctx.set_source_rgba(0.08, 0.12, 0.16, 0.85)
    for k in range(6):
        ang = k * math.pi / 3.0
        ctx.arc(math.cos(ang) * 16.5, math.sin(ang) * 16.5, 5.2, 0, math.tau)
        ctx.fill()
    ctx.set_source_rgba(0.96, 0.74, 0.22, 1.0)
    for k in range(6):
        ang = k * math.pi / 3.0
        ctx.arc(math.cos(ang) * 16.0, math.sin(ang) * 16.0, 4.2, 0, math.tau)
        ctx.fill()
    ctx.arc(0, 0, 12.5, 0, math.tau)
    ctx.set_line_width(5.8)
    ctx.stroke()
    ctx.arc(0, 0, 5.2, 0, math.tau)
    ctx.set_source_rgba(0.18, 0.25, 0.33, 1.0)
    ctx.fill()
    ctx.restore()
    ctx.restore()


def draw_vertical_drum(ctx: cairo.Context, dx: float, dy: float, w: float, h: float):
    # Ground AO
    draw_ground_shadow(ctx, dx, dy + h * 0.5 + 8, w * 0.66, w * 0.28, 0.48)
    # Drum cylinder body
    rx = w * 0.5
    ry = w * 0.23
    top_y = dy - h * 0.5
    bot_y = dy + h * 0.5

    ctx.new_path()
    ctx.move_to(dx - rx, top_y)
    ctx.line_to(dx - rx, bot_y)
    ctx.curve_to(dx - rx, bot_y + ry * 1.25, dx + rx, bot_y + ry * 1.25, dx + rx, bot_y)
    ctx.line_to(dx + rx, top_y)
    ctx.close_path()

    pat = cairo.LinearGradient(dx - rx, dy, dx + rx, dy)
    pat.add_color_stop_rgba(0.0, 0.58, 0.14, 0.12, 1.0)
    pat.add_color_stop_rgba(0.28, 0.92, 0.30, 0.22, 1.0)
    pat.add_color_stop_rgba(0.42, 0.98, 0.45, 0.32, 1.0)
    pat.add_color_stop_rgba(0.82, 0.65, 0.16, 0.13, 1.0)
    pat.add_color_stop_rgba(1.0, 0.38, 0.08, 0.07, 1.0)
    ctx.set_source(pat)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.06, 0.05, 0.06, 0.92)
    ctx.set_line_width(2.0)
    ctx.stroke()

    # Gold hazard middle band
    band_y0 = dy - h * 0.14
    band_y1 = dy + h * 0.14
    ctx.new_path()
    ctx.move_to(dx - rx + 1, band_y0)
    ctx.curve_to(dx - rx + 1, band_y0 + ry * 1.1, dx + rx - 1, band_y0 + ry * 1.1, dx + rx - 1, band_y0)
    ctx.line_to(dx + rx - 1, band_y1)
    ctx.curve_to(dx + rx - 1, band_y1 + ry * 1.1, dx - rx + 1, band_y1 + ry * 1.1, dx - rx + 1, band_y1)
    ctx.close_path()
    pat_b = cairo.LinearGradient(dx - rx, dy, dx + rx, dy)
    pat_b.add_color_stop_rgba(0.0, 0.66, 0.48, 0.11, 1.0)
    pat_b.add_color_stop_rgba(0.35, 0.98, 0.79, 0.24, 1.0)
    pat_b.add_color_stop_rgba(1.0, 0.54, 0.38, 0.09, 1.0)
    ctx.set_source(pat_b)
    ctx.fill()

    # Embossed rolling ribs
    for rib_y in (dy - h * 0.18, dy + h * 0.18):
        ctx.new_path()
        ctx.move_to(dx - rx, rib_y)
        ctx.curve_to(dx - rx, rib_y + ry * 1.18, dx + rx, rib_y + ry * 1.18, dx + rx, rib_y)
        ctx.set_source_rgba(0.14, 0.06, 0.06, 0.85)
        ctx.set_line_width(3.0)
        ctx.stroke()

    # Top ellipse
    ctx.save()
    ctx.translate(dx, top_y)
    ctx.scale(1.0, ry / rx)
    ctx.arc(0, 0, rx, 0, math.tau)
    pat_t = cairo.LinearGradient(-rx, -rx, rx, rx)
    pat_t.add_color_stop_rgba(0.0, 0.92, 0.35, 0.25, 1.0)
    pat_t.add_color_stop_rgba(1.0, 0.62, 0.16, 0.13, 1.0)
    ctx.set_source(pat_t)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.98, 0.72, 0.60, 0.45)
    ctx.set_line_width(2.0)
    ctx.stroke()
    ctx.arc(0, 0, rx, 0, math.tau)
    ctx.set_source_rgba(0.06, 0.05, 0.06, 0.92)
    ctx.set_line_width(1.8)
    ctx.stroke()
    # White bung cap
    ctx.arc(-rx * 0.36, rx * 0.15, rx * 0.18, 0, math.tau)
    ctx.set_source_rgba(0.92, 0.94, 0.96, 1.0)
    ctx.fill()
    ctx.restore()


def draw_cargo_fuel(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 150
    draw_ground_shadow(ctx, cx, cy + 44, 96, 36, 0.48)
    # Pallet base
    draw_iso_box(
        ctx, cx, cy, 46.0, -1.05, -0.95, -0.45, 1.05, 0.95, -0.25,
        (0.68, 0.49, 0.27), (0.48, 0.33, 0.15), (0.34, 0.22, 0.10),
        outline_w=1.7,
    )
    # Two crisp isometric oil drums back & front
    draw_vertical_drum(ctx, cx - 34, cy - 32, 74, 102)
    draw_vertical_drum(ctx, cx + 32, cy - 8, 76, 106)
    ctx.restore()


def draw_cargo_logs(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 150
    draw_ground_shadow(ctx, cx, cy + 40, 102, 42, 0.56)
    s = 46.0

    bark_cols = [
        (0.56, 0.37, 0.20),
        (0.42, 0.26, 0.13),
        (0.28, 0.17, 0.08),
        (0.18, 0.10, 0.05),
    ]
    # 3 bottom logs, 2 top logs (back-to-front painter's order)
    logs = [
        (-0.66, 0.14),
        (0.0, 0.14),
        (0.66, 0.14),
        (-0.33, 0.72),
        (0.33, 0.72),
    ]
    for lx, lz in logs:
        draw_iso_cylinder_along_y(
            ctx, cx, cy, s, lx, lz, -1.42, 1.42, 0.34,
            bark_cols, (0.87, 0.74, 0.52),
        )
        # Growth ring concentric circles on cut face
        fx, fy = iso_project(lx, 1.42, lz, cx, cy, s)
        ctx.save()
        ctx.translate(fx, fy)
        ctx.rotate(math.radians(-18))
        ctx.scale(0.84, 1.0)
        for ring_f, alpha in ((0.68, 0.45), (0.40, 0.50), (0.16, 0.75)):
            ctx.arc(0, 0, 0.34 * s * ring_f, 0, math.tau)
            ctx.set_source_rgba(0.48, 0.29, 0.13, alpha)
            ctx.set_line_width(1.6)
            ctx.stroke()
        ctx.restore()
    ctx.restore()


def draw_cargo_concrete(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 152
    draw_ground_shadow(ctx, cx, cy + 38, 100, 42, 0.55)
    s = 46.0

    # Timber skids
    draw_iso_box(
        ctx, cx, cy, s, -1.0, -0.95, -0.35, 1.0, -0.68, -0.15,
        (0.62, 0.45, 0.25), (0.45, 0.30, 0.15), (0.32, 0.21, 0.10), outline_w=1.4,
    )
    draw_iso_box(
        ctx, cx, cy, s, -1.0, 0.68, -0.35, 1.0, 0.95, -0.15,
        (0.62, 0.45, 0.25), (0.45, 0.30, 0.15), (0.32, 0.21, 0.10), outline_w=1.4,
    )

    # Bottom heavy concrete slab + Top slab
    for z0, z1 in ((-0.15, 0.42), (0.42, 1.00)):
        draw_iso_box(
            ctx, cx, cy, s, -1.02, -1.15, z0, 1.02, 1.15, z1,
            (0.76, 0.78, 0.81), (0.55, 0.58, 0.62), (0.39, 0.42, 0.46),
            outline_w=2.0,
        )

    # Rebar lifting pockets + bent steel loops protruding from top
    for lx, ly in ((-0.50, -0.50), (0.50, 0.50)):
        draw_iso_box(
            ctx, cx, cy, s, lx - 0.16, ly - 0.16, 0.92, lx + 0.16, ly + 0.16, 1.02,
            (0.28, 0.30, 0.34), (0.20, 0.22, 0.25), (0.15, 0.17, 0.20),
            outline_w=1.2, rim_highlight=False,
        )
        p_a = iso_project(lx - 0.08, ly, 1.0, cx, cy, s)
        p_b = iso_project(lx + 0.08, ly, 1.0, cx, cy, s)
        ctx.new_path()
        ctx.move_to(*p_a)
        ctx.curve_to(p_a[0], p_a[1] - 22, p_b[0], p_b[1] - 22, *p_b)
        ctx.set_source_rgba(0.18, 0.21, 0.25, 1.0)
        ctx.set_line_width(4.2)
        ctx.stroke()
        ctx.set_source_rgba(0.65, 0.70, 0.76, 0.75)
        ctx.set_line_width(1.6)
        ctx.stroke()
    ctx.restore()


def draw_cargo_bricks(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 150
    draw_ground_shadow(ctx, cx, cy + 40, 98, 42, 0.55)
    s = 47.0

    # Pallet base
    draw_iso_box(
        ctx, cx, cy, s, -1.04, -1.04, -0.40, 1.04, 1.04, -0.15,
        (0.72, 0.53, 0.30), (0.53, 0.37, 0.19), (0.37, 0.25, 0.12),
        outline_w=1.7,
    )

    # Stacked individual courses of terracotta bricks for crisp 3D mortar depth
    rng = random.Random(42)
    for row_z in range(4):
        z0 = -0.15 + row_z * 0.30
        z1 = z0 + 0.28
        for bx_i in range(3):
            x0 = -0.98 + bx_i * 0.66
            x1 = x0 + 0.62
            for by_i in range(3):
                y0 = -0.98 + by_i * 0.66
                y1 = y0 + 0.62
                jitter = (rng.random() - 0.5) * 0.08
                draw_iso_box(
                    ctx, cx, cy, s, x0, y0, z0, x1, y1, z1,
                    (min(1.0, 0.84 + jitter), max(0.2, 0.40 + jitter * 0.4), 0.27),
                    (min(1.0, 0.70 + jitter), max(0.15, 0.31 + jitter * 0.4), 0.21),
                    (min(1.0, 0.52 + jitter), max(0.12, 0.22 + jitter * 0.3), 0.15),
                    outline=(0.78, 0.72, 0.64, 0.55),
                    outline_w=1.1,
                    rim_highlight=(row_z == 3),
                )
    ctx.restore()


def draw_cargo_container(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 150
    draw_ground_shadow(ctx, cx, cy + 40, 102, 44, 0.56)
    s = 46.0

    # Deep industrial slate-teal ISO shipping container
    draw_iso_box(
        ctx, cx, cy, s, -0.92, -1.36, -0.25, 0.92, 1.36, 1.05,
        (0.32, 0.56, 0.64), (0.20, 0.39, 0.47), (0.14, 0.28, 0.35),
        outline_w=2.2,
    )
    # Corrugated vertical ribs on X=0.92 side face
    for k in range(-4, 5):
        yc = k * 0.27
        draw_iso_box(
            ctx, cx, cy, s, 0.90, yc - 0.08, -0.14, 0.98, yc + 0.08, 0.94,
            (0.35, 0.60, 0.68), (0.20, 0.40, 0.48), (0.19, 0.37, 0.45),
            outline_w=1.0, rim_highlight=False,
        )
    # Top roof corrugation strips
    for k in range(-4, 5):
        yc = k * 0.27
        p0 = iso_project(-0.80, yc, 1.06, cx, cy, s)
        p1 = iso_project(0.80, yc, 1.06, cx, cy, s)
        ctx.set_source_rgba(0.10, 0.22, 0.28, 0.55)
        ctx.set_line_width(3.0)
        ctx.move_to(*p0)
        ctx.line_to(*p1)
        ctx.stroke()

    # Rear double doors (Y = 1.36 face) vertical lock rods
    for rx in (-0.36, 0.36):
        d0 = iso_project(rx, 1.38, -0.16, cx, cy, s)
        d1 = iso_project(rx, 1.38, 0.98, cx, cy, s)
        ctx.set_source_rgba(0.82, 0.86, 0.90, 0.92)
        ctx.set_line_width(3.0)
        ctx.move_to(*d0)
        ctx.line_to(*d1)
        ctx.stroke()
    # Center door seam
    m0 = iso_project(0.0, 1.37, -0.22, cx, cy, s)
    m1 = iso_project(0.0, 1.37, 1.02, cx, cy, s)
    ctx.set_source_rgba(0.06, 0.09, 0.12, 0.95)
    ctx.set_line_width(2.4)
    ctx.move_to(*m0)
    ctx.line_to(*m1)
    ctx.stroke()
    ctx.restore()


def draw_cargo_bags(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 150
    draw_ground_shadow(ctx, cx, cy + 40, 96, 40, 0.52)
    s = 47.0

    # Pallet base
    draw_iso_box(
        ctx, cx, cy, s, -1.04, -1.00, -0.38, 1.04, 1.00, -0.16,
        (0.69, 0.50, 0.28), (0.50, 0.34, 0.17), (0.36, 0.23, 0.10),
        outline_w=1.6,
    )

    def draw_sack(sx_c, sy_c, sz_c):
        px, py = iso_project(sx_c, sy_c, sz_c, cx, cy, s)
        ctx.save()
        ctx.translate(px, py)
        # Plump rounded sack silhouette
        ctx.new_path()
        ctx.move_to(-38, -5)
        ctx.curve_to(-38, -24, 38, -24, 38, -5)
        ctx.curve_to(40, 14, 30, 24, 0, 26)
        ctx.curve_to(-30, 24, -40, 14, -38, -5)
        ctx.close_path()
        pat = cairo.LinearGradient(-32, -24, 28, 26)
        pat.add_color_stop_rgba(0.0, 0.97, 0.94, 0.87, 1.0)
        pat.add_color_stop_rgba(0.55, 0.86, 0.81, 0.71, 1.0)
        pat.add_color_stop_rgba(1.0, 0.62, 0.56, 0.46, 1.0)
        ctx.set_source(pat)
        ctx.fill_preserve()
        ctx.set_source_rgba(0.08, 0.09, 0.11, 0.92)
        ctx.set_line_width(2.2)
        ctx.stroke()

        # Printed steel-blue & ochre label band across sack
        ctx.new_path()
        ctx.move_to(-22, -9)
        ctx.line_to(22, -9)
        ctx.line_to(20, 6)
        ctx.line_to(-20, 6)
        ctx.close_path()
        ctx.set_source_rgba(0.22, 0.46, 0.66, 0.90)
        ctx.fill()
        ctx.set_source_rgba(0.95, 0.74, 0.24, 0.92)
        ctx.rectangle(-14, -4, 28, 3.5)
        ctx.fill()
        ctx.restore()

    # Stacked sacks back-to-front
    for sx, sy, sz in [(-0.46, -0.42, 0.16), (0.46, -0.42, 0.16), (-0.44, 0.38, 0.20), (0.44, 0.38, 0.20), (0.0, -0.02, 0.78)]:
        draw_sack(sx, sy, sz)
    ctx.restore()


def draw_cargo_generic(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 150
    draw_ground_shadow(ctx, cx, cy + 40, 96, 42, 0.54)
    s = 48.0

    # Inner recessed planks
    draw_iso_box(
        ctx, cx, cy, s, -0.96, -0.96, -0.22, 0.96, 0.96, 1.02,
        (0.75, 0.56, 0.33), (0.56, 0.39, 0.21), (0.41, 0.28, 0.14),
        outline_w=2.0,
    )
    # Outer wood framing battens (top & vertical posts + diagonal X brace)
    # Frame border accent on front-left face (y = 0.96)
    f_pts = [
        iso_project(-0.96, 0.97, -0.22, cx, cy, s),
        iso_project(0.96, 0.97, -0.22, cx, cy, s),
        iso_project(0.96, 0.97, 1.02, cx, cy, s),
        iso_project(-0.96, 0.97, 1.02, cx, cy, s),
    ]
    ctx.set_source_rgba(0.84, 0.65, 0.40, 1.0)
    ctx.set_line_width(7.5)
    ctx.move_to(*f_pts[0])
    ctx.line_to(*f_pts[2])
    ctx.move_to(*f_pts[1])
    ctx.line_to(*f_pts[3])
    ctx.stroke()

    draw_poly(ctx, f_pts)
    ctx.set_source_rgba(0.86, 0.67, 0.41, 1.0)
    ctx.set_line_width(8.0)
    ctx.stroke()

    # Right face frame + diagonal
    r_pts = [
        iso_project(0.97, -0.96, -0.22, cx, cy, s),
        iso_project(0.97, 0.96, -0.22, cx, cy, s),
        iso_project(0.97, 0.96, 1.02, cx, cy, s),
        iso_project(0.97, -0.96, 1.02, cx, cy, s),
    ]
    ctx.set_source_rgba(0.56, 0.40, 0.21, 1.0)
    ctx.set_line_width(7.0)
    ctx.move_to(*r_pts[0])
    ctx.line_to(*r_pts[2])
    ctx.stroke()
    draw_poly(ctx, r_pts)
    ctx.set_line_width(7.5)
    ctx.stroke()

    # Amber cargo manifest plate cleanly affixed to top-left corner of front face
    t0 = iso_project(-0.64, 0.99, 0.46, cx, cy, s)
    t1 = iso_project(-0.14, 0.99, 0.46, cx, cy, s)
    t2 = iso_project(-0.14, 0.99, 0.78, cx, cy, s)
    t3 = iso_project(-0.64, 0.99, 0.78, cx, cy, s)
    draw_poly(ctx, [t0, t1, t2, t3])
    ctx.set_source_rgba(0.95, 0.75, 0.26, 0.98)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.14, 0.10, 0.05, 0.85)
    ctx.set_line_width(1.4)
    ctx.stroke()
    ctx.restore()


# ==============================================================================
# ROW 1: TACTICAL OFFROAD TRUCK CAB, CRANE HOOK, WAREHOUSE, PORTAL, CHECK SEAL
# ==============================================================================


def draw_truck_cab_6x6(ctx: cairo.Context, col: int, row: int):
    """Crisp high-DPI 6x6 offroad truck silhouette (light silver-titanium, works on dark HUDs)."""
    ctx.save()
    clip_cell(ctx, col, row)
    x0, y0 = cell_origin(col, row)
    ctx.translate(x0, y0)

    # Soft ground shadow
    draw_ground_shadow(ctx, 128, 198, 108, 16, 0.46)

    # Chassis rail
    ctx.set_source_rgba(0.56, 0.62, 0.70, 1.0)
    ctx.rectangle(26, 148, 200, 14)
    ctx.fill()

    # Rear flatbed body + side slats
    draw_poly(ctx, [(28, 114), (154, 114), (154, 150), (28, 150)])
    pat_bed = cairo.LinearGradient(28, 114, 28, 150)
    pat_bed.add_color_stop_rgba(0.0, 0.80, 0.84, 0.90, 1.0)
    pat_bed.add_color_stop_rgba(1.0, 0.54, 0.59, 0.67, 1.0)
    ctx.set_source(pat_bed)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.08, 0.10, 0.13, 0.92)
    ctx.set_line_width(2.2)
    ctx.stroke()

    # Headboard / headache rack + vertical exhaust snorkel
    ctx.set_source_rgba(0.70, 0.75, 0.82, 1.0)
    ctx.rectangle(148, 70, 8, 46)
    ctx.fill()
    ctx.rectangle(158, 74, 7, 74)
    ctx.fill()

    # Heavy offroad cab body (facing right)
    draw_poly(ctx, [
        (158, 70),
        (202, 70),
        (222, 102),
        (232, 106),
        (234, 146),
        (158, 146),
    ])
    pat_cab = cairo.LinearGradient(158, 70, 234, 146)
    pat_cab.add_color_stop_rgba(0.0, 0.94, 0.96, 0.98, 1.0)
    pat_cab.add_color_stop_rgba(0.55, 0.78, 0.83, 0.89, 1.0)
    pat_cab.add_color_stop_rgba(1.0, 0.56, 0.62, 0.70, 1.0)
    ctx.set_source(pat_cab)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.08, 0.10, 0.13, 0.95)
    ctx.set_line_width(2.2)
    ctx.stroke()

    # Slanted dark glossy cab window
    draw_poly(ctx, [(168, 79), (199, 79), (213, 104), (168, 104)])
    pat_win = cairo.LinearGradient(168, 79, 213, 104)
    pat_win.add_color_stop_rgba(0.0, 0.14, 0.18, 0.24, 1.0)
    pat_win.add_color_stop_rgba(1.0, 0.26, 0.34, 0.44, 1.0)
    ctx.set_source(pat_win)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.92, 0.96, 1.0, 0.45)
    ctx.set_line_width(1.6)
    ctx.stroke()

    # Amber roof clearance lights + headlight
    ctx.set_source_rgba(0.98, 0.74, 0.22, 1.0)
    ctx.rectangle(166, 63, 24, 6)
    ctx.fill()
    ctx.rectangle(227, 114, 8, 10)
    ctx.fill()

    # Heavy front bullbar bumper
    ctx.set_source_rgba(0.45, 0.50, 0.58, 1.0)
    ctx.rectangle(230, 128, 12, 22)
    ctx.fill()

    # 3 Big deep-tread mud tires (rear tandem + front steer)
    for wx in (54, 114, 198):
        wy = 166
        r_outer = 28
        # Dark outer rubber
        ctx.arc(wx, wy, r_outer, 0, math.tau)
        ctx.set_source_rgba(0.11, 0.13, 0.16, 1.0)
        ctx.fill()
        # Tire rim highlight
        ctx.arc(wx, wy, r_outer - 1.5, 0, math.tau)
        ctx.set_source_rgba(0.48, 0.54, 0.62, 0.85)
        ctx.set_line_width(2.4)
        ctx.stroke()
        # Wheel rim + recessed hub
        ctx.arc(wx, wy, 14, 0, math.tau)
        ctx.set_source_rgba(0.76, 0.80, 0.86, 1.0)
        ctx.fill()
        ctx.arc(wx, wy, 6, 0, math.tau)
        ctx.set_source_rgba(0.24, 0.28, 0.34, 1.0)
        ctx.fill()
    ctx.restore()


def draw_crane_hook(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    x0, y0 = cell_origin(col, row)
    ctx.translate(x0, y0)

    # Cable
    ctx.set_source_rgba(0.72, 0.77, 0.84, 1.0)
    ctx.set_line_width(6.0)
    ctx.move_to(128, 18)
    ctx.line_to(128, 56)
    ctx.stroke()

    # Pulley block with gold hazard stripe accent
    draw_poly(ctx, [(88, 52), (168, 52), (160, 116), (96, 116)])
    pat = cairo.LinearGradient(88, 52, 168, 116)
    pat.add_color_stop_rgba(0.0, 0.96, 0.74, 0.22, 1.0)
    pat.add_color_stop_rgba(1.0, 0.78, 0.54, 0.12, 1.0)
    ctx.set_source(pat)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.06, 0.08, 0.10, 0.95)
    ctx.set_line_width(2.5)
    ctx.stroke()

    # Diagonal hazard bars across pulley block
    ctx.save()
    draw_poly(ctx, [(88, 52), (168, 52), (160, 116), (96, 116)])
    ctx.clip()
    ctx.set_source_rgba(0.12, 0.13, 0.16, 0.88)
    for sx in range(50, 210, 26):
        draw_poly(ctx, [(sx, 48), (sx + 13, 48), (sx - 18, 120), (sx - 31, 120)])
        ctx.fill()
    ctx.restore()

    # Forged steel hook curve
    ctx.new_path()
    ctx.move_to(128, 116)
    ctx.line_to(128, 146)
    ctx.curve_to(164, 146, 168, 212, 122, 216)
    ctx.curve_to(84, 216, 78, 178, 96, 160)
    ctx.set_line_cap(cairo.LINE_CAP_ROUND)
    ctx.set_source_rgba(0.06, 0.08, 0.10, 0.95)
    ctx.set_line_width(22.0)
    ctx.stroke_preserve()
    ctx.set_source_rgba(0.84, 0.88, 0.93, 1.0)
    ctx.set_line_width(15.0)
    ctx.stroke()
    ctx.restore()


def draw_depot_warehouse(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    cx, cy = col * CELL_SS + 128, row * CELL_SS + 162
    draw_ground_shadow(ctx, cx, cy + 36, 98, 40, 0.50)
    s = 46.0
    # Warehouse main walls
    draw_iso_box(
        ctx, cx, cy, s, -1.0, -1.0, -0.25, 1.0, 1.0, 0.72,
        (0.50, 0.56, 0.64), (0.38, 0.43, 0.50), (0.26, 0.30, 0.36),
        outline_w=2.0,
    )
    # Pitched industrial roof overhang (two subtle angled planes approximated cleanly as crisp roof cap)
    draw_iso_box(
        ctx, cx, cy, s, -1.12, -1.12, 0.72, 1.12, 1.12, 0.98,
        (0.92, 0.70, 0.24), (0.72, 0.52, 0.16), (0.54, 0.38, 0.11),
        outline_w=2.0,
    )
    # Loading bay shutter door on front face (y = 1.0)
    draw_iso_box(
        ctx, cx, cy, s, -0.58, 0.98, -0.24, 0.58, 1.04, 0.54,
        (0.20, 0.24, 0.29), (0.14, 0.17, 0.22), (0.10, 0.12, 0.16),
        outline_w=1.6, rim_highlight=False,
    )
    for rz in (-0.06, 0.14, 0.34):
        p0 = iso_project(-0.52, 1.05, rz, cx, cy, s)
        p1 = iso_project(0.52, 1.05, rz, cx, cy, s)
        ctx.set_source_rgba(0.65, 0.72, 0.80, 0.45)
        ctx.set_line_width(2.0)
        ctx.move_to(*p0)
        ctx.line_to(*p1)
        ctx.stroke()
    ctx.restore()


def draw_gateway_portal(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    x0, y0 = cell_origin(col, row)
    ctx.translate(x0, y0)
    # Octagonal tactical tunnel portal arch with dark rim halo for all backgrounds
    ctx.new_path()
    ctx.move_to(56, 206)
    ctx.line_to(56, 102)
    ctx.line_to(96, 56)
    ctx.line_to(160, 56)
    ctx.line_to(200, 102)
    ctx.line_to(200, 206)
    ctx.set_line_cap(cairo.LINE_CAP_SQUARE)
    ctx.set_source_rgba(0.06, 0.10, 0.14, 0.92)
    ctx.set_line_width(24.0)
    ctx.stroke_preserve()
    ctx.set_source_rgba(0.45, 0.82, 0.98, 1.0)
    ctx.set_line_width(13.0)
    ctx.stroke()
    # Double forward chevron with dark halo
    for ox in (-18, 22):
        ctx.new_path()
        ctx.move_to(108 + ox, 102)
        ctx.line_to(144 + ox, 138)
        ctx.line_to(108 + ox, 174)
        ctx.set_line_join(cairo.LINE_JOIN_MITER)
        ctx.set_source_rgba(0.05, 0.08, 0.12, 0.90)
        ctx.set_line_width(21.0)
        ctx.stroke_preserve()
        ctx.set_source_rgba(0.92, 0.97, 1.0, 1.0)
        ctx.set_line_width(12.0)
        ctx.stroke()
    ctx.restore()


def draw_check_seal(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    x0, y0 = cell_origin(col, row)
    ctx.translate(x0 + 128, y0 + 128)
    # Machined octagonal shield
    pts = []
    r = 88.0
    for i in range(8):
        a = math.radians(i * 45 + 22.5)
        pts.append((math.cos(a) * r, math.sin(a) * r))
    draw_poly(ctx, pts)
    pat = cairo.LinearGradient(0, -r, 0, r)
    pat.add_color_stop_rgba(0.0, 0.92, 0.97, 0.94, 1.0)
    pat.add_color_stop_rgba(1.0, 0.68, 0.78, 0.73, 1.0)
    ctx.set_source(pat)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.08, 0.11, 0.10, 0.95)
    ctx.set_line_width(4.0)
    ctx.stroke()
    # Bold checkmark
    ctx.new_path()
    ctx.move_to(-38, 4)
    ctx.line_to(-10, 32)
    ctx.line_to(42, -26)
    ctx.set_line_cap(cairo.LINE_CAP_ROUND)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.set_source_rgba(0.09, 0.13, 0.11, 1.0)
    ctx.set_line_width(16.0)
    ctx.stroke()
    ctx.restore()


# ==============================================================================
# ROW 2: BEVELED WRC RALLY TURN ARROWS, PADLOCK, COMPASS ARROW, RADIAL GLOW
# ==============================================================================


def draw_beveled_arrow_shape(ctx: cairo.Context, pts):
    """Draw a bright white/silver 3D-beveled arrow suitable for clean ImU32 vertex tinting."""
    # Soft dark drop shadow
    ctx.save()
    ctx.translate(3, 5)
    draw_poly(ctx, pts)
    ctx.set_source_rgba(0.02, 0.03, 0.04, 0.65)
    ctx.fill()
    ctx.restore()

    draw_poly(ctx, pts)
    pat = cairo.LinearGradient(0, 24, 0, 224)
    pat.add_color_stop_rgba(0.0, 1.0, 1.0, 1.0, 1.0)
    pat.add_color_stop_rgba(0.55, 0.93, 0.94, 0.96, 1.0)
    pat.add_color_stop_rgba(1.0, 0.76, 0.79, 0.84, 1.0)
    ctx.set_source(pat)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.10, 0.11, 0.14, 0.85)
    ctx.set_line_width(3.0)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.stroke()


def draw_rally_arrows(ctx: cairo.Context, row: int):
    # (0,2) Straight
    ctx.save()
    clip_cell(ctx, 0, row)
    x0, y0 = cell_origin(0, row)
    ctx.translate(x0, y0)
    draw_beveled_arrow_shape(
        ctx,
        [(128, 34), (192, 108), (150, 108), (150, 218), (106, 218), (106, 108), (64, 108)],
    )
    ctx.restore()

    # (1,2) Left (90 deg L)
    ctx.save()
    clip_cell(ctx, 1, row)
    x0, y0 = cell_origin(1, row)
    ctx.translate(x0, y0)
    draw_beveled_arrow_shape(
        ctx,
        [
            (36, 98),
            (104, 42),
            (104, 78),
            (168, 78),
            (196, 106),
            (196, 218),
            (152, 218),
            (152, 120),
            (104, 120),
            (104, 154),
        ],
    )
    ctx.restore()

    # (2,2) Right (90 deg mirrored)
    ctx.save()
    clip_cell(ctx, 2, row)
    x0, y0 = cell_origin(2, row)
    ctx.translate(x0, y0)
    draw_beveled_arrow_shape(
        ctx,
        [
            (220, 98),
            (152, 154),
            (152, 120),
            (104, 120),
            (104, 218),
            (60, 218),
            (60, 106),
            (88, 78),
            (152, 78),
            (152, 42),
        ],
    )
    ctx.restore()

    # (3,2) SharpLeft (hairpin hooked down-left)
    ctx.save()
    clip_cell(ctx, 3, row)
    x0, y0 = cell_origin(3, row)
    ctx.translate(x0, y0)
    draw_beveled_arrow_shape(
        ctx,
        [
            (46, 198),
            (38, 120),
            (66, 146),
            (132, 62),
            (176, 62),
            (204, 94),
            (204, 218),
            (160, 218),
            (160, 108),
            (146, 108),
            (96, 172),
            (126, 196),
        ],
    )
    ctx.restore()

    # (4,2) SharpRight (hairpin mirrored down-right)
    ctx.save()
    clip_cell(ctx, 4, row)
    x0, y0 = cell_origin(4, row)
    ctx.translate(x0, y0)
    draw_beveled_arrow_shape(
        ctx,
        [
            (210, 198),
            (130, 196),
            (160, 172),
            (110, 108),
            (96, 108),
            (96, 218),
            (52, 218),
            (52, 94),
            (80, 62),
            (124, 62),
            (190, 146),
            (218, 120),
        ],
    )
    ctx.restore()


def draw_padlock(ctx: cairo.Context, col: int, row: int):
    ctx.save()
    clip_cell(ctx, col, row)
    x0, y0 = cell_origin(col, row)
    ctx.translate(x0, y0)
    # Shackle
    ctx.new_path()
    ctx.move_to(84, 114)
    ctx.line_to(84, 82)
    ctx.arc(128, 82, 44, math.pi, math.tau)
    ctx.line_to(172, 114)
    ctx.set_source_rgba(0.95, 0.96, 0.98, 1.0)
    ctx.set_line_width(22.0)
    ctx.stroke()

    # Chamfered lock body
    draw_poly(ctx, [(64, 110), (192, 110), (200, 118), (200, 212), (192, 220), (64, 220), (56, 212), (56, 118)])
    pat = cairo.LinearGradient(56, 110, 200, 220)
    pat.add_color_stop_rgba(0.0, 1.0, 1.0, 1.0, 1.0)
    pat.add_color_stop_rgba(1.0, 0.78, 0.81, 0.86, 1.0)
    ctx.set_source(pat)
    ctx.fill_preserve()
    ctx.set_source_rgba(0.08, 0.09, 0.11, 0.90)
    ctx.set_line_width(3.0)
    ctx.stroke()

    # Keyhole cutout
    ctx.arc(128, 154, 15, 0, math.tau)
    ctx.set_source_rgba(0.10, 0.11, 0.14, 1.0)
    ctx.fill()
    draw_poly(ctx, [(121, 160), (135, 160), (139, 192), (117, 192)])
    ctx.fill()
    ctx.restore()


def draw_compass_arrow(ctx: cairo.Context, col: int, row: int):
    """3D faceted directional chevron (white/silver tintable) with dark rim halo."""
    ctx.save()
    clip_cell(ctx, col, row)
    x0, y0 = cell_origin(col, row)
    ctx.translate(x0, y0)
    # Dark outer contour
    draw_poly(ctx, [(128, 22), (218, 214), (128, 174), (38, 214)])
    ctx.set_source_rgba(0.04, 0.05, 0.07, 0.95)
    ctx.set_line_width(14.0)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.stroke()

    # Left bright facet
    draw_poly(ctx, [(128, 26), (128, 170), (42, 210)])
    ctx.set_source_rgba(1.0, 1.0, 1.0, 1.0)
    ctx.fill()
    # Right shaded facet
    draw_poly(ctx, [(128, 26), (214, 210), (128, 170)])
    ctx.set_source_rgba(0.76, 0.81, 0.87, 1.0)
    ctx.fill()
    # Crisp edge highlight
    draw_poly(ctx, [(128, 26), (214, 210), (128, 170), (42, 210)])
    ctx.set_source_rgba(1.0, 1.0, 1.0, 0.80)
    ctx.set_line_width(2.0)
    ctx.stroke()
    ctx.restore()


# ==============================================================================
# ROW 3 & BOTTOM HALF: LIGHTING OVERLAYS & TACTILE PANEL SURFACE TEXTURES
# ==============================================================================


def generate_row3_and_surfaces(atlas: Image.Image):
    px = atlas.load()

    # (7,2) GlowSoft -> x=[1792..2048), y=[512..768)
    gx0, gy0 = 7 * CELL_SS, 2 * CELL_SS
    for dy in range(CELL_SS):
        ny = (dy + 0.5) / CELL_SS * 2.0 - 1.0
        for dx in range(CELL_SS):
            nx = (dx + 0.5) / CELL_SS * 2.0 - 1.0
            r2 = nx * nx + ny * ny
            if r2 >= 0.96:
                a = 0
            else:
                fade = max(0.0, 1.0 - r2 / 0.96)
                a = int(255 * (fade * fade) * math.exp(-r2 * 3.8))
            px[gx0 + dx, gy0 + dy] = (255, 255, 255, a)

    # Row 3 (y=[768..1024)): 4 strips of 512x256
    y_r3 = 3 * CELL_SS

    # 3A: HazardStripe (x=0..512, y=768..1024) - smooth anti-aliased 45-deg white stripes
    for dy in range(CELL_SS):
        for dx in range(512):
            u = ((dx + dy) % 32) / 32.0
            # smooth stripe between u=0.05..0.45
            dist = min(abs(u - 0.25), 1.0 - abs(u - 0.25))
            cov = max(0.0, min(1.0, (0.22 - dist) * 16.0))
            px[dx, y_r3 + dy] = (255, 255, 255, int(255 * cov))

    # 3B: TopBevelGlint (x=512..1024, y=768..1024) - horizontal specular sheen tapering to edges
    for dy in range(CELL_SS):
        vy = dy / float(CELL_SS - 1)
        y_falloff = math.exp(-vy * 7.5) * (1.0 - vy)
        for dx in range(512):
            vx = dx / 511.0 * 2.0 - 1.0
            x_falloff = max(0.0, 1.0 - vx * vx) ** 1.3
            a = int(255 * y_falloff * x_falloff)
            px[512 + dx, y_r3 + dy] = (255, 255, 255, a)

    # 3C: LeftAccentGlow (x=1024..1536, y=768..1024) - left edge bleed decaying rightwards
    for dy in range(CELL_SS):
        vy = dy / float(CELL_SS - 1) * 2.0 - 1.0
        y_env = max(0.0, 1.0 - abs(vy) ** 2.6)
        for dx in range(512):
            vx = dx / 511.0
            x_env = ((1.0 - vx) ** 2.8) * math.exp(-vx * 2.2)
            a = int(255 * y_env * x_env)
            px[1024 + dx, y_r3 + dy] = (255, 255, 255, a)

    # 3D: TopoHeaderAccent (x=1536..2048, y=768..1024) - fine topo contours + hairlines
    surf_hdr = cairo.ImageSurface(cairo.FORMAT_ARGB32, 512, CELL_SS)
    ch = cairo.Context(surf_hdr)
    ch.set_source_rgba(1.0, 1.0, 1.0, 0.22)
    ch.set_line_width(1.6)
    for ring_i in range(6):
        cx_t, cy_t = 370 + (ring_i % 2) * 35, 118 + (ring_i // 2) * 12
        ch.save()
        ch.translate(cx_t, cy_t)
        ch.scale(1.6, 0.65)
        ch.arc(0, 0, 28 + ring_i * 22, 0, math.tau)
        ch.stroke()
        ch.restore()
    # Micro engineering crosshairs
    ch.set_source_rgba(1.0, 1.0, 1.0, 0.30)
    ch.set_line_width(1.4)
    for gx in (48, 180, 312, 464):
        ch.move_to(gx - 6, 128)
        ch.line_to(gx + 6, 128)
        ch.move_to(gx, 122)
        ch.line_to(gx, 134)
        ch.stroke()
    hdr_pil = surface_to_pil_fast(surf_hdr)
    atlas.paste(hdr_pil, (1536, y_r3))

    # Bottom Half (y=1024..2048): TWO 1024x1024 MATERIAL SURFACE SWATCHES
    # Left: PanelSurfaceCarbon (0..1024, 1024..2048) -> Rich tactile carbon-twill + brushed gunmetal grain
    surf_carbon = Image.new("RGBA", (1024, 1024))
    cp = surf_carbon.load()
    for y in range(1024):
        vf = y / 1023.0
        base_v = 23.0 - vf * 8.0
        for x in range(1024):
            # Crisp 2x2 diagonal carbon twill weave (16px pitch at 2x SS -> 8px crisp at 1x)
            tx = x >> 2
            ty = y >> 2
            diag = (tx + ty) & 3
            weave = 6.2 if diag < 2 else -4.2
            # Subtle brushed horizontal tooth
            grain = ((x * 13 + y * 29) & 7) * 0.42 - 1.5
            v = base_v + weave + grain
            r = max(8, min(52, int(v * 0.92)))
            g = max(9, min(56, int(v * 1.00)))
            b = max(12, min(64, int(v * 1.16)))
            cp[x, y] = (r, g, b, 255)
    atlas.paste(surf_carbon, (0, 1024))

    # Right: PanelSurfaceTopo (1024..2048, 1024..2048) -> Matte slate + subtle contour elevation rings
    surf_topo_c = cairo.ImageSurface(cairo.FORMAT_ARGB32, 1024, 1024)
    ct = cairo.Context(surf_topo_c)
    pat_bg = cairo.LinearGradient(0, 0, 0, 1024)
    pat_bg.add_color_stop_rgba(0.0, 0.082, 0.092, 0.112, 1.0)
    pat_bg.add_color_stop_rgba(0.5, 0.064, 0.072, 0.090, 1.0)
    pat_bg.add_color_stop_rgba(1.0, 0.048, 0.055, 0.068, 1.0)
    ct.set_source(pat_bg)
    ct.rectangle(0, 0, 1024, 1024)
    ct.fill()

    # Subtle micro dot-grid
    ct.set_source_rgba(0.75, 0.82, 0.92, 0.055)
    for gy in range(16, 1024, 32):
        for gx in range(16, 1024, 32):
            ct.rectangle(gx - 1, gy - 1, 2, 2)
    ct.fill()

    # Organic topographic elevation lines using harmonic perturbations
    ct.set_line_width(1.7)
    centers = [(280, 260), (790, 740), (760, 220)]
    for cx_p, cy_p in centers:
        for ring in range(1, 14):
            rad = ring * 34.0
            ct.new_path()
            steps = 72
            for s_i in range(steps + 1):
                ang = s_i / steps * math.tau
                wobble = (
                    math.sin(ang * 3.0 + ring * 0.4) * 14.0
                    + math.cos(ang * 5.0 - ring * 0.3) * 7.0
                )
                rr = rad + wobble
                px_r = cx_p + math.cos(ang) * rr * 1.25
                py_r = cy_p + math.sin(ang) * rr * 0.90
                if s_i == 0:
                    ct.move_to(px_r, py_r)
                else:
                    ct.line_to(px_r, py_r)
            alpha = 0.085 if (ring % 4 == 0) else 0.042
            ct.set_source_rgba(0.72, 0.82, 0.94, alpha)
            ct.stroke()
    topo_pil = surface_to_pil_fast(surf_topo_c)
    # Add light matte tactile grain so flat spots feel physical
    tp = topo_pil.load()
    for y in range(1024):
        for x in range(1024):
            r, g, b, a = tp[x, y]
            n = ((x * 17 + y * 31) & 3) - 1
            tp[x, y] = (max(0, r + n), max(0, g + n), max(0, b + n), a)
    atlas.paste(topo_pil, (1024, 1024))


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    out_path = root / "data" / "hud_atlas.png"
    out_path.parent.mkdir(parents=True, exist_ok=True)

    # Render Rows 0..2 sprites via Pycairo
    surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, CANVAS_SS, CANVAS_SS)
    ctx = cairo.Context(surf)
    ctx.set_antialias(cairo.ANTIALIAS_BEST)

    # Row 0: Cargo 0..7
    draw_cargo_beams(ctx, 0, 0)
    draw_cargo_planks(ctx, 1, 0)
    draw_cargo_pipes(ctx, 2, 0)
    draw_cargo_parts(ctx, 3, 0)
    draw_cargo_fuel(ctx, 4, 0)
    draw_cargo_logs(ctx, 5, 0)
    draw_cargo_concrete(ctx, 6, 0)
    draw_cargo_bricks(ctx, 7, 0)

    # Row 1: Cargo 8..10 + Tactical sprites
    draw_cargo_container(ctx, 0, 1)
    draw_cargo_bags(ctx, 1, 1)
    draw_cargo_generic(ctx, 2, 1)
    draw_truck_cab_6x6(ctx, 3, 1)
    draw_crane_hook(ctx, 4, 1)
    draw_depot_warehouse(ctx, 5, 1)
    draw_gateway_portal(ctx, 6, 1)
    draw_check_seal(ctx, 7, 1)

    # Row 2: Rally arrows + Padlock + CompassArrow
    draw_rally_arrows(ctx, 2)
    draw_padlock(ctx, 5, 2)
    draw_compass_arrow(ctx, 6, 2)

    atlas_ss = surface_to_pil_fast(surf)
    generate_row3_and_surfaces(atlas_ss)

    # Crisp 2x Lanczos downsample to 1024x1024
    atlas = atlas_ss.resize((FINAL_SIZE, FINAL_SIZE), Image.Resampling.LANCZOS)
    atlas.save(out_path, "PNG", optimize=True)
    print(f"Generated {out_path} ({os.path.getsize(out_path)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
