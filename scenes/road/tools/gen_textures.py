#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Procedural texture generator for the "Sweet Hollow Ct" road scene.

Everything in scenes/road/textures/ is generated from scratch here with numpy +
Pillow (no external images, no downloads).  All tileable maps are periodic by
construction: FFT-filtered spectral noise, torus-wrapped Voronoi cells and
wrapped rasterisation of strokes/specks.  Base colours are albedo-like sRGB
values (no baked sun lighting; only small form/ambient shading).

Usage (from the repository root):
    <python> scenes/road/tools/gen_textures.py                 # everything + contact sheet
    <python> scenes/road/tools/gen_textures.py grass asphalt   # selected tileable maps
    <python> scenes/road/tools/gen_textures.py signs leaves contact

Tileable albedo maps (all wrap in U and V):
    1024: grass, asphalt, sidewalk, hay
    512 : brick_red, brick_light, clapboard_white, clapboard_cream, roof_orange,
          roof_dark, stone, rubble_brick, rubble_concrete, rubble_dark,
          wood_planks, metal_white, gun_metal, bark
Alpha atlas:
    leaves.png  1024x1024 RGBA, 2x2 cells of 512 (dense leaf sprigs, clean gutter)
Sign plates / decals (not tileable, opaque RGB unless noted):
    keep_back.png 768x160 (mirrored KEEP BACK), street_sign.png 640x112,
    stop_sign.png 256x256 RGBA octagon, hardware_sign.png 768x128,
    gun_label.png 256x128 RGBA stencil decal
Optional tangent-space normal maps (derived from each material's height field,
OpenGL/+Y-up, subtle strength):
    brick_red_n, clapboard_white_n, stone_n (512); hay_n, sidewalk_n, asphalt_n (1024)
Overview:
    _contact_sheet.png (labelled sheet of every output)

