#!/usr/bin/env python3
"""Procedural textures for scenes/bathroom (all seamless, generated from scratch).

Usage (from repo root):
    python3 scenes/bathroom/tools/gen_textures.py
Outputs base color + normal PNGs into scenes/bathroom/models/textures/.
Requires numpy + Pillow; no external image input.
"""
from __future__ import annotations

from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

HERE = Path(__file__).resolve()
OUT = HERE.parent.parent / "models" / "textures"
S = 1024


# ----------------------------------------------------------------------------
# helpers
# ----------------------------------------------------------------------------
def fbm(size: int, beta: float = 1.8, seed: int = 0, *, kx: float = 1.0, ky: float = 1.0,
        fmin: float = 1.0, fmax: float | None = None) -> np.ndarray:
    """Periodic spectral noise (FFT filtered); zero mean, unit std."""
    rng = np.random.default_rng(seed)
    white = rng.standard_normal((size, size))
    spec = np.fft.rfft2(white)
    fy = np.fft.fftfreq(size)[:, None] * size
    fx = np.fft.rfftfreq(size)[None, :] * size
    k = np.sqrt((fx * kx) ** 2 + (fy * ky) ** 2)
    k[0, 0] = 1.0
    filt = 1.0 / np.power(k, beta)
    filt[k < fmin] = 0.0
    if fmax is not None:
        filt[k > fmax] = 0.0
    filt[0, 0] = 0.0
    out = np.fft.irfft2(spec * filt, s=(size, size))
    out -= out.mean()
    return out / (out.std() + 1e-9)


def n01(a: np.ndarray, k: float = 2.5) -> np.ndarray:
    return np.clip(a / (2.0 * k) + 0.5, 0.0, 1.0)


def smoothstep(e0: float, e1: float, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def mix(a, b, t):
    a = np.asarray(a, dtype=np.float64)
    b = np.asarray(b, dtype=np.float64)
    t = np.asarray(t, dtype=np.float64)
    if a.ndim == 1 and t.ndim != 1:
        a = a[None, None, :] if t.ndim == 2 else a
    if b.ndim == 1 and t.ndim != 1:
        b = b[None, None, :]
    return a + (b - a) * (t[..., None] if a.ndim == 3 or (a.ndim == 1 and t.ndim == 2) else t)


def save_rgb(name: str, arr: np.ndarray) -> None:
    arr = np.clip(arr, 0.0, 1.0)
    if arr.ndim == 2:
        arr = np.repeat(arr[..., None], 3, axis=2)
    img = Image.fromarray((arr * 255.0 + 0.5).astype(np.uint8), "RGB")
    OUT.mkdir(parents=True, exist_ok=True)
    img.save(OUT / name, optimize=True)
    print("wrote", OUT / name, img.size)


def save_normal(name: str, height: np.ndarray, strength: float = 2.0) -> None:
    """Tangent-space normal map from a tileable height field (0..1)."""
    dx = (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1)) * 0.5 * S
    dy = (np.roll(height, -1, axis=0) - np.roll(height, 1, axis=0)) * 0.5 * S
    # height is in 0..1 across S px; convert per-pixel slope to a gentle tangent-space tilt
    nx = -dx * strength * 0.055
    ny = dy * strength * 0.055
    nz = np.ones_like(height)
    ln = np.sqrt(nx * nx + ny * ny + nz * nz)
    n = np.stack([nx / ln, ny / ln, nz / ln], axis=-1)
    save_rgb(name, n * 0.5 + 0.5)


def tile_sdf(xx: np.ndarray, yy: np.ndarray, cols: int, rows: int, grout: float, radius: float):
    """Signed distance to rounded tile rect (negative inside tile, px units)."""
    size = xx.shape[0]
    cw = size / cols
    ch = size / rows
    cx = (xx % cw) - cw / 2.0
    cy = (yy % ch) - ch / 2.0
    bx = cw / 2.0 - grout / 2.0
    by = ch / 2.0 - grout / 2.0
    qx = np.abs(cx) - (bx - radius)
    qy = np.abs(cy) - (by - radius)
    outside = np.sqrt(np.maximum(qx, 0.0) ** 2 + np.maximum(qy, 0.0) ** 2)
    return outside + np.minimum(np.maximum(qx, qy), 0.0) - radius, cx, cy


