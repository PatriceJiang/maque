#!/usr/bin/env python3
"""Deterministic UI textures for NEON BREACH (Pillow + numpy).

Outputs to games/breach/assets/ui/:
  hud_vignette.png   1280x720 white RGBA alpha mask (dark/red edge overlays via tint)
  hud_scanlines.png  1280x720 subtle scanline alpha mask
  hud_crosshair.png  64x64 white reticle with dark outline
  hud_hitmarker.png  64x64 diagonal hit ticks with dark outline
  hud_glow.png       128x128 radial soft glow
  hud_logo.png       256x96 tiny Aegis mark (optional)
"""
from __future__ import annotations

import math
import pathlib

import numpy as np
from PIL import Image, ImageDraw

ROOT = pathlib.Path(__file__).resolve().parents[1]
OUT = ROOT / "assets" / "ui"
OUT.mkdir(parents=True, exist_ok=True)


def save_rgba(name: str, arr: np.ndarray) -> None:
    arr = np.clip(arr, 0, 255).astype(np.uint8)
    Image.fromarray(arr, "RGBA").save(OUT / name, optimize=True)
    print(f"wrote {name} {arr.shape[1]}x{arr.shape[0]}")


def vignette(w: int = 1280, h: int = 720) -> None:
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    nx = (xx - (w - 1) * 0.5) / (w * 0.5)
    ny = (yy - (h - 1) * 0.5) / (h * 0.5)
    # elliptical falloff: transparent in the middle, strong in the corners
    r = np.sqrt((nx * 0.92) ** 2 + (ny * 0.96) ** 2)
    edge = np.clip((r - 0.42) / 0.72, 0.0, 1.0)
    alpha = (edge * edge * (3 - 2 * edge)) ** 0.82
    # slightly stronger at the bottom edge
    alpha *= 1.0 + 0.18 * np.clip(ny, 0, 1)
    arr = np.zeros((h, w, 4), np.float32)
    arr[..., :3] = 255.0
    arr[..., 3] = np.clip(alpha, 0, 1) * 255.0
    save_rgba("hud_vignette.png", arr)


def scanlines(w: int = 1280, h: int = 720) -> None:
    arr = np.zeros((h, w, 4), np.float32)
    arr[..., :3] = 255.0
    ys = np.arange(h, dtype=np.float32)
    line = (0.5 + 0.5 * np.cos(ys * math.pi)) ** 6  # 1px bright every 2px
    arr[..., 3] = (line * 0.055 * 255.0)[:, None]
    # fade scanlines slightly towards the edges
    save_rgba("hud_scanlines.png", arr)


def rounded_line(draw: ImageDraw.ImageDraw, p0, p1, width: int, fill) -> None:
    draw.line([p0, p1], fill=fill, width=width)
    r = width / 2.0
    for px, py in (p0, p1):
        draw.ellipse([px - r, py - r, px + r, py + r], fill=fill)


def crosshair(size: int = 64, scale: int = 4) -> None:
    S = size * scale
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    c = S // 2
    arm_in = 11 * scale
    arm_out = 24 * scale
    gap = 5 * scale
    # dark underlay
    for w, col in ((8 * scale, (0, 0, 0, 175)),):
        for x0, y0, x1, y1 in (
            (c, c - arm_out, c, c - gap),
            (c, c + gap, c, c + arm_out),
            (c - arm_out, c, c - gap, c),
            (c + gap, c, c + arm_out, c),
        ):
            rounded_line(d, (x0, y0), (x1, y1), w, col)
    # white arms
    for x0, y0, x1, y1 in (
        (c, c - arm_out, c, c - arm_in),
        (c, c + arm_in, c, c + arm_out),
        (c - arm_out, c, c - arm_in, c),
        (c + arm_in, c, c + arm_out, c),
    ):
        rounded_line(d, (x0, y0), (x1, y1), 2 * scale, (255, 255, 255, 255))
    # center dot with dark halo
    rr = 3 * scale
    d.ellipse([c - rr * 1.7, c - rr * 1.7, c + rr * 1.7, c + rr * 1.7], fill=(0, 0, 0, 165))
    d.ellipse([c - rr, c - rr, c + rr, c + rr], fill=(255, 255, 255, 255))
    img = img.resize((size, size), Image.LANCZOS)
    arr = np.array(img)
    Image.fromarray(arr, "RGBA").save(OUT / "hud_crosshair.png", optimize=True)
    print("wrote hud_crosshair.png 64x64")


def hitmarker(size: int = 64, scale: int = 4) -> None:
    S = size * scale
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    c = S // 2
    r0, r1 = 12 * scale, 25 * scale
    ang = math.radians(45)
    for col, wid, dr in (((0, 0, 0, 180), 7 * scale, 0), ((255, 255, 255, 255), 2 * scale, 0)):
        for sx in (-1, 1):
            for sy in (-1, 1):
                x0 = c + sx * math.cos(ang) * r0
                y0 = c + sy * math.sin(ang) * r0
                x1 = c + sx * math.cos(ang) * r1
                y1 = c + sy * math.sin(ang) * r1
                rounded_line(d, (x0, y0), (x1, y1), wid, col)
    img = img.resize((size, size), Image.LANCZOS)
    Image.fromarray(np.array(img), "RGBA").save(OUT / "hud_hitmarker.png", optimize=True)
    print("wrote hud_hitmarker.png 64x64")


def glow(size: int = 128) -> None:
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    c = (size - 1) * 0.5
    r = np.sqrt((xx - c) ** 2 + (yy - c) ** 2) / c
    a = np.clip(1.0 - r, 0, 1) ** 2.6
    arr = np.zeros((size, size, 4), np.float32)
    arr[..., :3] = 255.0
    arr[..., 3] = a * 255.0
    save_rgba("hud_glow.png", arr)


def logo() -> None:
    W, H, S = 420, 96, 3
    img = Image.new("RGBA", (W * S, H * S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    cy = H * S // 2
    cyan = (53, 232, 255, 255)
    # angular Aegis chevron mark
    pts = [(30, 72), (92, 20), (154, 72), (128, 72), (92, 43), (56, 72)]
    d.polygon([(x * S, y * S) for x, y in pts], fill=cyan)
    pts2 = [(92, 53), (112, 72), (72, 72)]
    d.polygon([(x * S, y * S) for x, y in pts2], fill=(255, 179, 71, 255))
    for i, (x0, y0, x1, y1) in enumerate([(168, 30, 390, 30), (168, 48, 336, 48), (168, 66, 280, 66)]):
        d.rectangle([x0 * S, y0 * S, x1 * S, y1 * S], fill=(255, 255, 255, 255 if i == 0 else 150))
    img = img.resize((W, H), Image.LANCZOS)
    Image.fromarray(np.array(img), "RGBA").save(OUT / "hud_logo.png", optimize=True)
    print("wrote hud_logo.png 420x96")


if __name__ == "__main__":
    vignette()
    scanlines()
    crosshair()
    hitmarker()
    glow()
    logo()
