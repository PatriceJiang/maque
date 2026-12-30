#!/usr/bin/env python3
"""Generate procedural PBR texture sets, a daytime HDR IBL (.hdr), and enrich all
Sculta GLB models under games/breach/assets/models/ with triplanar UVs, normal maps,
metallic-roughness maps, clearcoat, specular, iridescence, and emissive strength.

Deterministic (no system randomness). Uses bundled numpy + Pillow.
"""
from __future__ import annotations

import json
import math
import pathlib
import struct

import numpy as np
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[1]
MODELS_DIR = ROOT / "assets" / "models"
PBR_DIR = MODELS_DIR / "pbr"
SKY_DIR = ROOT / "assets" / "sky"
PBR_DIR.mkdir(parents=True, exist_ok=True)
SKY_DIR.mkdir(parents=True, exist_ok=True)


# ---------------------------------------------------------------------------
# Deterministic tileable noise & height->normal helpers
# ---------------------------------------------------------------------------
def hash2(ix: np.ndarray, iy: np.ndarray, seed: int) -> np.ndarray:
    h = (ix.astype(np.int64) * 374761393 + iy.astype(np.int64) * 668265263 + seed * 1442695041) & 0xFFFFFFFF
    h = ((h ^ (h >> 13)) * 1274126177) & 0xFFFFFFFF
    h = (h ^ (h >> 16)) & 0xFFFFFFFF
    return h.astype(np.float32) / 4294967296.0


def tile_value_noise(size: int, freq_x: int, freq_y: int, seed: int) -> np.ndarray:
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    fx = (xx / size) * freq_x
    fy = (yy / size) * freq_y
    x0 = np.floor(fx).astype(np.int64)
    y0 = np.floor(fy).astype(np.int64)
    tx = fx - x0
    ty = fy - y0
    ux = tx * tx * (3.0 - 2.0 * tx)
    uy = ty * ty * (3.0 - 2.0 * ty)
    x1 = (x0 + 1) % freq_x
    y1 = (y0 + 1) % freq_y
    x0 = x0 % freq_x
    y0 = y0 % freq_y
    a = hash2(x0, y0, seed)
    b = hash2(x1, y0, seed)
    c = hash2(x0, y1, seed)
    d = hash2(x1, y1, seed)
    return (a * (1.0 - ux) + b * ux) * (1.0 - uy) + (c * (1.0 - ux) + d * ux) * uy


def tile_fbm(size: int, base_fx: int, base_fy: int, octaves: int, seed: int) -> np.ndarray:
    out = np.zeros((size, size), dtype=np.float32)
    amp = 0.5
    norm = 0.0
    for o in range(octaves):
        out += amp * tile_value_noise(size, base_fx << o, base_fy << o, seed + o * 31)
        norm += amp
        amp *= 0.5
    return out / norm


def height_to_normal(h: np.ndarray, strength: float = 2.0) -> np.ndarray:
    # Periodic central differences so normal maps tile seamlessly
    dx = (np.roll(h, -1, axis=1) - np.roll(h, 1, axis=1)) * 0.5 * strength
    dy = (np.roll(h, -1, axis=0) - np.roll(h, 1, axis=0)) * 0.5 * strength
    nx = -dx
    ny = -dy
    nz = np.ones_like(h)
    inv = 1.0 / np.sqrt(nx * nx + ny * ny + nz * nz + 1e-8)
    rgb = np.stack([nx * inv * 0.5 + 0.5, ny * inv * 0.5 + 0.5, nz * inv * 0.5 + 0.5], axis=-1)
    return np.clip(rgb * 255.0, 0, 255).astype(np.uint8)


def save_rgb(path: pathlib.Path, arr: np.ndarray) -> None:
    Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGB").save(path, optimize=True)