# ----------------------------------------------------------------------------
# floor: large-format charcoal slate, 2x2 tiles per repeat (1.2 m)
# ----------------------------------------------------------------------------
def make_floor() -> None:
    yy, xx = np.mgrid[0:S, 0:S].astype(np.float64)
    cols = rows = 2
    grout = 9.0
    sdf, cx, cy = tile_sdf(xx, yy, cols, rows, grout, 5.0)
    d_in = -sdf
    mask = smoothstep(0.0, 2.0, d_in)

    ti = (xx // (S / cols)).astype(int)
    tj = (yy // (S / rows)).astype(int)
    rng = np.random.default_rng(101)
    tint = (rng.random((rows, cols)) * 0.16 - 0.08)
    tint_map = tint[tj, ti]

    cloud = n01(fbm(S, 2.6, 202, fmin=2.0, fmax=36.0))
    mid = n01(fbm(S, 2.0, 203, fmin=5.0, fmax=80.0))
    fine = n01(fbm(S, 1.1, 204, fmin=40.0, fmax=260.0))
    warp = fbm(S, 2.2, 205, fmin=2.0, fmax=14.0)
    vein_raw = fbm(S, 2.0, 206, fmin=3.0, fmax=22.0)
    vein = np.exp(-((vein_raw + 0.35 * warp) ** 2) * 46.0)

    stone_mix = np.clip(0.30 + 0.34 * cloud + 0.18 * mid + 0.08 * fine + tint_map, 0.0, 1.0)
    stone = mix((70, 67, 63), (108, 103, 96), stone_mix)
    stone = stone + vein[..., None] * (9, 9, 8)
    stone *= (0.96 + 0.07 * fine)[..., None]

    g_noise = n01(fbm(S, 1.6, 208, fmin=8.0, fmax=200.0))
    grout_col = np.stack([(44 + 10 * g_noise), (42 + 10 * g_noise), (40 + 9 * g_noise)], axis=-1)

    col = stone * mask[..., None] + grout_col * (1.0 - mask)[..., None]
    # faint edge highlight on the bevel
    edge = smoothstep(0.0, 5.0, d_in) * (1.0 - smoothstep(5.0, 16.0, d_in)) * mask
    col += edge[..., None] * (7, 6, 5)
    save_rgb("floor_slate.png", col / 255.0)

    height = mask * (0.76 + 0.035 * cloud + 0.025 * mid + 0.012 * fine) + (1.0 - mask) * (0.28 + 0.02 * g_noise)
    height += mask * smoothstep(0.0, 6.0, d_in) * 0.07
    save_normal("floor_slate_n.png", np.clip(height, 0, 1), 1.6)


# ----------------------------------------------------------------------------
# wall plaster / microcement, warm off-white, seamless 2.2 m
# ----------------------------------------------------------------------------
def make_plaster() -> None:
    # Fine hand-trowelled mineral plaster / microcement: isotropic mottling,
    # soft trowel undulation, fine aggregate grain and sparse pinholes.  Paired
    # with a normal map so walls read matte and tactile, not like flat paint or
    # coarse stucco.
    cloud = n01(fbm(S, 2.6, 301, fmin=1.0, fmax=14.0))
    mid = n01(fbm(S, 2.2, 302, kx=1.25, ky=0.85, fmin=3.0, fmax=42.0))
    fine = n01(fbm(S, 1.4, 303, fmin=30.0, fmax=200.0))
    grit = n01(fbm(S, 0.8, 304, fmin=120.0, fmax=420.0))

    t = np.clip(0.25 + 0.40 * cloud + 0.25 * mid + 0.10 * fine, 0.0, 1.0)
    col = mix((193, 186, 173), (230, 224, 213), t)
    # warm / cool plaster drift
    col[..., 0] += (cloud - 0.5) * 5.0
    col[..., 2] -= (cloud - 0.5) * 4.0
    # aggregate / pinholes
    col += (grit[..., None] - 0.5) * 7.0
    dark = np.clip((fine - 0.70) * 3.2, 0.0, 1.0) * np.clip((grit - 0.45) * 2.0, 0.0, 1.0)
    col -= dark[..., None] * 18.0
    bright = np.clip((0.36 - fine) * 2.5, 0.0, 1.0) * np.clip((0.45 - grit) * 1.8, 0.0, 1.0)
    col += bright[..., None] * 6.0
    save_rgb("wall_plaster.png", col / 255.0)

    height = (0.5 + 0.12 * (mid - 0.5) + 0.05 * (cloud - 0.5) + 0.035 * (fine - 0.5) +
              0.012 * (grit - 0.5))
    save_normal("wall_plaster_n.png", np.clip(height, 0.0, 1.0), 1.0)


# ----------------------------------------------------------------------------
# shower wall: vertical stacked handmade sage zellige, 6 x 8 tiles = 0.6 x 1.2 m
# ----------------------------------------------------------------------------
def make_sage_tile() -> None:
    yy, xx = np.mgrid[0:S, 0:S].astype(np.float64)
    cols, rows = 6, 8
    cw, ch = S / cols, S / rows
    grout = 10.0
    radius = 14.0
    sdf, cx, cy = tile_sdf(xx, yy, cols, rows, grout, radius)
    d_in = -sdf
    mask = smoothstep(0.0, 2.2, d_in)

    ti = np.clip((xx // cw).astype(int), 0, cols - 1)
    tj = np.clip((yy // ch).astype(int), 0, rows - 1)
    palette = np.array([
        (124, 146, 128), (137, 158, 140), (116, 138, 122),
        (142, 162, 144), (128, 150, 133), (120, 142, 126),
        (136, 155, 137), (112, 134, 118),
    ], dtype=np.float64)
    rng = np.random.default_rng(404)
    idx = rng.integers(0, len(palette), size=(rows, cols))
    tile_col = palette[idx[tj, ti]]
    phase = rng.random((rows, cols))[tj, ti]
    # local 0..1 inside each tile: vertical glaze pooling + wavy handmade surface
    lv = (yy % ch) / ch
    lu = (xx % cw) / cw
    glide = 0.5 + 0.5 * np.sin(2.0 * np.pi * (0.85 * lv + phase) + 0.9 * np.sin(2.0 * np.pi * (lu * 0.5 + phase)))
    cloud = n01(fbm(S, 2.4, 405, fmin=2.0, fmax=30.0))
    fine = n01(fbm(S, 1.2, 406, fmin=30.0, fmax=180.0))
    tile = tile_col * (0.92 + 0.08 * glide[..., None] + 0.07 * (cloud[..., None] - 0.5))
    tile += (fine[..., None] - 0.5) * 8.0
    # glazed bevel bright rim + darker inner lip for pooled glaze
    rim = smoothstep(0.0, 5.0, d_in) * (1.0 - smoothstep(5.0, 20.0, d_in))
    tile += rim[..., None] * (13, 14, 12)
    inner_lip = smoothstep(12.0, 22.0, d_in) * (1.0 - smoothstep(22.0, 46.0, d_in))
    tile -= inner_lip[..., None] * 4.0
    # per-tile slight color drift (blue / yellow)
    drift = rng.random((rows, cols))[tj, ti] - 0.5
    tile[..., 0] += drift * 6.0
    tile[..., 2] -= drift * 5.0

    gn = n01(fbm(S, 1.6, 407, fmin=10.0, fmax=220.0))
    grout_col = np.stack([(196 + 16 * gn), (189 + 15 * gn), (174 + 14 * gn)], axis=-1)
    col = tile * mask[..., None] + grout_col * (1.0 - mask)[..., None]
    save_rgb("sage_tile.png", col / 255.0)

    pillow = np.sin(np.pi * np.clip((xx % cw) / cw, 0, 1)) * np.sin(np.pi * np.clip((yy % ch) / ch, 0, 1))
    height = mask * (0.68 + 0.10 * smoothstep(0.0, 9.0, d_in) + 0.035 * cloud + 0.012 * pillow + 0.02 * glide)
    height += (1.0 - mask) * (0.18 + 0.025 * gn)
    save_normal("sage_tile_n.png", np.clip(height, 0, 1), 2.2)


# ----------------------------------------------------------------------------
# walnut wood (vertical grain), seamless 0.45 x 1.2 m
# ----------------------------------------------------------------------------
def make_walnut() -> None:
    yy, xx = np.mgrid[0:S, 0:S].astype(np.float64)
    u = xx / S
    v = yy / S
    warp = n01(fbm(S, 2.3, 501, fmin=1.0, fmax=6.0))
    warp2 = fbm(S, 2.2, 502, fmin=1.0, fmax=8.0)
    # grain runs along V: phase varies across U (9 gentle cycles) with periodic waviness along V
    wave = np.sin(2.0 * np.pi * (1.0 * v + 0.30 * warp2)) + 0.40 * np.sin(2.0 * np.pi * (3.0 * v + 0.55 * warp))
    phase = 2.0 * np.pi * (7.0 * u + 0.07 * wave + 0.18 * (warp - 0.5))
    grain = 0.5 + 0.5 * np.sin(phase)
    grain = grain ** 1.15
    grain2 = 0.5 + 0.5 * np.sin(2.0 * np.pi * (19.0 * u + 0.18 * wave + 0.24 * (warp - 0.5)))
    fine = fbm(S, 1.5, 503, kx=1.0, ky=0.08, fmin=6.0, fmax=100.0)
    pores = fbm(S, 1.0, 504, kx=1.0, ky=0.18, fmin=50.0, fmax=280.0)
    low = n01(fbm(S, 2.5, 505, fmin=1.0, fmax=4.0))

    light_t = np.clip(0.18 + 0.30 * grain + 0.05 * grain2 + 0.17 * n01(fine) + 0.04 * n01(pores) + 0.14 * (low - 0.5), 0.0, 1.0)
    col = mix((56, 36, 24), (130, 84, 51), light_t)
    # dark open pores / fine streaks
    pore_dark = np.clip((-pores - 0.45) * 0.8, 0.0, 1.0) * 0.20
    col *= (1.0 - pore_dark)[..., None]
    # gentle golden highlight along raised grain
    col += (np.clip(grain - 0.78, 0.0, 1.0) * 1.5)[..., None] * (18, 11, 6)
    save_rgb("walnut.png", col / 255.0)

    # walnut uses only the colour map (normal-map grain produced a woven, corduroy look)


# ----------------------------------------------------------------------------
# honed cream quartz countertop
# ----------------------------------------------------------------------------
def make_quartz() -> None:
    cloud = n01(fbm(S, 2.7, 601, fmin=1.0, fmax=12.0))
    mid = n01(fbm(S, 2.2, 602, fmin=3.0, fmax=50.0))
    fine = n01(fbm(S, 1.2, 603, fmin=40.0, fmax=300.0))
    t = np.clip(0.20 + 0.55 * cloud + 0.25 * mid, 0.0, 1.0)
    col = mix((222, 213, 198), (242, 236, 224), t)
    warp = fbm(S, 2.2, 604, fmin=2.0, fmax=12.0)
    vein_a = np.exp(-((fbm(S, 2.0, 605, fmin=3.0, fmax=22.0) + 0.42 * warp) ** 2) * 46.0)
    vein_b = np.exp(-((fbm(S, 2.0, 606, fmin=3.0, fmax=28.0) - 0.30 * warp) ** 2) * 90.0)
    col = col * (1.0 - 0.15 * vein_a[..., None]) + np.array((182, 171, 154)) * 0.15 * vein_a[..., None]
    col = col * (1.0 - 0.08 * vein_b[..., None]) + np.array((202, 191, 173)) * 0.08 * vein_b[..., None]
    col += (fine[..., None] - 0.5) * 7.0
    save_rgb("quartz.png", col / 255.0)

    height = 0.5 + (mid - 0.5) * 0.08 + (vein_a - 0.2) * 0.05
    save_normal("quartz_n.png", height, 0.5)


# ----------------------------------------------------------------------------
# woven linen (grayscale, multiplied by material color), 0.12 m repeat
# ----------------------------------------------------------------------------
def make_linen() -> None:
    n = 512
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    u, v = xx / n, yy / n
    threads = 44
    fx = u * threads
    fy = v * threads
    cxi, cyi = np.floor(fx).astype(int), np.floor(fy).astype(int)
    lx, ly = fx - cxi, fy - cyi
    parity = (cxi + cyi) % 2
    # over-thread bump: warp visible when parity 0 (bump varies across lx? warp thread runs vertical -> profile across lx)
    warp_bump = 0.5 + 0.5 * np.sin(np.pi * lx) ** 0.7
    weft_bump = 0.5 + 0.5 * np.sin(np.pi * ly) ** 0.7
    weave = np.where(parity == 0, warp_bump, weft_bump)
    weave = 0.58 + 0.34 * weave
    fuzz = n01(fbm(n, 1.4, 701, kx=1.0, ky=1.0, fmin=30.0, fmax=180.0))
    cloud = n01(fbm(n, 2.2, 702, fmin=1.0, fmax=8.0))
    val = np.clip(weave * (0.86 + 0.16 * fuzz) + (cloud - 0.5) * 0.06, 0.0, 1.0)
    rgb = np.stack([val, val * 0.985, val * 0.955], axis=-1)
    img = Image.fromarray((rgb * 255.0 + 0.5).astype(np.uint8), "RGB")
    OUT.mkdir(parents=True, exist_ok=True)
    img.save(OUT / "linen.png", optimize=True)
    print("wrote", OUT / "linen.png", img.size)

    dx = (np.roll(val, -1, axis=1) - np.roll(val, 1, axis=1)) * 0.5 * n
    dy = (np.roll(val, -1, axis=0) - np.roll(val, 1, axis=0)) * 0.5 * n
    nx, ny, nz = -dx * 0.07, dy * 0.07, np.ones_like(val)
    ln = np.sqrt(nx * nx + ny * ny + nz * nz)
    normal = np.stack([nx / ln, ny / ln, nz / ln], axis=-1) * 0.5 + 0.5
    Image.fromarray((np.clip(normal, 0, 1) * 255 + 0.5).astype(np.uint8), "RGB").save(
        OUT / "linen_n.png", optimize=True)


# ----------------------------------------------------------------------------
# frosted window: warm daylight gradient + soft garden silhouettes
# ----------------------------------------------------------------------------
def make_window_frost() -> None:
    w, h = 512, 704
    rng = np.random.default_rng(801)
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float64)
    u = xx / (w - 1)
    v = yy / (h - 1)

    top = np.array((198, 216, 237), dtype=np.float64)
    mid = np.array((252, 246, 232), dtype=np.float64)
    bot = np.array((186, 199, 174), dtype=np.float64)
    t = v[..., None]
    col = np.where(t < 0.45, top + (mid - top) * (t / 0.45), mid + (bot - mid) * ((t - 0.45) / 0.55))
    # soft morning sun glow in the upper right
    glow = np.exp(-(((u - 0.66) / 0.28) ** 2 + ((v - 0.27) / 0.30) ** 2) * 2.0)
    col = col + glow[..., None] * np.array((26, 18, 4))[None, None, :]

    # blurred foliage layer (drawn in RGBA, then screen-blended)
    layer = Image.new("RGBA", (w, h), (0, 96, 0, 0))
    d = ImageDraw.Draw(layer)
    for _ in range(46):
        cx = rng.uniform(-20, w + 20)
        cy = rng.uniform(h * 0.48, h + 20)
        r = rng.uniform(22, 72)
        tone = rng.integers(0, 3)
        fill = [(48, 78, 44, 120), (68, 98, 58, 105), (34, 62, 38, 120)][tone]
        d.ellipse([cx - r, cy - r * 0.7, cx + r, cy + r * 0.7], fill=fill)
    for _ in range(14):
        cx = rng.uniform(0, w)
        cy = rng.uniform(h * 0.55, h)
        r = rng.uniform(25, 70)
        d.line([(cx, cy), (cx + rng.uniform(-25, 25), cy - rng.uniform(80, 190))], fill=(40, 66, 36, 115), width=5)
    leaf = layer.filter(ImageFilter.GaussianBlur(11))

    # bokeh discs
    bokeh = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    bd = ImageDraw.Draw(bokeh)
    for _ in range(22):
        cx = rng.uniform(0, w)
        cy = rng.uniform(h * 0.12, h * 0.75)
        r = rng.uniform(10, 30)
        a = int(rng.uniform(24, 70))
        bd.ellipse([cx - r, cy - r, cx + r, cy + r], fill=(255, 246, 214, a))
    bokeh = bokeh.filter(ImageFilter.GaussianBlur(7))

    base_img = Image.fromarray(np.clip(col, 0, 255).astype(np.uint8), "RGB").convert("RGBA")
    base_img.alpha_composite(leaf)
    base_img.alpha_composite(bokeh)
    # heavy frosted diffusion
    img = base_img.convert("RGB").filter(ImageFilter.GaussianBlur(7.0))
    arr = np.asarray(img, dtype=np.float64)
    # fine frost grain
    grain = fbm(max(w, h), 1.2, 802, fmin=20, fmax=120)[:h, :w]
    arr += grain[..., None] * 3.5
    # soft vignette toward the frame edges
    edge = (np.minimum(np.minimum(u, 1 - u) * w, np.minimum(v, 1 - v) * h) / 46.0).clip(0, 1)
    arr *= (0.90 + 0.10 * edge)[..., None]
    out = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGB")
    # the engine samples image textures with a flipped V axis; pre-flip so the
    # garden silhouettes sit at the bottom of the window
    out = out.transpose(Image.FLIP_TOP_BOTTOM)
    OUT.mkdir(parents=True, exist_ok=True)
    out.save(OUT / "window_frost.png", optimize=True)
    print("wrote", OUT / "window_frost.png", out.size)


# ----------------------------------------------------------------------------
# framed abstract print for the wall opposite the mirror (seen in the reflection)
# ----------------------------------------------------------------------------
def make_art() -> None:
    canvas = 1600  # 2x supersample
    img = Image.new("RGB", (canvas, canvas), (236, 228, 214))
    d = ImageDraw.Draw(img)

    def P(x, y):
        return (x * canvas, y * canvas)

    def ell(cx, cy, rx, ry, fill, outline=None, width=0):
        d.ellipse([P(cx - rx, cy - ry), P(cx + rx, cy + ry)], fill=fill, outline=outline, width=width)

    def poly(pts, fill):
        d.polygon([P(x, y) for x, y in pts], fill=fill)

    # paper ground wash
    d.rectangle([P(0.0, 0.68), P(1.0, 1.0)], fill=(208, 190, 160))
    # layered rolling hills at the bottom
    ell(0.25, 0.98, 0.46, 0.30, (124, 150, 129))
    ell(0.82, 1.00, 0.48, 0.28, (95, 115, 86))
    ell(0.48, 1.06, 0.70, 0.26, (198, 166, 124))
    ell(0.30, 1.10, 0.56, 0.20, (236, 226, 208))

    # sage arch / hill rising on the left
    d.pieslice([P(0.04, 0.42), P(0.70, 1.06)], 180, 360, fill=(133, 155, 135))
    d.rectangle([P(0.04, 0.74), P(0.70, 0.84)], fill=(133, 155, 135))
    # ochre sun behind
    ell(0.30, 0.28, 0.135, 0.135, (211, 160, 79))
    ell(0.30, 0.28, 0.10, 0.10, (224, 180, 102))
    # terracotta arch doorway on the right
    d.pieslice([P(0.50, 0.18), P(0.90, 0.96)], 180, 360, fill=(186, 100, 67))
    d.rectangle([P(0.50, 0.57), P(0.90, 0.88)], fill=(186, 100, 67))
    d.pieslice([P(0.57, 0.30), P(0.83, 0.92)], 180, 360, fill=(226, 207, 178))
    d.rectangle([P(0.57, 0.61), P(0.83, 0.88)], fill=(226, 207, 178))
    ell(0.70, 0.56, 0.075, 0.075, (211, 160, 79))
    # dark green botanical silhouettes
    stem = [(0.40, 0.78), (0.43, 0.64), (0.47, 0.52), (0.51, 0.43)]
    d.line([P(x, y) for x, y in stem], fill=(47, 72, 55), width=10)
    ell(0.40, 0.62, 0.060, 0.034, (54, 82, 62))
    ell(0.48, 0.58, 0.062, 0.034, (54, 82, 62))
    ell(0.44, 0.50, 0.060, 0.034, (47, 72, 55))
    ell(0.52, 0.46, 0.055, 0.032, (54, 82, 62))
    ell(0.49, 0.40, 0.040, 0.070, (47, 72, 55))
    # sage leaf on the left
    stem2 = [(0.19, 0.80), (0.16, 0.66), (0.14, 0.55)]
    d.line([P(x, y) for x, y in stem2], fill=(74, 100, 76), width=8)
    ell(0.145, 0.64, 0.045, 0.085, (92, 118, 92))
    ell(0.205, 0.58, 0.040, 0.075, (92, 118, 92))
    # cream circles accent
    ell(0.19, 0.40, 0.028, 0.028, (240, 233, 220))
    ell(0.25, 0.37, 0.016, 0.016, (186, 100, 67))
    ell(0.80, 0.84, 0.040, 0.040, (211, 160, 79))

    img = img.resize((800, 800), Image.LANCZOS)
    arr = np.asarray(img, dtype=np.float64)
    yy, xx = np.mgrid[0:800, 0:800].astype(np.float64)
    u, v = xx / 799.0, yy / 799.0
    # paper grain + soft edge darkening, like a matte giclee print
    grain = fbm(800, 2.0, 903, fmin=3.0, fmax=60.0)
    fine = fbm(800, 1.0, 904, fmin=80.0, fmax=360.0)
    arr += grain[..., None] * 3.0 + fine[..., None] * 1.6
    cloud = fbm(800, 2.6, 905, fmin=1.0, fmax=6.0)
    arr *= (1.0 - 0.035 * np.clip(-cloud, 0, 2))[..., None]
    edge = np.minimum(np.minimum(u, 1 - u), np.minimum(v, 1 - v))
    arr *= (0.94 + 0.06 * np.clip(edge * 22.0, 0, 1))[..., None]
    out = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGB")
    out = out.transpose(Image.FLIP_TOP_BOTTOM)  # engine samples V flipped; keep the print upright
    OUT.mkdir(parents=True, exist_ok=True)
    out.save(OUT / "art_print.png", optimize=True)
    print("wrote", OUT / "art_print.png", out.size)


def make_contact_shadow() -> None:
    """Soft radial contact-shadow blob (white RGB, alpha falloff) for floor decals."""
    n = 256
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    u = (xx + 0.5) / n * 2.0 - 1.0
    v = (yy + 0.5) / n * 2.0 - 1.0
    r = np.sqrt(u * u + v * v)
    alpha = np.clip(1.0 - r, 0.0, 1.0) ** 1.5
    alpha = smoothstep(0.0, 1.0, alpha)
    rgba = np.zeros((n, n, 4), dtype=np.uint8)
    rgba[..., :3] = 255
    rgba[..., 3] = (alpha * 255.0 + 0.5).astype(np.uint8)
    OUT.mkdir(parents=True, exist_ok=True)
    Image.fromarray(rgba, "RGBA").save(OUT / "contact_shadow.png", optimize=True)
    print("wrote", OUT / "contact_shadow.png", (n, n))


# ----------------------------------------------------------------------------
# contact sheet (not used at runtime)
# ----------------------------------------------------------------------------
def contact_sheet() -> None:
    names = ["floor_slate.png", "wall_plaster.png", "sage_tile.png", "walnut.png",
             "quartz.png", "linen.png", "window_frost.png", "art_print.png",
             "floor_slate_n.png", "wall_plaster_n.png", "sage_tile_n.png", "quartz_n.png"]
    cell = 320
    sheet = Image.new("RGB", (cell * 4, cell * 3), (24, 24, 26))
    for i, name in enumerate(names):
        img = Image.open(OUT / name).convert("RGBA")
        bg = Image.new("RGBA", img.size, (80, 80, 84, 255))
        tile = Image.alpha_composite(bg, img).convert("RGB").resize((cell, cell), Image.LANCZOS)
        sheet.paste(tile, ((i % 4) * cell, (i // 4) * cell))
    target = HERE.parent / "contact_sheet.png"
    sheet.save(target)
    print("wrote", target)


def main() -> None:
    make_floor()
    make_plaster()
    make_sage_tile()
    make_walnut()
    make_quartz()
    make_linen()
    make_window_frost()
    make_art()
    make_contact_shadow()
    contact_sheet()


if __name__ == "__main__":
    main()
