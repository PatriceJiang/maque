"""Generate a 2x2 atlas of soft cumulus sprites for the sky backdrop cards.

Pure procedural (numpy + Pillow): overlapping gaussian puffs, domain-warped
noise, soft alpha falloff and a cool underside tint.  Output:
scenes/road/sky/clouds.png (1024x512 RGBA).
"""
from pathlib import Path
import numpy as np
from PIL import Image, ImageFilter

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "sky"
OUT.mkdir(parents=True, exist_ok=True)

W, H = 512, 256


def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def value_noise(shape, gy, gx, seed):
    rng = np.random.default_rng(seed)
    g = rng.random((gy + 2, gx + 2)).astype(np.float32)
    y = np.linspace(0, gy, shape[0], endpoint=False)
    x = np.linspace(0, gx, shape[1], endpoint=False)
    yi = y.astype(int); xi = x.astype(int)
    yf = (y - yi)[:, None]; xf = (x - xi)[None, :]
    yf = yf * yf * (3 - 2 * yf); xf = xf * xf * (3 - 2 * xf)
    a = g[yi][:, xi]; b = g[yi][:, xi + 1]
    c = g[yi + 1][:, xi]; d = g[yi + 1][:, xi + 1]
    return (a * (1 - xf) + b * xf) * (1 - yf) + (c * (1 - xf) + d * xf) * yf


def fbm(shape, seed, base=4):
    total = np.zeros(shape, np.float32)
    amp = 0.5
    for i in range(4):
        gy = base * (2 ** i)
        total += value_noise(shape, gy, gy * 2, seed + i * 17) * amp
        amp *= 0.5
    return total


def make_cloud(seed, puffs, w=W, h=H):
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    u = xx / (w - 1); v = yy / (h - 1)
    # domain warp for wispy lumpy outlines
    wx = (fbm((h, w), seed + 3, 3) - 0.5) * 0.20
    wy = (fbm((h, w), seed + 9, 3) - 0.5) * 0.16
    uu = u + wx; vv = v + wy
    dens = np.zeros((h, w), np.float32)
    for cx, cy, rx, ry, wt in puffs:
        d = ((uu - cx) / rx) ** 2 + ((vv - cy) / ry) ** 2
        dens = np.maximum(dens, wt * np.exp(-d * 1.25))
    # erode the boundary with noise, keep center dense
    n1 = fbm((h, w), seed + 41, 5)
    n2 = fbm((h, w), seed + 55, 11)
    n3 = fbm((h, w), seed + 71, 21)
    field = dens + (n1 - 0.5) * 0.34 + (n2 - 0.5) * 0.14 + (n3 - 0.5) * 0.06
    alpha = smoothstep(0.36, 0.59, field)
    # no hard edges at tile borders
    edge = smoothstep(0.0, 0.10, u) * smoothstep(1.0, 0.90, u) * smoothstep(0.0, 0.14, v) * smoothstep(1.0, 0.88, v)
    alpha *= edge
    alpha = np.asarray(Image.fromarray(np.uint8(np.clip(alpha, 0, 1) * 255)).filter(ImageFilter.GaussianBlur(0.9)), np.float32) / 255.0
    # colour: sunlit warm white top, cool blue-grey underside, extra side shade near the base puffs
    shade = np.clip((vv - 0.34) / 0.52 + (n1 - 0.5) * 0.95 + (n2 - 0.5) * 0.55 + (0.5 - dens) * 0.55, 0, 1)
    lit = np.array([1.02, 1.00, 0.965], np.float32)
    under = np.array([0.58, 0.69, 0.86], np.float32)
    rgb = lit[None, None, :] * (1 - shade[:, :, None] * 0.78) + under[None, None, :] * (shade[:, :, None] * 0.78)
    rgb *= (0.93 + 0.09 * (n3 - 0.5))[:, :, None]
    # subtle bright crown
    crown = np.exp(-(((vv - 0.24) / 0.24) ** 2)) * 0.10
    rgb = np.clip(rgb + crown[:, :, None], 0, 1)
    rgba = np.concatenate([rgb, alpha[:, :, None]], axis=2)
    return Image.fromarray(np.uint8(np.clip(rgba, 0, 1) * 255), "RGBA")


# tile puffs: (cx, cy, rx, ry, weight) in normalized tile space
TILES = [
    [(0.17, 0.62, 0.16, 0.20, 0.92), (0.27, 0.52, 0.17, 0.22, 1.0), (0.37, 0.46, 0.19, 0.27, 1.08),
     (0.49, 0.40, 0.20, 0.30, 1.12), (0.61, 0.44, 0.19, 0.27, 1.05), (0.72, 0.50, 0.17, 0.24, 1.0),
     (0.82, 0.60, 0.13, 0.18, 0.86), (0.40, 0.62, 0.27, 0.20, 0.96), (0.59, 0.65, 0.27, 0.18, 0.95),
     (0.70, 0.64, 0.16, 0.16, 0.86)],
    [(0.23, 0.63, 0.15, 0.19, 0.88), (0.34, 0.54, 0.18, 0.23, 1.0), (0.45, 0.46, 0.19, 0.27, 1.08),
     (0.57, 0.40, 0.19, 0.29, 1.1), (0.68, 0.47, 0.17, 0.24, 1.0), (0.78, 0.57, 0.13, 0.19, 0.9),
     (0.44, 0.64, 0.30, 0.18, 0.95), (0.61, 0.65, 0.23, 0.15, 0.86)],
    [(0.16, 0.61, 0.14, 0.18, 0.86), (0.26, 0.53, 0.16, 0.22, 1.0), (0.36, 0.46, 0.18, 0.26, 1.05),
     (0.47, 0.42, 0.19, 0.28, 1.08), (0.58, 0.46, 0.18, 0.26, 1.04), (0.70, 0.51, 0.16, 0.23, 1.0),
     (0.81, 0.61, 0.13, 0.17, 0.84), (0.38, 0.63, 0.27, 0.18, 0.94), (0.56, 0.65, 0.27, 0.17, 0.93)],
    [(0.23, 0.60, 0.15, 0.20, 0.9), (0.33, 0.50, 0.17, 0.24, 1.02), (0.44, 0.43, 0.18, 0.27, 1.08),
     (0.55, 0.38, 0.18, 0.28, 1.08), (0.66, 0.44, 0.17, 0.24, 1.0), (0.77, 0.53, 0.14, 0.19, 0.9),
     (0.84, 0.62, 0.10, 0.15, 0.8), (0.44, 0.63, 0.28, 0.18, 0.93), (0.60, 0.64, 0.22, 0.16, 0.9)],
]

atlas = Image.new("RGBA", (W * 2, H * 2), (0, 0, 0, 0))
for i, puffs in enumerate(TILES):
    tile = make_cloud(100 + i * 37, puffs)
    atlas.alpha_composite(tile, ((i % 2) * W, (i // 2) * H))
atlas.save(OUT / "clouds.png")

# preview over the scene's sky gradient (not used at runtime)
bg = Image.new("RGB", (W * 2, H * 2), (105, 160, 220))
for y in range(H * 2):
    t = y / (H * 2)
    c = (int(105 + 50 * t), int(160 + 38 * t), int(220 + 20 * t))
    for x in range(0, W * 2, 32):
        bg.paste(c, (x, y, x + 32, y + 1))
bg.paste(atlas, (0, 0), atlas)
bg.save(OUT / "_clouds_preview.png")
print("wrote", OUT / "clouds.png", atlas.size)