# ---------------------------------------------------------------------------
# 1. Generate 7 tileable 512x512 PBR texture suites into assets/models/pbr/
# ---------------------------------------------------------------------------
def generate_pbr_textures(size: int = 512) -> None:
    u = np.linspace(0.0, 1.0, size, endpoint=False, dtype=np.float32)
    v = np.linspace(0.0, 1.0, size, endpoint=False, dtype=np.float32)
    uu, vv = np.meshgrid(u, v)

    # --- 1) concrete: architectural cast panels + expansion joints + aggregate grain ---
    n_macro = tile_fbm(size, 4, 4, 4, 101)
    n_micro = tile_fbm(size, 32, 32, 3, 109)
    n_pores = tile_value_noise(size, 96, 96, 117)
    # 2x2 architectural slab panel joints
    jx = np.minimum(np.abs((uu * 2.0) % 1.0), 1.0 - np.abs((uu * 2.0) % 1.0))
    jy = np.minimum(np.abs((vv * 2.0) % 1.0), 1.0 - np.abs((vv * 2.0) % 1.0))
    joint = np.clip(1.0 - np.minimum(jx, jy) / 0.016, 0.0, 1.0)
    # Formwork tie-holes
    hx = ((uu * 4.0 + 0.5) % 1.0) - 0.5
    hy = ((vv * 4.0 + 0.5) % 1.0) - 0.5
    hole = np.clip(1.0 - np.sqrt(hx * hx + hy * hy) / 0.032, 0.0, 1.0)
    # Height field
    h_conc = 0.55 + (n_macro - 0.5) * 0.22 + (n_micro - 0.5) * 0.14 - np.where(n_pores < 0.08, 0.12, 0.0)
    h_conc -= joint * 0.45 + hole * 0.28
    # Albedo (bright neutral multiplier centered ~0.92 so baseColorFactor tints cleanly)
    alb = 0.90 + (n_macro - 0.5) * 0.16 + (n_micro - 0.5) * 0.10 - joint * 0.24 - hole * 0.18
    alb_rgb = np.stack([alb * 0.99, alb * 1.00, alb * 1.02], axis=-1) * 255.0
    # Metallic-Roughness (glTF: G = roughness, B = metallic, R = AO)
    rough = np.clip(0.24 + n_macro * 0.34 + n_micro * 0.10 + joint * 0.28, 0.20, 0.88)
    metal = np.full_like(rough, 0.08)
    ao = np.clip(1.0 - joint * 0.52 - hole * 0.32, 0.35, 1.0)
    mr = np.stack([ao, rough, metal], axis=-1) * 255.0
    save_rgb(PBR_DIR / "concrete_albedo.png", alb_rgb)
    save_rgb(PBR_DIR / "concrete_normal.png", height_to_normal(h_conc, 4.4))
    save_rgb(PBR_DIR / "concrete_mr.png", mr)

    # --- 2) steel: brushed anodized titanium / machined metal with rivets & panel seam ---
    n_streak = tile_fbm(size, 4, 64, 4, 203)
    n_fine = tile_fbm(size, 16, 128, 3, 211)
    n_wear = tile_fbm(size, 6, 6, 3, 223)
    seam_y = np.minimum(np.abs((vv * 2.0) % 1.0), 1.0 - np.abs((vv * 2.0) % 1.0))
    seam_x = np.minimum(np.abs((uu * 2.0) % 1.0), 1.0 - np.abs((uu * 2.0) % 1.0))
    seam = np.clip(1.0 - np.minimum(seam_x, seam_y) / 0.010, 0.0, 1.0)
    h_st = 0.5 + (n_streak - 0.5) * 0.18 + (n_fine - 0.5) * 0.10 - seam * 0.50
    alb = 0.90 + (n_streak - 0.5) * 0.14 + (n_wear - 0.5) * 0.12 - seam * 0.28
    alb_rgb = np.stack([alb * 0.98, alb * 1.00, alb * 1.03], axis=-1) * 255.0
    rough = np.clip(0.10 + (1.0 - n_streak) * 0.14 + n_wear * 0.10 + seam * 0.36, 0.08, 0.62)
    metal = np.clip(0.96 - seam * 0.35, 0.50, 1.0)
    ao = np.clip(1.0 - seam * 0.45, 0.45, 1.0)
    save_rgb(PBR_DIR / "steel_albedo.png", alb_rgb)
    save_rgb(PBR_DIR / "steel_normal.png", height_to_normal(h_st, 4.0))
    save_rgb(PBR_DIR / "steel_mr.png", np.stack([ao, rough, metal], axis=-1) * 255.0)

    # --- 3) painted: metallic-flake satin-gloss armor coat with crisp panel seams ---
    n_flake = tile_value_noise(size, 128, 128, 307)
    n_mottle = tile_fbm(size, 8, 8, 4, 313)
    sx = np.minimum(np.abs((uu * 2.0) % 1.0), 1.0 - np.abs((uu * 2.0) % 1.0))
    sy = np.minimum(np.abs((vv * 2.0) % 1.0), 1.0 - np.abs((vv * 2.0) % 1.0))
    groove = np.clip(1.0 - np.minimum(sx, sy) / 0.011, 0.0, 1.0)
    # Edge highlight right next to groove
    edge_hi = np.clip(1.0 - np.abs(np.minimum(sx, sy) - 0.016) / 0.008, 0.0, 1.0)
    h_pt = 0.5 + (n_mottle - 0.5) * 0.08 + (n_flake - 0.5) * 0.04 - groove * 0.45
    alb = 0.94 + (n_mottle - 0.5) * 0.10 + (n_flake - 0.5) * 0.06 + edge_hi * 0.08 - groove * 0.30
    alb_rgb = np.stack([alb, alb, alb], axis=-1) * 255.0
    rough = np.clip(0.12 + n_mottle * 0.12 + n_flake * 0.05 + groove * 0.40 - edge_hi * 0.06, 0.08, 0.68)
    metal = np.clip(0.55 + edge_hi * 0.32 - groove * 0.22, 0.20, 0.92)
    ao = np.clip(1.0 - groove * 0.45, 0.45, 1.0)
    save_rgb(PBR_DIR / "painted_albedo.png", alb_rgb)
    save_rgb(PBR_DIR / "painted_normal.png", height_to_normal(h_pt, 3.5))
    save_rgb(PBR_DIR / "painted_mr.png", np.stack([ao, rough, metal], axis=-1) * 255.0)

    # --- 4) polymer: tactical diamond knurling / stippled matte-satin grip ---
    k1 = np.abs(((uu + vv) * 28.0) % 1.0 - 0.5) * 2.0
    k2 = np.abs(((uu - vv) * 28.0) % 1.0 - 0.5) * 2.0
    knurl = np.minimum(k1, k2)
    n_pol = tile_fbm(size, 16, 16, 3, 401)
    h_pol = knurl * 0.55 + n_pol * 0.15
    alb = 0.86 + knurl * 0.18 + (n_pol - 0.5) * 0.08
    rough = np.clip(0.66 - knurl * 0.22 + (n_pol - 0.5) * 0.12, 0.36, 0.84)
    metal = np.full_like(rough, 0.12)
    ao = np.clip(0.68 + knurl * 0.32, 0.55, 1.0)
    save_rgb(PBR_DIR / "polymer_albedo.png", np.stack([alb, alb, alb], axis=-1) * 255.0)
    save_rgb(PBR_DIR / "polymer_normal.png", height_to_normal(h_pol, 4.2))
    save_rgb(PBR_DIR / "polymer_mr.png", np.stack([ao, rough, metal], axis=-1) * 255.0)

    # --- 5) gold: machined anodized brass/gold with fine directional lathe sheen ---
    n_g1 = tile_fbm(size, 6, 96, 4, 503)
    n_g2 = tile_fbm(size, 12, 12, 3, 509)
    h_g = 0.5 + (n_g1 - 0.5) * 0.14 + (n_g2 - 0.5) * 0.06
    alb = 0.94 + (n_g1 - 0.5) * 0.10 + (n_g2 - 0.5) * 0.06
    rough = np.clip(0.08 + (1.0 - n_g1) * 0.09 + n_g2 * 0.05, 0.06, 0.26)
    metal = np.full_like(rough, 0.98)
    ao = np.full_like(rough, 1.0)
    save_rgb(PBR_DIR / "gold_albedo.png", np.stack([alb, alb * 0.99, alb * 0.96], axis=-1) * 255.0)
    save_rgb(PBR_DIR / "gold_normal.png", height_to_normal(h_g, 2.8))
    save_rgb(PBR_DIR / "gold_mr.png", np.stack([ao, rough, metal], axis=-1) * 255.0)

    # --- 6) skyline: daytime glass curtain-wall skyscraper mullions & reflective glazing ---
    wx = (uu * 8.0) % 1.0
    wy = (vv * 16.0) % 1.0
    is_glass = (wx > 0.14) & (wx < 0.86) & (wy > 0.22) & (wy < 0.88)
    # Subtle per-pane brightness variation
    pane_id = hash2(np.floor(uu * 8.0).astype(np.int64), np.floor(vv * 16.0).astype(np.int64), 601)
    n_sp = tile_fbm(size, 16, 16, 3, 607)
    glass_col = 0.72 + pane_id * 0.32
    spandrel_col = 0.82 + (n_sp - 0.5) * 0.16
    alb = np.where(is_glass, glass_col, spandrel_col)
    alb_rgb = np.stack([
        np.where(is_glass, alb * 0.78, alb * 0.98),
        np.where(is_glass, alb * 0.92, alb * 0.99),
        np.where(is_glass, alb * 1.08, alb * 1.02),
    ], axis=-1) * 255.0
    h_sky = np.where(is_glass, 0.28 + pane_id * 0.04, 0.75 + (n_sp - 0.5) * 0.10).astype(np.float32)
    rough = np.where(is_glass, 0.07 + pane_id * 0.06, 0.74 + n_sp * 0.12).astype(np.float32)
    metal = np.where(is_glass, 0.88, 0.12).astype(np.float32)
    ao = np.where(is_glass, 0.85, 1.0).astype(np.float32)
    save_rgb(PBR_DIR / "skyline_albedo.png", alb_rgb)
    save_rgb(PBR_DIR / "skyline_normal.png", height_to_normal(h_sky, 3.0))
    save_rgb(PBR_DIR / "skyline_mr.png", np.stack([ao, rough, metal], axis=-1) * 255.0)

    # --- 7) energy: crisp hexagonal/tech plasma cell pattern ---
    # Seamless hex-ish cell interference pattern
    gx = np.cos(uu * 2.0 * math.pi * 12.0)
    gy = np.cos((uu * 0.5 + vv * 0.8660254) * 2.0 * math.pi * 12.0)
    gz = np.cos((-uu * 0.5 + vv * 0.8660254) * 2.0 * math.pi * 12.0)
    cell = np.clip((gx + gy + gz) * 0.25 + 0.65, 0.25, 1.0)
    n_en = tile_fbm(size, 16, 16, 3, 701)
    val = np.clip(0.76 + cell * 0.24 + (n_en - 0.5) * 0.10, 0.55, 1.0)
    save_rgb(PBR_DIR / "energy_albedo.png", np.stack([val, val, val], axis=-1) * 255.0)
    save_rgb(PBR_DIR / "energy_normal.png", height_to_normal(cell * 0.5 + n_en * 0.2, 2.5))
    save_rgb(PBR_DIR / "energy_mr.png", np.stack([np.ones_like(val), np.full_like(val, 0.12), np.full_like(val, 0.10)], axis=-1) * 255.0)
    print(f"generated 7 PBR texture suites (21 PNGs) in {PBR_DIR}")