Sign lettering uses Impact / Arial Bold from C:/Windows/Fonts when present and
falls back to Pillow's bundled DejaVuSans-Bold.  Fully deterministic: a full run
regenerates byte-identical PNGs in ~40 s on the dev machine.  The printed
"seam=(x,y)" figure is the wrap-edge step divided by the 99.5th percentile of
interior neighbour steps (<= ~1.1 means no visible seam, including maps whose
tile edge deliberately falls on a joint or shadow line).
"""
from __future__ import annotations

import math
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
TEX = ROOT / "textures"


# ---------------------------------------------------------------------------
# Basic helpers
# ---------------------------------------------------------------------------

def smoothstep(e0, e1, x):
    """Hermite step; works with e0 > e1 for a falling edge."""
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def lerp(a, b, t):
    return a + (b - a) * t


def rgb(*c):
    return np.array(c, dtype=np.float32)


def norm01(a, lo=None, hi=None):
    a = np.asarray(a, np.float32)
    if lo is None:
        lo = float(a.min())
    if hi is None:
        hi = float(a.max())
    return np.clip((a - lo) / (hi - lo + 1e-9), 0.0, 1.0)


def ramp(t, stops):
    """Piecewise-linear colour ramp. t: array in [0,1]; stops: [(pos,(r,g,b)), ...]."""
    t = np.clip(np.asarray(t, np.float32), 0.0, 1.0)
    ps = np.array([s[0] for s in stops], dtype=np.float32)
    cs = np.array([s[1] for s in stops], dtype=np.float32)
    out = np.empty(t.shape + (3,), dtype=np.float32)
    for c in range(3):
        out[..., c] = np.interp(t, ps, cs[:, c])
    return out


def _freq_grid(h, w):
    fy = np.fft.fftfreq(h)[:, None] * h   # cycles per tile
    fx = np.fft.rfftfreq(w)[None, :] * w
    return fy, fx


def soft_noise(h, w, rng, beta=1.8, fmin=1.0, fmax=None, aniso=(1.0, 1.0)):
    """Periodic, zero-mean, unit-std spectral noise.

    aniso=(ax, ay): effective frequency sqrt((fx*ax)^2 + (fy*ay)^2).
    aniso=(0.2, 1) -> vertically elongated streaks, (1, 0.2) -> horizontal.
    """
    fy, fx = _freq_grid(h, w)
    f = np.sqrt((fx * aniso[0]) ** 2 + (fy * aniso[1]) ** 2)
    amp = np.zeros_like(f)
    mask = f >= fmin
    if fmax is not None:
        mask &= f <= fmax
    amp[mask] = f[mask] ** (-beta)
    amp[0, 0] = 0.0
    white = rng.standard_normal((h, w)).astype(np.float32)
    out = np.fft.irfft2(np.fft.rfft2(white) * amp, s=(h, w)).astype(np.float32)
    out -= out.mean()
    s = out.std()
    if s > 1e-9:
        out /= s
    return out


def blur(a, sigma):
    """Periodic Gaussian blur through FFT; 2D or HxWxC."""
    if sigma <= 0:
        return np.asarray(a, np.float32)
    a = np.asarray(a, np.float32)
    if a.ndim == 3:
        return np.stack([blur(a[..., c], sigma) for c in range(a.shape[-1])], axis=-1)
    h, w = a.shape
    ky = np.fft.fftfreq(h)[:, None]
    kx = np.fft.rfftfreq(w)[None, :]
    g = np.exp(-2.0 * (math.pi ** 2) * (sigma ** 2) * (kx * kx + ky * ky))
    return np.fft.irfft2(np.fft.rfft2(a) * g, s=(h, w)).astype(np.float32)


def torus_blob(h, w, cx, cy, sx, sy, ang=0.0):
    """Soft elongated blob on a torus. cx,cy in [0,1); sx,sy in pixels."""
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    dx = (xx + 0.5) / w - cx
    dx -= np.round(dx)
    dx *= w
    dy = (yy + 0.5) / h - cy
    dy -= np.round(dy)
    dy *= h
    ca, sa = math.cos(ang), math.sin(ang)
    xr = dx * ca + dy * sa
    yr = -dx * sa + dy * ca
    return np.exp(-(xr * xr / (2.0 * sx * sx) + yr * yr / (2.0 * sy * sy))).astype(np.float32)


def torus_voronoi(h, w, n, rng, aniso=(1.0, 1.0), warp_x=None, warp_y=None,
                  jitter=1.0):
    """Periodic Voronoi.  Returns (d1, d2, cell_id), distances scaled by sqrt(n)."""
    pts = rng.random((n, 2))
    # stratify a little for nicer cell-size distribution
    if jitter < 1.0:
        g = int(math.ceil(math.sqrt(n)))
        gx = (np.arange(n) % g + 0.5) / g
        gy = (np.arange(n) // g + 0.5) / max(1, math.ceil(n / g))
        perm = rng.permutation(n)
        pts = np.stack([gx[perm], gy[perm]], axis=1)
        pts = (pts + rng.normal(0, 0.35 / g * jitter, (n, 2))) % 1.0
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    u = (xx + 0.5) / w
    v = (yy + 0.5) / h
    if warp_x is not None:
        u = u + warp_x
    if warp_y is not None:
        v = v + warp_y
    d1 = np.full((h, w), 1e9, np.float32)
    d2 = np.full((h, w), 1e9, np.float32)
    cid = np.zeros((h, w), np.int32)
    for i in range(n):
        px, py = pts[i]
        dx = np.abs(u - px)
        dx = np.minimum(dx, 1.0 - dx) * aniso[0]
        dy = np.abs(v - py)
        dy = np.minimum(dy, 1.0 - dy) * aniso[1]
        d = np.sqrt(dx * dx + dy * dy).astype(np.float32)
        closer = d < d1
        d2 = np.where(closer, d1, np.minimum(d2, d))
        cid = np.where(closer, i, cid).astype(np.int32)
        d1 = np.where(closer, d, d1)
    s = math.sqrt(n)
    return d1 * s, d2 * s, cid


def resize_rgba(img, size):
    """Alpha-correct downsample.  Returns float straight RGBA in 0..1."""
    a = np.asarray(img.convert("RGBA"), dtype=np.float32) / 255.0
    pm = a[..., :3] * a[..., 3:4]
    pm_img = Image.fromarray(np.clip(pm * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGB")
    al_img = Image.fromarray(np.clip(a[..., 3] * 255.0 + 0.5, 0, 255).astype(np.uint8), "L")
    pm2 = np.asarray(pm_img.resize(size, Image.LANCZOS), dtype=np.float32) / 255.0
    a2 = np.asarray(al_img.resize(size, Image.LANCZOS), dtype=np.float32) / 255.0
    out = np.zeros((size[1], size[0], 4), np.float32)
    out[..., 3] = a2
    np.divide(pm2, a2[..., None], out=out[..., :3], where=a2[..., None] > 1e-5)
    return out


def composite_rgba(base, rgba, alpha_scale=1.0):
    """Alpha-over a float RGBA (0..1, straight) onto float RGB (0..255)."""
    a = np.clip(rgba[..., 3:4] * alpha_scale, 0.0, 1.0)
    return base * (1.0 - a) + rgba[..., :3] * 255.0 * a


def _wrap_offsets(v, r, S):
    offs = [0.0]
    if v < r + 1.5:
        offs.append(float(S))
    if v > S - r - 1.5:
        offs.append(float(-S))
    return offs


def scatter_specks(rgb, rng, count, palette, size_range=(0.6, 1.8),
                   alpha_range=(0.35, 1.0), ss=2, oval=(1.0, 1.0), soft=False):
    """Scatter anti-aliased specks/pebbles (periodic) onto an RGB float array."""
    h, w = rgb.shape[:2]
    S = w * ss
    overlay = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(overlay)
    for _ in range(count):
        x = rng.uniform(0, S)
        y = rng.uniform(0, S)
        r = rng.uniform(*size_range) * ss
        col = palette[rng.integers(len(palette))]
        a = int(round(255 * rng.uniform(*alpha_range)))
        rx = r * oval[0]
        ry = r * oval[1]
        for ox in _wrap_offsets(x, rx, S):
            for oy in _wrap_offsets(y, ry, S):
                d.ellipse((x + ox - rx, y + oy - ry, x + ox + rx, y + oy + ry),
                          fill=(int(col[0]), int(col[1]), int(col[2]), a))
    ov = resize_rgba(overlay, (w, h))
    if soft:
        ov = np.concatenate([blur(ov[..., :3] * ov[..., 3:4], 0.6), ov[..., 3:4]], axis=-1)
    return composite_rgba(rgb, ov)


def draw_wrapped_line(draw, S, pts, fill, width):
    xs = [p[0] for p in pts]
    ys = [p[1] for p in pts]
    pad = width + 8
    for ox in (-S, 0, S):
        if max(xs) + ox < -pad or min(xs) + ox > S + pad:
            continue
        for oy in (-S, 0, S):
            if max(ys) + oy < -pad or min(ys) + oy > S + pad:
                continue
            draw.line([(p[0] + ox, p[1] + oy) for p in pts], fill=fill,
                      width=width, joint="curve")


def crack_walk(rng, start, steps, step, angle, wobble=0.32, kink=0.10):
    pts = [tuple(start)]
    ang = angle
    for _ in range(steps):
        ang += rng.normal(0.0, wobble)
        if rng.random() < kink:
            ang += rng.normal(0.0, 0.6)
        pts.append((pts[-1][0] + math.cos(ang) * step,
                    pts[-1][1] + math.sin(ang) * step))
    return pts


def draw_cracks(size, rng, cracks, ss=2, blur_px=0.35):
    """Rasterise wrapped cracks. cracks: list of dicts(pts,width,val). Returns float mask HxW 0..1."""
    S = size * ss
    img = Image.new("L", (S, S), 0)
    d = ImageDraw.Draw(img)
    for c in cracks:
        draw_wrapped_line(d, S, c["pts"], int(255 * c.get("val", 1.0)),
                          max(1, int(round(c.get("width", 1.0) * ss))))
    m = np.asarray(img.resize((size, size), Image.LANCZOS), dtype=np.float32) / 255.0
    if blur_px > 0:
        m = blur(m, blur_px)
    return np.clip(m, 0.0, 1.0)


def normal_from_height(height, strength=2.0):
    """OpenGL-style tangent-space normal map (+Y up in texture) from a height field.

    Row index grows downward, so dH/drow is the negative of dH/dv_up; the green
    channel therefore uses +dH/drow.  Periodic central differences.
    """
    h = np.asarray(height, np.float32)
    gx = (np.roll(h, -1, axis=1) - np.roll(h, 1, axis=1)) * 0.5
    gy = (np.roll(h, -1, axis=0) - np.roll(h, 1, axis=0)) * 0.5
    nx = -gx * strength
    ny = gy * strength
    nz = np.ones_like(h)
    ln = np.sqrt(nx * nx + ny * ny + nz * nz)
    n = np.stack([nx / ln, ny / ln, nz / ln], axis=-1)
    return (n * 0.5 + 0.5) * 255.0


def save_rgb(name, arr):
    a = np.clip(arr + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(a, "RGB").save(TEX / name)


def save_rgba(name, arr):
    a = np.clip(arr + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(a, "RGBA").save(TEX / name)


def seam_ratio(arr):
    """Wrap-edge step relative to the 97th percentile of all interior row/column steps.

    A seamless tile should have a wrap step no larger than the steps that occur
    naturally inside the texture (a structural edge such as a clapboard shadow or
    a mortar joint repeats at the tile boundary, so comparing against the *mean*
    interior step of mostly smooth areas would be misleading). Values <= ~1.1
    are healthy; values above ~1.4 would flag a visible seam.
    """
    a = arr.astype(np.float32)
    ex = float(np.abs(a[:, 0] - a[:, -1]).mean())
    dx = np.abs(a[:, 1:] - a[:, :-1]).mean(axis=(0, 2))
    ref_x = float(np.percentile(dx, 99.5)) + 1e-6
    ey = float(np.abs(a[0] - a[-1]).mean())
    dy = np.abs(a[1:] - a[:-1]).mean(axis=(1, 2))
    ref_y = float(np.percentile(dy, 99.5)) + 1e-6
    return ex / ref_x, ey / ref_y


# ---------------------------------------------------------------------------
# 1. Grass - bright manicured lawn
# ---------------------------------------------------------------------------

def gen_grass(seed=1101, size=1024):
    rng = np.random.default_rng(seed)
    H = W = size

    low = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=12)
    mid = soft_noise(H, W, rng, beta=1.6, fmin=8, fmax=48)
    sun = soft_noise(H, W, rng, beta=2.1, fmin=1, fmax=9)
    base_t = np.clip(0.58 + 0.055 * low + 0.055 * mid + 0.050 * sun, 0.0, 1.0)
    base = ramp(base_t, [
        (0.00, (48, 80, 27)), (0.30, (62, 97, 31)), (0.50, (77, 114, 36)),
        (0.68, (95, 131, 41)), (0.84, (113, 146, 48)), (1.00, (132, 160, 56)),
    ])

    S = 2 * size
    overlay = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(overlay)

    pal_dark = [(44, 78, 25), (50, 86, 27), (56, 92, 29), (60, 96, 30)]
    pal_mid = [(64, 103, 31), (72, 112, 34), (80, 121, 37), (88, 129, 39), (94, 135, 41)]
    pal_bright = [(106, 143, 44), (118, 153, 48), (130, 162, 52), (142, 170, 57), (152, 177, 61)]
    pal_sun = [(168, 186, 72), (180, 192, 80), (190, 197, 86), (160, 174, 68)]
    pal_dry = [(158, 156, 84), (172, 163, 92), (146, 142, 76)]

    def pick_color(q):
        if q < 0.20:
            return pal_dark[rng.integers(len(pal_dark))]
        if q < 0.50:
            return pal_mid[rng.integers(len(pal_mid))]
        if q < 0.83:
            return pal_bright[rng.integers(len(pal_bright))]
        if q < 0.985:
            return pal_sun[rng.integers(len(pal_sun))]
        return pal_dry[rng.integers(len(pal_dry))]

    blades = []  # (brightness_key, x, y, length, lean, bend, width, color)

    def add_blade(x, y, color, length, lean, bend, width, key):
        blades.append((key, x, y, length, lean, bend, width, color))

    # Clumped lawn: each clump fans blades from a small root patch.
    n_clumps = 560
    for _ in range(n_clumps):
        cx = rng.uniform(0, S)
        cy = rng.uniform(0, S)
        ix = int((cx * 0.5) % W)
        iy = int((cy * 0.5) % H)
        sunv = float(np.clip(0.5 + 0.19 * sun[iy, ix] + 0.10 * low[iy, ix], 0.0, 1.0))
        tint = float(rng.normal(0.0, 0.6))
        radius = rng.uniform(8, 26) * 2.0
        lean_base = rng.normal(0.0, 0.20)
        nbl = int(rng.integers(36, 78))
        for _ in range(nbl):
            ang = rng.uniform(0, 2 * math.pi)
            rr = radius * (rng.uniform(0.05, 1.0) ** 0.65)
            bx = cx + math.cos(ang) * rr
            by = cy + math.sin(ang) * rr * 0.8
            L = rng.uniform(11, 30) * 2.0
            lean = lean_base + rng.normal(0.0, 0.30)
            bend = rng.normal(0.0, 0.13)
            width = int(rng.choice([2, 2, 2, 3, 3]))
            v = float(np.clip(sunv + 0.10 * tint + rng.normal(0.0, 0.13), 0.0, 1.0))
            q = float(np.clip(0.60 * v + 0.40 * rng.random(), 0.0, 1.0))
            col = pick_color(q)
            key = {"dark": 0, "mid": 1, "bright": 2, "sun": 3, "dry": 4}[
                "dark" if q < 0.20 else "mid" if q < 0.50 else
                "bright" if q < 0.83 else "sun" if q < 0.985 else "dry"]
            add_blade(bx, by, col, L, lean, bend, width, key + rng.random() * 0.6)

    # Scattered single blades / tufts fill the gaps.
    for _ in range(12000):
        bx = rng.uniform(0, S)
        by = rng.uniform(0, S)
        ix = int((bx * 0.5) % W)
        iy = int((by * 0.5) % H)
        sunv = float(np.clip(0.5 + 0.19 * sun[iy, ix] + 0.10 * low[iy, ix], 0.0, 1.0))
        L = rng.uniform(10, 26) * 2.0
        lean = rng.normal(0.0, 0.42)
        bend = rng.normal(0.0, 0.14)
        v = float(np.clip(sunv + rng.normal(0.0, 0.16), 0.0, 1.0))
        q = float(np.clip(0.60 * v + 0.40 * rng.random(), 0.0, 1.0))
        col = pick_color(q)
        key = 0 if q < 0.20 else 1 if q < 0.50 else 2 if q < 0.83 else 3 if q < 0.985 else 4
        width = int(rng.choice([2, 2, 2, 3, 3]))
        add_blade(bx, by, col, L, lean, bend, width, key + rng.random() * 0.6)

    # A thin top layer of longer sun-catching blades.
    for _ in range(2600):
        bx = rng.uniform(0, S)
        by = rng.uniform(0, S)
        ix = int((bx * 0.5) % W)
        iy = int((by * 0.5) % H)
        sunv = float(np.clip(0.5 + 0.16 * sun[iy, ix] + 0.08 * low[iy, ix], 0.0, 1.0))
        L = rng.uniform(24, 40) * 2.0
        lean = rng.normal(0.0, 0.34)
        bend = rng.normal(0.0, 0.16)
        v = float(np.clip(sunv + rng.normal(0.0, 0.15), 0.0, 1.0))
        q = float(np.clip(0.66 * v + 0.34 * rng.random(), 0.0, 1.0))
        col = pal_sun[rng.integers(len(pal_sun))] if q > 0.62 else pal_bright[rng.integers(len(pal_bright))]
        key = 3 + rng.random() * 0.5 if q > 0.62 else 2 + rng.random() * 0.5
        add_blade(bx, by, col, L, lean, bend, 2, key)

    # Short dense under-tuft blades first, then taller bright blades.
    blades.sort(key=lambda b: b[0] + (0.35 if b[3] > 40 else 0.0))

    for (_, x, y, L, lean, bend, width, col) in blades:
        dx = math.sin(lean)
        dy = -math.cos(lean)
        nx = math.cos(lean)
        ny = math.sin(lean)
        mx = x + dx * L * 0.55 + nx * bend * L
        my = y + dy * L * 0.55 + ny * bend * L
        tx = x + dx * L + nx * bend * L * 1.7
        ty = y + dy * L + ny * bend * L * 1.7
        pad = L * 0.5 + width + 6
        for ox in (-S, 0, S):
            if max(x, tx) + ox < -pad or min(x, tx) + ox > S + pad:
                continue
            for oy in (-S, 0, S):
                if max(y, ty) + oy < -pad or min(y, ty) + oy > S + pad:
                    continue
                d.line([(x + ox, y + oy), (mx + ox, my + oy), (tx + ox, ty + oy)],
                       fill=(col[0], col[1], col[2], 255), width=width, joint="curve")

    ov = resize_rgba(overlay, (size, size))
    arr = composite_rgba(base, ov)

    # Gentle final tuning: warm sunlit patches + fine grain, keep it green.
    arr *= 1.0 + 0.022 * sun[..., None] * np.array([0.9, 1.0, 0.45], np.float32)
    arr += rng.normal(0.0, 1.8, (H, W, 1)).astype(np.float32)
    return arr, None


# ---------------------------------------------------------------------------
# 2. Asphalt
# ---------------------------------------------------------------------------

def gen_asphalt(seed=2202, size=1024):
    rng = np.random.default_rng(seed)
    H = W = size

    low = soft_noise(H, W, rng, beta=2.2, fmin=1, fmax=7)
    mid = soft_noise(H, W, rng, beta=1.9, fmin=5, fmax=42)
    fine = soft_noise(H, W, rng, beta=1.1, fmin=40, fmax=260)
    grain = soft_noise(H, W, rng, beta=0.45, fmin=120, fmax=512)

    v = np.clip(0.50 + 0.032 * low + 0.030 * mid + 0.032 * fine + 0.038 * grain, 0.0, 1.0)
    arr = ramp(v, [
        (0.00, (44, 45, 46)), (0.25, (63, 64, 65)), (0.42, (78, 79, 80)),
        (0.52, (89, 90, 91)), (0.66, (103, 103, 104)), (0.82, (118, 117, 114)),
        (1.00, (136, 133, 126)),
    ])
    # slow warm/cool shifts
    tint = soft_noise(H, W, rng, beta=2.4, fmin=1, fmax=4)
    arr[..., 0] += 1.3 * tint
    arr[..., 1] += 0.4 * tint
    arr[..., 2] -= 0.9 * tint

    # Rectangular asphalt repair patches (feathered interior + darker tar seam).
    S = size * 2
    patches = [
        (104, 118, 430, 330, 28, 0.65, 0.50),    # lighter, older worn patch
        (590, 566, 976, 874, 32, -0.70, 0.55),   # darker, newer patch
        (60, 650, 250, 930, 24, 0.40, 0.35),
    ]
    patch_union = np.zeros((H, W), np.float32)
    for (x0, y0, x1, y1, rad, val, edge_a) in patches:
        m_img = Image.new("L", (S, S), 0)
        ImageDraw.Draw(m_img).rounded_rectangle(
            (x0 * 2, y0 * 2, x1 * 2, y1 * 2), radius=rad * 2, fill=255)
        m = blur(np.asarray(m_img.resize((W, H), Image.LANCZOS), np.float32) / 255.0, 4.5)
        m = np.clip(m * 1.05, 0.0, 1.0)
        patch_union = np.maximum(patch_union, m)
        arr += (val * 12.0) * m[..., None] * np.array([0.95, 1.0, 1.06], np.float32)
        e_img = Image.new("L", (S, S), 0)
        ImageDraw.Draw(e_img).rounded_rectangle(
            (x0 * 2, y0 * 2, x1 * 2, y1 * 2), radius=rad * 2, outline=255, width=6)
        e = blur(np.asarray(e_img.resize((W, H), Image.LANCZOS), np.float32) / 255.0, 0.7)
        e = np.clip(e * 1.3, 0.0, 1.0)[..., None] * edge_a
        arr = arr * (1.0 - 0.55 * e) + rgb(50, 50, 52) * (0.55 * e)

    # Oil / tire stain blobs on the torus.
    for _ in range(2):
        cx, cy = rng.random(), rng.random()
        blob = torus_blob(H, W, cx, cy, rng.uniform(45, 120), rng.uniform(22, 60),
                          rng.uniform(0, math.pi))
        blob *= np.clip(0.65 + 0.35 * mid, 0.2, 1.2)
        arr *= (1.0 - rng.uniform(0.06, 0.11) * blob)[..., None]

    # Aggregate: lots of fine stones, mostly low contrast, a few brighter quartz/tan.
    arr = scatter_specks(arr, rng, 7000,
                         [(128, 128, 126), (140, 138, 132), (108, 108, 110), (154, 150, 142),
                          (96, 97, 100), (122, 114, 100), (146, 144, 138)],
                         size_range=(0.5, 1.4), alpha_range=(0.10, 0.36))
    arr = scatter_specks(arr, rng, 750,
                         [(160, 156, 146), (128, 118, 102), (70, 70, 74), (96, 96, 100),
                          (176, 170, 158), (138, 128, 112)],
                         size_range=(1.0, 2.4), alpha_range=(0.22, 0.55))
    arr = scatter_specks(arr, rng, 800, [(52, 52, 55), (64, 63, 65)], size_range=(0.5, 1.2),
                         alpha_range=(0.18, 0.42))

    # Cracks: long jagged random walks, mostly with one branch; wrapped.
    cracks_main = []
    n_cracks = 3
    for i in range(n_cracks):
        start = (rng.uniform(0, S), rng.uniform(0, S))
        ang = rng.uniform(0, 2 * math.pi)
        steps = int(rng.integers(44, 66))
        pts = crack_walk(rng, start, steps, rng.uniform(15, 24), ang, wobble=0.24, kink=0.06)
        cracks_main.append({"pts": pts, "width": rng.uniform(1.2, 2.2), "val": 1.0})
        if rng.random() < 0.7:
            j = int(rng.integers(8, max(9, len(pts) - 8)))
            bp = crack_walk(rng, pts[j], int(rng.integers(8, 20)), rng.uniform(12, 22),
                            ang + rng.choice([-1, 1]) * rng.uniform(0.55, 1.1), wobble=0.30)
            cracks_main.append({"pts": bp, "width": rng.uniform(0.9, 1.6), "val": 0.9})
    cm = draw_cracks(size, rng, cracks_main, ss=2, blur_px=0.35)
    # slightly lighter, worn shoulders around cracks
    cm_soft = blur(cm, 2.2)
    arr += cm_soft[..., None] * 10.0 * np.array([1.0, 1.0, 0.96], np.float32)
    crack_col = rgb(29, 29, 31)
    ca = np.clip(cm * 1.35, 0, 1)[..., None]
    arr = arr * (1.0 - 0.85 * ca) + crack_col * (0.85 * ca)

    # A couple of tar-sealed seams (wide, smooth, dark) for variation.
    tar_mask_img = Image.new("L", (S, S), 0)
    td = ImageDraw.Draw(tar_mask_img)
    for i in range(2):
        start = (rng.uniform(0, S), rng.uniform(0, S))
        ang = rng.uniform(0, 2 * math.pi)
        pts = crack_walk(rng, start, int(rng.integers(36, 58)), rng.uniform(15, 24), ang,
                         wobble=0.13, kink=0.02)
        draw_wrapped_line(td, S, pts, 255, int(rng.integers(8, 12)))
    tm = np.asarray(tar_mask_img.resize((size, size), Image.LANCZOS), np.float32) / 255.0
    tm = blur(tm, 0.8)
    arr = arr * (1.0 - 0.50 * tm[..., None]) + rgb(34, 34, 36) * (0.50 * tm[..., None])
    arr += blur(tm, 3.0)[..., None] * 6.0 * np.array([1.0, 1.0, 0.97], np.float32)

    # Fine grain polish.
    arr += rng.normal(0.0, 1.6, (H, W, 1)).astype(np.float32)

    # Height for the optional normal map.
    height = (0.55 + 0.22 * fine + 0.16 * grain - 0.42 * cm - 0.10 * tm
              + 0.05 * mid + 0.035 * patch_union)
    height = blur(height, 0.45)
    return arr, height


# ---------------------------------------------------------------------------
# 3. Sidewalk concrete slabs
# ---------------------------------------------------------------------------

def gen_sidewalk(seed=3303, size=1024):
    rng = np.random.default_rng(seed)
    H = W = size

    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    # 2 x 2 slabs, joints centred on the tile boundary and on the mid lines.
    slab = size // 2
    dxj = np.abs(((xx + slab * 0.5) % slab) - slab * 0.5) / 1.0
    dyj = np.abs(((yy + slab * 0.5) % slab) - slab * 0.5) / 1.0
    # dxj is 0 at x=0, slab, 2*slab (joint centres).
    wob = 0.85 * soft_noise(H, W, rng, beta=1.6, fmin=4, fmax=30)
    dxj = dxj + wob
    dyj = dyj + 0.55 * soft_noise(H, W, rng, beta=1.6, fmin=4, fmax=30)
    dmin = np.minimum(dxj, dyj)
    joint = smoothstep(5.4, 2.8, dmin)          # 1 inside joint
    joint_soft = smoothstep(22.0, 0.0, dmin)    # dusty halo

    # Slab ids and individual tones.
    sx = np.floor(xx / slab).astype(int) % 2
    sy = np.floor(yy / slab).astype(int) % 2
    slab_shift = np.array([[2.2, -2.0], [-2.6, 1.4]], np.float32)[sy, sx]
    slab_warm = np.array([[0.0, 1.6], [-1.2, 0.6]], np.float32)[sy, sx]

    low = soft_noise(H, W, rng, beta=2.1, fmin=1, fmax=9)
    mid = soft_noise(H, W, rng, beta=1.8, fmin=6, fmax=40)
    fine = soft_noise(H, W, rng, beta=1.0, fmin=50, fmax=250)
    broom = soft_noise(H, W, rng, beta=1.25, fmin=18, fmax=220, aniso=(1.0, 0.14))
    grain = soft_noise(H, W, rng, beta=0.5, fmin=120, fmax=512)

    v = np.clip(0.55 + 0.030 * low + 0.028 * mid + 0.024 * broom + 0.022 * fine + 0.020 * grain,
                0.0, 1.0)
    arr = ramp(v, [
        (0.00, (128, 123, 113)), (0.22, (152, 147, 136)), (0.42, (171, 166, 153)),
        (0.55, (185, 180, 166)), (0.70, (199, 194, 180)), (0.86, (214, 208, 192)),
        (1.00, (226, 219, 202)),
    ])
    arr += slab_shift[..., None] * np.array([1.0, 0.98, 0.9], np.float32)
    arr[..., 0] += slab_warm
    arr[..., 2] -= slab_warm * 0.7

    # Soft stains: damp/dirty patches + a faint leaf-tannin greenish stain.
    for _ in range(3):
        b = torus_blob(H, W, rng.random(), rng.random(), rng.uniform(45, 120),
                       rng.uniform(35, 90), rng.uniform(0, math.pi))
        b *= np.clip(0.55 + 0.45 * mid, 0.25, 1.2)
        arr *= (1.0 - rng.uniform(0.045, 0.10) * b)[..., None]
    leaf_stain = torus_blob(H, W, 0.28, 0.71, 60, 34, 0.7)
    arr = arr * (1.0 - 0.16 * leaf_stain[..., None]) + rgb(124, 118, 94) * (0.16 * leaf_stain[..., None])
    damp = smoothstep(0.6, 1.8, soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=8))
    arr *= (1.0 - 0.10 * damp)[..., None]

    # Aggregate specks, pores and grit.
    arr = scatter_specks(arr, rng, 7500,
                         [(140, 135, 123), (160, 155, 141), (118, 113, 104), (196, 190, 174),
                          (172, 158, 132), (98, 94, 88), (208, 200, 182)],
                         size_range=(0.55, 1.6), alpha_range=(0.12, 0.40))
    arr = scatter_specks(arr, rng, 650, [(92, 88, 80), (70, 67, 62), (124, 110, 92)],
                         size_range=(0.9, 2.2), alpha_range=(0.22, 0.55))
    arr = scatter_specks(arr, rng, 1200, [(112, 107, 97), (96, 92, 84)],
                         size_range=(0.3, 0.9), alpha_range=(0.2, 0.45))

    # Hairline cracks / surface cracks.
    S = size * 2
    cracks = []
    for i in range(5):
        start = (rng.uniform(0, S), rng.uniform(0, S))
        ang = rng.uniform(0, 2 * math.pi)
        n = int(rng.integers(10, 24))
        step = rng.uniform(12, 26)
        pts = crack_walk(rng, start, n, step, ang, wobble=0.36)
        cracks.append({"pts": pts, "width": rng.uniform(0.7, 1.25), "val": rng.uniform(0.6, 0.9)})
    cm = draw_cracks(size, rng, cracks, ss=2, blur_px=0.3)
    ca = np.clip(cm * 1.3, 0, 1)[..., None]
    arr = arr * (1.0 - 0.72 * ca) + rgb(95, 90, 82) * (0.72 * ca)

    # Chipped corners near joints (a few pale/dark chips with angular shape).
    chip_img = Image.new("L", (S, S), 0)
    cd = ImageDraw.Draw(chip_img)
    for _ in range(14):
        # pick a point on a joint or near a corner
        jx = int(rng.choice([0, S // 2, S])) + int(rng.normal(0, 7))
        jy = int(rng.choice([0, S // 2, S])) + int(rng.normal(0, 7))
        if rng.random() < 0.5:
            cx = jx + int(rng.choice([-14, 14])) + int(rng.normal(0, 5))
            cy = jy + int(rng.choice([-14, 14])) + int(rng.normal(0, 5))
        else:
            cx = int(rng.uniform(0, S))
            cy = int(rng.choice([0, S // 2, S])) + int(rng.normal(0, 4))
        size_c = rng.uniform(2.0, 6.5) * 2
        n = int(rng.integers(5, 8))
        a0 = rng.uniform(0, math.pi)
        pts = []
        for k in range(n):
            a = a0 + k * 2 * math.pi / n + rng.normal(0, 0.22)
            rr = size_c * rng.uniform(0.45, 1.0)
            pts.append((cx + math.cos(a) * rr, cy + math.sin(a) * rr))
        for ox in (-S, 0, S):
            for oy in (-S, 0, S):
                if -20 < cx + ox < S + 20 and -20 < cy + oy < S + 20:
                    cd.polygon([(p[0] + ox, p[1] + oy) for p in pts], fill=255)
    chm = np.asarray(chip_img.resize((size, size), Image.LANCZOS), np.float32) / 255.0
    chm = blur(chm, 0.5) * (1.0 - joint)
    arr = arr * (1.0 - 0.55 * chm[..., None]) + rgb(147, 141, 128) * (0.55 * chm[..., None])

    # Joints: recessed fill with grit, dust halo and shadowed sides.
    jt = (0.55 + 0.22 * soft_noise(H, W, rng, beta=1.6, fmin=10, fmax=80)
          + 0.16 * soft_noise(H, W, rng, beta=0.8, fmin=60, fmax=300))
    joint_col = ramp(jt, [(0.0, (88, 83, 74)), (0.35, (112, 106, 95)), (0.65, (137, 130, 117)),
                          (1.0, (166, 157, 140))])
    # dust halo around joints
    arr *= (1.0 - 0.11 * joint_soft * (1.0 - joint))[..., None]
    arr = arr * (1.0 - joint[..., None]) + joint_col * joint[..., None]
    # small bright grit inside the joint
    arr = scatter_specks(arr, rng, 900, [(94, 88, 78), (170, 160, 140), (60, 57, 52)],
                         size_range=(0.35, 0.9), alpha_range=(0.25, 0.65))
    # fine seam shadow on one side of each joint (raking ambient occlusion)
    side = np.where(dxj < dyj, np.sign(((xx + slab * 0.5) % slab) - slab * 0.5), 0.0)
    arr *= (1.0 - 0.05 * joint_soft * (1.0 - joint))[..., None]

    arr += rng.normal(0.0, 1.6, (H, W, 1)).astype(np.float32)

    height = (0.62 - 0.52 * joint + 0.07 * low + 0.06 * mid + 0.03 * broom + 0.04 * fine
              - 0.12 * chm - 0.10 * cm + 0.02 * grain)
    height = blur(height, 0.4)
    return arr, height


# ---------------------------------------------------------------------------
# 4. Brick (running bond) - red chimney + light house brick
# ---------------------------------------------------------------------------

def _gen_brick(seed, size, palette, weights, mortar_stops):
    rng = np.random.default_rng(seed)
    H = W = size
    cols, rows = 8, 16
    bw = W / cols
    bh = H / rows
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xx += 0.5
    yy += 0.5

    # Slightly wavy hand-laid courses (periodic fields keep the wrap intact).
    wob_x = soft_noise(H, W, rng, beta=1.5, fmin=4, fmax=26)
    wob_y = soft_noise(H, W, rng, beta=1.5, fmin=4, fmax=26)
    yw = (yy - 1.3 * wob_y) % H
    row_f = np.floor(yw / bh)
    row = row_f.astype(np.int32) % rows
    ly = yw - row_f * bh
    offs = np.where(row % 2 == 1, bw * 0.5, 0.0).astype(np.float32)
    xw = (xx - offs - 1.7 * wob_x) % W
    k_f = np.floor(xw / bw)
    k = k_f.astype(np.int32) % cols
    lx = xw - k_f * bw

    # Per-brick colours.
    pal = np.array(palette, np.float32)
    w = np.array(weights, np.float32)
    w /= w.sum()
    pick = rng.choice(len(pal), size=(rows, cols), p=w)
    brick_col = pal[pick].copy()
    brick_col *= rng.uniform(0.93, 1.07, (rows, cols, 1)).astype(np.float32)
    colr = brick_col[row, k, :]
    h_tab = rng.uniform(0.0, 1.0, (rows, cols)).astype(np.float32)

    # Edge distances relative to the mortar half-width (positive = on brick).
    hm_x = 1.50 + 0.28 * soft_noise(H, W, rng, beta=1.2, fmin=20, fmax=120)
    hm_y = 1.55 + 0.28 * soft_noise(H, W, rng, beta=1.2, fmin=20, fmax=120)
    dxe = np.minimum(lx, bw - lx) - hm_x
    dye = np.minimum(ly, bh - ly) - hm_y
    face_x = smoothstep(-0.8, 0.8, dxe)
    face_y = smoothstep(-0.8, 0.8, dye)
    face = face_x * face_y
    edge_ao = smoothstep(0.0, 5.5, dxe) * smoothstep(0.0, 4.5, dye)

    clay = soft_noise(H, W, rng, beta=1.35, fmin=8, fmax=90)
    fine = soft_noise(H, W, rng, beta=0.7, fmin=60, fmax=256)
    grain = soft_noise(H, W, rng, beta=0.4, fmin=140, fmax=512)
    u = lx / bw
    v = ly / bh
    grad = 1.0 + (0.5 - v) * 0.055 + (0.5 - u) * 0.022
    tex = 1.0 + 0.050 * clay + 0.030 * fine + 0.022 * grain
    fc = colr * (grad * tex)[..., None]

    # Subtle bevel darkening at the brick edges + a little worn/bleached face variation.
    fc *= (0.86 + 0.14 * edge_ao)[..., None]
    bleach = smoothstep(0.7, 1.9, soft_noise(H, W, rng, beta=1.9, fmin=3, fmax=18))
    fc = fc * (1.0 - 0.16 * bleach[..., None]) + rgb(224, 178, 150) * (0.16 * bleach[..., None])
    damp = smoothstep(0.8, 2.0, soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=10))
    fc *= (1.0 - 0.13 * damp)[..., None]

    # Pits, pale sand specks, and chipped corners exposing fresh clay.
    pits = smoothstep(1.15, 1.95, soft_noise(H, W, rng, beta=0.55, fmin=50, fmax=256)) * face
    fc = fc * (1.0 - 0.42 * pits[..., None]) + rgb(104, 52, 34) * (0.42 * pits[..., None])
    sand = smoothstep(1.35, 2.3, soft_noise(H, W, rng, beta=0.5, fmin=70, fmax=300)) * face
    fc = fc * (1.0 - 0.38 * sand[..., None]) + rgb(228, 190, 156) * (0.38 * sand[..., None])
    corner = np.clip(1.0 - np.maximum(dxe, dye) / 5.0, 0.0, 1.0)
    chip = smoothstep(0.95, 1.65, soft_noise(H, W, rng, beta=0.9, fmin=22, fmax=110)) * corner * face
    fc = fc * (1.0 - 0.55 * chip[..., None]) + rgb(208, 152, 112) * (0.55 * chip[..., None])

    # Mortar: pale/dark variation, grit, recessed shadow next to the brick faces.
    mt = np.clip(0.5 + 0.27 * soft_noise(H, W, rng, beta=1.5, fmin=12, fmax=130)
                 + 0.17 * fine + 0.10 * grain, 0.0, 1.0)
    mortar_col = ramp(mt, mortar_stops)
    depth = np.clip(-np.minimum(dxe, dye), 0.0, 2.6)
    mortar_col *= (0.74 + 0.26 * smoothstep(0.0, 2.4, depth))[..., None]
    grit = smoothstep(1.2, 2.2, soft_noise(H, W, rng, beta=0.4, fmin=80, fmax=350))
    mortar_col = mortar_col * (1.0 - 0.30 * grit[..., None]) + rgb(84, 74, 63) * (0.30 * grit[..., None])
    mortar_col += 4.0 * fine[..., None] * np.array([1.0, 0.96, 0.9], np.float32)

    arr = mortar_col * (1.0 - face[..., None]) + fc * face[..., None]

    # Global gentle kiln-weathering drift (kept periodic).
    drift = soft_noise(H, W, rng, beta=2.1, fmin=1, fmax=5)
    arr *= 1.0 + 0.025 * drift[..., None]
    arr += rng.normal(0.0, 1.4, (H, W, 1)).astype(np.float32)

    brick_h = (0.62 + 0.07 * h_tab[row, k] + 0.035 * clay + 0.02 * (v - 0.5)
               - 0.10 * pits - 0.16 * chip + 0.03 * (edge_ao - 1.0))
    mortar_h = 0.16 + 0.035 * clay + 0.025 * fine
    height = mortar_h * (1.0 - face) + brick_h * face
    height = blur(height, 0.45)
    return arr, height


def gen_brick_red(seed=4404, size=512):
    palette = [
        (194, 84, 48), (184, 74, 42), (204, 96, 56), (174, 68, 40), (212, 108, 64),
        (160, 62, 38), (200, 90, 52), (188, 80, 50), (170, 86, 60), (134, 56, 36),
        (222, 112, 70), (178, 78, 46),
    ]
    weights = [15, 14, 12, 12, 8, 9, 12, 11, 4, 3, 4, 10]
    mortar = [(0.0, (106, 96, 84)), (0.35, (138, 126, 111)), (0.60, (162, 149, 132)),
              (0.82, (184, 170, 150)), (1.0, (208, 194, 172))]
    return _gen_brick(seed, size, palette, weights, mortar)


def gen_brick_light(seed=4505, size=512):
    palette = [
        (212, 118, 72), (222, 136, 88), (202, 106, 62), (230, 150, 100), (194, 98, 58),
        (218, 128, 78), (234, 160, 110), (206, 114, 70), (180, 90, 56), (226, 140, 92),
        (240, 168, 120), (210, 124, 80),
    ]
    weights = [13, 13, 11, 10, 9, 12, 8, 11, 5, 8, 4, 10]
    mortar = [(0.0, (146, 134, 118)), (0.4, (174, 162, 144)), (0.7, (198, 186, 166)),
              (1.0, (222, 210, 190))]
    return _gen_brick(seed, size, palette, weights, mortar)


# ---------------------------------------------------------------------------
# 5. Clapboard siding (horizontal painted boards)
# ---------------------------------------------------------------------------

def _gen_clapboard(seed, size, palette, grime_color, crack_color=(120, 110, 96)):
    rng = np.random.default_rng(seed)
    H = W = size
    boards = 8
    bh = H / boards
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xx += 0.5
    yy += 0.5

    yw = (yy + 0.28 * soft_noise(H, W, rng, beta=1.6, fmin=3, fmax=20)) % H
    bi_f = np.floor(yw / bh)
    bi = bi_f.astype(np.int32) % boards
    ly = yw - bi_f * bh
    t = ly / bh  # 0 = top (under the overlapping board), 1 = bottom lip

    pal = np.array(palette, np.float32)
    btab = rng.uniform(0.975, 1.025, boards).astype(np.float32)
    htab = rng.uniform(-1.0, 1.0, boards).astype(np.float32)
    base = pal[bi] * btab[bi][..., None]

    cloud = soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=12)
    brush = soft_noise(H, W, rng, beta=1.35, fmin=10, fmax=160, aniso=(1.0, 0.07))
    grain = soft_noise(H, W, rng, beta=1.2, fmin=28, fmax=200, aniso=(1.0, 0.05))
    fine = soft_noise(H, W, rng, beta=0.8, fmin=100, fmax=400)
    tex = 1.0 + 0.016 * cloud + 0.020 * brush + 0.018 * grain + 0.008 * fine
    arr = base * tex[..., None]

    # Painted wood grain reading through the paint (thin horizontal streaks).
    woodlines = smoothstep(0.75, 1.55, soft_noise(H, W, rng, beta=1.0, fmin=40, fmax=180,
                                                  aniso=(1.0, 0.04)))
    arr *= (1.0 - 0.030 * woodlines)[..., None]

    # Board profile: shadow under the overlapping course, subtle lit bottom lip.
    prof = 0.63 + 0.35 * smoothstep(0.0, 0.22, t)
    prof *= 1.0 - 0.15 * smoothstep(0.035, 0.0, t)
    prof += 0.028 * smoothstep(0.78, 0.98, t)
    prof *= 1.0 + 0.025 * htab[bi]
    arr *= prof[..., None]

    # Weathering: faint grey/ochre streaks running down from the shadow line,
    # dirt around the bottom lip, all low contrast.
    streak = smoothstep(0.80, 1.90, soft_noise(H, W, rng, beta=1.7, fmin=8, fmax=70,
                                                aniso=(0.16, 1.0)))
    streak *= smoothstep(0.55, 0.05, t) * (0.4 + 0.6 * smoothstep(0.0, 0.3, t))
    arr = arr * (1.0 - 0.24 * streak[..., None]) + rgb(*grime_color) * (0.24 * streak[..., None])
    edge_dirt = smoothstep(0.30, 0.0, t) * np.clip(0.35 + 0.45 * cloud, 0.0, 1.0)
    arr = arr * (1.0 - 0.16 * edge_dirt[..., None]) + rgb(*grime_color) * (0.16 * edge_dirt[..., None])
    yellowing = smoothstep(0.6, 1.7, soft_noise(H, W, rng, beta=2.1, fmin=1, fmax=7))
    arr = arr * (1.0 - 0.040 * yellowing[..., None]) + rgb(224, 214, 190) * (0.040 * yellowing[..., None])

    # A few short hairline paint checks, wrapped in x but kept inside their board.
    S = size * 2
    w_img = Image.new("L", (S, S), 0)
    wd = ImageDraw.Draw(w_img)
    for _ in range(6):
        b = int(rng.integers(0, boards))
        y0 = b * bh + rng.uniform(12, 48)
        x0 = rng.uniform(0, W)
        ln = rng.uniform(14, 56)
        pts = [(x0, y0)]
        for j in range(1, 7):
            pts.append((x0 + ln * j / 6.0, y0 + rng.normal(0, 0.45)))
        draw_wrapped_line(wd, S, [(p[0] * 2, p[1] * 2) for p in pts], 255, 2)
    wm = np.asarray(w_img.resize((size, size), Image.LANCZOS), np.float32) / 255.0
    wm = blur(wm, 0.25)
    arr = arr * (1.0 - 0.30 * wm[..., None]) + rgb(*crack_color) * (0.30 * wm[..., None])

    arr += rng.normal(0.0, 1.3, (H, W, 1)).astype(np.float32)

    height = (0.24 + 0.56 * t + 0.045 * brush + 0.035 * grain + 0.022 * cloud
              + 0.02 * htab[bi] + 0.025 * smoothstep(0.90, 1.0, t) - 0.03 * wm)
    height = blur(height, 0.45)
    return arr, height


def gen_clapboard_white(seed=5606, size=512):
    palette = [(242, 239, 231), (247, 244, 237), (237, 233, 224), (244, 240, 232),
               (239, 236, 228), (249, 246, 239), (235, 231, 221), (245, 242, 234)]
    return _gen_clapboard(seed, size, palette, grime_color=(150, 144, 130))


def gen_clapboard_cream(seed=5707, size=512):
    palette = [(240, 223, 181), (245, 229, 189), (234, 215, 171), (247, 234, 197),
               (238, 221, 177), (231, 211, 165), (243, 227, 187), (249, 237, 201)]
    return _gen_clapboard(seed, size, palette, grime_color=(150, 132, 98))


# ---------------------------------------------------------------------------
# 6. Roofs: orange standing-seam metal + dark asphalt shingles
# ---------------------------------------------------------------------------

def gen_roof_orange(seed=6608, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    panels = 8
    pw = W / panels
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xx += 0.5
    yy += 0.5
    wob = 0.55 * soft_noise(H, W, rng, beta=1.6, fmin=2, fmax=14)
    xw = (xx + wob) % W
    pi_f = np.floor(xw / pw)
    pi = pi_f.astype(np.int32) % panels
    lx = xw - pi_f * pw
    ds = np.where(lx < pw * 0.5, lx, lx - pw)  # signed distance to the raised seam

    pal = np.array([(214, 88, 50), (206, 82, 46), (220, 95, 56), (200, 78, 43),
                    (218, 92, 52), (210, 86, 48), (224, 100, 60), (204, 80, 44)], np.float32)
    base = pal[pi].copy()
    # each panel is uniform, with a gentle roll-off across its width
    grad = 1.0 + 0.030 * (0.5 - lx / pw)
    low = soft_noise(H, W, rng, beta=1.9, fmin=2, fmax=14)
    streak = soft_noise(H, W, rng, beta=1.5, fmin=4, fmax=90, aniso=(0.14, 1.0))
    brush = soft_noise(H, W, rng, beta=1.2, fmin=20, fmax=180, aniso=(0.2, 1.0))
    fine = soft_noise(H, W, rng, beta=0.7, fmin=90, fmax=380)
    tex = 1.0 + 0.020 * low + 0.018 * streak + 0.014 * brush + 0.010 * fine
    arr = base * (grad * tex)[..., None]

    # Sun-faded / oxidised patches (ashy orange), kept subtle.
    patina = smoothstep(0.7, 1.9, soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=10))
    arr = arr * (1.0 - 0.055 * patina[..., None]) + rgb(198, 106, 74) * (0.055 * patina[..., None])
    dark = smoothstep(0.9, 2.1, soft_noise(H, W, rng, beta=1.8, fmin=5, fmax=30))
    arr *= (1.0 - 0.025 * dark)[..., None]

    # Standing seams: narrow highlight on the left flank, shadow on the right.
    hi = np.exp(-((ds + 1.8) / 1.7) ** 2)
    lo = np.exp(-((ds - 2.7) / 2.2) ** 2)
    seam = np.exp(-(ds / 1.0) ** 2)
    arr *= (1.0 + 0.16 * hi - 0.30 * lo - 0.12 * seam)[..., None]

    # Light scuffs.
    S = size * 2
    sc_img = Image.new("L", (S, S), 0)
    sd = ImageDraw.Draw(sc_img)
    for _ in range(16):
        x0 = rng.uniform(0, S)
        y0 = rng.uniform(0, S)
        ang = rng.normal(0.0, 0.16)
        ln = rng.uniform(8, 40) * 2
        pts = [(x0, y0), (x0 + math.cos(ang) * ln * 0.5, y0 + math.sin(ang) * ln * 0.5),
               (x0 + math.cos(ang) * ln, y0 + math.sin(ang) * ln)]
        draw_wrapped_line(sd, S, pts, 255, int(rng.choice([1, 2])))
    sm = np.asarray(sc_img.resize((size, size), Image.LANCZOS), np.float32) / 255.0
    arr = arr * (1.0 - 0.10 * sm[..., None]) + rgb(236, 138, 96) * (0.10 * sm[..., None])
    arr += rng.normal(0.0, 1.4, (H, W, 1)).astype(np.float32)
    return arr, None


def gen_roof_dark(seed=6709, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    rows, tabs = 14, 8
    bh, tw = H / rows, W / tabs
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xx += 0.5
    yy += 0.5
    wob_y = 0.9 * soft_noise(H, W, rng, beta=1.4, fmin=4, fmax=30)
    wob_x = 0.7 * soft_noise(H, W, rng, beta=1.4, fmin=4, fmax=30)
    yw = (yy - wob_y) % H
    row_f = np.floor(yw / bh)
    row = row_f.astype(np.int32) % rows
    ly = yw - row_f * bh
    offs = np.where(row % 2 == 1, tw * 0.5, 0.0).astype(np.float32)
    xw = (xx - offs - wob_x) % W
    tab_f = np.floor(xw / tw)
    tab = tab_f.astype(np.int32) % tabs
    lx = xw - tab_f * tw

    pal = np.array([(78, 69, 61), (86, 76, 67), (70, 62, 56), (92, 81, 71), (64, 57, 52),
                    (82, 72, 63), (88, 77, 67), (74, 66, 58), (100, 89, 77), (60, 54, 49),
                    (84, 78, 72), (90, 77, 64)], np.float32)
    w = np.array([13, 13, 11, 8, 9, 13, 8, 12, 3, 5, 6, 8], np.float32)
    w /= w.sum()
    pick = rng.choice(len(pal), size=(rows, tabs), p=w)
    base = pal[pick].copy()
    base *= rng.uniform(0.95, 1.05, (rows, tabs, 1)).astype(np.float32)
    colr = base[row, tab, :]
    h_tab = rng.uniform(0.0, 1.0, (rows, tabs)).astype(np.float32)

    low = soft_noise(H, W, rng, beta=1.9, fmin=2, fmax=14)
    streak = soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=70, aniso=(0.18, 1.0))
    gran2 = soft_noise(H, W, rng, beta=0.85, fmin=35, fmax=160)
    gran = soft_noise(H, W, rng, beta=0.35, fmin=90, fmax=400)
    fine = soft_noise(H, W, rng, beta=0.6, fmin=160, fmax=512)
    tex = 1.0 + 0.025 * low + 0.040 * streak + 0.055 * gran2 + 0.085 * gran + 0.022 * fine
    arr = colr * tex[..., None]
    # Light / dark mineral granules.
    arr += smoothstep(1.15, 2.3, gran)[..., None] * 26.0 * np.array([1.0, 0.96, 0.86], np.float32)
    arr -= smoothstep(-1.15, -2.3, gran)[..., None] * 18.0

    # Row shadow under the overlapping shingle course + narrow tab slots.
    jag = 1.3 * soft_noise(H, W, rng, beta=1.2, fmin=20, fmax=100)
    top = smoothstep(0.0, 9.0, ly + jag)
    prof = 0.50 + 0.50 * top
    prof *= 1.0 - 0.12 * smoothstep(2.6, 0.0, ly + jag * 0.4)
    slot = smoothstep(2.3, 0.5, np.minimum(lx, tw - lx))
    prof *= 1.0 - (0.20 + 0.30 * (ly / bh)) * slot
    # per-tab tilt/patchiness
    prof *= 1.0 + 0.05 * (h_tab[row, tab] - 0.5)
    arr *= prof[..., None]

    # Worn tab corners / exposed substrate, mossy damp patches.
    corner = (smoothstep(11.0, 0.0, np.minimum(lx, tw - lx)) * smoothstep(8.0, 0.0, bh - ly))
    worn = smoothstep(0.9, 1.7, soft_noise(H, W, rng, beta=1.0, fmin=16, fmax=90)) * corner
    arr = arr * (1.0 - 0.40 * worn[..., None]) + rgb(118, 106, 92) * (0.40 * worn[..., None])
    moss = smoothstep(1.0, 2.0, soft_noise(H, W, rng, beta=1.8, fmin=3, fmax=16))
    arr = arr * (1.0 - 0.11 * moss[..., None]) + rgb(72, 72, 55) * (0.11 * moss[..., None])
    # A few lighter sun-bleached shingles on lower halves.
    fade = smoothstep(0.55, 1.0, ly / bh) * smoothstep(0.75, 1.6, low)
    arr += 7.0 * fade[..., None] * np.array([1.0, 0.94, 0.84], np.float32)

    arr += rng.normal(0.0, 1.8, (H, W, 1)).astype(np.float32)
    return arr, None


# ---------------------------------------------------------------------------
# 7. Stone boulders
# ---------------------------------------------------------------------------

def gen_stone(seed=7710, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xx += 0.5
    yy += 0.5

    # Large fracture plates + a finer craquelure, both periodic.
    wx = 0.035 * soft_noise(H, W, rng, beta=1.8, fmin=2, fmax=9)
    wy = 0.030 * soft_noise(H, W, rng, beta=1.8, fmin=2, fmax=9)
    d1, d2, cid = torus_voronoi(H, W, 9, rng, aniso=(1.06, 0.92), warp_x=wx, warp_y=wy)
    edge = d2 - d1
    crack_big = smoothstep(0.080, 0.014, edge)
    wx2 = 0.022 * soft_noise(H, W, rng, beta=1.8, fmin=3, fmax=12)
    wy2 = 0.022 * soft_noise(H, W, rng, beta=1.8, fmin=3, fmax=12)
    d1f, d2f, _ = torus_voronoi(H, W, 56, rng, warp_x=wx2, warp_y=wy2)
    crack_fine = smoothstep(0.070, 0.011, d2f - d1f)

    low = soft_noise(H, W, rng, beta=2.1, fmin=1, fmax=7)
    mid = soft_noise(H, W, rng, beta=1.7, fmin=5, fmax=45)
    fine = soft_noise(H, W, rng, beta=0.9, fmin=50, fmax=250)
    grain = soft_noise(H, W, rng, beta=0.4, fmin=120, fmax=512)

    t = np.clip(0.52 + 0.09 * low + 0.08 * mid + 0.06 * fine + 0.075 * grain, 0.0, 1.0)
    arr = ramp(t, [
        (0.00, (112, 102, 88)), (0.25, (138, 128, 112)), (0.45, (158, 148, 132)),
        (0.60, (174, 164, 147)), (0.78, (192, 182, 163)), (1.00, (214, 204, 184)),
    ])
    warm = soft_noise(H, W, rng, beta=2.2, fmin=1, fmax=6)
    arr[..., 0] += 5.0 * warm
    arr[..., 1] += 1.5 * warm
    arr[..., 2] -= 4.0 * warm

    # Per-plate tint and slightly lighter exposed planes.
    ctab = rng.uniform(0.95, 1.05, 9).astype(np.float32)
    arr *= ctab[cid][..., None]
    arr *= (0.97 + 0.03 * smoothstep(0.0, 0.22, edge))[..., None]
    # per-plate gentle facet gradient from a low-frequency direction field
    facet = np.sin(xx * 0.018 + yy * 0.011 + 1.4 * low)
    arr *= (1.0 + 0.025 * facet * smoothstep(0.05, 0.3, edge))[..., None]

    # Wavy sedimentary banding (4 cycles per tile; warped, so still periodic).
    band_y = yy + 24.0 * soft_noise(H, W, rng, beta=1.8, fmin=1, fmax=4) \
        + 7.0 * soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=14)
    strata = 0.5 + 0.5 * np.sin(2.0 * math.pi * band_y / 128.0
                                + 0.8 * soft_noise(H, W, rng, beta=1.8, fmin=2, fmax=6))
    arr *= (1.0 + 0.050 * (strata - 0.5))[..., None]
    arr = arr * (1.0 - 0.09 * (strata ** 2)[..., None]) + rgb(176, 150, 118) * (0.09 * (strata ** 2)[..., None])

    # Mineral grains: biotite, quartz/feldspar, small pebbles, mica glints.
    arr = scatter_specks(arr, rng, 5600, [(62, 55, 48), (78, 68, 58), (48, 44, 39), (92, 80, 64)],
                         size_range=(0.5, 1.35), alpha_range=(0.24, 0.62))
    arr = scatter_specks(arr, rng, 6600, [(226, 218, 200), (238, 230, 210), (208, 194, 172),
                                          (222, 188, 164), (196, 182, 158)],
                         size_range=(0.5, 1.5), alpha_range=(0.24, 0.66))
    arr = scatter_specks(arr, rng, 1300, [(192, 172, 144), (142, 128, 112), (206, 196, 178),
                                          (124, 112, 96)],
                         size_range=(1.0, 2.4), alpha_range=(0.24, 0.52))
    arr = scatter_specks(arr, rng, 300, [(246, 240, 224)], size_range=(0.4, 0.85),
                         alpha_range=(0.4, 0.8))

    # Weathering: pale lichen / iron stains, damp darkening.
    lichen = smoothstep(1.1, 2.0, soft_noise(H, W, rng, beta=1.8, fmin=4, fmax=26)) * (0.5 + 0.5 * fine)
    arr = arr * (1.0 - 0.20 * lichen[..., None]) + rgb(130, 134, 108) * (0.20 * lichen[..., None])
    iron = smoothstep(1.2, 2.2, soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=10))
    arr = arr * (1.0 - 0.08 * iron[..., None]) + rgb(164, 118, 82) * (0.08 * iron[..., None])
    damp = smoothstep(0.7, 1.8, soft_noise(H, W, rng, beta=2.1, fmin=2, fmax=9))
    arr *= (1.0 - 0.055 * damp)[..., None]

    # Pits and cracks.
    pits = smoothstep(1.25, 2.15, soft_noise(H, W, rng, beta=0.6, fmin=35, fmax=180))
    arr = arr * (1.0 - 0.32 * pits[..., None]) + rgb(84, 74, 62) * (0.32 * pits[..., None])
    arr += blur(crack_big, 2.2)[..., None] * 6.0 * np.array([1.0, 0.97, 0.9], np.float32)
    cb = np.clip(crack_big * (0.65 + 0.35 * smoothstep(-0.8, 0.8, mid)), 0.0, 1.0)
    arr = arr * (1.0 - 0.58 * cb[..., None]) + rgb(72, 63, 52) * (0.58 * cb[..., None])
    cf = np.clip(crack_fine * 0.55, 0.0, 1.0)
    arr = arr * (1.0 - 0.42 * cf[..., None]) + rgb(92, 80, 66) * (0.42 * cf[..., None])
    arr += rng.normal(0.0, 1.5, (H, W, 1)).astype(np.float32)

    height = (0.55 + 0.30 * (ctab[cid] - 1.0) + 0.10 * low + 0.08 * mid + 0.04 * (strata - 0.5)
              - 0.30 * cb - 0.20 * cf + 0.05 * fine - 0.15 * pits + 0.09 * grain + 0.04 * facet)
    height = blur(height, 0.5)
    return arr, height


# ---------------------------------------------------------------------------
# 8. Broken rubble surfaces (brick / concrete / charred dark chunks)
# ---------------------------------------------------------------------------

def _chunk_local_poly(rng, L, T):
    """Irregular chipped quad for one rubble chunk (local coordinates)."""
    hw, hh = L * 0.5, T * 0.5
    cap = 0.90 * min(hw, hh)
    cuts = [min(rng.uniform(0.0, 0.16) * min(L, T), cap) for _ in range(4)]
    if rng.random() < 0.30:
        cuts[rng.integers(4)] = min(rng.uniform(0.35, 0.62) * min(L, T), cap)
    tl, tr, br, bl = cuts
    pts = [(-hw + tl, -hh), (hw - tr, -hh), (hw, -hh + tr), (hw, hh - br),
           (hw - br, hh), (-hw + bl, hh), (-hw, hh - bl), (-hw, -hh + tl)]
    j = 0.018 * L
    return [(x + rng.normal(0, j), y + rng.normal(0, j)) for (x, y) in pts]


def _make_chunks(rng, count, palette, len_range, thick_range, inner=True, cracks=True):
    """Build chunk records (normalised centre, size, angle, colour)."""
    pal = np.asarray(palette, np.float32)
    out = []
    for _ in range(count):
        L = rng.uniform(*len_range)
        T = rng.uniform(*thick_range)
        ang = rng.uniform(0, 2 * math.pi)
        col = pal[rng.integers(len(pal))] * rng.uniform(0.94, 1.05)
        out.append({"cx": rng.uniform(0, 1), "cy": rng.uniform(0, 1), "L": L, "T": T,
                    "ang": ang, "col": tuple(int(np.clip(c, 0, 255)) for c in col),
                    "inner": inner, "cracks": cracks})
    return out


def compose_chunk_pile(base, rng, chunks, shadow_alpha=0.55, ss=2):
    """Draw angular broken chunks (wrapped, painter order) with contact shadows."""
    h, w = base.shape[:2]
    S = w * ss
    sh = Image.new("L", (S, S), 0)
    sd = ImageDraw.Draw(sh)
    ov = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    for ch in chunks:
        L, T, ang = ch["L"], ch["T"], ch["ang"]
        col = ch["col"]
        local = _chunk_local_poly(rng, L, T)
        ca, sa = math.cos(ang), math.sin(ang)
        cx, cy = ch["cx"] * w, ch["cy"] * h

        def world(pts):
            return [(cx + x * ca - y * sa, cy + x * sa + y * ca) for (x, y) in pts]

        pts2 = world(local)
        xs = [p[0] * ss for p in pts2]
        ys = [p[1] * ss for p in pts2]
        for ox in (-S, 0, S):
            if max(xs) + ox < -10 * ss or min(xs) + ox > S + 10 * ss:
                continue
            for oy in (-S, 0, S):
                if max(ys) + oy < -10 * ss or min(ys) + oy > S + 10 * ss:
                    continue
                sp = [(p[0] * ss + ox, p[1] * ss + oy) for p in pts2]
                sd.polygon([(x + 2.2 * ss, y + 3.2 * ss) for (x, y) in sp], fill=255)
                od.polygon(sp, fill=(col[0], col[1], col[2], 255))
                dark = (max(0, int(col[0] * 0.48)), max(0, int(col[1] * 0.48)),
                        max(0, int(col[2] * 0.46)), 255)
                if ch.get("inner", True):
                    inner_local = [(x * 0.90 - L * 0.010, y * 0.86 - T * 0.045) for (x, y) in local]
                    ip = world(inner_local)
                    light = (min(255, int(col[0] * 1.08 + 5)), min(255, int(col[1] * 1.08 + 5)),
                             min(255, int(col[2] * 1.08 + 5)), 255)
                    od.polygon([(p[0] * ss + ox, p[1] * ss + oy) for p in ip], fill=light)
                od.line(sp + [sp[0]], fill=dark, width=max(1, int(round(1.15 * ss))), joint="curve")
                if ch.get("cracks", True) and L > 50 and rng.random() < 0.62:
                    p0 = (rng.uniform(-0.36, -0.10) * L, rng.uniform(-0.22, 0.10) * T)
                    p1 = (rng.uniform(-0.10, 0.12) * L, rng.uniform(-0.08, 0.22) * T)
                    p2 = (rng.uniform(0.12, 0.38) * L, rng.uniform(-0.16, 0.28) * T)
                    cl = world([p0, p1, p2])
                    od.line([(p[0] * ss + ox, p[1] * ss + oy) for p in cl],
                            fill=dark[:3] + (205,), width=max(1, int(round(0.8 * ss))),
                            joint="curve")
    shm = blur(np.asarray(sh.resize((w, h), Image.LANCZOS), np.float32) / 255.0, 1.25)
    base = base * (1.0 - shadow_alpha * shm[..., None])
    ovf = resize_rgba(ov, (w, h))
    return composite_rgba(base, ovf)


def _gap_ground(rng, H, W, stops, slope=0.12, dark=None, crev_amt=0.42):
    """Periodic dusty mortar/gravel ground that shows in the gaps between chunks."""
    low = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=8)
    mid = soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=42)
    fine = soft_noise(H, W, rng, beta=0.9, fmin=45, fmax=240)
    grain = soft_noise(H, W, rng, beta=0.4, fmin=120, fmax=512)
    t = np.clip(0.52 + slope * low + 0.12 * mid + 0.07 * fine + 0.05 * grain, 0.0, 1.0)
    base = ramp(t, stops)
    crev = smoothstep(0.45, -1.0, low)
    if dark is not None:
        base = base * (1.0 - crev_amt * crev[..., None]) + rgb(*dark) * (crev_amt * crev[..., None])
    return base, (low, mid, fine, grain)


def gen_rubble_brick(seed=8811, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    base, (low, mid, fine, grain) = _gap_ground(
        rng, H, W,
        [(0.0, (104, 88, 70)), (0.25, (132, 116, 96)), (0.5, (162, 146, 124)),
         (0.75, (188, 172, 150)), (1.0, (214, 200, 178))],
        slope=0.10, dark=(84, 70, 56), crev_amt=0.38)
    base = scatter_specks(base, rng, 5000,
                          [(150, 130, 106), (118, 100, 80), (188, 170, 144), (92, 78, 62),
                           (210, 196, 172)],
                          size_range=(0.5, 1.6), alpha_range=(0.20, 0.55))
    base = scatter_specks(base, rng, 900, [(74, 60, 46), (96, 78, 58), (168, 142, 110)],
                          size_range=(1.0, 2.6), alpha_range=(0.30, 0.65))

    chunks = []
    chunks += _make_chunks(rng, 52,
                           [(182, 100, 60), (172, 88, 52), (194, 112, 68), (160, 78, 46),
                            (200, 120, 76), (152, 74, 46), (178, 94, 58), (190, 106, 64),
                            (206, 128, 82), (142, 72, 48), (122, 102, 86), (196, 176, 152)],
                           (64, 150), (30, 60))
    chunks += _make_chunks(rng, 26,
                           [(170, 88, 52), (190, 106, 64), (204, 126, 80), (148, 72, 46),
                            (180, 98, 60), (112, 94, 80)],
                           (20, 48), (14, 30), inner=False, cracks=False)
    chunks += _make_chunks(rng, 5, [(204, 190, 168), (188, 174, 152), (220, 208, 188)],
                           (26, 64), (16, 30), inner=True, cracks=False)
    chunks += _make_chunks(rng, 4, [(48, 42, 38), (64, 54, 46), (38, 34, 31)],
                           (18, 40), (12, 24), inner=True, cracks=False)
    rng.shuffle(chunks)
    arr = compose_chunk_pile(base, rng, chunks, shadow_alpha=0.55)

    # Clay mottling, dust veil, pits and grit over everything.
    clay_a = soft_noise(H, W, rng, beta=1.7, fmin=3, fmax=26)
    clay_b = soft_noise(H, W, rng, beta=1.2, fmin=20, fmax=120, aniso=(1.0, 0.28))
    arr *= (1.0 + 0.055 * clay_a + 0.035 * clay_b + 0.022 * fine + 0.016 * grain)[..., None]
    dust = smoothstep(0.65, 1.7, soft_noise(H, W, rng, beta=1.8, fmin=3, fmax=28))
    dust *= (0.55 + 0.45 * low)
    arr = arr * (1.0 - 0.30 * dust[..., None]) + rgb(206, 192, 170) * (0.30 * dust[..., None])
    dirt = smoothstep(0.8, 1.9, soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=9))
    arr *= (1.0 - 0.10 * dirt)[..., None]
    pits = smoothstep(1.2, 2.1, soft_noise(H, W, rng, beta=0.55, fmin=40, fmax=200))
    arr = arr * (1.0 - 0.36 * pits[..., None]) + rgb(76, 56, 40) * (0.36 * pits[..., None])
    sand = smoothstep(1.3, 2.3, soft_noise(H, W, rng, beta=0.5, fmin=70, fmax=300))
    arr = arr * (1.0 - 0.30 * sand[..., None]) + rgb(222, 204, 178) * (0.30 * sand[..., None])
    arr = scatter_specks(arr, rng, 2600,
                         [(214, 196, 172), (188, 170, 146), (226, 212, 190), (150, 110, 78),
                          (104, 80, 62)],
                         size_range=(0.45, 1.35), alpha_range=(0.18, 0.50))
    arr = scatter_specks(arr, rng, 420, [(72, 54, 40), (96, 72, 52), (176, 98, 60)],
                         size_range=(0.9, 2.2), alpha_range=(0.22, 0.50))
    arr += rng.normal(0.0, 1.6, (H, W, 1)).astype(np.float32)
    return arr, None


def gen_rubble_concrete(seed=8912, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    base, (low, mid, fine, grain) = _gap_ground(
        rng, H, W,
        [(0.0, (112, 106, 96)), (0.25, (146, 140, 128)), (0.5, (176, 170, 157)),
         (0.75, (200, 194, 180)), (1.0, (220, 214, 200))],
        slope=0.10, dark=(84, 78, 68), crev_amt=0.35)
    base = scatter_specks(base, rng, 5200,
                          [(140, 134, 122), (118, 112, 102), (170, 162, 146), (100, 96, 88),
                           (198, 190, 172), (152, 132, 108), (86, 84, 80)],
                          size_range=(0.5, 1.6), alpha_range=(0.15, 0.45))
    base = scatter_specks(base, rng, 900,
                          [(166, 154, 132), (132, 120, 102), (198, 188, 168), (104, 98, 88),
                           (176, 150, 116), (76, 74, 70)],
                          size_range=(1.2, 3.4), alpha_range=(0.28, 0.65))

    chunks = []
    chunks += _make_chunks(rng, 32,
                           [(200, 195, 182), (190, 185, 172), (206, 200, 187), (182, 177, 164),
                            (196, 190, 176), (174, 170, 158), (210, 204, 190), (166, 162, 152)],
                           (80, 180), (44, 92))
    chunks += _make_chunks(rng, 22,
                           [(196, 191, 178), (184, 179, 166), (204, 198, 184), (170, 166, 155),
                            (210, 204, 190)],
                           (30, 68), (18, 38), inner=False, cracks=False)
    chunks += _make_chunks(rng, 5, [(210, 200, 182), (194, 184, 166), (222, 214, 198)],
                           (24, 56), (14, 28), inner=True, cracks=False)
    chunks += _make_chunks(rng, 4, [(96, 90, 80), (116, 106, 92), (78, 74, 68)],
                           (18, 38), (12, 24), inner=True, cracks=False)
    rng.shuffle(chunks)
    arr = compose_chunk_pile(base, rng, chunks, shadow_alpha=0.50)

    # Cracks travelling across slabs and rubble.
    S = size * 2
    cracks = []
    for _ in range(5):
        start = (rng.uniform(0, S), rng.uniform(0, S))
        ang = rng.uniform(0, 2 * math.pi)
        pts = crack_walk(rng, start, int(rng.integers(18, 34)), rng.uniform(11, 21), ang, wobble=0.32)
        cracks.append({"pts": pts, "width": rng.uniform(0.8, 1.5), "val": rng.uniform(0.6, 0.95)})
    cm = draw_cracks(size, rng, cracks, ss=2, blur_px=0.3)
    arr += blur(cm, 2.0)[..., None] * 8.0 * np.array([1.0, 0.98, 0.93], np.float32)
    ca = np.clip(cm * 1.25, 0, 1)[..., None]
    arr = arr * (1.0 - 0.74 * ca) + rgb(74, 68, 60) * (0.74 * ca)

    # Exposed aggregate and surface detail over the slabs.
    arr *= (1.0 + 0.035 * soft_noise(H, W, rng, beta=1.7, fmin=3, fmax=26)
            + 0.020 * fine + 0.016 * grain)[..., None]
    arr = scatter_specks(arr, rng, 3600,
                         [(140, 134, 122), (118, 112, 102), (170, 162, 146), (100, 96, 88),
                          (198, 190, 172), (152, 132, 108), (86, 84, 80)],
                         size_range=(0.55, 1.6), alpha_range=(0.14, 0.42))
    arr = scatter_specks(arr, rng, 1100,
                         [(166, 154, 132), (132, 120, 102), (198, 188, 168), (104, 98, 88),
                          (176, 150, 116), (76, 74, 70)],
                         size_range=(1.2, 3.4), alpha_range=(0.26, 0.62))
    arr = scatter_specks(arr, rng, 800, [(84, 80, 72), (64, 60, 54)], size_range=(0.5, 1.2),
                         alpha_range=(0.20, 0.48))
    dust = smoothstep(0.7, 1.8, soft_noise(H, W, rng, beta=1.8, fmin=3, fmax=28)) * (0.5 + 0.5 * low)
    arr = arr * (1.0 - 0.20 * dust[..., None]) + rgb(218, 212, 198) * (0.20 * dust[..., None])
    dirt = smoothstep(0.8, 1.9, soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=9))
    arr *= (1.0 - 0.10 * dirt)[..., None]
    rust = torus_blob(H, W, 0.31, 0.67, 48, 20, 0.5)
    arr = arr * (1.0 - 0.12 * rust[..., None]) + rgb(166, 116, 78) * (0.12 * rust[..., None])
    arr += rng.normal(0.0, 1.5, (H, W, 1)).astype(np.float32)
    return arr, None


def gen_rubble_dark(seed=9013, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    base, (low, mid, fine, grain) = _gap_ground(
        rng, H, W,
        [(0.0, (12, 11, 10)), (0.3, (24, 21, 19)), (0.6, (38, 33, 29)),
         (0.82, (54, 46, 38)), (1.0, (72, 61, 50))],
        slope=0.11, dark=(10, 9, 9), crev_amt=0.5)
    base = scatter_specks(base, rng, 2400,
                          [(104, 92, 78), (70, 62, 53), (130, 116, 98), (46, 40, 35),
                           (152, 138, 118)],
                          size_range=(0.45, 1.35), alpha_range=(0.14, 0.44))
    base = scatter_specks(base, rng, 400, [(60, 50, 40), (88, 70, 52), (118, 80, 54)],
                          size_range=(0.9, 2.2), alpha_range=(0.20, 0.48))

    chunks = []
    chunks += _make_chunks(rng, 46,
                           [(42, 37, 33), (52, 45, 40), (34, 31, 28), (60, 51, 43),
                            (70, 58, 48), (46, 40, 35), (28, 26, 25), (62, 54, 46),
                            (36, 32, 29), (58, 48, 40)],
                           (58, 142), (28, 58))
    chunks += _make_chunks(rng, 24,
                           [(40, 35, 31), (56, 47, 40), (30, 28, 26), (66, 55, 46),
                            (50, 42, 36)],
                           (18, 44), (10, 24), inner=False, cracks=False)
    chunks += _make_chunks(rng, 3, [(108, 68, 46), (88, 54, 37), (124, 80, 52)],
                           (24, 52), (12, 25), inner=True, cracks=False)
    chunks += _make_chunks(rng, 4, [(106, 96, 82), (86, 78, 68), (126, 114, 98)],
                           (11, 26), (7, 14), inner=True, cracks=False)
    rng.shuffle(chunks)
    arr = compose_chunk_pile(base, rng, chunks, shadow_alpha=0.65)

    arr *= (1.0 + 0.070 * soft_noise(H, W, rng, beta=1.7, fmin=3, fmax=26)
            + 0.045 * soft_noise(H, W, rng, beta=1.2, fmin=18, fmax=110, aniso=(0.4, 1.0))
            + 0.050 * fine + 0.040 * grain)[..., None]
    ash = smoothstep(0.7, 1.8, soft_noise(H, W, rng, beta=1.8, fmin=3, fmax=26)) * (0.5 + 0.5 * mid)
    arr = arr * (1.0 - 0.20 * ash[..., None]) + rgb(92, 82, 70) * (0.20 * ash[..., None])
    dirt = smoothstep(0.8, 1.9, soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=9))
    arr *= (1.0 - 0.16 * dirt)[..., None]
    arr = scatter_specks(arr, rng, 1700,
                         [(126, 114, 98), (96, 88, 76), (160, 148, 128), (70, 64, 56)],
                         size_range=(0.45, 1.35), alpha_range=(0.14, 0.44))
    arr = scatter_specks(arr, rng, 330,
                         [(150, 100, 64), (112, 74, 50), (182, 170, 148)],
                         size_range=(0.8, 2.0), alpha_range=(0.20, 0.48))
    arr = scatter_specks(arr, rng, 180, [(196, 184, 162), (170, 158, 138)],
                         size_range=(0.5, 1.2), alpha_range=(0.20, 0.50))
    arr += rng.normal(0.0, 1.4, (H, W, 1)).astype(np.float32)
    return arr, None


# ---------------------------------------------------------------------------
# 9. Weathered wood planks (vertical boards)
# ---------------------------------------------------------------------------

def gen_wood_planks(seed=10114, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    boards = 8
    bw = W / boards
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xx += 0.5
    yy += 0.5
    wob = 0.6 * soft_noise(H, W, rng, beta=1.6, fmin=3, fmax=22)
    xw = (xx + wob) % W
    bi_f = np.floor(xw / bw)
    bi = bi_f.astype(np.int32) % boards
    lx = xw - bi_f * bw
    d_edge = np.minimum(lx, bw - lx)
    gap = smoothstep(2.7, 0.75, d_edge + 0.35 * soft_noise(H, W, rng, beta=1.4, fmin=10, fmax=70))
    bevel = smoothstep(7.0, 1.0, d_edge)

    pal = np.array([(176, 140, 92), (158, 122, 78), (190, 156, 108), (148, 112, 70),
                    (170, 134, 86), (184, 148, 100), (162, 126, 82), (196, 164, 116)], np.float32)
    btab = rng.uniform(0.94, 1.06, (boards, 1)).astype(np.float32)
    base = pal[bi] * btab[bi]

    # Per-board butt joints: the board is made of two pieces with different grain.
    joint_y = np.array([-1.0, 168.0, -1.0, 315.0, 236.0, -1.0, 402.0, 116.0], np.float32)
    piece = (yy > joint_y[bi]).astype(np.int32)

    g1 = soft_noise(H, W, rng, beta=1.5, fmin=4, fmax=42, aniso=(0.13, 1.0))
    g2 = soft_noise(H, W, rng, beta=1.2, fmin=18, fmax=130, aniso=(0.12, 1.0))
    g3 = soft_noise(H, W, rng, beta=0.7, fmin=70, fmax=320)
    g1v = np.where(piece == 1, np.roll(g1, 173, axis=0), g1)
    g2v = np.where(piece == 1, np.roll(g2, 211, axis=0), g2)
    g3v = np.where(piece == 1, np.roll(g3, 97, axis=0), g3)

    low = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=7)
    mid = soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=36)
    phase = rng.uniform(0.0, 2 * math.pi, boards)[bi]
    rings = np.sin(2.0 * math.pi * (lx / bw) * 2.6 + 2.1 * g1v
                   + 0.55 * np.sin(2.0 * math.pi * yy / 170.0 + phase) + phase * 0.4)
    ring_amt = 0.5 + 0.5 * rings
    tex = (1.0 + 0.085 * (ring_amt - 0.5) + 0.050 * g2v + 0.032 * g3v
           + 0.055 * low + 0.045 * mid)
    arr = base * tex[..., None]

    # Warm/cool streak tinting within the grain.
    warm = 0.5 + 0.5 * rings
    arr[..., 0] += 6.0 * (warm - 0.5)
    arr[..., 1] += 3.0 * (warm - 0.5)
    arr[..., 2] -= 4.0 * (warm - 0.5)

    # Knots (3 per tile, on different boards).
    knots = [(2, 0.42, 0.30, 18.0), (5, 0.63, 0.66, 15.0), (7, 0.30, 0.82, 12.0)]
    for (kb, kx, ky, kr) in knots:
        dx = lx - kx * bw
        dy = (yy - ky * H) / 2.1
        dy -= np.round(dy / (H / 2.1)) * (H / 2.1)
        rr = np.sqrt(dx * dx + dy * dy) / kr
        m = (bi == kb).astype(np.float32)
        core = np.exp(-(rr ** 2) * 2.2) * m
        swirl = (np.sin(rr * 5.2 + 0.4) * 0.5 + 0.5) * np.exp(-((rr - 0.9) ** 2) * 1.4) * m
        arr = arr * (1.0 - 0.52 * core[..., None]) + rgb(86, 58, 34) * (0.52 * core[..., None])
        arr *= (1.0 - 0.20 * swirl[..., None])

    # Weathering: grey silvering patches, damp darkening near gaps and board ends.
    grey = smoothstep(0.6, 1.7, soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=11))
    arr = arr * (1.0 - 0.26 * grey[..., None]) + rgb(156, 142, 120) * (0.26 * grey[..., None])
    arr *= (0.70 + 0.30 * smoothstep(0.0, 8.0, d_edge))[..., None]
    arr *= (1.0 - 0.16 * bevel * np.clip(0.4 + 0.6 * low, 0, 1))[..., None]

    # Butt joints: dark seam + slightly worn/broken board ends.
    jdist = np.abs(yy - joint_y[bi])
    jmask = (joint_y[bi] > 0).astype(np.float32)
    jseam = smoothstep(2.3, 0.6, jdist) * jmask
    jwear = smoothstep(8.0, 1.0, jdist) * jmask
    arr = arr * (1.0 - 0.30 * jwear[..., None]) + rgb(196, 172, 132) * (0.30 * jwear[..., None])
    arr = arr * (1.0 - 0.88 * jseam[..., None]) + rgb(46, 34, 22) * (0.88 * jseam[..., None])

    # Gap fill (shadowed dark timber) with lighter worn arris on either side.
    gap_col = rgb(46, 34, 22) * (1.0 + 0.25 * soft_noise(H, W, rng, beta=1.2, fmin=20, fmax=120))[..., None]
    arr = arr * (1.0 - gap[..., None]) + gap_col * gap[..., None]
    arr += (smoothstep(4.5, 1.5, d_edge) * (1.0 - gap))[..., None] * 6.0 * np.array([1.0, 0.94, 0.82], np.float32)

    # Splits / checks and nail heads (drawn wrapped on a 2x overlay).
    S = size * 2
    ov = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    for _ in range(7):
        b = int(rng.integers(0, boards))
        x0 = (b * bw + rng.uniform(8, 56)) * 2
        y0 = rng.uniform(20, H - 30) * 2
        ln = rng.uniform(8, 30) * 2
        pts = [(x0, y0), (x0 + rng.normal(0, 1.5), y0 + ln * 0.5), (x0 + rng.normal(0, 2.0), y0 + ln)]
        draw_wrapped_line(od, S, pts, (52, 38, 24, 220), int(rng.choice([2, 3])))
    for b in range(boards):
        nails = [(b * bw + 15, rng.uniform(34, 78)), (b * bw + bw - 15, rng.uniform(300, 470))]
        if joint_y[b] > 0:
            nails = [(b * bw + 15, joint_y[b] - 13), (b * bw + bw - 15, joint_y[b] + 14)]
        for (nx, ny) in nails:
            # rust weep below the nail
            rv = rng.uniform(10, 26) * 2
            od.ellipse((nx * 2 - 5, ny * 2 - 2, nx * 2 + 5, ny * 2 + rv),
                       fill=(104, 62, 34, 46))
            r = 2.7 * 2
            od.ellipse((nx * 2 - r - 2, ny * 2 - r - 2, nx * 2 + r + 2, ny * 2 + r + 2),
                       fill=(58, 47, 36, 160))
            od.ellipse((nx * 2 - r, ny * 2 - r, nx * 2 + r, ny * 2 + r), fill=(48, 40, 32, 255))
            od.ellipse((nx * 2 - r * 0.55, ny * 2 - r * 0.65, nx * 2 + r * 0.1, ny * 2 - r * 0.05),
                       fill=(124, 104, 80, 235))
    ovf = resize_rgba(ov, (size, size))
    arr = composite_rgba(arr, ovf)

    arr += rng.normal(0.0, 1.5, (H, W, 1)).astype(np.float32)
    return arr, None


# ---------------------------------------------------------------------------
# 10. Hay / wicker bales (dense golden weave)
# ---------------------------------------------------------------------------

def gen_hay(seed=11115, size=1024):
    rng = np.random.default_rng(seed)
    H = W = size
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xx += 0.5
    yy += 0.5

    n_str = 32
    sw = W / n_str
    Py = 32.0
    n_band = int(H / Py)

    # Gently swaying vertical splints (periodic warp).
    wx = 4.5 * soft_noise(H, W, rng, beta=1.8, fmin=1, fmax=5, aniso=(0.35, 1.0))
    xw = (xx + wx) % W
    kf = np.floor(xw / sw)
    k = kf.astype(np.int32) % n_str
    u = (xw - kf * sw) / sw

    gold = np.array([(206, 158, 72), (214, 166, 80), (198, 148, 64), (220, 172, 86),
                     (190, 140, 58), (210, 160, 74), (202, 152, 68), (224, 178, 92),
                     (186, 138, 60), (216, 168, 82), (196, 146, 62), (208, 156, 72),
                     (212, 164, 78), (192, 142, 60), (218, 170, 84), (200, 150, 66)],
                    np.float32)
    hgold = np.array([(226, 182, 96), (234, 190, 104), (218, 172, 86), (230, 186, 100),
                      (212, 164, 78), (222, 176, 90)], np.float32)
    scol = gold[k % len(gold)]
    phase_k = (k % 2).astype(np.float32) * 0.5

    edge = np.minimum(u, 1.0 - u)
    splint = smoothstep(0.0, 0.075, edge)
    prof = np.sin(np.pi * np.clip(u, 0.0, 1.0)) ** 0.55

    long = soft_noise(H, W, rng, beta=1.5, fmin=3, fmax=40, aniso=(0.15, 1.0))
    fine = soft_noise(H, W, rng, beta=0.8, fmin=60, fmax=300, aniso=(0.25, 1.0))
    cloud = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=8)
    grain = soft_noise(H, W, rng, beta=0.45, fmin=120, fmax=512)

    ph = rng.uniform(0.0, 2 * math.pi, n_str)[k]
    fibres = 0.5 + 0.5 * np.cos(2 * math.pi * (u * 3.0 + 0.20 * np.sin(2 * math.pi * yy / 512.0 + ph)))
    vshade = (0.68 + 0.32 * prof) * (0.42 + 0.58 * splint)
    vcol = scol * (vshade * (1.0 + 0.055 * long + 0.05 * (fibres - 0.5) * 2 + 0.03 * fine))[..., None]

    # Horizontal weavers: alternate over/under on neighbouring splints -> basket weave.
    yf = yy / Py - phase_k
    d = np.abs(((yf + 0.5) % 1.0) - 0.5) * Py       # px from nearest band centre (0..16)
    band = smoothstep(8.4, 5.0, d)
    bshadow = np.exp(-((d - 10.4) / 1.9) ** 2)
    band_id = np.floor(yf + 0.5).astype(np.int32) % n_band
    htab = hgold[rng.integers(0, len(hgold), n_band)]
    hbtab = rng.uniform(0.93, 1.06, (n_band, 1)).astype(np.float32)
    hfib = 0.5 + 0.5 * np.cos(2 * math.pi * (yf * 5.0 + 0.10 * np.sin(2 * math.pi * xx / 96.0 + 0.7)))
    hshade = ((0.62 + 0.38 * smoothstep(0.0, 0.20, edge))
              * (0.80 + 0.20 * smoothstep(8.4, 5.0, d)))
    hbase = htab[band_id] * hbtab[band_id]
    hcol = hbase * (hshade * (1.0 + 0.045 * long + 0.07 * (hfib - 0.5) * 2 + 0.025 * fine))[..., None]

    arr = vcol * (1.0 - band[..., None]) + hcol * band[..., None]
    arr *= (1.0 - 0.20 * bshadow * (1.0 - band))[..., None]
    arr *= (1.0 + 0.050 * cloud)[..., None]
    # darker worn/damp patches and a faint dusty sun-bleaching
    wear = smoothstep(0.9, 1.9, soft_noise(H, W, rng, beta=1.8, fmin=2, fmax=12))
    arr *= (1.0 - 0.10 * wear)[..., None]
    bleach = smoothstep(0.9, 1.9, soft_noise(H, W, rng, beta=1.8, fmin=2, fmax=12))
    arr = arr * (1.0 - 0.10 * bleach[..., None]) + rgb(232, 198, 126) * (0.10 * bleach[..., None])

    # Loose straw / frayed fibre strands.
    S = size * 2
    ov = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    for _ in range(900):
        x0 = rng.uniform(0, S)
        y0 = rng.uniform(0, S)
        ang = rng.normal(0.0, 0.55)
        ln = rng.uniform(14, 72) * 2
        pts = [(x0, y0),
               (x0 + math.sin(ang) * ln * 0.5 + rng.normal(0, 3.0), y0 + math.cos(ang) * ln * 0.5),
               (x0 + math.sin(ang) * ln + rng.normal(0, 4.5), y0 + math.cos(ang) * ln)]
        if rng.random() < 0.62:
            col = (int(rng.integers(214, 246)), int(rng.integers(178, 208)), int(rng.integers(96, 130)),
                   int(rng.integers(55, 135)))
        else:
            col = (int(rng.integers(108, 148)), int(rng.integers(78, 112)), int(rng.integers(34, 60)),
                   int(rng.integers(45, 110)))
        draw_wrapped_line(od, S, pts, col, int(rng.choice([1, 2, 2, 3])))
    arr = composite_rgba(arr, resize_rgba(ov, (size, size)))

    arr += rng.normal(0.0, 1.6, (H, W, 1)).astype(np.float32)

    height = (0.30 + 0.42 * prof * splint + 0.20 * band * (0.6 + 0.4 * smoothstep(8.4, 5.0, d))
              - 0.22 * (1.0 - splint) - 0.10 * bshadow * (1.0 - band)
              + 0.05 * (fibres - 0.5) + 0.04 * long + 0.025 * fine)
    height = blur(height, 0.5)
    return arr, height


# ---------------------------------------------------------------------------
# 11. Off-white painted metal sheet
# ---------------------------------------------------------------------------

def gen_metal_white(seed=12116, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xx += 0.5
    yy += 0.5
    panels = 4
    pw = W / panels
    wob = 0.35 * soft_noise(H, W, rng, beta=1.6, fmin=2, fmax=12)
    xw = (xx + wob) % W
    pi_f = np.floor(xw / pw)
    pi = pi_f.astype(np.int32) % panels
    lx = xw - pi_f * pw
    ds = np.where(lx < pw * 0.5, lx, lx - pw)

    pal = np.array([(232, 229, 221), (227, 225, 217), (230, 227, 219), (225, 223, 215)],
                   np.float32)
    btab = rng.uniform(0.985, 1.012, panels).astype(np.float32)
    base = pal[pi] * btab[pi][..., None]

    cloud = soft_noise(H, W, rng, beta=2.1, fmin=1, fmax=8)
    mid = soft_noise(H, W, rng, beta=1.8, fmin=3, fmax=26)
    streak = soft_noise(H, W, rng, beta=1.6, fmin=3, fmax=60, aniso=(0.14, 1.0))
    brush = soft_noise(H, W, rng, beta=1.3, fmin=20, fmax=200, aniso=(1.0, 0.12))
    peel = soft_noise(H, W, rng, beta=0.85, fmin=70, fmax=320)
    tex = 1.0 + 0.010 * cloud + 0.008 * mid + 0.014 * streak + 0.007 * brush + 0.007 * peel
    arr = base * tex[..., None]

    # Very subtle standing panel seams.
    hi = np.exp(-((ds + 1.4) / 1.6) ** 2)
    lo = np.exp(-((ds - 2.0) / 2.2) ** 2)
    seam = np.exp(-(ds / 0.9) ** 2)
    arr *= (1.0 + 0.028 * hi - 0.055 * lo - 0.025 * seam)[..., None]

    # Drips/grime gathering near the seams, plus soft weathered patches.
    nears = np.exp(-(np.abs(ds) / 26.0) ** 2)
    drip = smoothstep(0.6, 1.8, streak) * (0.25 + 0.75 * nears) * (0.55 + 0.45 * mid)
    arr = arr * (1.0 - 0.16 * drip[..., None]) + rgb(188, 184, 172) * (0.16 * drip[..., None])
    grime = smoothstep(0.75, 1.9, cloud) * smoothstep(0.2, 1.2, mid)
    arr = arr * (1.0 - 0.09 * grime[..., None]) + rgb(198, 194, 182) * (0.09 * grime[..., None])
    for _ in range(4):
        b = torus_blob(H, W, rng.random(), rng.random(), rng.uniform(14, 32),
                       rng.uniform(10, 22), rng.uniform(0, math.pi))
        arr *= (1.0 - 0.04 * b)[..., None]

    # Fine scratches and dust specks.
    S = size * 2
    ov = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    for _ in range(22):
        x0 = rng.uniform(0, S)
        y0 = rng.uniform(0, S)
        ang = rng.normal(0.05, 0.55)
        ln = rng.uniform(8, 46) * 2
        pts = [(x0, y0),
               (x0 + math.cos(ang) * ln * 0.5 + rng.normal(0, 1.5), y0 + math.sin(ang) * ln * 0.5),
               (x0 + math.cos(ang) * ln, y0 + math.sin(ang) * ln + rng.normal(0, 2.0))]
        if rng.random() < 0.5:
            col = (252, 250, 244, int(rng.integers(28, 70)))
        else:
            col = (156, 152, 142, int(rng.integers(24, 60)))
        draw_wrapped_line(od, S, pts, col, int(rng.choice([1, 2, 2])))
    arr = composite_rgba(arr, resize_rgba(ov, (size, size)))
    arr = scatter_specks(arr, rng, 260, [(176, 172, 162), (160, 156, 146), (204, 200, 190)],
                         size_range=(0.4, 1.0), alpha_range=(0.15, 0.40))
    arr += rng.normal(0.0, 1.2, (H, W, 1)).astype(np.float32)
    return arr, None


# ---------------------------------------------------------------------------
# 12. Olive-drab launcher paint
# ---------------------------------------------------------------------------

def gen_gun_metal(seed=13117, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    large = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=7)
    mid = soft_noise(H, W, rng, beta=1.7, fmin=5, fmax=40)
    brush = soft_noise(H, W, rng, beta=1.3, fmin=18, fmax=180, aniso=(0.16, 1.0))
    peel = soft_noise(H, W, rng, beta=0.8, fmin=80, fmax=320)
    grain = soft_noise(H, W, rng, beta=0.45, fmin=140, fmax=512)
    t = np.clip(0.5 + 0.14 * large + 0.10 * mid + 0.08 * brush + 0.06 * peel + 0.04 * grain, 0.0, 1.0)
    arr = ramp(t, [(0.0, (76, 80, 58)), (0.25, (94, 98, 72)), (0.5, (110, 113, 84)),
                   (0.72, (123, 125, 95)), (0.9, (138, 138, 108)), (1.0, (152, 150, 120))])
    tint = soft_noise(H, W, rng, beta=2.2, fmin=1, fmax=5)
    arr[..., 0] += 2.0 * tint
    arr[..., 1] += 1.5 * tint
    arr[..., 2] -= 1.0 * tint

    # Oil / grease darkening, rubbed-through lighter paint, small chips.
    oil = smoothstep(0.55, 1.7, soft_noise(H, W, rng, beta=1.9, fmin=2, fmax=12)) * (0.55 + 0.45 * mid)
    arr = arr * (1.0 - 0.16 * oil[..., None]) + rgb(66, 70, 51) * (0.16 * oil[..., None])
    worn = smoothstep(0.8, 1.9, soft_noise(H, W, rng, beta=1.9, fmin=2, fmax=14))
    arr = arr * (1.0 - 0.12 * worn[..., None]) + rgb(140, 140, 114) * (0.12 * worn[..., None])
    chips = smoothstep(1.5, 2.4, soft_noise(H, W, rng, beta=0.7, fmin=50, fmax=220))
    arr = arr * (1.0 - 0.45 * chips[..., None]) + rgb(66, 68, 52) * (0.45 * chips[..., None])
    arr = scatter_specks(arr, rng, 220, [(52, 54, 40), (160, 156, 132), (84, 86, 64)],
                         size_range=(0.5, 1.3), alpha_range=(0.20, 0.50))

    # Scratches: pale metal showing through paint + a few dark scuffs.
    S = size * 2
    ov = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    for _ in range(30):
        x0 = rng.uniform(0, S)
        y0 = rng.uniform(0, S)
        ang = rng.normal(0.15, 0.75)
        ln = rng.uniform(10, 84) * 2
        pts = [(x0, y0),
               (x0 + math.cos(ang) * ln * 0.45 + rng.normal(0, 2.0),
                y0 + math.sin(ang) * ln * 0.45 + rng.normal(0, 2.0)),
               (x0 + math.cos(ang) * ln, y0 + math.sin(ang) * ln)]
        if rng.random() < 0.55:
            col = (184, 180, 158, int(rng.integers(60, 130)))
        else:
            col = (50, 52, 38, int(rng.integers(50, 110)))
        draw_wrapped_line(od, S, pts, col, int(rng.choice([1, 2, 2, 3])))
    arr = composite_rgba(arr, resize_rgba(ov, (size, size)))
    arr += rng.normal(0.0, 1.4, (H, W, 1)).astype(np.float32)
    return arr, None


# ---------------------------------------------------------------------------
# 13. Tree bark
# ---------------------------------------------------------------------------

def gen_bark(seed=14118, size=512):
    rng = np.random.default_rng(seed)
    H = W = size
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    xx += 0.5
    yy += 0.5
    # Long vertical plates split by winding fissures (strongly anisotropic torus cells).
    wx = 0.020 * soft_noise(H, W, rng, beta=1.7, fmin=2, fmax=9)
    wy = 0.014 * soft_noise(H, W, rng, beta=1.7, fmin=2, fmax=9)
    d1, d2, cid = torus_voronoi(H, W, 34, rng, aniso=(5.0, 0.8), warp_x=wx, warp_y=wy)
    edge = d2 - d1
    fissure = smoothstep(0.16, 0.035, edge)

    # Longitudinal ridged fibres (elongated along Y).
    r1 = soft_noise(H, W, rng, beta=1.5, fmin=5, fmax=46, aniso=(0.20, 1.0))
    ridge1 = 1.0 - np.abs(np.clip(r1, -2.0, 2.0)) / 2.0
    r2 = soft_noise(H, W, rng, beta=1.2, fmin=22, fmax=120, aniso=(0.22, 1.0))
    ridge2 = 1.0 - np.abs(np.clip(r2, -2.0, 2.0)) / 2.0
    ridge = np.clip(0.66 * ridge1 + 0.34 * ridge2, 0.0, 1.0)

    fine = soft_noise(H, W, rng, beta=1.0, fmin=28, fmax=180, aniso=(0.28, 1.0))
    grain = soft_noise(H, W, rng, beta=0.5, fmin=100, fmax=430, aniso=(0.30, 1.0))
    low = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=7)
    mid = soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=34)
    ctab = rng.uniform(0.90, 1.10, 34).astype(np.float32)
    v = np.clip(0.50 + 0.26 * (ridge - 0.52) + 0.07 * (ctab[cid] - 1.0) * 2.0
                + 0.08 * low + 0.06 * mid + 0.04 * fine + 0.03 * grain, 0.0, 1.0)
    arr = ramp(v, [(0.0, (36, 31, 27)), (0.24, (62, 54, 45)), (0.44, (86, 75, 63)),
                   (0.60, (104, 92, 78)), (0.76, (124, 110, 94)), (0.90, (142, 127, 108)),
                   (1.0, (160, 144, 122))])

    groove = smoothstep(0.44, 0.12, ridge)
    arr = arr * (1.0 - 0.34 * groove[..., None]) + rgb(40, 34, 29) * (0.34 * groove[..., None])
    arr *= (1.0 - 0.22 * blur(fissure, 1.8))[..., None]
    arr = arr * (1.0 - 0.80 * fissure[..., None]) + rgb(27, 24, 21) * (0.80 * fissure[..., None])
    crest = smoothstep(0.66, 0.95, ridge) * (1.0 - fissure)
    arr = arr * (1.0 - 0.28 * crest[..., None]) + rgb(152, 136, 114) * (0.28 * crest[..., None])

    moss = smoothstep(1.1, 2.0, soft_noise(H, W, rng, beta=1.9, fmin=2, fmax=12)) * (0.5 + 0.5 * mid)
    arr = arr * (1.0 - 0.18 * moss[..., None]) + rgb(98, 102, 78) * (0.18 * moss[..., None])
    umber = smoothstep(0.9, 1.9, soft_noise(H, W, rng, beta=1.9, fmin=2, fmax=10))
    arr = arr * (1.0 - 0.14 * umber[..., None]) + rgb(118, 94, 70) * (0.14 * umber[..., None])
    damp = smoothstep(0.9, 2.0, soft_noise(H, W, rng, beta=2.0, fmin=2, fmax=9))
    arr *= (1.0 - 0.08 * damp)[..., None]

    # Peeling strips / short horizontal fissures.
    S = size * 2
    ov = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    for _ in range(20):
        x0 = rng.uniform(0, S)
        y0 = rng.uniform(0, S)
        ang = rng.normal(0.0, 0.30) + (math.pi / 2.0 if rng.random() < 0.20 else 0.0)
        ln = rng.uniform(8, 44) * 2
        pts = [(x0, y0),
               (x0 + math.cos(ang) * ln * 0.5 + rng.normal(0, 2.0), y0 + math.sin(ang) * ln * 0.5),
               (x0 + math.cos(ang) * ln, y0 + math.sin(ang) * ln + rng.normal(0, 2.0))]
        draw_wrapped_line(od, S, pts, (30, 26, 22, int(rng.integers(100, 185))),
                          int(rng.choice([2, 3, 3])))
    arr = composite_rgba(arr, resize_rgba(ov, (size, size)))

    arr = scatter_specks(arr, rng, 900, [(42, 36, 31), (60, 50, 41), (76, 64, 52)],
                         size_range=(0.45, 1.3), alpha_range=(0.18, 0.48))
    arr = scatter_specks(arr, rng, 700, [(166, 150, 126), (140, 124, 104), (188, 170, 142)],
                         size_range=(0.45, 1.2), alpha_range=(0.16, 0.42))
    arr += rng.normal(0.0, 1.5, (H, W, 1)).astype(np.float32)
    return arr, None


# ---------------------------------------------------------------------------
# 14. Leaf sprig atlas (1024 RGBA, 2x2 cells of 512, transparent background)
# ---------------------------------------------------------------------------

LEAF_FAMILIES = [
    ((24, 50, 20), (42, 78, 26), -0.55),
    ((30, 60, 23), (56, 92, 30), -0.35),
    ((38, 70, 26), (72, 108, 34), -0.15),
    ((46, 80, 28), (90, 124, 40), 0.05),
    ((56, 92, 32), (108, 140, 46), 0.25),
    ((70, 104, 38), (128, 154, 54), 0.45),
    ((86, 114, 44), (146, 166, 64), 0.65),
]


def _pick_leaf_family(rng, bias):
    q = bias + rng.normal(0.0, 0.30) - 0.03
    d = np.array([f[2] for f in LEAF_FAMILIES], np.float32)
    w = np.exp(-((d - q) / 0.33) ** 2)
    w /= w.sum()
    return LEAF_FAMILIES[int(rng.choice(len(LEAF_FAMILIES), p=w))]


def _draw_leaf(canvas, rng, bx, by, ang, length, width, col_base, col_tip,
               curve=0.10, serr=0.0, teeth=7):
    """Alpha-over one shaded, veined leaf onto a float RGBA canvas (RGB 0..255, A 0..1)."""
    H, W = canvas.shape[:2]
    ca, sa = math.cos(ang), math.sin(ang)
    half_w = width * 0.5
    bend = curve * length
    pad = half_w + abs(bend) * 1.3 + 5.0
    x0 = max(0, int(math.floor(min(bx, bx + ca * length) - pad)))
    x1 = min(W, int(math.ceil(max(bx, bx + ca * length) + pad)))
    y0 = max(0, int(math.floor(min(by, by + sa * length) - pad)))
    y1 = min(H, int(math.ceil(max(by, by + sa * length) + pad)))
    if x1 <= x0 or y1 <= y0:
        return
    yy, xx = np.mgrid[y0:y1, x0:x1].astype(np.float32)
    dx = xx + 0.5 - bx
    dy = yy + 0.5 - by
    xl = dx * ca + dy * sa
    yl = -dx * sa + dy * ca
    t = xl / length
    tc = np.clip(t, 0.0, 1.0)
    off = bend * 4.0 * tc * (1.0 - tc)
    yc = yl - off
    hw = half_w * (np.clip(np.sin(np.pi * tc), 0.0, 1.0) ** 0.68) * (1.12 - 0.28 * tc)
    if serr > 0:
        saw = np.abs(((tc * teeth) % 1.0) - 0.5) * 2.0 - 0.5
        hw = hw * (1.0 + serr * saw)
    sd = hw - np.abs(yc)
    alpha = smoothstep(0.0, 1.5, sd) * smoothstep(0.0, 2.5, xl) * smoothstep(0.0, 2.5, length - xl)
    if float(alpha.max()) <= 0.0:
        return

    tg = smoothstep(0.0, 1.0, tc)
    col = col_base[None, None, :] * (1.0 - tg[..., None]) + col_tip[None, None, :] * tg[..., None]
    # darker rim for a crisp cut-out silhouette
    rim = smoothstep(3.0, 0.0, sd)
    col = col * (1.0 - 0.32 * rim[..., None]) + (col * 0.60) * (0.32 * rim[..., None])
    # lit / shaded halves
    sd_ratio = np.clip(yc / np.maximum(hw, 1.0), -1.0, 1.0)
    col *= (1.0 - 0.065 * sd_ratio)[..., None]
    # midrib
    ribw = max(1.1, 0.009 * length)
    rib = np.exp(-((yc / ribw) ** 2)) * smoothstep(0.0, 0.04, tc) * smoothstep(1.0, 0.94, tc)
    rib_col = np.clip(col * 0.76, 0.0, 255.0)
    col = col * (1.0 - 0.34 * rib[..., None]) + rib_col * (0.34 * rib[..., None])
    # side veins fanning from the midrib
    vph = rng.uniform(0.0, 2.0 * math.pi)
    ratio = np.clip(np.abs(yc) / np.maximum(hw, 1e-3), 0.0, 1.0)
    veins = 0.5 + 0.5 * np.cos(2.0 * math.pi * (tc * 6.5 + 0.75 * ratio + vph))
    veins *= smoothstep(0.95, 0.35, ratio) * smoothstep(0.05, 0.16, tc) * smoothstep(0.96, 0.78, tc)
    col *= (1.0 + 0.085 * veins)[..., None]
    # soft sheen along the lit edge
    hl = np.exp(-(((yc + 0.42 * hw) / (0.24 * hw + 1.5)) ** 2)) * np.sin(np.pi * tc)
    col *= (1.0 + 0.075 * hl)[..., None]
    col = np.clip(col, 0.0, 255.0)

    a = alpha.astype(np.float32)
    dst = canvas[y0:y1, x0:x1]
    da = dst[..., 3]
    out_a = a + da * (1.0 - a)
    safe = np.maximum(out_a, 1e-6)
    out_rgb = (col * a[..., None] + dst[..., :3] * da[..., None] * (1.0 - a[..., None])) / safe[..., None]
    dst[..., :3] = out_rgb
    dst[..., 3] = out_a


def _bezier_pts(p0, p1, p2, n=24):
    t = np.linspace(0.0, 1.0, n)
    x = (1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t ** 2 * p2[0]
    y = (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t ** 2 * p2[1]
    return list(zip(x.tolist(), y.tolist()))


def _tangent(pts, idx):
    a = pts[max(0, idx - 1)]
    b = pts[min(len(pts) - 1, idx + 1)]
    return math.atan2(b[1] - a[1], b[0] - a[0])


def _clamp_leaf_len(bx, by, ang, length, margin=14.0, cell=512.0):
    c, s = math.cos(ang), math.sin(ang)
    lim = cell - margin
    tm = 1.0
    if c > 1e-3:
        tm = min(tm, (lim - bx) / (c * length))
    if c < -1e-3:
        tm = min(tm, (margin - bx) / (c * length))
    if s > 1e-3:
        tm = min(tm, (lim - by) / (s * length))
    if s < -1e-3:
        tm = min(tm, (margin - by) / (s * length))
    return length * max(0.28, min(1.0, tm))


def _render_leaf_tile(rng, variant, cell=512, ss=2):
    """Build one 512 leaf-cluster cell; returns straight RGBA float (RGB 0..255, A 0..1).

    Each cell is a dense, overlapping leafy sprig filling most of the square with an
    irregular cut-out silhouette (transparent gaps around the edge and between lobes).
    """
    S = cell * ss
    branches = []
    leaves = []
    wr_mult = {0: 1.08, 1: 1.14, 2: 1.04, 3: 1.08}[variant]

    def add_branch(p0, p1, p2, w0, w1, n=24):
        pts = _bezier_pts(p0, p1, p2, n)
        branches.append({"pts": pts, "w0": w0, "w1": w1})
        return pts

    def push_leaf(px, py, ang, L_range, wr, serr, curve, layer, bias):
        px = min(486.0, max(26.0, px))
        py = min(486.0, max(26.0, py))
        wr_eff = wr * wr_mult
        L0 = rng.uniform(*L_range)
        # keep the blade's lateral bulge inside the cell as well as its tip
        mg = 13.5 + 0.31 * L0 * wr_eff
        L = _clamp_leaf_len(px, py, ang, L0, margin=mg)
        leaves.append({"x": px, "y": py, "ang": ang, "L": L,
                       "W": L * wr_eff * rng.uniform(0.88, 1.12),
                       "serr": serr, "teeth": int(rng.integers(6, 10)),
                       "curve": rng.normal(0.0, curve),
                       "layer": layer + rng.normal(0.0, 0.22),
                       "bias": bias + rng.normal(0.0, 0.13)})

    def add_leaves(pts, count, L_range, wr, serr, curve, layer, bias,
                   spread=0.95, start=0.12, end=0.95, side0=1, extra_ang=0.0):
        for i in range(count):
            tt = start + (end - start) * (i + rng.uniform(0.15, 0.85)) / max(1, count)
            idx = int(round(tt * (len(pts) - 1)))
            px, py = pts[idx]
            tang = _tangent(pts, idx)
            side = side0 if i % 2 == 0 else -side0
            ang = tang + side * rng.uniform(0.48, 1.02) * spread + extra_ang + rng.normal(0.0, 0.10)
            push_leaf(px, py, ang, L_range, wr, serr, curve, layer, bias)

    def add_tip(pts, count, L_range, wr, serr, curve, layer, bias, fan=0.55):
        px, py = pts[-1]
        tang = _tangent(pts, len(pts) - 1)
        for j in range(count):
            da = (j - (count - 1) / 2.0) * rng.uniform(fan * 0.8, fan * 1.25)
            push_leaf(px, py, tang + da + rng.normal(0.0, 0.08), L_range, wr, serr, curve, layer, bias)

    def add_cluster(cx, cy, count, L_range, wr, serr, curve, layer, bias, jitter=13.0):
        cx = min(474.0, max(38.0, cx))
        cy = min(474.0, max(38.0, cy))
        for _ in range(count):
            ang = rng.uniform(0.0, 2.0 * math.pi)
            px = cx + rng.uniform(-jitter, jitter)
            py = cy + rng.uniform(-jitter, jitter)
            push_leaf(px, py, ang, L_range, wr, serr, curve, layer, bias)

    def branch_from(px, py, ang, ln, w0, w1, bow=12.0, clamp_lo=26.0, clamp_hi=486.0):
        ex = min(clamp_hi, max(clamp_lo, px + math.cos(ang) * ln))
        ey = min(clamp_hi, max(clamp_lo, py + math.sin(ang) * ln))
        mx = (px + ex) * 0.5 + rng.normal(0.0, 8.0)
        my = (py + ey) * 0.5 - bow * rng.uniform(0.4, 1.2)
        return add_branch((px, py), (mx, my), (ex, ey), w0, w1)

    if variant == 0:
        # Dense upright sprig with serrated ovate leaves.
        stem = add_branch((258, 502), (232, 320), (252, 34), 6.0, 2.0)
        add_leaves(stem, 20, (48, 78), 0.52, 0.22, 0.10, 0.85, -0.06, spread=1.0, start=0.03, end=0.95)
        add_tip(stem, 5, (48, 76), 0.52, 0.22, 0.10, 1.10, 0.04, fan=0.62)
        specs = [(0.09, -1, 138, 12, -0.10), (0.19, 1, 158, 13, -0.02), (0.30, -1, 148, 12, -0.06),
                 (0.41, 1, 162, 13, 0.02), (0.52, -1, 148, 12, -0.03), (0.63, 1, 150, 13, 0.05),
                 (0.74, -1, 128, 11, 0.00), (0.84, 1, 116, 10, 0.05), (0.93, -1, 92, 8, 0.07)]
        for (tt, side, ln, cnt, bias) in specs:
            idx = int(tt * (len(stem) - 1))
            px, py = stem[idx]
            tang = _tangent(stem, idx)
            bpts = branch_from(px, py, tang + side * 0.95, ln, 3.0, 1.2, bow=10.0)
            add_leaves(bpts, cnt, (44, 72), 0.50, 0.22, 0.11, 0.95, bias, spread=0.95,
                       start=0.10, end=0.93, side0=side)
            add_tip(bpts, 5, (46, 74), 0.50, 0.22, 0.11, 1.08, bias + 0.08)
        for (cx, cy, cnt, bias) in [(76, 474, 13, -0.12), (440, 474, 13, -0.10), (62, 300, 10, -0.10),
                                     (454, 295, 10, -0.07), (112, 78, 10, -0.02), (398, 68, 10, 0.00),
                                     (92, 180, 8, -0.06), (430, 180, 8, -0.02),
                                     (186, 430, 11, -0.10), (330, 430, 11, -0.09),
                                     (200, 112, 10, -0.05), (318, 108, 10, -0.03)]:
            add_cluster(cx, cy, cnt, (44, 70), 0.50, 0.22, 0.11, 0.55, bias, jitter=12.0)

    elif variant == 1:
        # Spreading diagonal sprig with longer, smoother leaves; still dense.
        stem = add_branch((48, 470), (250, 236), (472, 46), 5.6, 1.8)
        add_leaves(stem, 16, (46, 80), 0.42, 0.06, 0.10, 0.85, 0.02, spread=0.98, start=0.05, end=0.93)
        add_tip(stem, 5, (46, 74), 0.42, 0.06, 0.10, 1.10, 0.10, fan=0.6)
        specs = [(0.12, 1, 106, 10, -0.02), (0.25, -1, 122, 11, 0.04), (0.38, 1, 132, 12, -0.01),
                 (0.51, -1, 126, 11, 0.05), (0.63, 1, 118, 11, 0.02), (0.75, -1, 108, 10, 0.07),
                 (0.86, 1, 92, 9, 0.04), (0.94, -1, 74, 7, 0.08)]
        for (tt, side, ln, cnt, bias) in specs:
            idx = int(tt * (len(stem) - 1))
            px, py = stem[idx]
            tang = _tangent(stem, idx)
            bpts = branch_from(px, py, tang + side * 0.86, ln, 2.8, 1.1, bow=10.0)
            add_leaves(bpts, cnt, (44, 74), 0.41, 0.06, 0.11, 0.95, bias, spread=0.92,
                       start=0.12, end=0.90, side0=side)
            add_tip(bpts, 5, (46, 72), 0.41, 0.06, 0.11, 1.08, bias + 0.08)
        for (cx, cy, cnt, bias) in [(72, 86, 12, -0.08), (152, 54, 10, -0.04), (430, 70, 12, 0.00),
                                     (464, 146, 10, 0.02), (64, 388, 12, -0.10), (44, 290, 9, -0.08),
                                     (120, 466, 11, -0.06), (350, 478, 12, -0.05), (468, 384, 11, -0.03),
                                     (288, 54, 10, 0.04), (206, 142, 11, -0.04), (330, 320, 13, -0.02),
                                     (414, 306, 12, -0.04), (252, 436, 12, -0.07), (142, 250, 11, -0.06),
                                     (370, 398, 11, -0.05)]:
            add_cluster(cx, cy, cnt, (44, 72), 0.41, 0.06, 0.11, 0.55, bias, jitter=12.0)

    elif variant == 2:
        # Broad-leaf fan: large, bold leaves rising from the bottom.
        base = (258, 500)
        for (a, ln, bias) in [(-0.80, 300, -0.10), (-0.20, 340, -0.01), (0.40, 310, -0.05)]:
            ex = min(482, max(30, base[0] + math.sin(a) * ln))
            ey = min(488, max(36, base[1] - math.cos(a) * ln))
            mx = (base[0] + ex) * 0.5 + rng.normal(0, 14)
            my = (base[1] + ey) * 0.5 - 22
            bpts = add_branch(base, (mx, my), (ex, ey), 5.8, 1.8)
            add_leaves(bpts, 13, (60, 94), 0.60, 0.10, 0.10, 0.95, bias, spread=1.0,
                       start=0.12, end=0.94)
            add_tip(bpts, 5, (60, 92), 0.60, 0.10, 0.10, 1.08, bias + 0.08, fan=0.62)
            for tt, side in [(0.34, 1 if a < 0 else -1), (0.56, -1 if a < 0 else 1), (0.76, 1 if a < 0 else -1)]:
                idx = int(tt * (len(bpts) - 1))
                px, py = bpts[idx]
                tang = _tangent(bpts, idx)
                ex2 = min(480, max(30, px + math.cos(tang + side * 0.96) * 104))
                ey2 = min(476, max(30, py + math.sin(tang + side * 0.96) * 104))
                tpts = add_branch((px, py), ((px + ex2) * 0.5 + rng.normal(0, 7),
                                             (py + ey2) * 0.5 - 8), (ex2, ey2), 2.8, 1.2)
                add_leaves(tpts, 6, (56, 86), 0.60, 0.10, 0.10, 0.95, bias + 0.03,
                           spread=0.95, start=0.16, end=0.92, side0=side)
                add_tip(tpts, 4, (58, 86), 0.60, 0.10, 0.10, 1.08, bias + 0.10)
        for (cx, cy, cnt, bias) in [(86, 108, 12, -0.10), (248, 74, 11, -0.04), (424, 108, 12, -0.06),
                                     (56, 268, 10, -0.08), (456, 274, 10, -0.04), (118, 430, 11, -0.08),
                                     (398, 430, 11, -0.05), (258, 252, 11, -0.10),
                                     (176, 268, 11, -0.07), (344, 272, 11, -0.06),
                                     (196, 168, 11, -0.05), (326, 160, 11, -0.04)]:
            add_cluster(cx, cy, cnt, (54, 82), 0.58, 0.10, 0.10, 0.55, bias, jitter=14.0)

    else:
        # Dense rounded canopy cluster: branches radiating from the centre.
        center = (256, 266)
        for k in range(9):
            a = -math.pi / 2.0 + k * (2.0 * math.pi / 9.0) + rng.normal(0.0, 0.09)
            ln = rng.uniform(160, 218)
            ex = min(480, max(32, center[0] + math.cos(a) * ln))
            ey = min(480, max(32, center[1] + math.sin(a) * ln))
            mx = (center[0] + ex) * 0.5 - math.sin(a) * rng.uniform(-22, 22)
            my = (center[1] + ey) * 0.5 + math.cos(a) * rng.uniform(-22, 22)
            bpts = add_branch((center[0] + rng.normal(0, 4), center[1] + rng.normal(0, 4)),
                              (mx, my), (ex, ey), 4.0, 1.4)
            add_leaves(bpts, 14, (42, 70), 0.50, 0.22, 0.12, 0.95, -0.05 + 0.04 * (k % 2),
                       spread=1.0, start=0.16, end=0.95)
            add_tip(bpts, 5, (42, 68), 0.50, 0.22, 0.12, 1.08, 0.05, fan=0.62)
        for k in range(10):
            a = -math.pi / 2.0 + (k + 0.5) * 2.0 * math.pi / 10.0 + rng.normal(0.0, 0.08)
            rr = rng.uniform(164, 202)
            cx = min(478, max(34, center[0] + math.cos(a) * rr))
            cy = min(478, max(34, center[1] + math.sin(a) * rr))
            add_cluster(cx, cy, 14, (40, 66), 0.50, 0.22, 0.12, 0.55,
                        -0.10 + 0.06 * rng.random(), jitter=13.0)
        for k in range(7):
            a = -math.pi / 2.0 + (k + 0.25) * 2.0 * math.pi / 7.0 + rng.normal(0.0, 0.10)
            rr = rng.uniform(106, 140)
            add_cluster(center[0] + math.cos(a) * rr, center[1] + math.sin(a) * rr, 11,
                        (40, 64), 0.50, 0.22, 0.12, 0.50, -0.10, jitter=15.0)
        add_cluster(center[0], center[1], 24, (38, 62), 0.50, 0.22, 0.12, 0.45, -0.12, jitter=38.0)

    # Background filler foliage along the edges and inner holes so each cell reads as a
    # lush, mostly closed leaf mass (still with a ragged cut-out silhouette at the margin).
    fill_wr = {0: 0.52, 1: 0.45, 2: 0.60, 3: 0.52}[variant]
    fill_serr = {0: 0.22, 1: 0.06, 2: 0.10, 3: 0.22}[variant]
    fill_curve = {0: 0.11, 1: 0.11, 2: 0.10, 3: 0.12}[variant]
    fill_L = {0: (46, 72), 1: (46, 74), 2: (58, 86), 3: (42, 68)}[variant]
    fill_pts = [(56, 60), (256, 48), (456, 60), (48, 170), (464, 170), (48, 352), (464, 352),
                (58, 456), (256, 464), (454, 456), (150, 250), (362, 250)]
    if variant == 1:
        fill_pts += [(144, 396), (402, 300), (392, 132), (188, 106),
                     (100, 430), (430, 420), (250, 326), (338, 204),
                     (250, 128), (428, 372), (312, 392)]
    elif variant == 3:
        fill_pts += [(140, 140), (380, 392), (110, 360), (410, 180), (256, 122),
                     (118, 262), (402, 322), (256, 268)]
    fill_cnt = 12 if variant in (1, 3) else 10
    for i, (cx, cy) in enumerate(fill_pts):
        add_cluster(cx, cy, fill_cnt, fill_L, fill_wr, fill_serr, fill_curve, 0.48,
                    -0.13 + 0.05 * (i % 3), jitter=13.0)

    # Twigs first.
    twig = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    td = ImageDraw.Draw(twig)
    for br in branches:
        pts = [(p[0] * ss, p[1] * ss) for p in br["pts"]]
        bc = np.array([58.0, 47.0, 30.0]) + rng.normal(0.0, 5.0, 3)
        col = (int(np.clip(bc[0], 26, 100)), int(np.clip(bc[1], 22, 88)),
               int(np.clip(bc[2], 14, 58)), 255)
        n = len(pts) - 1
        for i in range(n):
            t = i / max(1, n - 1)
            wpx = max(1, int(round(br["w0"] * (1.0 - t) + br["w1"] * t)))
            td.line([pts[i], pts[i + 1]], fill=col, width=wpx)
    ta = np.asarray(twig, np.float32)
    canvas = np.zeros((S, S, 4), np.float32)
    canvas[..., :3] = ta[..., :3]
    canvas[..., 3] = ta[..., 3] / 255.0

    # Leaves: back/dark first, front/bright on top.
    leaves.sort(key=lambda l: (l["layer"], l["bias"]))
    for lf in leaves:
        fam = _pick_leaf_family(rng, lf["bias"])
        base = np.clip(np.array(fam[0], np.float32) * rng.uniform(0.90, 1.08, 3)
                       + rng.normal(0.0, 3.0, 3), 0.0, 255.0)
        tip = np.clip(np.array(fam[1], np.float32) * rng.uniform(0.90, 1.08, 3)
                      + rng.normal(0.0, 3.0, 3), 0.0, 255.0)
        if rng.random() < 0.04:  # occasional sun-warmed leaf
            base = np.clip(base + np.array([12.0, 4.0, -3.0]), 0, 255)
            tip = np.clip(tip + np.array([16.0, 7.0, -7.0]), 0, 255)
        _draw_leaf(canvas, rng, lf["x"] * ss, lf["y"] * ss, lf["ang"], lf["L"] * ss,
                   lf["W"] * ss, base, tip, curve=lf["curve"], serr=lf["serr"], teeth=lf["teeth"])

    # Premultiplied-alpha downsample.
    pm = canvas[..., :3] / 255.0 * canvas[..., 3:4]
    pm_img = Image.fromarray(np.clip(pm * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGB")
    al_img = Image.fromarray(np.clip(canvas[..., 3] * 255.0 + 0.5, 0, 255).astype(np.uint8), "L")
    pm2 = np.asarray(pm_img.resize((cell, cell), Image.LANCZOS), np.float32) / 255.0
    a2 = np.asarray(al_img.resize((cell, cell), Image.LANCZOS), np.float32) / 255.0
    rgb = np.zeros((cell, cell, 3), np.float32)
    np.divide(pm2, a2[..., None], out=rgb, where=a2[..., None] > 1e-4)
    # clean transparent gutter at the cell border so neighbouring atlas cells never bleed
    gy, gx = np.mgrid[0:cell, 0:cell].astype(np.float32)
    edge = np.minimum(np.minimum(gx + 0.5, cell - gx - 0.5), np.minimum(gy + 0.5, cell - gy - 0.5))
    gutter = smoothstep(0.0, 5.0, edge)
    a2 = a2 * gutter
    return np.concatenate([np.clip(rgb * 255.0, 0, 255), a2[..., None]], axis=-1)


def gen_leaves(seed=15119):
    rng = np.random.default_rng(seed)
    atlas = np.zeros((1024, 1024, 4), np.float32)
    for variant in range(4):
        tile = _render_leaf_tile(rng, variant)
        ty, tx = divmod(variant, 2)
        atlas[ty * 512:(ty + 1) * 512, tx * 512:(tx + 1) * 512] = tile
    a = atlas[..., 3]
    a[a < 0.012] = 0.0
    atlas[..., 3] = a
    atlas[..., :3] = np.where(a[..., None] > 0.0, atlas[..., :3], 0.0)
    rgba = np.concatenate([atlas[..., :3], atlas[..., 3:4] * 255.0], axis=-1)
    save_rgba("leaves.png", rgba)
    cov = float((a > 0.5).mean())
    cell_cov = [float((a[ty * 512:(ty + 1) * 512, tx * 512:(tx + 1) * 512] > 0.5).mean())
                for ty in range(2) for tx in range(2)]
    print(f"[atlas] leaves.png              1024x1024 RGBA 2x2 cells  opaque coverage={cov*100:.1f}%  "
          f"cells={[round(c*100) for c in cell_cov]}%")
    return atlas


# ---------------------------------------------------------------------------
# 15. Sign plates & decals (not tileable)
# ---------------------------------------------------------------------------

_FONT_CANDIDATES = {
    "impact": ["impact.ttf", "Impact.ttf"],
    "arialbd": ["arialbd.ttf", "Arial Bold.ttf", "Arial_Bold.ttf"],
}
_FONT_DIRS = [Path("C:/Windows/Fonts"), Path("/usr/share/fonts/truetype/msttcorefonts"),
              Path("/usr/share/fonts/truetype/dejavu"), Path("/Library/Fonts"),
              Path("/System/Library/Fonts/Supplemental")]


def _find_font(kind):
    for name in _FONT_CANDIDATES[kind]:
        for folder in _FONT_DIRS:
            p = folder / name
            if p.exists():
                return str(p)
    # Pillow bundles DejaVuSans-Bold; deterministic fallback if Impact/Arial are absent.
    return "DejaVuSans-Bold.ttf"


def _fit_text(text, kind, max_w, max_h, tracking_ratio=0.0, ss=2):
    """Largest integer font size whose rendered cap block fits max_w x max_h (final px)."""
    path = _find_font(kind)
    lo, hi, best = 8, 420, 8
    while lo <= hi:
        mid = (lo + hi) // 2
        font = ImageFont.truetype(path, int(round(mid * ss)))
        tr = tracking_ratio * mid * ss
        w = sum(font.getlength(ch) for ch in text) + tr * max(0, len(text) - 1)
        bb = font.getbbox(text, anchor="ls")
        if w <= max_w * ss and (bb[3] - bb[1]) <= max_h * ss:
            best = mid
            lo = mid + 1
        else:
            hi = mid - 1
    return best


def _downsample_rgba_pm(img, w, h):
    """Premultiplied-alpha downsample of a PIL RGBA image; returns straight RGBA 0..1."""
    arr = np.asarray(img.convert("RGBA"), np.float32) / 255.0
    pm = arr[..., :3] * arr[..., 3:4]
    pm2 = np.asarray(Image.fromarray(np.clip(pm * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGB")
                     .resize((w, h), Image.LANCZOS), np.float32) / 255.0
    a2 = np.asarray(Image.fromarray(np.clip(arr[..., 3] * 255.0 + 0.5, 0, 255).astype(np.uint8), "L")
                    .resize((w, h), Image.LANCZOS), np.float32) / 255.0
    rgb = np.zeros((h, w, 3), np.float32)
    np.divide(pm2, a2[..., None], out=rgb, where=a2[..., None] > 1e-4)
    return np.concatenate([rgb, a2[..., None]], axis=-1)


def _text_layout(text, kind, size, tracking_ratio=0.0, fill=(0, 0, 0, 255), ss=3):
    """Render text at ss x supersampling; returns (straight RGBA float layer, per-char boxes)."""
    path = _find_font(kind)
    font = ImageFont.truetype(path, int(round(size * ss)))
    tr = tracking_ratio * size * ss
    widths = [font.getlength(ch) for ch in text]
    w_total = sum(widths) + tr * max(0, len(text) - 1)
    bb = font.getbbox(text, anchor="ls")
    pad = int(math.ceil(size * ss * 0.32))
    Wp = int(math.ceil(w_total)) + 2 * pad
    Hp = int(math.ceil(bb[3] - bb[1])) + 2 * pad
    img = Image.new("RGBA", (Wp, Hp), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    x = float(pad)
    by = pad - bb[1]
    boxes = []
    for i, ch in enumerate(text):
        d.text((x, by), ch, font=font, fill=fill, anchor="ls")
        boxes.append((x / ss, (x + widths[i]) / ss, (by + bb[1]) / ss, (by + bb[3]) / ss))
        x += widths[i] + tr
    layer = _downsample_rgba_pm(img, max(1, int(round(Wp / ss))), max(1, int(round(Hp / ss))))
    return layer, boxes


def _paste_layer(canvas, layer, cx, cy, alpha_scale=1.0, flip_x=False):
    """Alpha-over an RGBA float layer (RGB 0..1) onto an RGB float canvas (0..255)."""
    if flip_x:
        layer = layer[:, ::-1]
    lh, lw = layer.shape[:2]
    H, W = canvas.shape[:2]
    x0 = int(round(cx - lw / 2.0))
    y0 = int(round(cy - lh / 2.0))
    xa, ya = max(0, x0), max(0, y0)
    xb, yb = min(W, x0 + lw), min(H, y0 + lh)
    if xb <= xa or yb <= ya:
        return canvas
    sub = layer[ya - y0:yb - y0, xa - x0:xb - x0]
    a = np.clip(sub[..., 3:4] * alpha_scale, 0.0, 1.0)
    canvas[ya:yb, xa:xb] = canvas[ya:yb, xa:xb] * (1.0 - a) + sub[..., :3] * 255.0 * a
    return canvas


def _over_rgb(canvas, layer, alpha_scale=1.0):
    a = np.clip(layer[..., 3:4] * alpha_scale, 0.0, 1.0)
    return canvas * (1.0 - a) + layer[..., :3] * 255.0 * a


def _scratch_overlay(w, h, rng, count, light_col=(252, 236, 190), dark_col=(74, 52, 22),
                     len_range=(5, 34), light_alpha=(18, 55), dark_alpha=(18, 55),
                     width_choices=(1, 2), angle_mean=0.0, angle_sd=0.85, ss=2):
    img = Image.new("RGBA", (w * ss, h * ss), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    for _ in range(count):
        x0 = rng.uniform(0, w * ss)
        y0 = rng.uniform(0, h * ss)
        ang = rng.normal(angle_mean, angle_sd)
        ln = rng.uniform(*len_range) * ss
        pts = [(x0, y0),
               (x0 + math.cos(ang) * ln * 0.5 + rng.normal(0, 1.2),
                y0 + math.sin(ang) * ln * 0.5 + rng.normal(0, 1.2)),
               (x0 + math.cos(ang) * ln, y0 + math.sin(ang) * ln)]
        if rng.random() < 0.5:
            col = tuple(light_col) + (int(rng.integers(*light_alpha)),)
        else:
            col = tuple(dark_col) + (int(rng.integers(*dark_alpha)),)
        d.line(pts, fill=col, width=int(rng.choice(width_choices)), joint="curve")
    return _downsample_rgba_pm(img, w, h)


def _specks_nowrap(rgb, rng, count, palette, size_range=(0.5, 1.5), alpha_range=(0.2, 0.5), ss=2):
    """Like scatter_specks but without wrapping (for non-tileable sign plates)."""
    h, w = rgb.shape[:2]
    S_w, S_h = w * ss, h * ss
    overlay = Image.new("RGBA", (S_w, S_h), (0, 0, 0, 0))
    d = ImageDraw.Draw(overlay)
    for _ in range(count):
        x = rng.uniform(0, S_w)
        y = rng.uniform(0, S_h)
        r = rng.uniform(*size_range) * ss
        col = palette[rng.integers(len(palette))]
        a = int(round(255 * rng.uniform(*alpha_range)))
        d.ellipse((x - r, y - r, x + r, y + r), fill=(int(col[0]), int(col[1]), int(col[2]), a))
    return _over_rgb(rgb, _downsample_rgba_pm(overlay, w, h))


def _paste_alpha(alpha_layer, w, h, cx, cy):
    """Place a 2D alpha layer centred at (cx, cy) on a zero canvas of (h, w)."""
    lh, lw = alpha_layer.shape
    out = np.zeros((h, w), np.float32)
    x0 = int(round(cx - lw / 2.0))
    y0 = int(round(cy - lh / 2.0))
    xa, ya = max(0, x0), max(0, y0)
    xb, yb = min(w, x0 + lw), min(h, y0 + lh)
    if xb <= xa or yb <= ya:
        return out
    out[ya:yb, xa:xb] = alpha_layer[ya - y0:yb - y0, xa - x0:xb - x0]
    return out


def _sign_base(w, h, bg, draw_fn, ss=2):
    """Draw rounded shapes at ss x and return float RGB (0..255)."""
    img = Image.new("RGB", (w * ss, h * ss), bg)
    d = ImageDraw.Draw(img)
    draw_fn(d, ss)
    return np.asarray(img.resize((w, h), Image.LANCZOS), np.float32)


def gen_keep_back(seed=16001):
    """768x160 golden enamel sign, mirrored KEEP BACK, rounded red corner accents. Opaque."""
    rng = np.random.default_rng(seed)
    W, H = 768, 160

    def draw(d, ss):
        d.rectangle((0, 0, W * ss, H * ss), fill=(24, 46, 38))
        d.rounded_rectangle((5 * ss, 5 * ss, (W - 5) * ss, (H - 5) * ss), radius=25 * ss,
                            fill=(194, 54, 40))
        d.rounded_rectangle((5 * ss, 5 * ss, (W - 5) * ss, (H - 5) * ss), radius=25 * ss,
                            outline=(122, 30, 24), width=2 * ss)
        # yellow face uses a smaller corner radius so red shows as rounded corner accents
        d.rounded_rectangle((10 * ss, 10 * ss, (W - 10) * ss, (H - 10) * ss), radius=13 * ss,
                            fill=(240, 190, 46))
        d.rounded_rectangle((10 * ss, 10 * ss, (W - 10) * ss, (H - 10) * ss), radius=13 * ss,
                            outline=(92, 68, 20), width=2 * ss)

    canvas = _sign_base(W, H, (24, 46, 38), draw, ss=2)

    text = "KEEP BACK"
    size = _fit_text(text, "impact", 650, 100, tracking_ratio=0.035)
    layer, _ = _text_layout(text, "impact", size, tracking_ratio=0.035, fill=(20, 18, 13, 255), ss=3)
    canvas = _paste_layer(canvas, layer, W / 2, H / 2 + 1.0, flip_x=True)  # mirrored lettering

    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    low = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=5)
    mid = soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=30)
    fine = soft_noise(H, W, rng, beta=0.8, fmin=50, fmax=300)
    canvas *= (1.0 + 0.020 * low + 0.012 * mid + 0.007 * fine)[..., None]
    canvas *= (1.0 + 0.020 * (0.5 - yy / H))[..., None]
    fade = smoothstep(1.0, 2.0, low)
    canvas = canvas * (1.0 - 0.06 * fade[..., None]) + rgb(226, 170, 62) * (0.06 * fade[..., None])
    streak = soft_noise(H, W, rng, beta=1.7, fmin=4, fmax=40, aniso=(0.15, 1.0))
    canvas *= (1.0 - 0.025 * smoothstep(0.8, 1.8, streak))[..., None]

    edge_d = np.minimum(np.minimum(xx, W - 1 - xx), np.minimum(yy, H - 1 - yy))
    edge_wear = smoothstep(22.0, 0.0, edge_d) * np.clip(0.45 + 0.55 * (0.5 + 0.5 * mid), 0.0, 1.0)
    canvas = canvas * (1.0 - 0.22 * edge_wear[..., None]) + rgb(84, 62, 30) * (0.22 * edge_wear[..., None])

    canvas = _over_rgb(canvas, _scratch_overlay(
        W, H, rng, 28, light_col=(252, 238, 194), dark_col=(70, 50, 22), len_range=(5, 38),
        light_alpha=(18, 50), dark_alpha=(18, 52), width_choices=(1, 2), angle_sd=0.9))
    canvas = _specks_nowrap(canvas, rng, 150,
                            [(208, 164, 66), (248, 216, 132), (92, 72, 34), (170, 120, 34),
                             (250, 230, 170)],
                            size_range=(0.45, 1.7), alpha_range=(0.18, 0.52))
    canvas += rng.normal(0.0, 1.2, (H, W, 1)).astype(np.float32)
    save_rgb("keep_back.png", np.clip(canvas, 0, 255))


def gen_street_sign(seed=16002):
    """640x112 dark green street-name plate: SWEET HOLLOW CT + thin white border. Opaque."""
    rng = np.random.default_rng(seed)
    W, H = 640, 112

    def draw(d, ss):
        d.rectangle((0, 0, W * ss, H * ss), fill=(8, 16, 13))
        d.rounded_rectangle((3 * ss, 3 * ss, (W - 3) * ss, (H - 3) * ss), radius=11 * ss,
                            fill=(15, 34, 27))
        d.rounded_rectangle((7 * ss, 7 * ss, (W - 7) * ss, (H - 7) * ss), radius=8 * ss,
                            fill=(21, 44, 36))
        d.rounded_rectangle((7 * ss, 7 * ss, (W - 7) * ss, (H - 7) * ss), radius=8 * ss,
                            outline=(236, 234, 222), width=3 * ss)

    canvas = _sign_base(W, H, (8, 16, 13), draw, ss=2)

    text = "SWEET HOLLOW CT"
    size = _fit_text(text, "impact", 540, 58, tracking_ratio=0.025)
    layer, _ = _text_layout(text, "impact", size, tracking_ratio=0.025, fill=(242, 240, 230, 255), ss=3)
    # paint wear on the white lettering: sparse flakes let the green show through slightly
    lh, lw = layer.shape[:2]
    flake = smoothstep(1.45, 2.35, soft_noise(lh, lw, rng, beta=0.9, fmin=14, fmax=80)) * 0.75
    layer[..., 3] *= (1.0 - flake)
    canvas = _paste_layer(canvas, layer, W / 2, H / 2 + 0.5)

    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    low = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=5)
    mid = soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=30)
    fine = soft_noise(H, W, rng, beta=0.8, fmin=50, fmax=300)
    canvas *= (1.0 + 0.018 * low + 0.010 * mid + 0.006 * fine)[..., None]
    canvas *= (1.0 + 0.030 * (0.5 - yy / H))[..., None]
    edge_d = np.minimum(np.minimum(xx, W - 1 - xx), np.minimum(yy, H - 1 - yy))
    edge_wear = smoothstep(16.0, 0.0, edge_d) * np.clip(0.45 + 0.55 * (0.5 + 0.5 * mid), 0.0, 1.0)
    canvas = canvas * (1.0 - 0.25 * edge_wear[..., None]) + rgb(8, 16, 13) * (0.25 * edge_wear[..., None])
    # small chips / grime on the enamel
    canvas = _specks_nowrap(canvas, rng, 90,
                            [(120, 112, 88), (66, 62, 48), (190, 184, 160), (16, 28, 22),
                             (40, 58, 46)],
                            size_range=(0.45, 1.5), alpha_range=(0.16, 0.48))
    canvas = _over_rgb(canvas, _scratch_overlay(
        W, H, rng, 22, light_col=(226, 222, 200), dark_col=(6, 12, 10), len_range=(4, 30),
        light_alpha=(14, 42), dark_alpha=(16, 46), width_choices=(1, 2), angle_sd=0.9))
    canvas += rng.normal(0.0, 1.1, (H, W, 1)).astype(np.float32)
    save_rgb("street_sign.png", np.clip(canvas, 0, 255))


def gen_stop_sign(seed=16003):
    """256x256 RGBA red octagon STOP sign; transparent outside the octagon."""
    rng = np.random.default_rng(seed)
    W = H = 256
    SS = 4
    S = W * SS
    img = Image.new("RGB", (S, S), (198, 32, 40))
    d = ImageDraw.Draw(img)
    cx = cy = S / 2.0
    R = 122.0 * SS / math.cos(math.radians(22.5))

    def oct_pts(r):
        return [(cx + math.cos(math.radians(22.5 + 45.0 * k)) * r,
                 cy + math.sin(math.radians(22.5 + 45.0 * k)) * r) for k in range(8)]

    d.polygon(oct_pts(R), fill=(196, 32, 40))
    d.polygon(oct_pts(R - 3.0 * SS), fill=(242, 240, 232))
    d.polygon(oct_pts(R - 10.0 * SS), fill=(202, 34, 40))
    mask_img = Image.new("L", (S, S), 0)
    ImageDraw.Draw(mask_img).polygon(oct_pts(R), fill=255)
    # bolt heads top & bottom centre
    for byy in (46, 210):
        d.ellipse((cx - 16, byy * SS - 16, cx + 16, byy * SS + 16), fill=(118, 38, 34))
        d.ellipse((cx - 10, byy * SS - 10, cx + 10, byy * SS + 10), fill=(206, 202, 190))
        d.ellipse((cx - 6, byy * SS - 7, cx + 1, byy * SS - 1), fill=(240, 236, 224))

    rgb4 = np.asarray(img, np.float32) / 255.0
    m4 = np.asarray(mask_img, np.float32) / 255.0
    pm = rgb4 * m4[..., None]
    pm2 = np.asarray(Image.fromarray(np.clip(pm * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGB")
                     .resize((W, H), Image.LANCZOS), np.float32) / 255.0
    a2 = np.asarray(Image.fromarray(np.clip(m4 * 255.0 + 0.5, 0, 255).astype(np.uint8), "L")
                    .resize((W, H), Image.LANCZOS), np.float32) / 255.0
    rgb8 = np.zeros((H, W, 3), np.float32)
    np.divide(pm2, a2[..., None], out=rgb8, where=a2[..., None] > 1e-4)
    canvas = rgb8 * 255.0

    # Face shading + wear.
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    low = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=5)
    mid = soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=30)
    fine = soft_noise(H, W, rng, beta=0.8, fmin=50, fmax=300)
    canvas *= (1.0 + 0.022 * low + 0.012 * mid + 0.007 * fine)[..., None]
    canvas *= (1.0 + 0.035 * (0.5 - yy / H))[..., None]
    # grime near the border (based on the anti-aliased octagon coverage)
    core = smoothstep(0.985, 0.999, blur(a2, 2.2))
    edge_wear = np.clip(a2 * (1.0 - core), 0.0, 1.0) * np.clip(0.5 + 0.5 * mid, 0.0, 1.0)
    canvas = canvas * (1.0 - 0.28 * edge_wear[..., None]) + rgb(92, 28, 26) * (0.28 * edge_wear[..., None])

    # STOP lettering (bold white sans; slight dark drop shadow for legibility).
    text = "STOP"
    size = _fit_text(text, "arialbd", 178, 62, tracking_ratio=0.055)
    layer, _ = _text_layout(text, "arialbd", size, tracking_ratio=0.055, fill=(246, 244, 236, 255), ss=4)
    shadow = layer.copy()
    shadow[..., :3] = np.array([86.0, 22.0, 20.0], np.float32) / 255.0
    shadow[..., 3] *= 0.55
    canvas = _paste_layer(canvas, shadow, W / 2 + 1.2, H / 2 + 2.0)
    canvas = _paste_layer(canvas, layer, W / 2, H / 2 + 0.5)

    canvas = _specks_nowrap(canvas, rng, 70,
                            [(120, 28, 24), (236, 230, 214), (168, 40, 34), (70, 26, 22)],
                            size_range=(0.4, 1.3), alpha_range=(0.15, 0.42))
    canvas = _over_rgb(canvas, _scratch_overlay(
        W, H, rng, 16, light_col=(250, 238, 220), dark_col=(96, 24, 22), len_range=(4, 26),
        light_alpha=(12, 38), dark_alpha=(14, 38), width_choices=(1, 1, 2), angle_sd=0.9))
    canvas += rng.normal(0.0, 1.0, (H, W, 1)).astype(np.float32)

    out = np.zeros((H, W, 4), np.float32)
    out[..., :3] = np.clip(canvas, 0, 255)
    out[..., 3] = np.clip(a2, 0.0, 1.0) * 255.0
    out[..., 3][out[..., 3] < 1.2] = 0.0
    out[..., :3][out[..., 3] <= 0.0] = 0.0
    save_rgba("stop_sign.png", out)
    print(f"[sign]  stop_sign.png            256x256 RGBA  octagon coverage={float((a2 > 0.5).mean())*100:.1f}%")


def gen_hardware_sign(seed=16004):
    """768x128 weathered pale blue-grey storefront board: HOW HARDWARE. Opaque."""
    rng = np.random.default_rng(seed)
    W, H = 768, 128
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)

    low = soft_noise(H, W, rng, beta=2.0, fmin=1, fmax=6)
    mid = soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=34)
    fine = soft_noise(H, W, rng, beta=0.9, fmin=40, fmax=240)
    brush = soft_noise(H, W, rng, beta=1.3, fmin=12, fmax=150, aniso=(1.0, 0.10))
    grain = soft_noise(H, W, rng, beta=0.45, fmin=120, fmax=512)
    t = np.clip(0.50 + 0.12 * low + 0.10 * mid + 0.045 * brush + 0.04 * fine + 0.035 * grain, 0.0, 1.0)
    canvas = ramp(t, [(0.0, (60, 86, 100)), (0.25, (76, 104, 118)), (0.5, (94, 122, 136)),
                      (0.72, (112, 138, 150)), (0.9, (134, 154, 160)), (1.0, (158, 172, 172))])
    # sun-faded / chalky patches
    faded = smoothstep(0.75, 1.8, low)
    canvas = canvas * (1.0 - 0.22 * faded[..., None]) + rgb(154, 168, 168) * (0.22 * faded[..., None])
    # remnants of pale blue/white paint wash
    wash = smoothstep(0.9, 1.9, soft_noise(H, W, rng, beta=1.7, fmin=3, fmax=20))
    canvas = canvas * (1.0 - 0.15 * wash[..., None]) + rgb(176, 186, 184) * (0.15 * wash[..., None])

    # Old horizontal boards: faint grooves where planks meet.
    for gy in (43.0, 86.0):
        dy = yy - gy - 0.8 * np.sin(xx / 70.0 + gy)
        groove = np.exp(-((dy / 1.1) ** 2))
        canvas *= (1.0 - 0.16 * groove[..., None])
        canvas += np.exp(-(((dy - 2.2) / 1.4) ** 2))[..., None] * 7.0 * np.array([1.0, 1.0, 0.98], np.float32)

    # Chipped paint along the edges and in a few scuffs: pale primer/wood showing.
    edge_d = np.minimum(np.minimum(xx, W - 1 - xx), np.minimum(yy, H - 1 - yy))
    chip_n = soft_noise(H, W, rng, beta=1.0, fmin=12, fmax=90)
    chips = smoothstep(1.0, 1.7, chip_n) * smoothstep(9.0, 0.0, edge_d)
    chips += smoothstep(1.55, 2.2, soft_noise(H, W, rng, beta=0.9, fmin=20, fmax=110)) * 0.8
    chips = np.clip(chips, 0.0, 1.0)
    canvas = canvas * (1.0 - 0.72 * chips[..., None]) + rgb(196, 184, 160) * (0.72 * chips[..., None])
    dark_chips = smoothstep(1.2, 1.9, soft_noise(H, W, rng, beta=1.1, fmin=16, fmax=100)) * smoothstep(11.0, 0.0, edge_d)
    canvas = canvas * (1.0 - 0.55 * dark_chips[..., None]) + rgb(54, 66, 68) * (0.55 * dark_chips[..., None])

    # Dirt / grime gathering at the bottom and corners; rain streaks.
    grime = smoothstep(0.55, 1.0, yy / H) * np.clip(0.45 + 0.55 * (0.5 + 0.5 * mid), 0.0, 1.0)
    canvas = canvas * (1.0 - 0.24 * grime[..., None]) + rgb(48, 64, 66) * (0.24 * grime[..., None])
    edge_wear = smoothstep(24.0, 0.0, edge_d) * np.clip(0.5 + 0.5 * mid, 0.0, 1.0)
    canvas = canvas * (1.0 - 0.22 * edge_wear[..., None]) + rgb(40, 56, 60) * (0.22 * edge_wear[..., None])
    drip = smoothstep(0.9, 1.9, soft_noise(H, W, rng, beta=1.6, fmin=5, fmax=60, aniso=(0.13, 1.0)))
    canvas = canvas * (1.0 - 0.13 * drip[..., None]) + rgb(60, 80, 84) * (0.13 * drip[..., None])

    # HOW HARDWARE lettering, light paint on the blue-grey board, slightly eroded.
    text = "HOW HARDWARE"
    size = _fit_text(text, "arialbd", 678, 76, tracking_ratio=0.035)
    layer, _ = _text_layout(text, "arialbd", size, tracking_ratio=0.035, fill=(242, 237, 222, 255), ss=3)
    lh, lw = layer.shape[:2]
    flake = smoothstep(1.30, 2.15, soft_noise(lh, lw, rng, beta=0.9, fmin=14, fmax=90)) * 0.85
    layer[..., 3] *= (1.0 - flake)
    shadow = layer.copy()
    shadow[..., :3] = np.array([30.0, 48.0, 56.0], np.float32) / 255.0
    shadow[..., 3] *= 0.5
    canvas = _paste_layer(canvas, shadow, W / 2 + 1.6, H / 2 + 2.2)
    canvas = _paste_layer(canvas, layer, W / 2, H / 2 + 0.6)

    canvas = _specks_nowrap(canvas, rng, 140,
                            [(200, 188, 164), (44, 62, 66), (150, 164, 168), (88, 112, 122),
                             (232, 228, 212)],
                            size_range=(0.45, 1.6), alpha_range=(0.16, 0.48))
    canvas = _over_rgb(canvas, _scratch_overlay(
        W, H, rng, 30, light_col=(224, 222, 208), dark_col=(36, 52, 56), len_range=(5, 42),
        light_alpha=(14, 42), dark_alpha=(14, 44), width_choices=(1, 2), angle_sd=0.8))
    canvas += rng.normal(0.0, 1.3, (H, W, 1)).astype(np.float32)
    save_rgb("hardware_sign.png", np.clip(canvas, 0, 255))


def gen_gun_label(seed=16005):
    """256x128 RGBA decal: stencilled off-white/yellow M7 with worn paint, transparent bg."""
    rng = np.random.default_rng(seed)
    W, H = 256, 128
    text = "M7"
    size = _fit_text(text, "impact", 190, 94, tracking_ratio=0.035)
    layer, boxes = _text_layout(text, "impact", size, tracking_ratio=0.035, fill=(238, 232, 204, 255), ss=4)
    lh, lw = layer.shape[:2]

    # Stencil bridges: a horizontal slit through each glyph at a different height.
    ink_top = min(b[2] for b in boxes)
    ink_bot = max(b[3] for b in boxes)
    ink_h = ink_bot - ink_top
    yy_l = np.arange(lh, dtype=np.float32)[:, None]
    xx_l = np.arange(lw, dtype=np.float32)[None, :]
    cut = np.zeros((lh, lw), np.float32)
    for i, (bx0, bx1, by0, by1) in enumerate(boxes):
        frac = 0.48 if i == 0 else 0.60
        cy = ink_top + ink_h * frac
        half = 2.3
        in_x = smoothstep(bx0 - 2.0, bx0 + 1.0, xx_l) * smoothstep(bx1 + 2.0, bx1 - 1.0, xx_l)
        in_y = smoothstep(half + 0.8, half - 0.2, np.abs(yy_l - cy))
        cut = np.maximum(cut, in_x * in_y)
    layer[..., 3] *= (1.0 - cut)

    # Paint wear: flaky patches + softer worn mottling + edge chipping.
    n_flake = soft_noise(lh, lw, rng, beta=1.0, fmin=18, fmax=110)
    flake = np.clip(smoothstep(1.15, 2.05, n_flake) * 0.92, 0.0, 1.0)
    n_soft = soft_noise(lh, lw, rng, beta=1.6, fmin=6, fmax=44)
    soft = 0.72 + 0.28 * np.clip(0.5 + 0.5 * n_soft, 0.0, 1.0)
    layer[..., 3] *= (1.0 - flake) * soft

    # Colour: cream with a yellowed lower half and faint grime mottling.
    v = np.linspace(0.0, 1.0, lh, dtype=np.float32)[:, None]
    c0 = np.array([240.0, 234.0, 208.0], np.float32)
    c1 = np.array([226.0, 202.0, 126.0], np.float32)
    grad = c0[None, None, :] * (1.0 - v[..., None] * 0.55) + c1[None, None, :] * (v[..., None] * 0.55)
    mott = np.clip(0.5 + 0.5 * soft_noise(lh, lw, rng, beta=1.5, fmin=8, fmax=60), 0.0, 1.0)
    layer[..., :3] = np.clip(grad / 255.0 * (0.86 + 0.20 * mott[..., None]), 0.0, 1.0)

    canvas = np.zeros((H, W, 3), np.float32)
    canvas = _paste_layer(canvas, layer, W / 2, H / 2 + 1.0)
    out = np.zeros((H, W, 4), np.float32)
    out[..., :3] = np.clip(canvas, 0, 255)
    out[..., 3] = np.clip(_paste_alpha(layer[..., 3], W, H, W / 2, H / 2 + 1.0), 0.0, 1.0) * 255.0
    out[..., 3][out[..., 3] < 1.2] = 0.0
    out[..., :3][out[..., 3] <= 0.0] = 0.0
    save_rgba("gun_label.png", out)
    print(f"[sign]  gun_label.png            256x128 RGBA  coverage={float((out[..., 3] > 128).mean())*100:.1f}%")


SIGNS = [
    ("keep_back", gen_keep_back),
    ("street_sign", gen_street_sign),
    ("stop_sign", gen_stop_sign),
    ("hardware_sign", gen_hardware_sign),
    ("gun_label", gen_gun_label),
]

# ---------------------------------------------------------------------------
# Output registry + entry point (extended further below)
# ---------------------------------------------------------------------------

MATERIALS = [
    {"name": "grass", "file": "grass.png", "fn": gen_grass, "normal": None},
    {"name": "asphalt", "file": "asphalt.png", "fn": gen_asphalt, "normal": ("asphalt_n.png", 1.8)},
    {"name": "sidewalk", "file": "sidewalk.png", "fn": gen_sidewalk, "normal": ("sidewalk_n.png", 1.6)},
    {"name": "brick_red", "file": "brick_red.png", "fn": gen_brick_red, "normal": ("brick_red_n.png", 2.2)},
    {"name": "brick_light", "file": "brick_light.png", "fn": gen_brick_light, "normal": None},
    {"name": "clapboard_white", "file": "clapboard_white.png", "fn": gen_clapboard_white,
     "normal": ("clapboard_white_n.png", 1.5)},
    {"name": "clapboard_cream", "file": "clapboard_cream.png", "fn": gen_clapboard_cream, "normal": None},
    {"name": "roof_orange", "file": "roof_orange.png", "fn": gen_roof_orange, "normal": None},
    {"name": "roof_dark", "file": "roof_dark.png", "fn": gen_roof_dark, "normal": None},
    {"name": "stone", "file": "stone.png", "fn": gen_stone, "normal": ("stone_n.png", 2.0)},
    {"name": "rubble_brick", "file": "rubble_brick.png", "fn": gen_rubble_brick, "normal": None},
    {"name": "rubble_concrete", "file": "rubble_concrete.png", "fn": gen_rubble_concrete, "normal": None},
    {"name": "rubble_dark", "file": "rubble_dark.png", "fn": gen_rubble_dark, "normal": None},
    {"name": "wood_planks", "file": "wood_planks.png", "fn": gen_wood_planks, "normal": None},
    {"name": "hay", "file": "hay.png", "fn": gen_hay, "normal": ("hay_n.png", 2.4)},
    {"name": "metal_white", "file": "metal_white.png", "fn": gen_metal_white, "normal": None},
    {"name": "gun_metal", "file": "gun_metal.png", "fn": gen_gun_metal, "normal": None},
    {"name": "bark", "file": "bark.png", "fn": gen_bark, "normal": None},
]


def generate_named(names, all_flag):
    for spec in MATERIALS:
        if not (all_flag or spec["name"] in names):
            continue
        t0 = time.time()
        arr, height = spec["fn"]()
        arr = np.clip(arr, 0, 255)
        sr = seam_ratio(arr)
        save_rgb(spec["file"], arr)
        print(f"[tile] {spec['file']:<24} {arr.shape[1]}x{arr.shape[0]}  "
              f"mean=({arr[...,0].mean():.0f},{arr[...,1].mean():.0f},{arr[...,2].mean():.0f})  "
              f"seam=({sr[0]:.2f},{sr[1]:.2f})  {time.time()-t0:.2f}s")
        if spec["normal"] and height is not None:
            nname, strength = spec["normal"]
            nrm = normal_from_height(height, strength)
            save_rgb(nname, nrm)
            print(f"[norm] {nname:<24} derived from {spec['name']} height (strength {strength})")


def generate_signs(names, all_flag):
    for name, fn in SIGNS:
        if not (all_flag or name in names):
            continue
        t0 = time.time()
        fn()
        print(f"[sign]  {name}.png done in {time.time()-t0:.2f}s")


def main(argv):
    TEX.mkdir(parents=True, exist_ok=True)
    args = [a.lower() for a in argv[1:]]
    all_flag = (len(args) == 0) or ("all" in args)
    names = set(args)
    t0 = time.time()
    generate_named(names, all_flag)
    if all_flag or "leaves" in names:
        gen_leaves()
    if all_flag or "signs" in names or any(n in names for n, _ in SIGNS):
        generate_signs(names, all_flag or ("signs" in names))
    if all_flag or "contact" in names:
        make_contact_sheet()
    print(f"done in {time.time()-t0:.1f}s")


def _checker(w, h, s=16, c0=(86, 92, 98), c1=(68, 74, 80)):
    yy, xx = np.mgrid[0:h, 0:w]
    m = ((xx // s) + (yy // s)) % 2
    out = np.zeros((h, w, 3), np.uint8)
    out[m == 0] = c0
    out[m == 1] = c1
    return Image.fromarray(out, "RGB")


def _sheet_font(size, bold=False):
    name = "DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf"
    for folder in [Path("C:/Windows/Fonts"), Path("/usr/share/fonts/truetype/dejavu"),
                   Path("/usr/share/fonts/truetype/msttcorefonts")]:
        p = folder / name
        if p.exists():
            return ImageFont.truetype(str(p), size)
    return ImageFont.truetype(name, size)


def _thumb(path, box_w, box_h, kind):
    im = Image.open(path)
    if kind == "alpha":
        im = im.convert("RGBA")
        scale = min(box_w / im.width, box_h / im.height)
        w2, h2 = max(1, int(round(im.width * scale))), max(1, int(round(im.height * scale)))
        im = im.resize((w2, h2), Image.LANCZOS)
        bg = _checker(w2, h2).convert("RGBA")
        bg.alpha_composite(im)
        return bg.convert("RGB")
    im = im.convert("RGB")
    scale = min(box_w / im.width, box_h / im.height)
    w2, h2 = max(1, int(round(im.width * scale))), max(1, int(round(im.height * scale)))
    return im.resize((w2, h2), Image.LANCZOS)


def make_contact_sheet():
    """Compose a labelled overview sheet of every generated texture, sign and normal map."""
    t0 = time.time()
    TILE = [
        ("grass.png", "1024² seamless · bright lawn albedo"),
        ("asphalt.png", "1024² seamless · road albedo"),
        ("sidewalk.png", "1024² seamless · concrete slabs + joints"),
        ("brick_red.png", "512² seamless · chimney brick"),
        ("brick_light.png", "512² seamless · house brick"),
        ("clapboard_white.png", "512² seamless · white siding"),
        ("clapboard_cream.png", "512² seamless · cream siding"),
        ("roof_orange.png", "512² seamless · standing-seam metal"),
        ("roof_dark.png", "512² seamless · asphalt shingles"),
        ("stone.png", "512² seamless · boulder granite"),
        ("rubble_brick.png", "512² seamless · broken brick + mortar dust"),
        ("rubble_concrete.png", "512² seamless · broken concrete + aggregate"),
        ("rubble_dark.png", "512² seamless · charred chunks"),
        ("wood_planks.png", "512² seamless · weathered boards"),
        ("hay.png", "1024² seamless · golden wicker weave"),
        ("metal_white.png", "512² seamless · painted sheet"),
        ("gun_metal.png", "512² seamless · olive launcher paint"),
        ("bark.png", "512² seamless · tree bark"),
        ("leaves.png", "1024×1024 RGBA · 2×2 leaf sprig atlas"),
        ("keep_back.png", "768×160 · opaque · mirrored KEEP BACK enamel"),
        ("street_sign.png", "640×112 · opaque · SWEET HOLLOW CT plate"),
        ("stop_sign.png", "256×256 RGBA · octagonal STOP, transparent corners"),
        ("hardware_sign.png", "768×128 · opaque · HOW HARDWARE storefront board"),
        ("gun_label.png", "256×128 RGBA · stencilled M7 launcher decal"),
    ]
    NORMALS = [
        ("brick_red_n.png", "512² · brick_red normal (OpenGL +Y)"),
        ("clapboard_white_n.png", "512² · clapboard_white normal"),
        ("stone_n.png", "512² · stone normal"),
        ("hay_n.png", "1024² · hay normal"),
        ("sidewalk_n.png", "1024² · sidewalk normal"),
        ("asphalt_n.png", "1024² · asphalt normal"),
    ]
    W = 1680
    margin = 24
    gap_x = 16
    cols = 4
    col_w = (W - 2 * margin - (cols - 1) * gap_x) // cols
    box_h = 252
    label_h = 50
    row_h = box_h + label_h + 12
    header_h = 108
    n_rows = int(math.ceil(len(TILE) / cols))
    n_rows_n = int(math.ceil(len(NORMALS) / cols))
    H = header_h + n_rows * row_h + 62 + n_rows_n * (box_h + 58) + 30
    sheet = Image.new("RGB", (W, H), (32, 35, 39))
    d = ImageDraw.Draw(sheet)
    f_title = _sheet_font(34, True)
    f_sub = _sheet_font(15)
    f_name = _sheet_font(16, True)
    f_info = _sheet_font(12)
    f_sec = _sheet_font(20, True)
    d.text((margin, 22), "SWEET HOLLOW CT  —  procedural material atlas", font=f_title,
           fill=(240, 236, 226))
    d.text((margin, 68),
           "scenes/road/textures  ·  generated by scenes/road/tools/gen_textures.py (numpy + Pillow, deterministic)"
           "  ·  sRGB albedo, no baked sun",
           font=f_sub, fill=(158, 164, 168))
    d.line((margin, 97, W - margin, 97), fill=(70, 76, 82), width=1)

    def draw_cell(x, y, entry, kind):
        name, info = entry
        path = TEX / name
        d.rounded_rectangle((x, y, x + col_w, y + box_h + label_h - 6), radius=10,
                            fill=(43, 47, 52), outline=(62, 67, 73), width=1)
        if not path.exists():
            d.text((x + 16, y + 16), "missing", font=f_name, fill=(220, 120, 110))
            return
        if kind == "sign":
            th = _thumb(path, col_w - 24, box_h - 24, kind)
        elif kind == "normal":
            th = _thumb(path, 190, 190, kind)
        else:
            th = _thumb(path, 238, 238, kind)
        ix = x + (col_w - th.width) // 2
        iy = y + 8 + (box_h - 8 - th.height) // 2
        d.rectangle((ix - 2, iy - 2, ix + th.width + 1, iy + th.height + 1), outline=(72, 77, 83))
        sheet.paste(th, (ix, iy))
        d.text((x + 14, y + box_h + 3), name, font=f_name, fill=(238, 235, 228))
        d.text((x + 14, y + box_h + 25), info, font=f_info, fill=(154, 160, 166))

    for i, entry in enumerate(TILE):
        r, c = divmod(i, cols)
        nm = entry[0]
        kind = "alpha" if nm in ("leaves.png", "stop_sign.png", "gun_label.png") else (
            "sign" if nm in ("keep_back.png", "street_sign.png", "hardware_sign.png") else "tile")
        draw_cell(margin + c * (col_w + gap_x), header_h + r * row_h, entry, kind)

    y2 = header_h + n_rows * row_h + 8
    d.text((margin, y2),
           "Optional tangent-space normal maps  ·  derived from each material's height field  ·  OpenGL/+Y-up, subtle strength",
           font=f_sec, fill=(232, 226, 214))
    d.line((margin, y2 + 34, W - margin, y2 + 34), fill=(70, 76, 82), width=1)
    for i, entry in enumerate(NORMALS):
        r, c = divmod(i, cols)
        x = margin + c * (col_w + gap_x)
        yy0 = y2 + 48 + r * (box_h + 58)
        d.rounded_rectangle((x, yy0, x + col_w, yy0 + box_h + 46), radius=10,
                            fill=(43, 47, 52), outline=(62, 67, 73), width=1)
        path = TEX / entry[0]
        if path.exists():
            th = _thumb(path, 190, 190, "normal")
            d.rectangle((x + (col_w - th.width) // 2 - 2, yy0 + 8 + (box_h - th.height) // 2 - 2,
                         x + (col_w - th.width) // 2 + th.width + 1,
                         yy0 + 8 + (box_h - th.height) // 2 + th.height + 1), outline=(72, 77, 83))
            sheet.paste(th, (x + (col_w - th.width) // 2, yy0 + 8 + (box_h - th.height) // 2))
        d.text((x + 14, yy0 + box_h + 2), entry[0], font=f_name, fill=(238, 235, 228))
        d.text((x + 14, yy0 + box_h + 24), entry[1], font=f_info, fill=(154, 160, 166))

    sheet.save(TEX / "_contact_sheet.png")
    print(f"[contact] _contact_sheet.png     {sheet.width}x{sheet.height}  ({time.time()-t0:.2f}s)")


if __name__ == "__main__":
    main(sys.argv)
