#!/usr/bin/env python3
"""Fallback generator for the 4x4-expanded logistics park seams & world minimap.

These are only written when missing; map-ui-artist may replace them with final art.
  seam_h.png        200x440  (horizontal road connector across a tile seam)
  seam_v.png        180x240  (vertical service-alley gate across a tile seam)
  minimap_world.png 480x320  (4x4 tiled minimap)
"""
from __future__ import annotations

import json
import math
import random
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
MAP = ROOT / "assets" / "map"
WORLD = json.loads((ROOT / "config" / "world.json").read_text(encoding="utf-8"))


def ensure(path: Path) -> bool:
    path.parent.mkdir(parents=True, exist_ok=True)
    return not path.exists()


def noise_layer(w: int, h: int, base, amp: int, seed: int) -> Image.Image:
    rnd = random.Random(seed)
    im = Image.new("RGB", (w, h), base)
    px = im.load()
    for y in range(h):
        for x in range(w):
            n = rnd.randint(-amp, amp)
            r = max(0, min(255, base[0] + n))
            g = max(0, min(255, base[1] + n))
            b = max(0, min(255, base[2] + n))
            px[x, y] = (r, g, b)
    return im


def feather_alpha(w: int, h: int, fx: int, fy: int) -> Image.Image:
    mask = Image.new("L", (w, h), 255)
    px = mask.load()
    for y in range(h):
        for x in range(w):
            a = 255
            if fx > 0:
                ex = min(x, w - 1 - x)
                if ex < fx:
                    a = min(a, int(255 * (ex + 1) / (fx + 1)))
            if fy > 0:
                ey = min(y, h - 1 - y)
                if ey < fy:
                    a = min(a, int(255 * (ey + 1) / (fy + 1)))
            px[x, y] = a
    return mask