# ---------------------------------------------------------------------------
# 2. Generate daytime Radiance RGBE HDR IBL (assets/sky/day_ibl.hdr)
# ---------------------------------------------------------------------------
def write_rgbe_hdr(path: pathlib.Path, rgb: np.ndarray) -> None:
    """Write uncompressed Radiance RGBE .hdr (H, W, 3) float32 linear RGB."""
    h, w, _ = rgb.shape
    rgb = np.maximum(rgb, 0.0).astype(np.float32)
    mx = np.max(rgb, axis=-1)
    rgbe = np.zeros((h, w, 4), dtype=np.uint8)
    mask = mx >= 1e-32
    mant, exp = np.frexp(mx[mask])
    scale = (mant * 256.0 / mx[mask])[:, None]
    rgbe[mask, :3] = np.clip(rgb[mask] * scale, 0, 255).astype(np.uint8)
    rgbe[mask, 3] = np.clip(exp + 128, 0, 255).astype(np.uint8)
    header = f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {h} +X {w}\n".encode("ascii")
    with open(path, "wb") as f:
        f.write(header)
        f.write(rgbe.tobytes())


def generate_daytime_hdr(w: int = 512, h: int = 256) -> None:
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    theta = (0.5 - (yy + 0.5) / h) * math.pi  # +pi/2 zenith -> -pi/2 nadir
    phi = ((xx + 0.5) / w) * 2.0 * math.pi    # azimuth

    dx = np.cos(theta) * np.cos(phi)
    dy = np.sin(theta)
    dz = np.cos(theta) * np.sin(phi)

    # Sun aligned with crisp morning daylight (elev ~44 deg, az ~44 deg)
    sun_el = math.radians(44.0)
    sun_az = math.radians(44.0)
    sx = math.cos(sun_el) * math.cos(sun_az)
    sy = math.sin(sun_el)
    sz = math.cos(sun_el) * math.sin(sun_az)
    sun_dot = np.clip(dx * sx + dy * sy + dz * sz, -1.0, 1.0)

    # High-contrast outdoor HDR: low diffuse sky/ground so real-time shadows stay deep,
    # paired with compact ultra-bright sun/cloud/rim strips so metals and clearcoat get crisp gloss.
    sky_t = np.clip(dy, 0.0, 1.0) ** 0.55
    zenith = np.array([0.012, 0.040, 0.140], dtype=np.float32)
    horizon = np.array([0.085, 0.115, 0.165], dtype=np.float32)
    sky = horizon * (1.0 - sky_t[..., None]) + zenith * sky_t[..., None]

    # Soft bright sunlit cloud bands for crisp specular variation across curved metal!
    clouds = tile_fbm(w, 6, 3, 4, 901)[:h, :]
    cloud_mask = (np.clip((clouds - 0.56) / 0.15, 0.0, 1.0) ** 2.2) * np.clip(dy * 4.0, 0.0, 1.0) * np.clip(1.1 - dy, 0.0, 1.0)
    sky += cloud_mask[..., None] * np.array([5.2, 5.6, 6.2], dtype=np.float32)

    # Bright HDR sun disc + warm Mie aureole (creates crisp specular glints on metal & clearcoat!)
    aureole = np.power(np.clip(sun_dot, 0.0, 1.0), 36.0) * 3.2
    sun_disc = np.power(np.clip(sun_dot, 0.0, 1.0), 600.0) * 115.0
    sun_col = np.array([1.0, 0.94, 0.84], dtype=np.float32)
    sky += (aureole + sun_disc)[..., None] * sun_col
    rim_dot = np.clip(-dx * sx + dy * 0.55 - dz * sz, 0.0, 1.0)
    sky += (np.power(rim_dot, 26.0) * 4.0)[..., None] * np.array([0.48, 0.80, 1.0], dtype=np.float32)

    # Architectural sunlit concrete ground bounce (prevents dark black undersides on metals)
    gnd_t = np.clip(-dy, 0.0, 1.0) ** 0.65
    gnd_hor = np.array([0.034, 0.040, 0.050], dtype=np.float32)
    gnd_nad = np.array([0.010, 0.012, 0.016], dtype=np.float32)
    gnd = gnd_hor * (1.0 - gnd_t[..., None]) + gnd_nad * gnd_t[..., None]
    # Add subtle architectural horizon band bounce
    horizon_glow = np.exp(-np.abs(dy) * 18.0)[..., None] * np.array([0.055, 0.068, 0.088], dtype=np.float32)

    is_sky = (dy >= 0.0)[..., None]
    img = np.where(is_sky, sky, gnd) + horizon_glow
    out = SKY_DIR / "day_ibl.hdr"
    write_rgbe_hdr(out, img)
    print(f"generated HDR IBL {out} ({out.stat().st_size} bytes)")


# ---------------------------------------------------------------------------
# 3. Material recipe lookup table (maps Sculta material name -> PBR finish)
# ---------------------------------------------------------------------------
# Keys:
#   suite: pbr texture suite name in assets/models/pbr/
#   uv_scale: world meters per texture repeat (smaller = denser detail)
#   normal_scale: normal map bump strength
#   clearcoat: (factor, roughness) or None
#   specular: float or None
#   emissive_strength: float or None
#   iridescence: (factor, ior) or None
#   rough_mult: multiplier on glTF roughnessFactor (multiplied with mr.G)
#   metal_mult: multiplier on glTF metallicFactor (multiplied with mr.B)
#   color_boost: optional RGB brightness/saturation tweak for daytime punch
def classify_material(mat_name: str, glb_stem: str) -> dict:
    n = mat_name.lower()
    is_weapon = glb_stem.startswith("weapon_")
    is_pickup = glb_stem.startswith("pickup_")
    is_enemy = glb_stem.startswith("enemy_")

    # Glass / translucent transmission materials
    if "glass" in n:
        return dict(suite=None, uv_scale=1.0, clearcoat=(1.0, 0.04), specular=1.0, iridescence=(0.35, 1.35), ior=1.52)

    # Glowing emissive cores / visors / energy strips / beacons
    if any(k in n for k in ("glow", "cyan", "amber", "emerald", "visor", "reactor", "core", "orb", "beacon", "plasma")):
        if "cyan_line" in n:
            return dict(suite="energy", uv_scale=1.2, normal_scale=0.35, clearcoat=(0.85, 0.12), emissive_strength=1.4, rough_mult=0.25, metal_mult=0.2)
        if "gimbal_cyan" in n or "shield_cyan" in n or "wall_cyan" in n:
            return dict(suite="energy", uv_scale=0.55, normal_scale=0.45, clearcoat=(0.90, 0.10), emissive_strength=2.0, rough_mult=0.20, metal_mult=0.2)
        return dict(suite="energy", uv_scale=0.22 if is_weapon else 0.45, normal_scale=0.5, clearcoat=(0.95, 0.08), emissive_strength=2.6, rough_mult=0.18, metal_mult=0.15)

    # Distant skyline curtain-wall glass & concrete
    if "skyline_glass" in n:
        return dict(suite="skyline", uv_scale=12.0, normal_scale=1.1, clearcoat=(0.75, 0.08), specular=1.0, rough_mult=1.0, metal_mult=1.0)
    if "skyline_concrete" in n:
        return dict(suite="skyline", uv_scale=14.0, normal_scale=0.9, clearcoat=(0.25, 0.28), rough_mult=1.0, metal_mult=0.65)
    if "skyline_steel" in n:
        return dict(suite="steel", uv_scale=4.0, normal_scale=0.6, clearcoat=(0.5, 0.15), rough_mult=0.85, metal_mult=1.0)

    # Architectural concrete: polished court floor gets stronger clearcoat sheen; rough walls/cover softer.
    if "court_concrete" in n:
        return dict(suite="concrete", uv_scale=3.4, normal_scale=1.4, clearcoat=(0.72, 0.09), specular=1.0, rough_mult=0.72, metal_mult=0.5)

    # Architectural concrete (walls, barricades, core plinth)
    if "concrete" in n:
        uv = 3.0 if "wall" in glb_stem else 1.6
        return dict(suite="concrete", uv_scale=uv, normal_scale=1.35, clearcoat=(0.38, 0.16), specular=1.0, rough_mult=0.85, metal_mult=0.5)

    # Machined gold / brass (Warden & Solar Core)
    if "gold" in n or "brass" in n:
        return dict(suite="gold", uv_scale=0.85, normal_scale=0.85, clearcoat=(0.95, 0.05), specular=1.0, rough_mult=0.80, metal_mult=1.0)

    # Tactical knurled polymer (weapon grips / forends)
    if "polymer" in n:
        return dict(suite="polymer", uv_scale=0.14 if is_weapon else 0.45, normal_scale=1.25, clearcoat=(0.15, 0.38), specular=0.75, rough_mult=1.0, metal_mult=0.6)

    # Painted glossy/satin armor & accents (ceramic, orange, crimson, shell, drum, markings, crate)
    if any(k in n for k in ("ceramic", "orange", "crimson", "shell", "drum", "accent", "white", "marking", "olive")):
        uv = 0.28 if is_weapon else (0.55 if is_pickup else (0.95 if is_enemy else 1.6))
        cc = (1.0, 0.05) if (is_enemy or is_weapon or is_pickup or "drum" in n) else (0.72, 0.12)
        return dict(suite="painted", uv_scale=uv, normal_scale=1.05, clearcoat=cc, specular=1.0, rough_mult=0.85, metal_mult=1.0)

    # Default: brushed steel / gunmetal / titanium / alloy / chassis / frame / helmet / slate
    uv = 0.26 if is_weapon else (0.50 if is_pickup else (0.85 if is_enemy else 1.8))
    return dict(suite="steel", uv_scale=uv, normal_scale=1.15, clearcoat=(0.85, 0.07), specular=1.0, rough_mult=0.82, metal_mult=1.0)