def make_seam_h():
    p = MAP / "seam_h.png"
    if not ensure(p):
        return
    w, h = 200, 440
    rnd = random.Random(4201)
    base = noise_layer(w, h, (37, 60, 63), 6, 77).convert("RGBA")
    d = ImageDraw.Draw(base)
    # 与道路同色系的压暗接缝 / 轮胎痕迹
    for i in range(8):
        y = 40 + i * 46
        d.arc((rnd.randint(-90, 40), y - 24, rnd.randint(150, 300), y + 70), 200, 340, fill=(18, 31, 34, 150), width=rnd.randint(3, 7))
    for _ in range(5):
        x = rnd.randint(30, 170)
        y = rnd.randint(50, 390)
        d.ellipse((x - 34, y - 12, x + 34, y + 12), fill=(20, 36, 40, 140))
        d.arc((x - 22, y - 9, x + 22, y + 4), 190, 330, fill=(96, 140, 138, 90), width=2)
    # 道路边线（延续原地图）
    for y in (18, h - 19):
        for x in range(0, w, 46):
            d.rectangle((x + 4, y, x + 34, y + 3), fill=(210, 214, 198, 150))
    # 中央黄虚线
    for x in range(2, w, 100):
        d.rounded_rectangle((x, h // 2 - 7, x + 62, h // 2 + 7), 5, fill=(226, 174, 78, 235))
        d.rectangle((x + 8, h // 2 - 9, x + 48, h // 2 - 7), fill=(255, 208, 118, 180))
    # 角落闸柱 + 黄黑警示
    for cx, cy in ((14, 16), (w - 14, 16), (14, h - 16), (w - 14, h - 16)):
        d.rounded_rectangle((cx - 9, cy - 14, cx + 9, cy + 14), 4, fill=(42, 48, 44, 255), outline=(232, 180, 76, 255), width=2)
        for k in range(-10, 12, 6):
            d.line((cx - 7, cy + k, cx + 7, cy + k + 7), fill=(232, 180, 76, 235), width=2)
    # 路边小灯
    for cx, cy in ((w - 24, 44), (24, h - 44)):
        d.ellipse((cx - 7, cy - 7, cx + 7, cy + 7), fill=(255, 196, 104, 240))
        d.ellipse((cx - 16, cy - 16, cx + 16, cy + 16), fill=(255, 190, 96, 50))
    base.putalpha(feather_alpha(w, h, 14, 0))
    base.save(p)
    print("seam_h ->", p)


def make_seam_v():
    p = MAP / "seam_v.png"
    if not ensure(p):
        return
    w, h = 180, 240
    base = noise_layer(w, h, (32, 50, 52), 5, 91).convert("RGBA")
    d = ImageDraw.Draw(base)
    # 通道沥青带
    d.rectangle((20, 0, w - 20, h), fill=(42, 65, 66, 255))
    # 中央导向箭头
    for cy in (86, 150):
        d.polygon([(w // 2, cy - 20), (w // 2 + 15, cy - 2), (w // 2 + 5, cy - 2), (w // 2 + 5, cy + 16), (w // 2 - 5, cy + 16), (w // 2 - 5, cy - 2), (w // 2 - 15, cy - 2)], fill=(224, 192, 118, 200))
    # 两侧警示边
    for x in (14, w - 24):
        for y in range(6, h, 26):
            d.polygon([(x, y + 16), (x + 10, y + 16), (x + 10, y), (x, y)], fill=(232, 180, 76, 235))
            d.rectangle((x, y, x + 10, y + 16), fill=(28, 32, 30, 220))
    # 闸柱
    for cx, cy in ((14, 22), (w - 14, 22), (14, h - 22), (w - 14, h - 22)):
        d.rounded_rectangle((cx - 10, cy - 16, cx + 10, cy + 16), 4, fill=(44, 50, 46, 255), outline=(238, 186, 78, 255), width=2)
        d.rectangle((cx - 10, cy - 6, cx + 10, cy + 2), fill=(238, 186, 78, 235))
    # 小灯
    for cx, cy in ((24, 6), (w - 24, h - 6)):
        d.ellipse((cx - 6, cy - 6, cx + 6, cy + 6), fill=(255, 196, 104, 240))
    # 接缝阴影
    for y in (0, h - 22):
        d.rectangle((0, y, w, y + 22), fill=(10, 18, 19, 120))
    base.putalpha(feather_alpha(w, h, 8, 14))
    base.save(p)
    print("seam_v ->", p)


def make_world_minimap():
    p = MAP / "minimap_world.png"
    if not ensure(p):
        return
    src = Image.open(MAP / "minimap.png").convert("RGB")
    rx, ry = WORLD.get("repeatX", 4), WORLD.get("repeatY", 4)
    tw, th = src.size
    out = Image.new("RGB", (tw * rx, th * ry), (12, 20, 22))
    for ty in range(ry):
        for tx in range(rx):
            out.paste(src, (tx * tw, ty * th))
    d = ImageDraw.Draw(out, "RGBA")
    for tx in range(1, rx):
        x = tx * tw
        d.line((x, 0, x, out.size[1]), fill=(6, 12, 14, 150), width=2)
        # 道路闸口亮线
        road = WORLD["road"]
        gy0 = int(road["y0"] / WORLD["height"] * th)
        gy1 = int(road["y1"] / WORLD["height"] * th)
        d.line((x, gy0, x, gy1), fill=(240, 184, 82, 180), width=3)
    for ty in range(1, ry):
        y = ty * th
        d.line((0, y, out.size[0], y), fill=(6, 12, 14, 150), width=2)
        gate = WORLD["gates"]["alley"]
        gx0 = int(gate["x0"] / WORLD["width"] * tw)
        gx1 = int(gate["x1"] / WORLD["width"] * tw)
        for tx in range(rx):
            d.line((tx * tw + gx0, y, tx * tw + gx1, y), fill=(240, 184, 82, 180), width=3)
    out = out.filter(ImageFilter.SMOOTH)
    out.save(p)
    print("minimap_world ->", p)


if __name__ == "__main__":
    make_seam_h()
    make_seam_v()
    make_world_minimap()