# ---------------------------------------------------------------------------
# 4. GLB reader/writer with triplanar UV generation + PBR material enrichment
# ---------------------------------------------------------------------------
COMP_TYPES = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
TYPE_COUNTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}


def read_accessor(g: dict, bin_data: bytes, acc_idx: int) -> np.ndarray:
    acc = g["accessors"][acc_idx]
    bv = g["bufferViews"][acc["bufferView"]]
    offset = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
    fmt, bsz = COMP_TYPES[acc["componentType"]]
    ncomp = TYPE_COUNTS[acc["type"]]
    count = acc["count"]
    stride = bv.get("byteStride", bsz * ncomp)
    dtype = np.dtype("<" + fmt)
    if stride == bsz * ncomp:
        arr = np.frombuffer(bin_data, dtype=dtype, count=count * ncomp, offset=offset)
        return arr.reshape((count, ncomp)) if ncomp > 1 else arr.copy()
    out = np.empty((count, ncomp), dtype=dtype)
    for i in range(count):
        p = offset + i * stride
        out[i] = np.frombuffer(bin_data, dtype=dtype, count=ncomp, offset=p)
    return out if ncomp > 1 else out[:, 0]


def compute_triplanar_uvs(pos: np.ndarray, nrm: np.ndarray, idx: np.ndarray, uv_scale: float):
    """Un-index triangles (or split per dominant axis) to give distortion-free box-projected UVs."""
    tri_p = pos[idx]  # (T, 3, 3)
    tri_n = nrm[idx]  # (T, 3, 3)
    # Face geometric normal for consistent box projection per triangle
    e1 = tri_p[:, 1] - tri_p[:, 0]
    e2 = tri_p[:, 2] - tri_p[:, 0]
    fn = np.cross(e1, e2)
    afn = np.abs(fn)
    dom = np.argmax(afn, axis=-1)  # 0=X, 1=Y, 2=Z

    flat_p = tri_p.reshape(-1, 3)
    flat_n = tri_n.reshape(-1, 3)
    flat_dom = np.repeat(dom, 3)

    inv = 1.0 / max(uv_scale, 1e-4)
    uv = np.empty((flat_p.shape[0], 2), dtype=np.float32)
    # X-dominant faces -> project (z, y)
    mx = flat_dom == 0
    uv[mx, 0] = flat_p[mx, 2] * inv
    uv[mx, 1] = flat_p[mx, 1] * inv
    # Y-dominant faces (horizontal floors/tops) -> project (x, z)
    my = flat_dom == 1
    uv[my, 0] = flat_p[my, 0] * inv
    uv[my, 1] = flat_p[my, 2] * inv
    # Z-dominant faces -> project (x, y)
    mz = flat_dom == 2
    uv[mz, 0] = flat_p[mz, 0] * inv
    uv[mz, 1] = flat_p[mz, 1] * inv

    new_idx = np.arange(flat_p.shape[0], dtype=np.uint32)
    return flat_p.astype(np.float32), flat_n.astype(np.float32), uv, new_idx


def enrich_glb(glb_path: pathlib.Path) -> tuple[int, int]:
    raw = glb_path.read_bytes()
    if raw[:4] != b"glTF":
        raise ValueError(f"Not a GLB: {glb_path}")
    jlen = struct.unpack("<I", raw[12:16])[0]
    g = json.loads(raw[20:20 + jlen].decode("utf-8"))
    bin_off = 20 + jlen
    blen = struct.unpack("<I", raw[bin_off:bin_off + 4])[0]
    old_bin = raw[bin_off + 8:bin_off + 8 + blen]

    new_bin = bytearray()
    new_bvs = []
    new_accs = []

    def append_buf(data: bytes, target: int | None = None) -> int:
        while len(new_bin) % 4 != 0:
            new_bin.append(0)
        off = len(new_bin)
        new_bin.extend(data)
        bv = {"buffer": 0, "byteOffset": off, "byteLength": len(data)}
        if target is not None:
            bv["target"] = target
        new_bvs.append(bv)
        return len(new_bvs) - 1

    def add_acc(arr: np.ndarray, comp_type: int, acc_type: str, target: int | None = None, with_minmax: bool = False) -> int:
        bvi = append_buf(arr.tobytes(), target)
        acc = {"bufferView": bvi, "componentType": comp_type, "count": int(arr.shape[0]), "type": acc_type}
        if with_minmax:
            acc["min"] = [float(x) for x in arr.min(axis=0)]
            acc["max"] = [float(x) for x in arr.max(axis=0)]
        new_accs.append(acc)
        return len(new_accs) - 1

    # Shared sampler + deduplicated external image/texture tables
    samplers = [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}]
    images: list[dict] = []
    textures: list[dict] = []
    tex_cache: dict[str, int] = {}

    def get_tex(uri: str) -> int:
        if uri in tex_cache:
            return tex_cache[uri]
        img_idx = len(images)
        images.append({"uri": uri})
        tex_idx = len(textures)
        textures.append({"sampler": 0, "source": img_idx})
        tex_cache[uri] = tex_idx
        return tex_idx

    # Classify & upgrade every material
    mats = g.get("materials", [])
    mat_recipes = []
    used_exts: set[str] = set()
    for m in mats:
        rec = classify_material(m.get("name", ""), glb_path.stem)
        mat_recipes.append(rec)
        pbr = m.setdefault("pbrMetallicRoughness", {})
        suite = rec.get("suite")
        if suite:
            pbr["baseColorTexture"] = {"index": get_tex(f"pbr/{suite}_albedo.png")}
            pbr["metallicRoughnessTexture"] = {"index": get_tex(f"pbr/{suite}_mr.png")}
            # When using metallicRoughnessTexture, glTF multiplies factor * texture channel
            pbr["roughnessFactor"] = float(rec.get("rough_mult", 1.0))
            pbr["metallicFactor"] = float(rec.get("metal_mult", 1.0))
            m["normalTexture"] = {"index": get_tex(f"pbr/{suite}_normal.png"), "scale": float(rec.get("normal_scale", 1.0))}
            m["occlusionTexture"] = {"index": get_tex(f"pbr/{suite}_mr.png"), "strength": 0.65}

        exts = m.setdefault("extensions", {})
        if rec.get("clearcoat"):
            cf, cr = rec["clearcoat"]
            exts["KHR_materials_clearcoat"] = {"clearcoatFactor": cf, "clearcoatRoughnessFactor": cr}
            used_exts.add("KHR_materials_clearcoat")
        if rec.get("specular") is not None:
            exts["KHR_materials_specular"] = {"specularFactor": float(rec["specular"])}
            used_exts.add("KHR_materials_specular")
        if rec.get("emissive_strength") is not None and m.get("emissiveFactor"):
            exts["KHR_materials_emissive_strength"] = {"emissiveStrength": float(rec["emissive_strength"])}
            used_exts.add("KHR_materials_emissive_strength")
        if rec.get("iridescence"):
            irf, ior = rec["iridescence"]
            exts["KHR_materials_iridescence"] = {"iridescenceFactor": irf, "iridescenceIor": ior}
            used_exts.add("KHR_materials_iridescence")
        if rec.get("ior"):
            exts["KHR_materials_ior"] = {"ior": float(rec["ior"])}
            used_exts.add("KHR_materials_ior")
        if not exts:
            m.pop("extensions", None)
        else:
            for k in exts:
                used_exts.add(k)

    # Rebuild primitives with clean box-projected UVs and strip bulky CAD extras
    total_tris = 0
    for mesh in g.get("meshes", []):
        mesh.pop("extras", None)
        for prim in mesh.get("primitives", []):
            prim.pop("extras", None)
            attrs = prim["attributes"]
            pos = read_accessor(g, old_bin, attrs["POSITION"]).astype(np.float32)
            nrm = read_accessor(g, old_bin, attrs["NORMAL"]).astype(np.float32)
            if "indices" in prim:
                idx = read_accessor(g, old_bin, prim["indices"]).astype(np.uint32).reshape(-1, 3)
            else:
                idx = np.arange(pos.shape[0], dtype=np.uint32).reshape(-1, 3)
            mat_i = prim.get("material", 0)
            uv_scale = mat_recipes[mat_i].get("uv_scale", 1.0) if mat_i < len(mat_recipes) else 1.0
            fp, fn, fuv, fidx = compute_triplanar_uvs(pos, nrm, idx, uv_scale)
            total_tris += fidx.shape[0] // 3
            prim["attributes"] = {
                "POSITION": add_acc(fp, 5126, "VEC3", 34962, with_minmax=True),
                "NORMAL": add_acc(fn, 5126, "VEC3", 34962),
                "TEXCOORD_0": add_acc(fuv, 5126, "VEC2", 34962),
            }
            if fidx.shape[0] < 65535:
                prim["indices"] = add_acc(fidx.astype(np.uint16), 5123, "SCALAR", 34963)
            else:
                prim["indices"] = add_acc(fidx.astype(np.uint32), 5125, "SCALAR", 34963)

    while len(new_bin) % 4 != 0:
        new_bin.append(0)

    g["buffers"] = [{"byteLength": len(new_bin)}]
    g["bufferViews"] = new_bvs
    g["accessors"] = new_accs
    if textures:
        g["samplers"] = samplers
        g["images"] = images
        g["textures"] = textures
    if used_exts:
        g["extensionsUsed"] = sorted(used_exts)
    g.pop("extensionsRequired", None)

    json_bytes = json.dumps(g, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_len = 12 + 8 + len(json_bytes) + 8 + len(new_bin)
    out = bytearray()
    out.extend(b"glTF")
    out.extend(struct.pack("<II", 2, total_len))
    out.extend(struct.pack("<I", len(json_bytes)))
    out.extend(b"JSON")
    out.extend(json_bytes)
    out.extend(struct.pack("<I", len(new_bin)))
    out.extend(b"BIN\x00")
    out.extend(new_bin)
    glb_path.write_bytes(out)
    return len(mats), total_tris


def main() -> None:
    generate_pbr_textures(512)
    generate_daytime_hdr(512, 256)
    glbs = sorted(MODELS_DIR.glob("*.glb"))
    for p in glbs:
        nm, nt = enrich_glb(p)
        print(f"enriched {p.name:28s} mats={nm} tris={nt:5d} bytes={p.stat().st_size}")
    print(f"done: {len(glbs)} GLB models enriched")


if __name__ == "__main__":
    main()
