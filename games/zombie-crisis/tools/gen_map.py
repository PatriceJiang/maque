#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""《僵尸危机》场景贴图生成器（地图 + 可破坏墙 + 贴花 + 小地图 + 预览）。

用法（在 games/zombie-crisis 下）：
    python tools/gen_map.py

读取 config/world.json（唯一布局源），输出：
    assets/map/park_bg.png       2400x1600 RGB  夜间物流园俯视主场景（主菜单 / 2D 预览用）
    assets/map/ground_tile.png   2400x1600 RGB  3D 地面纯贴图（24m×16m，UV 1:1，四边可平铺）
    assets/map/minimap.png       240x160 RGB    HUD 单块小地图
    assets/map/minimap_world.png 480x320 RGB    4×4 整张世界小地图（9600×6400 → ×0.05）
    assets/map/seam_h.png        200x440 RGBA   横向道路接缝贴片（2D 平铺备用；3D 不需要）
    assets/map/seam_v.png        180x240 RGBA   纵向巷口接缝贴片（2D 平铺备用；3D 不需要）
    assets/map/wall_thin_h.png   360x96 RGBA    横向可破坏薄墙
    assets/map/wall_thin_v.png   96x440 RGBA    纵向可破坏薄墙
    assets/map/rubble_h.png      200x80 RGBA    横向墙炸毁碎石贴花
    assets/map/rubble_v.png      80x200 RGBA    纵向墙炸毁碎石贴花
    assets/map/lamp_glow.png     256x256 RGBA   暖色径向光晕
    assets/map/fog.png           512x256 RGBA   可平铺夜雾
    scripts/gen/world.js                        WORLD 常量（与 config/world.json 同步）
    shots/art_map.png                           审阅拼图

4×4 世界（9600×6400 = 4×4 个 2400×1600 货场）：ground_tile / park_bg 均为单块尺寸；
minimap_world 为 16 块各 120×80 的平铺（接缝补道路中线、闸柱点与巷口通道）。
3D 场景使用 ground_tile.png；park_bg.png 保留给主菜单背景与 2D 预览。

全部程序化绘制：固定种子、无外部图片、可重复生成。所有 RGBA 贴图为直通 alpha
（unpremultiplied），与引擎 2D 图元（SrcAlpha / OneMinusSrcAlpha）一致。
"""
from __future__ import annotations

import json
import math
import random
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parent.parent
REPO = ROOT.parent.parent
MAP_DIR = ROOT / "assets" / "map"
SHOTS = ROOT / "shots"
WORLD_JSON = ROOT / "config" / "world.json"
WORLD_JS = ROOT / "scripts" / "gen" / "world.js"
FONT_CJK = REPO / "scenes" / "fonts" / "AlibabaPuHuiTi-3-55-Regular.ttf"
FONT_FALLBACKS = [
    FONT_CJK,
    Path("C:/Windows/Fonts/msyhbd.ttc"),
    Path("C:/Windows/Fonts/msyh.ttc"),
    Path("C:/Windows/Fonts/simhei.ttf"),
]

WORLD = json.loads(WORLD_JSON.read_text(encoding="utf-8"))
W = int(WORLD["width"])
H = int(WORLD["height"])
SS = 2  # 细节层超采样倍数

# 4×4 世界扩展后的围栏 / 闸口元数据（来自 world.json；旧版缺省值保持兼容）
FENCE = WORLD.get("fence", {})
F_L = int(FENCE.get("leftX", 80))
F_R = int(FENCE.get("rightX", 2316))
F_T = int(FENCE.get("topY", 80))
F_B = int(FENCE.get("bottomY", 1514))
GATE_ROAD = WORLD.get("gates", {}).get("road", {"y0": 710, "y1": 1120})
GATE_ALLEY = WORLD.get("gates", {}).get("alley", {"x0": 1048, "x1": 1184})
GR_Y0, GR_Y1 = int(GATE_ROAD["y0"]), int(GATE_ROAD["y1"])
GA_X0, GA_X1 = int(GATE_ALLEY["x0"]), int(GATE_ALLEY["x1"])
ALLEY_CX = (GA_X0 + GA_X1) * 0.5
SEAMS = WORLD.get("seams", {"hW": 200, "hH": 440, "vW": 180, "vH": 240})


# ----------------------------------------------------------------------------
# 基础工具
# ----------------------------------------------------------------------------

def hexc(s: str):
    s = s.lstrip("#")
    return (int(s[0:2], 16), int(s[2:4], 16), int(s[4:6], 16))


def mix(a, b, t):
    t = max(0.0, min(1.0, float(t)))
    return tuple(int(round(a[i] * (1 - t) + b[i] * t)) for i in range(3))


def rgba(*args):
    """rgba((r,g,b), a) 或 rgba(r, g, b, a)。"""
    if len(args) == 2:
        c, a = args
        return (int(c[0]), int(c[1]), int(c[2]), int(max(0, min(255, a))))
    r, g, b, a = args
    return (int(r), int(g), int(b), int(max(0, min(255, a))))


def clamp(v, lo, hi):
    return lo if v < lo else hi if v > hi else v


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0 + 1e-9), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def lerp(a, b, t):
    return a + (b - a) * t


def load_font(size: float, bold: bool = False):
    px = max(4, int(round(size)))
    paths = FONT_FALLBACKS if not bold else [Path("C:/Windows/Fonts/msyhbd.ttc"), Path("C:/Windows/Fonts/arialbd.ttf")] + FONT_FALLBACKS
    for fp in paths:
        try:
            if fp.exists():
                return ImageFont.truetype(str(fp), px)
        except Exception:
            continue
    return ImageFont.load_default()


def fbm(w, h, seed, cells=(4, 3), octaves=5, gain=0.52, lac=2.0):
    """分形值噪声（0..1），双三次放缩，确定性。"""
    rng = np.random.default_rng(seed)
    out = np.zeros((h, w), np.float32)
    amp = 1.0
    norm = 0.0
    cx, cy = float(cells[0]), float(cells[1])
    for _ in range(octaves):
        gw = max(2, int(round(cx)))
        gh = max(2, int(round(cy)))
        g = rng.random((gh, gw), dtype=np.float32)
        gi = Image.fromarray((g * 255).astype(np.uint8), "L").resize((w, h), Image.BICUBIC)
        out += amp * (np.asarray(gi, dtype=np.float32) / 255.0)
        norm += amp
        amp *= gain
        cx *= lac
        cy *= lac
    return out / max(norm, 1e-6)


class Pen:
    """在 2x 超采样 RGBA 画布上以世界坐标作画，完成后 LANCZOS 缩回 1x。"""

    def __init__(self, w=W, h=H, ss=SS):
        self.ss = ss
        self.w = w
        self.h = h
        self.im = Image.new("RGBA", (w * ss, h * ss), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.im)

    def s(self, v):
        return int(round(v * self.ss))

    def rect(self, x, y, w, h, fill=None, outline=None, width=1):
        self.d.rectangle((self.s(x), self.s(y), self.s(x + w) - 1, self.s(y + h) - 1),
                         fill=fill, outline=outline, width=max(1, self.s(width)))

    def rrect(self, x, y, w, h, r=6, fill=None, outline=None, width=1):
        self.d.rounded_rectangle((self.s(x), self.s(y), self.s(x + w) - 1, self.s(y + h) - 1),
                                 radius=max(1, self.s(r)), fill=fill, outline=outline,
                                 width=max(1, self.s(width)))

    def poly(self, pts, fill=None, outline=None, width=1):
        pp = [(self.s(x), self.s(y)) for x, y in pts]
        self.d.polygon(pp, fill=fill, outline=outline, width=max(1, self.s(width)))

    def line(self, pts, fill, width=1, cap=False):
        pp = [(self.s(x), self.s(y)) for x, y in pts]
        self.d.line(pp, fill=fill, width=max(1, self.s(width)), joint="curve")
        if cap:
            r = width * 0.5
            for x, y in pts:
                self.circle(x, y, r, fill=fill)

    def circle(self, cx, cy, r, fill=None, outline=None, width=1):
        self.d.ellipse((self.s(cx - r), self.s(cy - r), self.s(cx + r) - 1, self.s(cy + r) - 1),
                       fill=fill, outline=outline, width=max(1, self.s(width)))

    def ellipse(self, cx, cy, rx, ry, fill=None, outline=None, width=1):
        self.d.ellipse((self.s(cx - rx), self.s(cy - ry), self.s(cx + rx) - 1, self.s(cy + ry) - 1),
                       fill=fill, outline=outline, width=max(1, self.s(width)))

    def arc(self, cx, cy, rx, ry, a0, a1, fill, width=1):
        self.d.arc((self.s(cx - rx), self.s(cy - ry), self.s(cx + rx) - 1, self.s(cy + ry) - 1),
                   start=a0, end=a1, fill=fill, width=max(1, self.s(width)))

    def text(self, x, y, txt, size, fill, anchor="mm", stroke=0, stroke_fill=None, bold=False):
        f = load_font(size * self.ss, bold=bold)
        sw = max(0, self.s(stroke)) if stroke else 0
        self.d.text((self.s(x), self.s(y)), txt, font=f, fill=fill, anchor=anchor,
                    stroke_width=sw, stroke_fill=stroke_fill)

    def text_spaced(self, x, y, txt, size, fill, spacing=0.0, anchor="mm", stroke=0, stroke_fill=None, bold=False):
        f = load_font(size * self.ss, bold=bold)
        sw = max(0, self.s(stroke)) if stroke else 0
        adv = [f.getlength(ch) for ch in txt]
        total = sum(adv) + spacing * self.ss * max(0, len(txt) - 1)
        if anchor == "mm":
            cur = self.s(x) - total * 0.5
        elif anchor == "rm":
            cur = self.s(x) - total
        else:
            cur = self.s(x)
        for ch, a in zip(txt, adv):
            self.d.text((cur, self.s(y)), ch, font=f, fill=fill, anchor="lm",
                        stroke_width=sw, stroke_fill=stroke_fill)
            cur += a + spacing * self.ss

    def finish(self):
        return self.im.resize((self.w, self.h), Image.Resampling.LANCZOS)


def new_layer():
    return Image.new("RGBA", (W, H), (0, 0, 0, 0))


def soft_blob(layer, pts, color, alpha, blur=0.0, width=None):
    """在 1x RGBA 层上用直通 alpha 叠加一个（可模糊的）多边形/折线。"""
    tmp = Image.new("RGBA", layer.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(tmp)
    a = int(max(0, min(255, round(alpha * 255))))
    if width is None:
        d.polygon([(int(round(x)), int(round(y))) for x, y in pts], fill=rgba(color, a))
    else:
        d.line([(int(round(x)), int(round(y))) for x, y in pts], fill=rgba(color, a),
               width=max(1, int(round(width))), joint="curve")
        r = width * 0.5
        if r >= 1.2:
            for x, y in (pts[0], pts[-1]):
                d.ellipse((x - r, y - r, x + r, y + r), fill=rgba(color, a))
    if blur > 0:
        tmp = tmp.filter(ImageFilter.GaussianBlur(blur))
    layer.alpha_composite(tmp)


def blob_points(cx, cy, rx, ry, seed, n=26, wobble=0.22):
    rng = random.Random(seed)
    pts = []
    ph1, ph2 = rng.uniform(0, 6.28), rng.uniform(0, 6.28)
    for i in range(n):
        a = 2 * math.pi * i / n
        w = 1.0 + wobble * 0.55 * math.sin(3 * a + ph1) + wobble * 0.35 * math.sin(5 * a + ph2) + rng.uniform(-0.06, 0.06)
        pts.append((cx + math.cos(a) * rx * w, cy + math.sin(a) * ry * w))
    return pts


# ----------------------------------------------------------------------------
# 噪声场
# ----------------------------------------------------------------------------

def build_noise():
    return {
        "a": fbm(W, H, 101, (5, 4), 5, 0.55),
        "b": fbm(W, H, 102, (24, 16), 4, 0.55),
        "c": fbm(W, H, 103, (110, 74), 3, 0.6),
        "d": fbm(W, H, 104, (64, 5), 3, 0.55),      # 沿 x 拉长的条带（轮胎磨痕 / 沥青）
        "e": fbm(W, H, 105, (20, 14), 3, 0.55),
        "f": fbm(W, H, 106, (300, 200), 2, 0.6),    # 细颗粒
    }


def grain(w, h, seed, amp=1.0):
    rng = np.random.default_rng(seed)
    return (rng.random((h, w), dtype=np.float32) - 0.5) * 2.0 * amp


# ----------------------------------------------------------------------------
# 底图：地形 / 混凝土场坪 / 沥青路 / 路缘石 / 仓库地面
# ----------------------------------------------------------------------------

def paint_field(arr, x0, y0, x1, y1, col, noise, amt=1.0, alpha=1.0):
    x0, y0 = max(0, int(x0)), max(0, int(y0))
    x1, y1 = min(W, int(x1)), min(H, int(y1))
    if x1 <= x0 or y1 <= y0:
        return
    sl = (slice(y0, y1), slice(x0, x1))
    n = noise[sl]
    target = np.array(col, dtype=np.float32) / 255.0
    mod = target[None, None, :] * (1.0 + n[..., None] * amt)
    arr[sl] = arr[sl] * (1.0 - alpha) + mod * alpha


def periodic_field(w, h, seed, n=10, maxf=5):
    """二维周期平滑场（整数波数正弦叠加）→ 四边可无缝平铺，用于 3D 地面外圈草地/碎石带。"""
    rng = random.Random(seed)
    u = np.linspace(0.0, 2.0 * math.pi, w, endpoint=False, dtype=np.float32)[None, :]
    v = np.linspace(0.0, 2.0 * math.pi, h, endpoint=False, dtype=np.float32)[:, None]
    out = np.zeros((h, w), np.float32)
    norm = 0.0
    for i in range(n):
        fx = rng.randint(1, maxf)
        fy = rng.randint(1, maxf)
        ph = rng.uniform(0.0, 2.0 * math.pi)
        amp = 1.0 / (1.0 + 0.35 * (fx + fy))
        out += amp * np.sin(fx * u + fy * v + ph)
        norm += amp
    out /= max(norm, 1e-6)
    return np.clip(out * 0.5 + 0.5, 0.0, 1.0)


def make_base(noise, ground_only=False):
    nA, nB, nC, nD, nE, nF = (noise[k] for k in "abcdef")

    # --- 夜间荒草 / 泥地 -----------------------------------------------------
    t = np.clip(0.52 * nA + 0.32 * nB + 0.16 * nC, 0.0, 1.0)
    lo = np.array([15, 28, 28], np.float32) / 255.0
    hi = np.array([39, 55, 43], np.float32) / 255.0
    arr = lo[None, None, :] + (hi - lo)[None, None, :] * t[..., None]
    # 干土斑块
    patch = smoothstep(0.56, 0.78, nA * 0.6 + nC * 0.4)
    earth = np.array([54, 57, 42], np.float32) / 255.0
    arr = arr * (1 - patch[..., None] * 0.38) + earth[None, None, :] * patch[..., None] * 0.38
    arr *= (0.9 + 0.2 * nB + 0.1 * nF)[..., None]

    # --- 北侧场坪 / 南侧堆场（混凝土） ---------------------------------------
    for (x0, y0, x1, y1, col) in (
        (96, 108, 2330, 650, (45, 62, 63)),
        (96, 1170, 2330, 1508, (43, 60, 60)),
        (1462, 112, 2330, 650, (47, 64, 64)),
    ):
        sl = (slice(y0, y1), slice(x0, x1))
        n = (nB[sl] - 0.5) * 1.1 + (nC[sl] - 0.5) * 0.9
        target = np.array(col, np.float32) / 255.0
        arr[sl] = target[None, None, :] * (1.0 + n[..., None] * 0.16)
    # 混凝土的大块污渍 / 潮湿区
    damp = smoothstep(0.54, 0.80, 0.6 * nA + 0.4 * nE)
    for (x0, y0, x1, y1) in ((96, 108, 2330, 650), (96, 1170, 2330, 1508)):
        sl = (slice(y0, y1), slice(x0, x1))
        arr[sl] *= (1.0 - 0.22 * damp[sl][..., None])
    # 场坪与泥地交界处的脏边
    for (x0, y0, x1, y1) in ((96, 108, 2330, 650), (96, 1170, 2330, 1508)):
        for (a0, b0, a1, b1) in ((x0 - 5, y0 - 5, x1 + 5, y0 + 4), (x0 - 5, y1 - 4, x1 + 5, y1 + 5),
                                 (x0 - 5, y0, x0 + 4, y1), (x1 - 4, y0, x1 + 5, y1)):
            paint_field(arr, a0, b0, a1, b1, (32, 44, 43), nE * 0.4, 0.3, 0.75)

    # --- 沥青路 ---------------------------------------------------------------
    ry0, ry1 = WORLD["road"]["y0"], WORLD["road"]["y1"]
    sl = (slice(ry0, ry1), slice(0, W))
    tb = np.clip(0.55 + 0.9 * (nB[sl] - 0.5) + 0.6 * (nC[sl] - 0.5), 0, 1)
    as_lo = np.array([29, 47, 50], np.float32) / 255.0
    as_hi = np.array([46, 69, 71], np.float32) / 255.0
    road = as_lo[None, None, :] + (as_hi - as_lo)[None, None, :] * tb[..., None]
    # 沿路方向的轮胎磨亮 / 油迹带
    streak = (nD[sl] - 0.5) * 2.0
    road *= (1.0 + 0.075 * streak[..., None])
    yy = np.arange(ry0, ry1, dtype=np.float32)[:, None]
    wheel = np.zeros_like(yy)
    for wy, amp, sig in ((736, 0.055, 13), (772, 0.045, 12), (838, 0.05, 12), (868, 0.04, 11),
                         (930, 0.05, 12), (962, 0.04, 11), (1038, 0.055, 13), (1072, 0.045, 12)):
        wheel += amp * np.exp(-((yy - wy) ** 2) / (2 * sig * sig))
    road *= (1.0 + wheel[..., None] * (0.6 + 1.0 * nC[sl][..., None]))
    # 冷色环境反光：路中略偏青
    road[..., 1] += 0.012
    road[..., 2] += 0.014
    arr[sl] = road

    # 沥青骨料细粒
    sp = (grain(W, W, 31, 1.0)[: ry1 - ry0, :])
    arr[ry0:ry1] *= (1.0 + sp[..., None] * 0.055)
    # 粗骨料亮点
    rng = np.random.default_rng(32)
    spark = rng.random((ry1 - ry0, W), dtype=np.float32)
    mask = spark > 0.994
    arr[ry0:ry1][mask] += np.array([0.055, 0.065, 0.065], np.float32)
    mask = spark < 0.006
    arr[ry0:ry1][mask] -= np.array([0.045, 0.045, 0.045], np.float32)

    # --- 路缘石（上 / 下各 40px）--------------------------------------------
    cT0, cT1 = WORLD["road"]["curbTop"], ry0        # 650..690
    cB0, cB1 = ry1, WORLD["road"]["curbBottom"]    # 1130..1170
    # 上侧：上表面 650..679，朝路立面 679..690
    paint_field(arr, 0, cT0, W, cT0 + 29, (63, 82, 80), nB * 0.55 + nC * 0.35, 0.30)
    paint_field(arr, 0, cT0 + 29, W, cT1, (42, 58, 58), nB * 0.35 + nE * 0.2, 0.18)
    arr[cT0:cT0 + 2] *= 1.22
    arr[cT0 + 2:cT0 + 4] *= 1.12
    arr[cT0 + 27:cT0 + 29] *= 1.12
    arr[cT0 + 29:cT0 + 32] *= 0.72
    arr[cT1 - 2:cT1] *= 0.82
    # 下侧：朝路立面 1130..1141，上表面 1141..1170
    paint_field(arr, 0, cB0, W, cB0 + 11, (40, 56, 56), nB * 0.35 + nE * 0.2, 0.18)
    paint_field(arr, 0, cB0 + 11, W, cB1, (60, 79, 77), nB * 0.55 + nC * 0.35, 0.30)
    arr[cB0:cB0 + 3] *= 0.74
    arr[cB0 + 3:cB0 + 5] *= 1.10
    arr[cB0 + 11:cB0 + 13] *= 1.18
    arr[cB1 - 2:cB1] *= 0.86

    # --- 仓库室内地面（暖灰混凝土）-------------------------------------------
    wh = WORLD["warehouse"]
    ix0, iy0, ix1, iy1 = (wh["interior"][k] for k in ("x0", "y0", "x1", "y1"))
    sl = (slice(iy0, iy1), slice(ix0, ix1))
    n = (nB[sl] - 0.5) * 1.2 + (nC[sl] - 0.5) * 0.7 + (nE[sl] - 0.5) * 0.5
    arr[sl] = np.array([70, 65, 53], np.float32) / 255.0 * (1.0 + n[..., None] * 0.14)
    # 补给间：略冷、略亮
    lr = wh["lootRoom"]
    sl = (slice(lr["y0"], lr["y1"]), slice(lr["x0"], lr["x1"]))
    n2 = (nB[sl] - 0.5) * 1.2 + (nC[sl] - 0.5) * 0.7
    arr[sl] = np.array([73, 71, 60], np.float32) / 255.0 * (1.0 + n2[..., None] * 0.12)
    # 可破坏墙基槽（被薄墙贴图覆盖；炸开后仍是地面）
    for b in WORLD["breakables"]:
        paint_field(arr, b["x"], b["y"], b["x"] + b["w"], b["y"] + b["h"], (65, 61, 51), nE * 0.9, 0.5, 0.92)
    # 门洞地面（金属门槛/水泥）
    door = wh["door"]
    paint_field(arr, door["x0"], door["y0"], door["x1"], door["y1"], (58, 59, 52), nE * 0.6, 0.4, 0.95)

    if ground_only:
        return _finish_ground_base(arr, noise)

    # --- 围栏外侧压暗（大门通道保留通光）------------------------------------
    fx0, fx1, fy0, fy1 = float(F_L), float(F_R), float(F_T), float(F_B)
    xs = np.arange(W, dtype=np.float32)[None, :]
    ys = np.arange(H, dtype=np.float32)[:, None]
    inside = (smoothstep(fx0 - 12, fx0 + 12, xs) * (1 - smoothstep(fx1 - 12, fx1 + 12, xs)) *
              smoothstep(fy0 - 12, fy0 + 12, ys) * (1 - smoothstep(fy1 - 12, fy1 + 12, ys)))
    gate = np.zeros((H, W), np.float32)
    for (gx0, gy0, gx1, gy1) in ((F_L - 40, GR_Y0, F_L + 20, GR_Y1), (F_R - 20, GR_Y0, F_R + 40, GR_Y1),
                                 (GA_X0 - 12, 0, GA_X1 + 12, F_T + 16), (GA_X0 - 12, F_B - 16, GA_X1 + 12, H)):
        gate = np.maximum(gate, smoothstep(gx0, gx0 + 18, xs) * (1 - smoothstep(gx1 - 18, gx1, xs)) *
                          smoothstep(gy0, gy0 + 18, ys) * (1 - smoothstep(gy1 - 18, gy1, ys)))
    out_dark = 0.56 + (1.0 - 0.56) * 0.78 * gate       # 围栏外压暗；大门通道保留更多光
    dark = 1.0 - (1.0 - inside) * (1.0 - out_dark)
    arr *= dark[..., None]

    # --- 细颗粒 ----------------------------------------------------------------
    arr *= (1.0 + grain(W, H, 33, 1.0)[..., None] * 0.035)
    return np.clip(arr, 0.0, 1.0)


def _finish_ground_base(arr, noise):
    """ground_tile：纯地面底图（3D 地面 mesh 用）。
    - 仓库地面扩展到墙脚脚印下方（3D 墙体会压在上面）；
    - 外圈草地/碎石带用周期场（四边可平铺）；道路/路缘带贯通左右边缘；
    - 巷口 x=1048..1184 沥青通道延伸至上下边缘；
    - 整体略提亮、更干净。"""
    nB, nC, nE, nF = noise["b"], noise["c"], noise["e"], noise["f"]
    xs = np.arange(W, dtype=np.float32)[None, :]
    ys = np.arange(H, dtype=np.float32)[:, None]

    def fillr(x0, y0, x1, y1, col, amt=0.10):
        sl = (slice(y0, y1), slice(x0, x1))
        nn = (nB[sl] - 0.5) * 1.1 + (nC[sl] - 0.5) * 0.55 + (nE[sl] - 0.5) * 0.5
        arr[sl] = np.array(col, np.float32) / 255.0 * (1.0 + nn[..., None] * amt)

    # 仓库地面：覆盖墙脚脚印（主仓 / 隔墙 / 补给间）
    fillr(1500, 160, 1960, 650, (74, 70, 58))
    fillr(1960, 160, 1996, 650, (74, 70, 58))
    fillr(1996, 160, 2320, 650, (81, 77, 64))
    fillr(1640, 610, 1800, 650, (62, 63, 56), 0.08)      # 门洞金属门槛底

    # 外圈草地 / 碎石带（周期纹理 → 四边无缝）
    per = periodic_field(W, H, 8801, n=12, maxf=5)
    per2 = periodic_field(W, H, 8802, n=14, maxf=11)
    lo = np.array([25, 41, 35], np.float32) / 255.0
    hi = np.array([50, 61, 43], np.float32) / 255.0
    grass = lo[None, None, :] + (hi - lo)[None, None, :] * np.clip(per * 1.25 - 0.12, 0.0, 1.0)[..., None]
    grav = smoothstep(0.56, 0.82, per2)[..., None]
    grass = grass * (1.0 - grav * 0.58) + (np.array([78, 74, 60], np.float32) / 255.0)[None, None, :] * grav * 0.58
    grass *= (1.0 + (nF[..., None] - 0.5) * 0.30 + grain(W, H, 8803, 1.0)[..., None] * 0.055)
    top = 1.0 - smoothstep(92.0, 116.0, ys)
    bot = smoothstep(1490.0, 1514.0, ys)
    left = 1.0 - smoothstep(80.0, 102.0, xs)
    right = smoothstep(2298.0, 2320.0, xs)
    band = np.maximum(np.maximum(top, bot), np.maximum(left, right))
    road_band = smoothstep(640.0, 650.0, ys) * (1.0 - smoothstep(1170.0, 1180.0, ys))
    alley = smoothstep(GA_X0 - 6, GA_X0 + 2, xs) * (1.0 - smoothstep(GA_X1 - 2, GA_X1 + 6, xs))
    wh_mask = (smoothstep(1484.0, 1500.0, xs) * (1.0 - smoothstep(2320.0, 2336.0, xs)) *
               smoothstep(148.0, 160.0, ys) * (1.0 - smoothstep(650.0, 662.0, ys)))
    band = band * (1.0 - road_band) * (1.0 - alley) * (1.0 - wh_mask)
    arr[:] = arr * (1.0 - band[..., None]) + grass * band[..., None]

    # 巷口沥青通道延伸至上下边缘（x = GA_X0..GA_X1）
    for (y0, y1, fade_low, fade_high) in ((0, 116, 0.0, 1.0), (1498, H, 1.0, 0.0)):
        sl = (slice(y0, y1), slice(GA_X0, GA_X1))
        n = (nB[sl] - 0.5) * 1.0 + (nC[sl] - 0.5) * 0.6 + (nE[sl] - 0.5) * 0.5
        asp = np.array([38, 58, 61], np.float32) / 255.0 * (1.0 + n[..., None] * 0.14)
        yy = np.arange(y0, y1, dtype=np.float32)[:, None]
        xx = np.arange(GA_X0, GA_X1, dtype=np.float32)[None, :]
        m = np.ones_like(asp[..., 0])
        if fade_high:
            m *= 1.0 - smoothstep(106.0, 116.0, yy)
        if fade_low:
            m *= smoothstep(1496.0, 1508.0, yy)
        m *= smoothstep(GA_X0 - 0.5, GA_X0 + 4.0, xx) * (1.0 - smoothstep(GA_X1 - 4.0, GA_X1 + 0.5, xx))
        arr[sl] = arr[sl] * (1.0 - m[..., None]) + asp * m[..., None]

    # 整体略提亮（3D 光照后仍清晰）
    arr = np.clip(arr * 1.075 + 0.008, 0.0, 1.0)
    return arr


# ----------------------------------------------------------------------------
# 地面标线 / 喷漆（单独的“油漆层”，之后按噪声做磨损侵蚀）
# ----------------------------------------------------------------------------

ROAD_WHITE = (216, 218, 204)
ROAD_YELLOW = (234, 180, 78)
FLOOR_YELLOW = (240, 198, 112)
FLOOR_TEAL = (146, 206, 196)


def arrow_poly(tip, direction, length=68, head=24, shaft=9, spread=24):
    dx, dy = {"up": (0, -1), "down": (0, 1), "left": (-1, 0), "right": (1, 0)}[direction]
    px, py = -dy, dx
    tx, ty = tip
    bx, by = tx - dx * head, ty - dy * head
    ex, ey = tx - dx * length, ty - dy * length
    sw, hw = shaft * 0.5, spread * 0.5
    return [(tx, ty), (bx + px * hw, by + py * hw), (bx + px * sw, by + py * sw),
            (ex + px * sw, ey + py * sw), (ex - px * sw, ey - py * sw),
            (bx - px * sw, by - py * sw), (bx - px * hw, by - py * hw)]


def arrow(p, cx, cy, direction, length=68, head=24, shaft=9, spread=24, fill=(216, 218, 204, 200)):
    dx, dy = {"up": (0, -1), "down": (0, 1), "left": (-1, 0), "right": (1, 0)}[direction]
    tip = (cx + dx * length * 0.5, cy + dy * length * 0.5)
    p.poly(arrow_poly(tip, direction, length, head, shaft, spread), fill=fill)


def diag_hatch(p, x, y, w, h, color, gap=20.0, t=5.0, lean=0.75):
    """在矩形内画 “/” 向斜线（用于警示带 / 装卸区 / 门槛）。"""
    span = h * lean
    bx = x
    while bx <= x + w + span:
        s0 = max(0.0, (bx - x - w) / max(span, 1e-6))
        s1 = min(1.0, (bx - x) / max(span, 1e-6))
        if s1 > s0 + 0.02:
            p.line([(bx - span * s0, y + h - h * s0), (bx - span * s1, y + h - h * s1)], color, t)
        bx += gap


def bracket(p, x, y, w, h, color, arm=18.0, t=3.0):
    for (cx, cy, sx, sy) in ((x, y, 1, 1), (x + w, y, -1, 1), (x, y + h, 1, -1), (x + w, y + h, -1, -1)):
        p.line([(cx + sx * arm, cy), (cx, cy), (cx, cy + sy * arm)], color, t)


def draw_paint(p):
    road = WORLD["road"]
    cy = road["centerY"]

    # --- 车道边线 / 中线 / 车道分界（按 2400 宽平铺无缝设计）-------------------
    # 边线贯通整块；中线 15 段（74..2400，周期 160），车道虚线末段止于 2400，
    # 这样相邻货场左右平铺时道路标线天然连续，seam_h 覆盖层再沿用同一相位。
    p.rect(0, 702, W, 5, fill=rgba(ROAD_WHITE, 150))
    p.rect(0, 1115, W, 5, fill=rgba(ROAD_WHITE, 150))
    x = 74
    while x + 86 <= W:
        p.rrect(x, cy - 6, 86, 12, 5.5, fill=rgba(ROAD_YELLOW, 232))
        x += 160
    for ly in (788, 1002):
        x = 76
        while x + 44 <= W:
            p.rrect(x, ly - 2.5, 44, 5, 2.5, fill=rgba(ROAD_WHITE, 120))
            x += 114

    # --- 车道箭头（上半幅向西，下半幅向东）------------------------------------
    for (ax, ay) in ((430, 736), (980, 736), (1560, 736), (2120, 736),
                     (600, 838), (1100, 838), (1700, 838), (2140, 838)):
        arrow(p, ax, ay, "left", 68, 24, 9, 26, rgba(ROAD_WHITE, 178))
    for (ax, ay) in ((430, 942), (980, 942), (1600, 942), (2140, 942),
                     (640, 1064), (1150, 1064), (1800, 1064), (2200, 1064)):
        arrow(p, ax, ay, "right", 68, 24, 9, 26, rgba(ROAD_WHITE, 178))

    # --- 斑马线 + 停止线 -------------------------------------------------------
    for i in range(6):
        bx = 1238 + i * 19
        p.rrect(bx, 706, 14, 408, 3, fill=rgba(ROAD_WHITE, 190))
    p.rrect(1220, 894, 6, 226, 2, fill=rgba(ROAD_WHITE, 170))    # 下半幅（向东）停止线
    p.rrect(1356, 700, 6, 186, 2, fill=rgba(ROAD_WHITE, 170))    # 上半幅（向西）停止线
    # “慢” 路面标记
    p.text(1454, 770, "慢", 56, rgba(ROAD_WHITE, 172), bold=True)

    # --- 北侧场坪：货车/托盘/叉车泊位 + 03 装卸区指示 ---------------------------
    bay = rgba(214, 192, 134, 120)
    lab = rgba(216, 200, 156, 138)
    bracket(p, 824, 166, 224, 344, bay, 20, 3)
    p.text(828, 152, "N-01", 15, lab, anchor="lm")
    bracket(p, 1066, 176, 188, 160, bay, 18, 3)
    p.text(1070, 162, "N-02", 15, lab, anchor="lm")
    bracket(p, 1112, 436, 132, 154, bay, 18, 3)
    p.text(1116, 422, "N-03", 15, lab, anchor="lm")
    # 调度中心门前导向
    p.text(258, 492, "调度中心", 22, rgba(FLOOR_YELLOW, 150))
    p.text(258, 518, "DISPATCH", 10, rgba(FLOOR_YELLOW, 110), anchor="lm")
    arrow(p, 452, 500, "up", 44, 16, 7, 20, rgba(FLOOR_YELLOW, 130))
    # 03 装卸区（通往仓门）
    p.text(1292, 612, "03 装卸区", 25, rgba(FLOOR_YELLOW, 158), anchor="lm", bold=True)
    p.text(1428, 612, "→", 29, rgba(FLOOR_YELLOW, 170))
    # 仓门前人行道斜纹警示
    diag_hatch(p, 1614, 654, 212, 32, rgba(FLOOR_YELLOW, 90), 24, 6, 0.7)
    p.rrect(1614, 652, 212, 3, 1, fill=rgba(FLOOR_YELLOW, 110))
    p.rrect(1614, 686, 212, 3, 1, fill=rgba(FLOOR_YELLOW, 110))

    # --- 南侧堆场：集装箱 / 拖车 / 垃圾箱 / 托盘位 -------------------------------
    for (bx, by, bw, bh, code) in (
        (108, 1198, 324, 144, "A-01"), (448, 1198, 314, 144, "A-02"),
        (158, 1358, 284, 134, "A-03"), (508, 1368, 154, 108, "A-04"),
        (966, 1318, 358, 138, "T-01"), (1648, 1228, 304, 122, "W-01"),
        (1688, 1378, 204, 124, "B-01"), (2108, 1318, 124, 124, "B-02"),
    ):
        bracket(p, bx, by, bw, bh, bay, 20, 3)
        if by <= 1228 or code in ("T-01", "B-01", "B-02", "A-04"):
            p.text(bx + 4, by - 13, code, 14, lab, anchor="lm")
    # 堆场导向：大号磨损箭头与 “03 号仓” 指向
    arrow(p, 1512, 1262, "up", 72, 26, 10, 28, rgba(FLOOR_YELLOW, 105))
    p.text(1512, 1312, "03 仓", 22, rgba(FLOOR_YELLOW, 118))
    # 消防通道（堆场中部纵向通道，纯地面标线，不阻挡通行）
    p.rrect(796, 1224, 4, 238, 2, fill=rgba(FLOOR_YELLOW, 92))
    p.rrect(944, 1224, 4, 238, 2, fill=rgba(FLOOR_YELLOW, 92))
    p.text_spaced(870, 1272, "消防通道", 29, rgba(FLOOR_YELLOW, 124), 5.5)
    p.text_spaced(870, 1298, "FIRE LANE", 10, rgba(FLOOR_YELLOW, 100), 2.6)
    arrow(p, 870, 1380, "up", 62, 23, 9, 24, rgba(FLOOR_YELLOW, 115))
    # 西南大门进入堆场的导向箭头
    arrow(p, 786, 1458, "up", 54, 20, 8, 22, rgba(FLOOR_YELLOW, 95))

    # --- 仓库室内地面标线 -------------------------------------------------------
    # 主仓通道边线（从仓门向内）
    p.rrect(1662, 456, 5, 140, 2, fill=rgba(FLOOR_YELLOW, 170))
    p.rrect(1782, 456, 5, 140, 2, fill=rgba(FLOOR_YELLOW, 170))
    arrow(p, 1723, 540, "up", 54, 20, 8, 24, rgba(FLOOR_YELLOW, 180))
    # 货架前禁放线
    p.line([(1560, 274), (1560, 286), (1880, 286), (1880, 274)], rgba(FLOOR_YELLOW, 160), 4)
    p.text(1562, 300, "KEEP CLEAR", 10, rgba(FLOOR_YELLOW, 100), anchor="lm")
    # 门槛黄黑警示带
    p.rect(1640, 597, 160, 13, fill=(28, 30, 26, 235))
    diag_hatch(p, 1640, 597, 160, 13, (236, 182, 84, 235), 18, 6, 0.85)
    # 地面喷字 “03 / 主仓”
    p.text(1592, 474, "03", 74, rgba((238, 222, 182), 172), bold=True)
    p.text(1592, 524, "主仓", 21, rgba((238, 222, 182), 150))
    p.text_spaced(1592, 548, "MAIN FLOOR", 9, rgba((238, 222, 182), 105), 1.6)
    # 指向补给间
    p.text(1912, 452, "补给间", 19, rgba((246, 200, 116), 190))
    p.text(1912, 480, "→", 24, rgba((246, 200, 116), 190))
    p.text_spaced(1912, 502, "SUPPLY", 9, rgba((246, 200, 116), 130), 1.4)
    # 补给间地面区域框 + 水印 + 金色标识
    bracket(p, 2012, 290, 252, 302, rgba(FLOOR_TEAL, 130), 26, 3)
    for i in range(24):
        a0 = 2 * math.pi * i / 24
        a1 = a0 + 2 * math.pi / 48
        p.arc(2135, 420, 118, 118, math.degrees(a0), math.degrees(a1), rgba(FLOOR_TEAL, 105), 3)
    p.text_spaced(2138, 420, "SUPPLY", 62, rgba((214, 230, 216), 44), 10, bold=True)
    p.text(2106, 580, "补给间", 24, rgba((246, 204, 122), 200), bold=True)
    p.text_spaced(2200, 580, "SUPPLY", 12, rgba((246, 204, 122), 190), 2.2)
    # 室内地面箭头与禁停网格（小）
    arrow(p, 1858, 470, "right", 40, 15, 7, 18, rgba(FLOOR_TEAL, 150))


def apply_paint_wear(layer, holes_amt=0.86, wear_base=0.48):
    arr = np.asarray(layer, np.float32) / 255.0
    fine = fbm(W, H, 301, (420, 280), 2, 0.62)
    mid = fbm(W, H, 302, (72, 48), 3, 0.58)
    fine = np.asarray(Image.fromarray((fine * 255).astype(np.uint8), "L").filter(ImageFilter.GaussianBlur(0.7)), np.float32) / 255.0
    wear = wear_base + 1.35 * (0.52 * mid + 0.48 * fine)
    holes = 1.0 - smoothstep(0.30, 0.42, 0.55 * mid + 0.45 * fine)
    wear = np.clip(wear, 0.0, 1.0) * (1.0 - holes_amt * holes)
    arr[..., 3] *= wear
    return Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8), "RGBA")


# ----------------------------------------------------------------------------
# 地面细节：伸缩缝 / 裂缝 / 井盖 / 排水篦 / 围栏 / 荒草 / 碎屑 / 可破坏墙基槽
# ----------------------------------------------------------------------------

def draw_crack(p, x, y, ang, length, seed, col=(24, 37, 39), hi=None, width=1.8, branch=2, depth=0):
    rng = random.Random(seed)
    pts = [(x, y)]
    a = ang
    cur = (x, y)
    n = max(3, int(length / 12))
    for i in range(n):
        a += rng.uniform(-0.52, 0.52)
        step = length / n * rng.uniform(0.55, 1.45)
        cur = (cur[0] + math.cos(a) * step, cur[1] + math.sin(a) * step)
        pts.append(cur)
        if depth < branch and rng.random() < 0.24:
            draw_crack(p, cur[0], cur[1], a + rng.choice([-1, 1]) * rng.uniform(0.55, 1.15),
                       length * 0.46, seed * 7 + i + 3, col, hi, width * 0.68, branch, depth + 1)
    p.line(pts, col, width)
    if hi is not None:
        p.line([(px + 1.4, py + 1.3) for px, py in pts], hi, max(1.0, width * 0.55))


def draw_tuft(p, x, y, size, rng, base=(34, 52, 38)):
    n = rng.randint(6, 10)
    for i in range(n):
        a = -math.pi * 0.5 + rng.uniform(-0.95, 0.95)
        ln = size * rng.uniform(0.55, 1.25)
        bx = x + rng.uniform(-size * 0.32, size * 0.32)
        by = y + rng.uniform(-1.5, 2.0)
        tip = (bx + math.cos(a) * ln, by + math.sin(a) * ln)
        col = mix(base, (86, 104, 62), rng.uniform(0.0, 0.6))
        if rng.random() < 0.25:
            col = mix(col, (134, 122, 76), rng.uniform(0.2, 0.6))
        p.line([(bx, by), ((bx + tip[0]) * 0.5 + rng.uniform(-2, 2), (by + tip[1]) * 0.5), tip], col + (255,), rng.uniform(1.2, 2.2), cap=True)
        if rng.random() < 0.22:
            p.circle(tip[0], tip[1], rng.uniform(1.2, 2.2), fill=mix(col, (150, 136, 84), 0.5) + (255,))


def draw_patch_rect(p, x, y, w, h, col, r=10, seam=(22, 34, 36)):
    p.rrect(x - 2, y - 2, w + 4, h + 4, r + 2, fill=(31, 44, 45, 255))
    p.rrect(x, y, w, h, r, fill=col + (255,))
    p.rrect(x + 2, y + 2, w - 4, h - 4, max(1, r - 2), outline=mix(col, (90, 108, 104), 0.35) + (255,), width=1)


def draw_manhole(p, cx, cy, r=18.5, seed=0):
    rng = random.Random(seed)
    p.ellipse(cx + 2.5, cy + 3.5, r + 1, r + 0.5, fill=(16, 27, 29, 255))
    p.circle(cx, cy, r, fill=(52, 64, 62, 255))
    p.circle(cx, cy, r - 2.2, fill=(33, 47, 49, 255))
    p.circle(cx, cy, r - 5.0, fill=(27, 40, 42, 255), outline=(70, 84, 80, 255), width=1.2)
    # 内圈防滑纹
    for k in range(-2, 3):
        yy = cy + k * 4.2
        half = math.sqrt(max(0.0, (r - 8.0) ** 2 - (k * 4.2) ** 2))
        p.line([(cx - half, yy), (cx + half, yy)], (46, 60, 58, 255), 1.6)
    for k in range(-2, 3):
        xx = cx + k * 4.2
        half = math.sqrt(max(0.0, (r - 8.0) ** 2 - (k * 4.2) ** 2))
        p.line([(xx, cy - half), (xx, cy + half)], (22, 34, 36, 255), 1.4)
    # 螺栓 + 锈迹
    for k in range(8):
        a = 2 * math.pi * k / 8 + 0.3
        p.circle(cx + math.cos(a) * (r - 3.6), cy + math.sin(a) * (r - 3.6), 1.5, fill=(92, 104, 96, 255))
    p.arc(cx, cy, r - 1.2, r - 1.2, 196, 268, (126, 140, 128, 255), 2.2)
    p.arc(cx, cy, r - 1.2, r - 1.2, 20, 82, (28, 40, 40, 255), 2.2)
    if rng.random() < 0.9:
        p.ellipse(cx - r * 0.25, cy + r * 0.2, r * 0.36, r * 0.22, fill=(62, 48, 36, 255))


def draw_drain(p, x, y, w=48, h=13):
    p.rrect(x - 2, y - 2, w + 4, h + 4, 2.5, fill=(58, 72, 70, 255))
    p.rrect(x, y, w, h, 1.5, fill=(11, 19, 21, 255))
    for i in range(7):
        bx = x + 4 + i * (w - 8) / 6.0
        p.line([(bx, y + 1.5), (bx, y + h - 1.5)], (54, 68, 66, 255), 2.4)
    p.line([(x + 2, y + 0.6), (x + w - 2, y + 0.6)], (98, 112, 104, 255), 1.2)


def fence_h(p, xa, xb, y, rng):
    xa, xb = int(round(xa)), int(round(xb))
    if xb - xa < 8:
        return
    # 基座 + 网面
    p.rect(xa, y - 2.2, xb - xa, 4.4, fill=(25, 38, 38, 255))
    # 斜向铁丝网纹
    for x in range(xa, xb, 8):
        p.line([(x, y + 4.5), (x + 9, y - 4.5)], (60, 82, 80, 255), 1.0)
    for x in range(xa, xb, 8):
        p.line([(x + 9, y + 4.5), (x, y - 4.5)], (48, 68, 66, 255), 0.9)
    # 上下横杆
    p.line([(xa, y - 4.6), (xb, y - 4.6)], (126, 146, 134, 255), 2.0)
    p.line([(xa, y + 4.6), (xb, y + 4.6)], (60, 82, 80, 255), 2.0)
    p.line([(xa, y - 5.6), (xb, y - 5.6)], (38, 54, 54, 255), 1.0)
    # 立柱
    x = xa + 6
    i = 0
    while x < xb - 2:
        p.rect(x - 3.5, y - 6.5, 7, 13, fill=(88, 106, 100, 255), outline=(22, 34, 35, 255), width=1.2)
        p.rect(x - 2.0, y - 6.0, 3.0, 3.2, fill=(150, 164, 150, 255))
        p.rect(x - 3.5, y + 4.8, 7, 2.2, fill=(34, 48, 48, 255))
        if i % 4 == 2:
            p.circle(x, y - 6.8, 2.2, fill=(240, 168, 72, 255))
        x += 108
        i += 1


def fence_v(p, ya, yb, x, rng):
    ya, yb = int(round(ya)), int(round(yb))
    if yb - ya < 8:
        return
    p.rect(x - 2.2, ya, 4.4, yb - ya, fill=(25, 38, 38, 255))
    for y in range(ya, yb, 8):
        p.line([(x - 4.5, y), (x + 4.5, y + 9)], (60, 82, 80, 255), 1.0)
        p.line([(x + 4.5, y), (x - 4.5, y + 9)], (48, 68, 66, 255), 0.9)
    p.line([(x - 4.6, ya), (x - 4.6, yb)], (126, 146, 134, 255), 2.0)
    p.line([(x + 4.6, ya), (x + 4.6, yb)], (60, 82, 80, 255), 2.0)
    p.line([(x - 5.6, ya), (x - 5.6, yb)], (38, 54, 54, 255), 1.0)
    y = ya + 6
    i = 0
    while y < yb - 2:
        p.rect(x - 6.5, y - 3.5, 13, 7, fill=(88, 106, 100, 255), outline=(22, 34, 35, 255), width=1.2)
        p.rect(x - 6.0, y - 2.0, 3.2, 3.0, fill=(150, 164, 150, 255))
        if i % 4 == 2:
            p.circle(x - 6.8, y, 2.2, fill=(240, 168, 72, 255))
        y += 108
        i += 1


def gate_post(p, x, y, w=12, h=14, beacon="amber"):
    p.rrect(x - w / 2 + 1.5, y - h / 2 + 2.5, w, h, 3, fill=(12, 20, 21, 255))
    p.rrect(x - w / 2, y - h / 2, w, h, 3, fill=(74, 86, 78, 255), outline=(18, 28, 29, 255), width=1.6)
    for k in range(-1, 2):
        p.line([(x - w / 2 + 1, y + k * 4.2 + 2), (x + w / 2 - 1, y + k * 4.2 - 2)], (238, 184, 78, 255), 2.4)
    p.circle(x, y, 2.8, fill=(255, 214, 130, 255) if beacon == "amber" else (160, 234, 226, 255))
    p.circle(x - 0.8, y - 0.8, 1.2, fill=(255, 250, 226, 255))


def gate_leaf(p, x, y, length, vertical=True, rng=None):
    """敞开的铁艺门扇（贴地，平行于围栏向外打开）。"""
    if vertical:
        p.rrect(x - 3, y, 6, length, 2, fill=(52, 68, 64, 255), outline=(20, 30, 30, 255), width=1.2)
        for k in range(6, int(length) - 4, 9):
            p.line([(x - 2.5, y + k), (x + 2.5, y + k + 6)], (110, 128, 118, 255), 1.2)
            p.line([(x + 2.5, y + k), (x - 2.5, y + k + 6)], (92, 112, 104, 255), 1.0)
        p.line([(x, y + 2), (x, y + length - 2)], (132, 150, 138, 255), 1.8)
    else:
        p.rrect(x, y - 3, length, 6, 2, fill=(52, 68, 64, 255), outline=(20, 30, 30, 255), width=1.2)
        for k in range(6, int(length) - 4, 9):
            p.line([(x + k, y - 2.5), (x + k + 6, y + 2.5)], (110, 128, 118, 255), 1.2)
            p.line([(x + k, y + 2.5), (x + k + 6, y - 2.5)], (92, 112, 104, 255), 1.0)
        p.line([(x + 2, y), (x + length - 2, y)], (132, 150, 138, 255), 1.8)


def draw_fence(p, rng):
    """围栏与闸口：与 world.json 的 fence / gates（4×4 世界连通）严格对齐。
    仅保留：左右道路闸口（y=GR_Y0..GR_Y1）与上下巷口闸口（x=GA_X0..GA_X1）。"""
    xL, xR, yT, yB = F_L, F_R, F_T, F_B
    # 上边（北）：巷口 x=GA_X0..GA_X1 留空
    for xa, xb in ((xL + 8, GA_X0 - 10), (GA_X1 + 10, xR - 6)):
        fence_h(p, xa, xb, yT, rng)
    # 下边（南）
    for xa, xb in ((xL + 8, GA_X0 - 10), (GA_X1 + 10, xR - 6)):
        fence_h(p, xa, xb, yB, rng)
    # 左边（西）/ 右边（东）：道路闸口 y=GR_Y0..GR_Y1 留空
    for ya, yb in ((yT + 6, GR_Y0 - 8), (GR_Y1 + 8, yB - 6)):
        fence_v(p, ya, yb, xL, rng)
        fence_v(p, ya, yb, xR, rng)

    # 巷口闸门（上下）：门柱 + 敞开的铁艺门扇 + 门外通道地坪
    for gx in (GA_X0 - 6, GA_X1 + 6):
        gate_post(p, gx, yT, 13, 15, "amber")
        gate_post(p, gx, yB, 13, 15, "amber")
        gate_leaf(p, gx, yT - 70, 62, vertical=True)
        gate_leaf(p, gx, yB + 8, 64, vertical=True)
    # 巷口外接通道（短混凝土段 + 端头黄黑警示条）
    for (x0, y0, w, h, hy) in ((GA_X0, 64, GA_X1 - GA_X0, 20, 68), (GA_X0, yB - 4, GA_X1 - GA_X0, 26, yB + 12)):
        p.rect(x0, y0, w, h, fill=(52, 66, 62, 255))
        p.line([(x0, y0 + 1.2), (x0 + w, y0 + 1.2)], (88, 104, 96, 255), 1.4)
        for ex in (x0 + 8, x0 + w - 26):
            p.rrect(ex, hy, 18, 7, 2, fill=(24, 26, 23, 255))
            p.rrect(ex + 1, hy + 1, 16, 5, 1.5, fill=(236, 182, 84, 255))
            p.line([(ex + 3, hy + 5), (ex + 9, hy + 2)], (28, 30, 26, 255), 2.0)
            p.line([(ex + 9, hy + 5), (ex + 15, hy + 2)], (28, 30, 26, 255), 2.0)

    # 道路两端闸口：门柱 + 抬起的道闸杆（双向）
    for gx, sgn in ((xL, 1), (xR, -1)):
        gate_post(p, gx, GR_Y0 - 4, 14, 16, "cyan")
        gate_post(p, gx, GR_Y1 + 4, 14, 16, "cyan")
        base_y = GR_Y1 + 4
        p.rrect(gx + (4 if sgn > 0 else -14), base_y - 8, 10, 16, 3, fill=(50, 62, 60, 255), outline=(16, 26, 27, 255), width=1.2)
        for k in range(10):
            y0 = base_y - 16 - k * 10
            col = (240, 184, 78, 255) if k % 2 == 0 else (232, 228, 212, 255)
            p.rrect(gx - 3 + sgn * 1, y0 - 8, 5.5, 10, 2, fill=col)
        p.circle(gx, base_y - 124, 2.6, fill=(255, 96, 76, 255))


def draw_seams(p, rng):
    """可破坏薄墙的底层：地面接缝 + 黄黑警示线 + 碎石 / 钢筋头（不要画成完整墙）。"""
    for b in WORLD["breakables"]:
        x, y, w, h = b["x"], b["y"], b["w"], b["h"]
        if b["orient"] == "h":
            # 基槽底色略深，强调“预制的可破坏墙段”
            p.rrect(x + 1, y + 1, w - 2, h - 2, 3, fill=(50, 50, 43, 255))
            p.rrect(x + 1, y + 1, w - 2, h - 2, 3, outline=(26, 30, 27, 255), width=2)
            # 中央虚线（黄） + 接缝
            xx = x + 24
            while xx < x + w - 26:
                p.line([(xx, y + h * 0.5), (min(xx + 14, x + w - 26), y + h * 0.5)], (236, 180, 78, 255), 3.4, cap=True)
                xx += 23
            # 两端黄黑警示块
            for ex in (x + 2, x + w - 22):
                p.rect(ex, y + 5, 20, h - 10, fill=(26, 28, 25, 255))
                diag_hatch(p, ex, y + 5, 20, h - 10, (238, 182, 82, 255), 9, 3.4, 0.9)
            # 与保留墙段的伸缩缝
            p.line([(x, y + 1), (x, y + h - 1)], (17, 23, 22, 255), 2.6)
            p.line([(x + w, y + 1), (x + w, y + h - 1)], (17, 23, 22, 255), 2.6)
            # 裸露钢筋头（从两端探出）
            for k, yy in enumerate((y + 10, y + 18, y + 26, y + 32)):
                p.line([(x + 1, yy), (x + 8 + (k % 2) * 4, yy + 2.2 * (1 if k % 2 else -1)), (x + 13 + k % 3 * 2, yy + (2 if k % 2 else -2))],
                       (150, 92, 44, 255), 2.0, cap=True)
                p.line([(x + w - 1, yy), (x + w - 8 - (k % 2) * 4, yy + 2.2 * (1 if k % 2 else -1)), (x + w - 13 - k % 3 * 2, yy + (2 if k % 2 else -2))],
                       (150, 92, 44, 255), 2.0, cap=True)
            # 小碎块与裂缝
            for _ in range(7):
                cx = rng.uniform(x + 16, x + w - 16)
                cy = rng.uniform(y + 6, y + h - 6)
                s = rng.uniform(2.5, 6.0)
                p.poly([(cx - s, cy + s * 0.4), (cx - s * 0.3, cy - s * 0.7), (cx + s, cy - s * 0.1), (cx + s * 0.5, cy + s * 0.7)],
                       fill=mix((92, 88, 74), (140, 132, 112), rng.uniform(0, 1)) + (255,))
            p.line([(x + w * 0.3, y + 2), (x + w * 0.34, y + 14), (x + w * 0.31, y + 26), (x + w * 0.36, y + h - 3)], (24, 28, 26, 255), 1.8)
            p.line([(x + w * 0.67, y + h - 2), (x + w * 0.64, y + 26), (x + w * 0.69, y + 12)], (24, 28, 26, 255), 1.6)
        else:
            p.rrect(x + 1, y + 1, w - 2, h - 2, 3, fill=(49, 50, 43, 255))
            p.rrect(x + 1, y + 1, w - 2, h - 2, 3, outline=(26, 30, 27, 255), width=2)
            yy = y + 24
            while yy < y + h - 26:
                p.line([(x + w * 0.5, yy), (x + w * 0.5, min(yy + 14, y + h - 26))], (236, 180, 78, 255), 3.4, cap=True)
                yy += 23
            for ey in (y + 2, y + h - 22):
                p.rect(x + 5, ey, w - 10, 20, fill=(26, 28, 25, 255))
                diag_hatch(p, x + 5, ey, w - 10, 20, (238, 182, 82, 255), 9, 3.4, 0.9)
            p.line([(x + 1, y), (x + w - 1, y)], (17, 23, 22, 255), 2.6)
            p.line([(x + 1, y + h), (x + w - 1, y + h)], (17, 23, 22, 255), 2.6)
            for k, xx in enumerate((x + 8, x + 15, x + 22, x + 28)):
                p.line([(xx, y + 1), (xx + 2.2 * (1 if k % 2 else -1), y + 8 + (k % 2) * 4), (xx + (2 if k % 2 else -2), y + 13 + k % 3 * 2)],
                       (150, 92, 44, 255), 2.0, cap=True)
                p.line([(xx, y + h - 1), (xx + 2.2 * (1 if k % 2 else -1), y + h - 8 - (k % 2) * 4), (xx + (2 if k % 2 else -2), y + h - 13 - k % 3 * 2)],
                       (150, 92, 44, 255), 2.0, cap=True)
            for _ in range(7):
                cx = rng.uniform(x + 6, x + w - 6)
                cy = rng.uniform(y + 16, y + h - 16)
                s = rng.uniform(2.5, 5.5)
                p.poly([(cx - s, cy + s * 0.4), (cx - s * 0.3, cy - s * 0.7), (cx + s, cy - s * 0.1), (cx + s * 0.5, cy + s * 0.7)],
                       fill=mix((92, 88, 74), (140, 132, 112), rng.uniform(0, 1)) + (255,))
            p.line([(x + 2, y + h * 0.3), (x + 14, y + h * 0.34), (x + 26, y + h * 0.31), (x + w - 3, y + h * 0.36)], (24, 28, 26, 255), 1.8)
            p.line([(x + w - 2, y + h * 0.67), (x + 26, y + h * 0.64), (x + 12, y + h * 0.69)], (24, 28, 26, 255), 1.6)


def draw_puddles(water):
    P = [
        (742, 1012, 78, 25, 401, (255, 190, 104)), (1288, 814, 58, 17, 402, (255, 190, 104)),
        (1872, 1004, 86, 25, 403, (255, 190, 104)), (2158, 776, 64, 18, 404, (255, 190, 104)),
        (432, 1070, 54, 15, 405, None), (868, 1016, 36, 11, 406, None),
        (1092, 606, 44, 12, 407, None), (356, 612, 42, 13, 408, None),
        (1440, 1268, 54, 16, 409, (255, 190, 104)), (2020, 1462, 46, 13, 410, None),
        (1614, 950, 34, 12, 411, None), (236, 950, 40, 12, 412, None),
    ]
    for cx, cy, rx, ry, seed, warm in P:
        pts = blob_points(cx, cy, rx, ry, seed, 26, 0.24)
        soft_blob(water, pts, (8, 22, 26), 0.62, blur=1.0)
        # 内层反光：冷青天光
        inner = blob_points(cx - rx * 0.12, cy - ry * 0.22, rx * 0.66, ry * 0.52, seed + 5, 22, 0.2)
        soft_blob(water, inner, (64, 110, 114), 0.46, blur=1.6)
        sheen = blob_points(cx - rx * 0.28, cy - ry * 0.32, rx * 0.36, ry * 0.28, seed + 9, 18, 0.2)
        soft_blob(water, sheen, (132, 180, 176), 0.28, blur=1.2)
        # 弧面高光
        arc = []
        for i in range(9):
            a = math.pi * (1.08 + 0.34 * i / 8.0)
            arc.append((cx + math.cos(a) * rx * 0.82, cy + math.sin(a) * ry * 0.78))
        soft_blob(water, arc, (172, 208, 200), 0.34, blur=1.0, width=2.2)
        # 灯光倒影（暖色竖streak）
        if warm is not None:
            for k in range(3):
                sx = cx + (k - 1) * rx * 0.3
                seg = [(sx + math.sin(i * 0.7 + seed) * 2.5, cy - ry * 0.55 + i * ry * 0.28) for i in range(5)]
                soft_blob(water, seg, warm, 0.35 - k * 0.06, blur=1.4, width=4.0 + k)
        # 小水珠
        rngw = random.Random(seed + 21)
        for _ in range(4):
            ax = cx + rngw.uniform(-rx, rx) * 1.15
            ay = cy + rngw.uniform(-ry, ry) * 1.5
            soft_blob(water, blob_points(ax, ay, rngw.uniform(2, 5), rngw.uniform(1.2, 2.6), seed + int(ax), 10, 0.15),
                      (10, 26, 30), 0.5, blur=0.7)


def draw_stains(stains):
    oil = [(652, 386, 44, 24, 501), (900, 486, 60, 28, 502), (1190, 590, 46, 22, 503),
           (404, 1346, 66, 24, 504), (1750, 1362, 68, 26, 505), (1280, 1468, 58, 20, 506),
           (560, 490, 42, 22, 507), (2250, 600, 40, 26, 508), (1480, 1140, 50, 16, 509),
           (1010, 700, 44, 14, 510), (2060, 1188, 38, 14, 511), (700, 1210, 44, 16, 512)]
    for cx, cy, rx, ry, seed in oil:
        soft_blob(stains, blob_points(cx, cy, rx, ry, seed, 22, 0.32), (9, 16, 18), 0.52, blur=3.4)
        soft_blob(stains, blob_points(cx + rx * 0.1, cy + ry * 0.1, rx * 0.55, ry * 0.5, seed + 3, 18, 0.3), (16, 24, 24), 0.5, blur=2.2)
        # 油膜彩光
        soft_blob(stains, blob_points(cx - rx * 0.2, cy - ry * 0.15, rx * 0.36, ry * 0.3, seed + 7, 16, 0.3),
                  (54, 92, 96), 0.22, blur=2.4)
    rng = random.Random(77)
    for _ in range(26):
        cx, cy = rng.uniform(140, 2280), rng.uniform(130, 1490)
        if 690 < cy < 1130 and rng.random() < 0.5:
            cy = 690 + rng.random() * 440
        r = rng.uniform(4, 13)
        soft_blob(stains, blob_points(cx, cy, r, r * 0.6, rng.randint(0, 9999), 14, 0.35), (10, 18, 19), rng.uniform(0.25, 0.5), blur=2.0)
    # 仓库内部的大片水渍 / 灰尘
    for cx, cy, rx, ry, seed in ((1640, 400, 70, 40, 601), (1870, 350, 54, 34, 602), (2100, 470, 80, 44, 603), (2190, 340, 46, 28, 604)):
        soft_blob(stains, blob_points(cx, cy, rx, ry, seed, 22, 0.3), (48, 43, 32), 0.34, blur=4.0)
        soft_blob(stains, blob_points(cx - rx * 0.2, cy - ry * 0.2, rx * 0.4, ry * 0.34, seed + 2, 16, 0.3), (94, 88, 68), 0.22, blur=3.0)


def draw_marks(marks):
    # 弧形刹车胎痕
    def skid(p0, p1, p2, p3, width, alpha, seed):
        rng = random.Random(seed)
        pts = []
        for i in range(24):
            t = i / 23.0
            mt = 1 - t
            x = mt ** 3 * p0[0] + 3 * mt * mt * t * p1[0] + 3 * mt * t * t * p2[0] + t ** 3 * p3[0]
            y = mt ** 3 * p0[1] + 3 * mt * mt * t * p1[1] + 3 * mt * t * t * p2[1] + t ** 3 * p3[1]
            pts.append((x + rng.uniform(-1.2, 1.2), y + rng.uniform(-1.2, 1.2)))
        soft_blob(marks, pts, (8, 16, 18), alpha, blur=1.6, width=width)
    skid((1672, 1058), (1600, 1016), (1530, 1000), (1444, 1022), 11, 0.42, 801)
    skid((1664, 1040), (1592, 1002), (1526, 988), (1448, 1004), 9, 0.36, 802)
    skid((2280, 748), (2206, 730), (2138, 734), (2074, 752), 10, 0.34, 803)
    skid((2272, 762), (2208, 744), (2140, 748), (2084, 764), 8, 0.28, 804)
    skid((356, 752), (420, 770), (488, 768), (560, 750), 9, 0.28, 805)
    # 场内叉车 / 拖车转向痕
    skid((1706, 608), (1672, 560), (1650, 512), (1652, 470), 9, 0.2, 806)
    skid((1714, 606), (1682, 560), (1662, 514), (1666, 470), 7, 0.16, 807)
    skid((1064, 548), (1010, 580), (958, 566), (920, 530), 10, 0.22, 808)
    skid((1318, 1410), (1380, 1420), (1450, 1410), (1500, 1380), 10, 0.22, 809)
    # 路面细长拖痕
    rng = random.Random(811)
    for _ in range(9):
        x0 = rng.uniform(200, 2000)
        y0 = rng.uniform(720, 1100)
        ln = rng.uniform(40, 130)
        soft_blob(marks, [(x0, y0), (x0 + ln * 0.5, y0 + rng.uniform(-6, 6)), (x0 + ln, y0 + rng.uniform(-10, 10))],
                  (8, 16, 18), rng.uniform(0.12, 0.22), blur=1.4, width=rng.uniform(2, 4))


def draw_ground(pen, rng, ground_only=False):
    # ---------------- 混凝土场坪伸缩缝 ----------------
    north_grid = [x for x in range(130, 2320, 146)]
    for x in north_grid:
        pen.line([(x, 108), (x, 650)], (34, 47, 47, 255), 2.0)
        pen.line([(x + 1.6, 108), (x + 1.6, 650)], (58, 76, 74, 255), 1.0)
    for y in (144, 316, 488, 604):
        pen.line([(96, y), (2330, y)], (34, 47, 47, 255), 2.0)
        pen.line([(96, y + 1.6), (2330, y + 1.6)], (58, 76, 74, 255), 1.0)
    for x in range(140, 2320, 152):
        pen.line([(x, 1170), (x, 1508)], (33, 46, 46, 255), 2.0)
        pen.line([(x + 1.6, 1170), (x + 1.6, 1508)], (56, 73, 71, 255), 1.0)
    for y in (1264, 1378, 1476):
        pen.line([(96, y), (2330, y)], (33, 46, 46, 255), 2.0)
        pen.line([(96, y + 1.6), (2330, y + 1.6)], (56, 73, 71, 255), 1.0)

    # ---------------- 路缘石分缝 + 排水篦 ----------------
    for x in range(98, 2320, 92):
        pen.line([(x, 650), (x, 679)], (43, 59, 58, 255), 2.2)
        pen.line([(x + 1.4, 650), (x + 1.4, 679)], (82, 101, 97, 255), 1.0)
        pen.line([(x + 30, 1141), (x + 30, 1170)], (42, 57, 56, 255), 2.2)
    # 装卸区黄色路缘（磨损）
    for x in range(1310, 1890, 92):
        pen.rect(x + 3, 653, 86, 23, fill=(104, 90, 56, 255))
        pen.rect(x + 3, 653, 86, 3, fill=(142, 118, 66, 255))
        for _ in range(6):
            rx = x + rng.uniform(6, 80)
            ry = rng.uniform(658, 674)
            pen.ellipse(rx, ry, rng.uniform(2, 6), rng.uniform(1.5, 3), fill=(60, 70, 66, 255))
    for dx in (430, 1140, 1710, 2120, 2440):
        if dx < 2320:
            draw_drain(pen, dx, 678)
    for dx in (660, 1300, 1900, 2250):
        draw_drain(pen, dx, 1128)

    # ---------------- 沥青修补块 + 井盖 ----------------
    draw_patch_rect(pen, 1430, 1044, 180, 56, (34, 51, 54), 8)
    draw_patch_rect(pen, 2060, 700, 150, 46, (42, 61, 62), 7)
    draw_patch_rect(pen, 560, 838, 140, 44, (34, 51, 54), 7)
    draw_patch_rect(pen, 880, 330, 120, 70, (51, 67, 67), 6)
    draw_patch_rect(pen, 1380, 1236, 110, 54, (49, 65, 64), 6)
    draw_patch_rect(pen, 480, 443, 80, 52, (36, 50, 50), 6)
    for (mx, my, mr, sd) in ((1042, 988, 18.5, 1), (1732, 792, 18.5, 2), (2192, 1024, 17.5, 3), (360, 838, 17.5, 4)):
        draw_manhole(pen, mx, my, mr, sd)
    # 场坪检修盖板（小）
    for (hx, hy) in ((1256, 322), (1436, 566), (1620, 1286), (2004, 1242), (2262, 1500), (770, 1490)):
        pen.rrect(hx - 9, hy - 7, 18, 14, 2.5, fill=(54, 70, 68, 255), outline=(20, 32, 33, 255), width=1.8)
        pen.line([(hx - 5, hy - 1.5), (hx + 5, hy - 1.5)], (28, 42, 44, 255), 1.6)
        pen.line([(hx - 5, hy + 1.8), (hx + 5, hy + 1.8)], (28, 42, 44, 255), 1.6)
        pen.line([(hx - 6, hy - 5.4), (hx + 6, hy - 5.4)], (96, 110, 104, 255), 1.2)
    # 路面小坑 / 破损沥青
    for _ in range(16):
        cx, cy = rng.uniform(140, 2280), rng.uniform(710, 1110)
        rr = rng.uniform(5, 13)
        pen.ellipse(cx, cy, rr * 1.5, rr, fill=(25, 40, 43, 255))
        pen.ellipse(cx - 1, cy - 1.5, rr * 1.0, rr * 0.55, fill=(34, 52, 54, 255))

    # ---------------- 裂缝（沥青）----------------
    road_cracks = [
        (648, 762, 0.35, 130, 901), (886, 1082, -0.2, 150, 902), (1566, 912, 0.55, 110, 903),
        (1996, 724, 0.3, 140, 904), (2140, 1082, -0.4, 120, 905), (1166, 748, 0.18, 150, 906),
        (250, 1006, 0.42, 120, 907), (1460, 1096, 0.2, 96, 908), (2260, 904, 0.4, 100, 909),
        (760, 890, -0.25, 86, 910),
    ]
    for (cx, cy, ang, ln, sd) in road_cracks:
        draw_crack(pen, cx, cy, ang, ln, sd, (20, 33, 36, 255), (52, 74, 76, 255), 2.3, 2)
    # 沥青灌缝（黑亮蛇形条）
    for (x0, y0, x1, y1, sd) in ((1180, 806, 1340, 826, 921), (730, 962, 920, 998, 922), (1880, 862, 2070, 880, 923)):
        rr = random.Random(sd)
        pts = []
        for i in range(22):
            t = i / 21.0
            pts.append((x0 + (x1 - x0) * t, y0 + (y1 - y0) * t + math.sin(t * 12) * 4.5 + rr.uniform(-1.2, 1.2)))
        pen.line(pts, (13, 23, 25, 255), 5.4)
        pen.line([(px - 0.8, py - 1.8) for px, py in pts], (58, 80, 80, 255), 1.2)
        pen.line(pts, (15, 26, 28, 255), 3.0)

    # ---------------- 裂缝（混凝土场坪）----------------
    pad_cracks = [
        (250, 560, 0.3, 120, 931), (560, 190, 0.6, 100, 932), (720, 610, 0.1, 110, 933),
        (1080, 400, 0.9, 95, 934), (1280, 520, -0.2, 130, 935), (1340, 300, 0.5, 90, 936),
        (200, 1226, 0.2, 110, 937), (790, 1392, 0.5, 100, 938), (1560, 1250, 0.3, 120, 939),
        (1580, 1460, -0.15, 100, 940), (2040, 1250, 0.4, 100, 941), (2240, 1430, 0.2, 90, 942),
        (900, 1250, 0.7, 90, 943), (2150, 590, 0.2, 80, 944),
    ]
    for (cx, cy, ang, ln, sd) in pad_cracks:
        draw_crack(pen, cx, cy, ang, ln, sd, (31, 44, 45, 255), (61, 78, 76, 255), 2.0, 2)
    # 仓库室内裂缝
    for (cx, cy, ang, ln, sd) in ((1620, 566, -0.2, 80, 951), (1800, 400, 0.6, 90, 952), (2110, 540, 0.25, 80, 953), (1990, 450, -0.5, 60, 954)):
        draw_crack(pen, cx, cy, ang, ln, sd, (42, 39, 31, 255), (96, 88, 70, 255), 1.8, 2)

    # ---------------- 仓库室内地面分缝 / 磨损 ----------------
    for x in (1640, 1760, 1880, 2020, 2140, 2260):
        pen.line([(x, 200), (x, 610)], (49, 45, 36, 255), 1.8)
        pen.line([(x + 1.4, 200), (x + 1.4, 610)], (88, 81, 64, 255), 0.9)
    for y in (320, 470):
        pen.line([(1540, y), (2280, y)], (49, 45, 36, 255), 1.8)
        pen.line([(1540, y + 1.4), (2280, y + 1.4)], (88, 81, 64, 255), 0.9)
    # 地面划痕 / 托盘拖痕
    for _ in range(14):
        x0 = rng.uniform(1560, 1930)
        y0 = rng.uniform(300, 595)
        pen.line([(x0, y0), (x0 + rng.uniform(20, 60), y0 + rng.uniform(-3, 3))], (56, 51, 40, 255), rng.uniform(1.2, 2.6))
    # 门槛钢板（花纹 + 两侧警示条）
    pen.rect(1640, 610, 160, 40, fill=(69, 70, 62, 255))
    pen.rect(1640, 610, 160, 3, fill=(104, 104, 90, 255))
    pen.rect(1640, 646, 160, 4, fill=(34, 38, 35, 255))
    for yy in range(618, 646, 8):
        for xx in range(1660, 1790, 12):
            dx = xx + (4 if (yy // 8) % 2 else 0)
            pen.line([(dx, yy + 3), (dx + 5, yy - 3)], (94, 94, 82, 255), 1.4)
    for ex in (1640, 1784):
        pen.rect(ex, 610, 16, 40, fill=(26, 28, 25, 255))
        diag_hatch(pen, ex, 610, 16, 40, (238, 182, 82, 255), 10, 4.2, 0.8)
        pen.rect(ex, 610, 16, 2, fill=(120, 98, 54, 255))
    # 仓库门内侧防撞护角
    if not ground_only:
        for bx in (1636, 1804):
            pen.rrect(bx - 5, 606, 10, 44, 3, fill=(214, 164, 70, 255), outline=(24, 26, 24, 255), width=1.8)
            for k in range(3):
                pen.line([(bx - 4, 614 + k * 11), (bx + 4, 609 + k * 11)], (32, 34, 30, 255), 2.6)

    # ---------------- 可破坏墙基槽 ----------------
    if not ground_only:
        draw_seams(pen, rng)

    # ---------------- 碎屑：纸片 / 落叶 / 纸箱片 ----------------
    for _ in range(46):
        px = rng.uniform(100, 2300)
        py = rng.uniform(112, 1500)
        if 690 < py < 1130:
            py = rng.choice([rng.uniform(700, 760), rng.uniform(1060, 1120), rng.uniform(880, 900)])
        if rng.random() < 0.45:
            w, h = rng.uniform(4, 9), rng.uniform(5, 11)
            ang = rng.uniform(0, 3.14)
            pts = [(px + math.cos(ang) * w * 0.5 - math.sin(ang) * h * 0.5, py + math.sin(ang) * w * 0.5 + math.cos(ang) * h * 0.5),
                   (px - math.cos(ang) * w * 0.5 - math.sin(ang) * h * 0.5, py - math.sin(ang) * w * 0.5 + math.cos(ang) * h * 0.5),
                   (px - math.cos(ang) * w * 0.5 + math.sin(ang) * h * 0.5, py - math.sin(ang) * w * 0.5 - math.cos(ang) * h * 0.5),
                   (px + math.cos(ang) * w * 0.5 + math.sin(ang) * h * 0.5, py + math.sin(ang) * w * 0.5 - math.cos(ang) * h * 0.5)]
            pen.poly([(qx + 1.2, qy + 1.6) for qx, qy in pts], fill=(18, 28, 28, 255))
            pen.poly(pts, fill=mix((152, 144, 116), (206, 194, 160), rng.random()) + (255,))
        else:
            lw, lh = rng.uniform(3, 7), rng.uniform(1.6, 3.4)
            col = rng.choice([(94, 92, 52), (116, 96, 52), (68, 82, 50), (132, 104, 58)])
            pen.ellipse(px + 1, py + 1.2, lw, lh, fill=(18, 28, 28, 255))
            pen.ellipse(px, py, lw, lh, fill=col + (255,))

    # ---------------- 围栏 + 大门 + 门外野草 ----------------
    if ground_only:
        # 3D 地面：不画围栏 / 门 / 基础设施；只在草地碎石带零星撒草
        for _ in range(130):
            gx, gy = rng.uniform(6, 2394), rng.uniform(6, 1594)
            on_band = (gx < 104 or gx > 2296 or gy < 122 or gy > 1486)
            if not on_band or (646 < gy < 1174) or (GA_X0 - 8 < gx < GA_X1 + 8):
                continue
            draw_tuft(pen, gx, gy, rng.uniform(8, 16), rng, (28, 44, 35))
        return
    draw_fence(pen, rng)
    # 场坪边缘的泥土 / 草丛过渡
    for _ in range(80):
        side = rng.choice(["top", "bot", "left", "right"])
        if side == "top":
            gx, gy = rng.uniform(96, 2300), rng.uniform(F_T + 6, 112)
        elif side == "bot":
            gx, gy = rng.uniform(96, 2300), rng.uniform(1500, F_B + 6)
        elif side == "left":
            gx, gy = rng.uniform(F_L + 4, 98), rng.uniform(108, 1500)
        else:
            gx, gy = rng.uniform(2300, F_R + 10), rng.uniform(108, 1500)
        if (F_T - 10 < gy < F_T + 16 or F_B - 16 < gy < F_B + 10) and GA_X0 - 8 < gx < GA_X1 + 8:
            continue
        pen.ellipse(gx, gy, rng.uniform(6, 16), rng.uniform(4, 9), fill=mix((28, 42, 34), (46, 56, 38), rng.random()) + (255,))
    # 场内杂草（围栏内侧 / 角落 / 裂缝边；巷口闸道内不长草）
    for _ in range(120):
        side = rng.random()
        if side < 0.72:
            if rng.random() < 0.5:
                gx, gy = rng.uniform(100, 2300), rng.choice([rng.uniform(F_T + 4, 106), rng.uniform(F_B - 8, F_B + 4)])
            else:
                gx, gy = rng.choice([rng.uniform(F_L + 2, 94), rng.uniform(F_R - 12, F_R + 8)]), rng.uniform(100, 1500)
        elif side < 0.88:
            gx, gy = rng.choice([rng.uniform(120, 170), rng.uniform(600, 740), rng.uniform(2280, 2308)]), rng.uniform(1210, 1500)
        else:
            gx, gy = rng.uniform(120, 2280), rng.uniform(110, 140)
        if (F_T - 12 < gy < F_T + 16 or F_B - 16 < gy < F_B + 12) and GA_X0 - 10 < gx < GA_X1 + 10:
            continue
        draw_tuft(pen, gx, gy, rng.uniform(9, 18), rng, (30, 46, 36))
    # 围栏外侧野草 / 灌木（更暗、更荒；避开巷口/道路闸道）
    for _ in range(95):
        gx = rng.uniform(4, 2396)
        gy = rng.choice([rng.uniform(4, F_T - 8), rng.uniform(F_B + 8, 1596)])
        if GA_X0 - 8 < gx < GA_X1 + 8:
            continue
        draw_tuft(pen, gx, gy, rng.uniform(12, 26), rng, (24, 38, 32))
    for _ in range(40):
        gx = rng.choice([rng.uniform(4, 72), rng.uniform(F_R + 8, 2396)])
        gy = rng.uniform(8, 1592)
        if GR_Y0 - 8 < gy < GR_Y1 + 8:
            continue
        draw_tuft(pen, gx, gy, rng.uniform(12, 24), rng, (24, 38, 32))
    for (bx, by, br) in ((36, 40, 34), (2380, 36, 40), (34, 1560, 42), (2376, 1570, 46), (196, 34, 24), (1660, 1572, 26), (2120, 36, 22), (2216, 1584, 30)):
        for k in range(7):
            ox, oy = rng.uniform(-br * 0.7, br * 0.7), rng.uniform(-br * 0.4, br * 0.4)
            pen.ellipse(bx + ox, by + oy, rng.uniform(br * 0.45, br * 0.9), rng.uniform(br * 0.35, br * 0.6),
                        fill=mix((16, 29, 27), (30, 43, 34), rng.random()) + (255,))
    # 围栏边零星枯枝
    for _ in range(16):
        gx, gy = rng.uniform(100, 2300), rng.choice([rng.uniform(F_T + 6, 100), rng.uniform(F_B - 2, F_B + 6)])
        if GA_X0 - 8 < gx < GA_X1 + 8:
            continue
        ln = rng.uniform(10, 22)
        pen.line([(gx, gy), (gx + ln * 0.6, gy - rng.uniform(2, 5)), (gx + ln, gy + rng.uniform(-2, 3))], (70, 62, 44, 255), 1.8, cap=True)


# ----------------------------------------------------------------------------
# 物体层：集装箱 / 拖车 / 货车 / 叉车 / 调度中心 / 发电机 / 货架 / 木箱 / 托盘 / 垃圾箱 / 路障
# ----------------------------------------------------------------------------

OUT = (12, 22, 23)
STEEL = (74, 88, 86)
STEEL_HI = (134, 148, 138)

CONTAINER_STYLE = {
    "teal": dict(top=(46, 102, 96), hi=(80, 148, 136), lo=(28, 68, 65), side=(20, 48, 48),
                 rib=(24, 58, 56), ribhi=(66, 128, 120), code="ZC-031", trim=(236, 186, 94)),
    "rust": dict(top=(140, 78, 46), hi=(188, 112, 68), lo=(86, 44, 26), side=(60, 30, 20),
                 rib=(80, 40, 24), ribhi=(176, 100, 60), code="ZC-112", trim=(242, 206, 144)),
    "blue": dict(top=(48, 86, 128), hi=(84, 130, 176), lo=(28, 54, 84), side=(20, 38, 62),
                 rib=(26, 50, 76), ribhi=(76, 120, 164), code="ZC-204", trim=(238, 198, 120)),
}

CRATE_STYLE = {
    "wood": dict(top=(150, 112, 68), hi=(196, 154, 98), lo=(94, 66, 38), side=(66, 46, 28)),
    "card": dict(top=(152, 128, 86), hi=(194, 168, 120), lo=(104, 84, 54), side=(78, 62, 40)),
    "olive": dict(top=(86, 96, 66), hi=(124, 134, 90), lo=(52, 60, 40), side=(40, 46, 32)),
    "teal": dict(top=(52, 96, 92), hi=(92, 140, 132), lo=(30, 60, 58), side=(24, 46, 46)),
    "steel": dict(top=(78, 92, 90), hi=(122, 138, 132), lo=(46, 58, 58), side=(36, 46, 46)),
}


def draw_container(p, s, rng):
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    st = CONTAINER_STYLE[s.get("color", "teal")]
    top, hi, lo, side = st["top"], st["hi"], st["lo"], st["side"]
    sh = 16 if h >= 118 else 14
    p.rrect(x, y, w, h, 5, fill=side, outline=OUT, width=2.0)
    p.rrect(x, y, w, h - sh, 5, fill=top, outline=OUT, width=2.0)
    # 顶面内板 + 波纹
    ix, iy, iw, ih = x + 9, y + 9, w - 18, h - sh - 17
    p.rrect(ix, iy, iw, ih, 2, fill=lo)
    n = max(3, int(iw // 13))
    step = iw / n
    for i in range(n):
        rx = ix + i * step + step * 0.42
        p.line([(rx, iy + 2), (rx, iy + ih - 2)], st["rib"] + (255,), 2.6)
        p.line([(rx + 2.4, iy + 2), (rx + 2.4, iy + ih - 2)], st["ribhi"] + (255,), 1.3)
    p.rrect(ix, iy, iw, ih, 2, outline=st["rib"] + (255,), width=1.4)
    # 顶缘高光
    p.line([(x + 8, y + 2.4), (x + w - 8, y + 2.4)], mix(top, (255, 244, 218), 0.5) + (255,), 2.2)
    p.line([(x + 2.4, y + 9), (x + 2.4, y + h - sh - 9)], mix(top, (255, 244, 218), 0.34) + (255,), 1.8)
    # 角件
    for (cx, cy) in ((x + 3, y + 3), (x + w - 15, y + 3), (x + 3, y + h - sh - 13), (x + w - 15, y + h - sh - 13)):
        p.rrect(cx, cy, 12, 10, 2, fill=(52, 64, 60), outline=OUT, width=1.4)
        p.line([(cx + 2, cy + 2), (cx + 9, cy + 2)], (116, 130, 120), 1.4)
        p.circle(cx + 6, cy + 6, 1.6, fill=(20, 30, 30))
    # 编号 + 小字
    cy = y + (h - sh) * 0.5 - 2
    p.text_spaced(x + w * 0.5 + 1, cy + 1.5, st["code"], 26, lo + (235,), 2.2, bold=True)
    p.text_spaced(x + w * 0.5, cy, st["code"], 26, mix(top, (250, 242, 220), 0.86), 2.2, bold=True,
                  stroke=2.0, stroke_fill=lo + (255,))
    p.text_spaced(x + w * 0.5, cy + 22, "NIGHT FREIGHT · 40HQ", 8.4, mix(top, (244, 232, 204), 0.62), 2.4)
    # 警示标牌
    p.rrect(x + w - 46, y + 13, 24, 20, 2, fill=st["trim"], outline=OUT, width=1.4)
    p.poly([(x + w - 34, y + 16), (x + w - 27, y + 29), (x + w - 41, y + 29)], fill=(28, 28, 24, 255))
    p.text(x + w - 34, y + 24.2, "!", 9, st["trim"] + (255,), bold=True)
    # 锈迹 / 刮痕
    for _ in range(5):
        rx = rng.uniform(ix + 8, ix + iw - 8)
        ry = rng.uniform(iy + 4, iy + ih * 0.5)
        p.line([(rx, ry), (rx + rng.uniform(-2, 2), ry + rng.uniform(18, 42))],
               mix(top, (104, 62, 34), rng.uniform(0.35, 0.65)) + (255,), rng.uniform(1.6, 3.0))
    for _ in range(4):
        sx = rng.uniform(x + 20, x + w - 30)
        sy = rng.uniform(y + 12, y + h - sh - 16)
        p.line([(sx, sy), (sx + rng.uniform(8, 22), sy + rng.uniform(-6, 6))], mix(top, (244, 228, 190), 0.4) + (255,), 1.3)
    # 前立面
    fy = y + h - sh
    for i in range(int(w // 15)):
        bx = x + 8 + i * 15
        if bx < x + w - 8:
            p.line([(bx, fy + 3.5), (bx, y + h - 3.5)], mix(side, (0, 0, 0), 0.25) + (255,), 2.2)
            p.line([(bx + 2, fy + 3.5), (bx + 2, y + h - 3.5)], mix(side, hi, 0.26) + (255,), 1.1)
    p.rect(x + 12, fy + 5, 38, 6, fill=st["trim"] + (255,))
    p.rect(x + 54, fy + 5, 10, 6, fill=(24, 28, 26, 255))
    p.line([(x + 3, y + h - 2.2), (x + w - 3, y + h - 2.2)], (8, 14, 15, 255), 2.0)
    p.line([(x + 6, fy + 0.8), (x + w - 6, fy + 0.8)], mix(side, (150, 160, 146), 0.3) + (255,), 1.2)


def draw_trailer(p, s, rng):
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    # 牵引三角架 + 支撑腿（左侧）
    p.poly([(x + 40, y + 30), (x + 48, y + 30), (x + 8, y + h * 0.5 - 8), (x + 8, y + h * 0.5 + 2),
            (x + 48, y + h - 32), (x + 40, y + h - 32), (x + 2, y + h * 0.5 - 2)], fill=(62, 74, 72, 255), outline=OUT, width=1.8)
    p.circle(x + 9, y + h * 0.5 - 3, 6, fill=(82, 94, 90, 255), outline=OUT, width=1.8)
    p.circle(x + 9, y + h * 0.5 - 3, 2.2, fill=(26, 36, 36, 255))
    p.rrect(x + 24, y + h * 0.5 + 14, 8, 20, 2, fill=(40, 50, 50, 255), outline=OUT, width=1.4)
    p.circle(x + 28, y + h * 0.5 + 34, 4.2, fill=(16, 24, 25, 255))
    # 厢体
    bx, by, bw, bh = x + 46, y + 4, w - 46, h - 8
    side_h = 14
    p.rrect(bx, by, bw, bh, 5, fill=(26, 38, 40, 255), outline=OUT, width=2.0)
    p.rrect(bx, by, bw, bh - side_h, 5, fill=(74, 90, 94, 255), outline=OUT, width=2.0)
    ix, iy, iw, ih = bx + 9, by + 9, bw - 18, bh - side_h - 17
    p.rrect(ix, iy, iw, ih, 2, fill=(54, 70, 74, 255))
    n = max(4, int(iw // 14))
    for i in range(n):
        rx = ix + 4 + i * (iw - 8) / max(1, n - 1)
        p.line([(rx, iy + 2), (rx, iy + ih - 2)], (40, 54, 58, 255), 2.4)
        p.line([(rx + 2.2, iy + 2), (rx + 2.2, iy + ih - 2)], (96, 112, 114, 255), 1.2)
    p.rrect(ix, iy, iw, ih, 2, outline=(40, 54, 58, 255), width=1.3)
    # 顶部高光 / 腰线
    p.line([(bx + 8, by + 2.3), (bx + bw - 8, by + 2.3)], (152, 170, 168, 255), 2.2)
    p.rect(bx + 4, by + bh - side_h - 14, bw - 8, 9, fill=(214, 166, 82, 255))
    p.rect(bx + 4, by + bh - side_h - 14, 48, 9, fill=(24, 28, 26, 255))
    for k in range(4):
        p.line([(bx + 8 + k * 11, by + bh - side_h - 13), (bx + 17 + k * 11, by + bh - side_h - 6)], (232, 180, 86, 255), 3.2)
    # 编号
    cx, cy = bx + bw * 0.48, by + 44
    p.text_spaced(cx + 1.2, cy + 1.4, "ZC · TR-07", 26, (34, 44, 46, 255), 2.2, bold=True)
    p.text_spaced(cx, cy, "ZC · TR-07", 26, (226, 224, 208, 255), 2.2, bold=True, stroke=1.8, stroke_fill=(38, 50, 52, 255))
    p.text_spaced(cx, cy + 23, "NIGHT LINE  ·  40T", 8.2, (176, 188, 180, 255), 2.4)
    # 尾部双开门（右侧）
    dx = bx + bw - 26
    p.rrect(dx, by + 9, 22, bh - side_h - 10, 2, fill=(64, 80, 82, 255), outline=OUT, width=1.6)
    for k in range(3):
        p.line([(dx + 5 + k * 6, by + 12), (dx + 5 + k * 6, by + bh - side_h - 14)], (36, 48, 50, 255), 1.8)
        p.line([(dx + 6.4 + k * 6, by + 12), (dx + 6.4 + k * 6, by + bh - side_h - 14)], (110, 126, 124, 255), 0.9)
    p.rrect(dx - 3, by + bh * 0.5 - 22, 4, 14, 1.5, fill=(40, 52, 52, 255))
    p.rrect(dx - 3, by + bh * 0.5 + 2, 4, 14, 1.5, fill=(40, 52, 52, 255))
    # 边角小灯
    for k in range(5):
        p.circle(bx + 34 + k * 42, by + 6.5, 2.4, fill=(255, 206, 118, 255))
    p.circle(bx + bw - 10, by + bh - side_h + 6, 3.0, fill=(236, 94, 70, 255))
    p.circle(bx + 9, by + bh - side_h + 6, 3.0, fill=(236, 94, 70, 255))
    # 侧面 + 车轮
    fy = by + bh - side_h
    for i in range(int(bw // 16)):
        p.line([(bx + 10 + i * 16, fy + 3), (bx + 10 + i * 16, by + bh - 3)], (18, 28, 30, 255), 2.2)
    for wx in (bx + 118, bx + 178, bx + 230):
        p.rrect(wx, by + bh - 9, 42, 15, 5, fill=(13, 20, 22, 255), outline=(38, 48, 48, 255), width=1.4)
        p.circle(wx + 12, by + bh - 1.5, 2.4, fill=(88, 98, 92, 255))
        p.circle(wx + 30, by + bh - 1.5, 2.4, fill=(88, 98, 92, 255))
    p.line([(bx + 4, by + bh - 2.2), (bx + bw - 4, by + bh - 2.2)], (8, 14, 15, 255), 2.0)


def draw_truck(p, s, rng):
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    cy0 = y + 202
    p.rrect(x, y, w, cy0 + 10 - y, 6, fill=(20, 46, 46, 255), outline=OUT, width=2.2)
    p.rrect(x, y, w, cy0 - y, 6, fill=(46, 100, 96, 255), outline=OUT, width=2.2)
    ix, iy, iw, ih = x + 10, y + 10, w - 20, cy0 - y - 26
    p.rrect(ix, iy, iw, ih, 3, fill=(35, 80, 78, 255))
    n = max(5, int(iw // 14))
    for i in range(n):
        rx = ix + 4 + i * (iw - 8) / max(1, n - 1)
        p.line([(rx, iy + 2), (rx, iy + ih - 2)], (27, 64, 63, 255), 2.4)
        p.line([(rx + 2.2, iy + 2), (rx + 2.2, iy + ih - 2)], (70, 128, 122, 255), 1.2)
    p.rrect(ix, iy, iw, ih, 3, outline=(27, 64, 63, 255), width=1.4)
    # 货厢高光 + 顶部警示条
    p.line([(x + 8, y + 2.6), (x + w - 8, y + 2.6)], (152, 198, 188, 255), 2.4)
    p.rect(x + 8, y + 12, w - 16, 15, fill=(24, 28, 26, 255))
    diag_hatch(p, x + 8, y + 12, w - 16, 15, (236, 184, 88, 255), 18, 5, 0.9)
    # 大字 03 + 物流标
    p.text(x + w * 0.5 + 1.6, y + 92, "03", 66, (22, 48, 48, 255), bold=True)
    p.text(x + w * 0.5, y + 90, "03", 66, (246, 232, 198, 255), bold=True, stroke=2.4, stroke_fill=(26, 58, 57, 255))
    p.text_spaced(x + w * 0.5, y + 134, "NIGHT LOGISTICS", 11, (228, 216, 186, 255), 2.6)
    p.rect(x + w * 0.5 - 46, y + 150, 92, 4, fill=(224, 168, 76, 255))
    p.text(x + w * 0.5, y + 170, "夜间配送", 18, (208, 216, 200, 255))
    # 车头
    cx0, cy0b = x + 8, y + 214
    cw, chh = w - 16, h - 214
    p.rrect(cx0, cy0b, cw, chh, 11, fill=(24, 50, 50, 255), outline=OUT, width=2.2)
    p.rrect(cx0, cy0b, cw, chh - 16, 11, fill=(48, 102, 98, 255), outline=OUT, width=2.0)
    p.line([(cx0 + 14, cy0b + 3), (cx0 + cw - 14, cy0b + 3)], (160, 204, 192, 255), 2.4)
    p.line([(cx0 + 18, cy0b + 20), (cx0 + cw - 18, cy0b + 20)], (72, 128, 122, 255), 2.0)
    for lx in (cx0 + 44, cx0 + cw * 0.5, cx0 + cw - 44):
        p.circle(lx, cy0b + 12, 3.2, fill=(255, 210, 126, 255), outline=(26, 40, 40, 255), width=1.2)
    p.circle(cx0 + cw * 0.5, cy0b + 36, 7.5, fill=(40, 50, 46, 255), outline=OUT, width=1.6)
    p.circle(cx0 + cw * 0.5, cy0b + 36, 4.8, fill=(255, 196, 102, 255))
    p.circle(cx0 + cw * 0.5 - 1.4, cy0b + 34.6, 2.0, fill=(255, 244, 210, 255))
    # 挡风玻璃
    p.rrect(cx0 + 10, cy0b + 50, cw - 20, 32, 7, fill=(14, 30, 37, 255), outline=OUT, width=2.0)
    p.rrect(cx0 + 14, cy0b + 53, cw - 28, 26, 5, fill=(22, 48, 58, 255))
    p.poly([(cx0 + 22, cy0b + 76), (cx0 + 58, cy0b + 55), (cx0 + 80, cy0b + 55), (cx0 + 40, cy0b + 76)], fill=(54, 100, 108, 255))
    p.poly([(cx0 + 92, cy0b + 76), (cx0 + 112, cy0b + 55), (cx0 + 122, cy0b + 55), (cx0 + 102, cy0b + 76)], fill=(42, 84, 94, 255))
    p.line([(cx0 + 40, cy0b + 62), (cx0 + 46, cy0b + 76)], (10, 20, 24, 255), 2.0)
    p.line([(cx0 + 104, cy0b + 62), (cx0 + 110, cy0b + 76)], (10, 20, 24, 255), 2.0)
    # 后视镜
    for mx in (cx0 - 5, cx0 + cw - 3):
        p.rrect(mx, cy0b + 56, 8, 16, 3, fill=(26, 38, 40, 255), outline=OUT, width=1.4)
    # 前脸 / 保险杠 / 大灯
    p.rrect(x + 6, y + h - 24, w - 12, 22, 8, fill=(36, 48, 50, 255), outline=OUT, width=2.2)
    p.rrect(x + 14, y + h - 19, w - 28, 12, 5, fill=(24, 34, 36, 255))
    for gx in range(5):
        p.line([(x + 82 + gx * 6, y + h - 18), (x + 82 + gx * 6, y + h - 9)], (52, 64, 64, 255), 2.0)
    for hx in (x + 18, x + w - 42):
        p.rrect(hx, y + h - 21, 24, 12, 4, fill=(255, 224, 152, 255), outline=OUT, width=1.6)
        p.rrect(hx + 4, y + h - 19, 16, 8, 3, fill=(255, 248, 222, 255))
    p.circle(x + 52, y + h - 10, 2.6, fill=(240, 170, 76, 255))
    p.circle(x + w - 52, y + h - 10, 2.6, fill=(240, 170, 76, 255))
    # 轮胎侧露
    for wy in (y + 308, y + 430):
        p.rrect(x - 1.5, wy, 8, 38, 3, fill=(12, 18, 20, 255))
        p.rrect(x + w - 6.5, wy, 8, 38, 3, fill=(12, 18, 20, 255))


def draw_forklift(p, s, rng):
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    cx = x + w * 0.5
    # 配重（车尾，上方）
    p.rrect(x + 10, y + 4, w - 20, 24, 6, fill=(80, 82, 64, 255), outline=OUT, width=2.0)
    p.rect(x + 18, y + 9, 26, 10, fill=(26, 28, 24, 255))
    for k in range(3):
        p.line([(x + 22, y + 11.5 + k * 2.6), (x + 40, y + 11.5 + k * 2.6)], (112, 112, 88, 255), 1.2)
    p.rect(x + w - 34, y + 9, 18, 9, fill=(232, 180, 84, 255))
    for k in range(2):
        p.line([(x + w - 33 + k * 4, y + 16), (x + w - 27 + k * 4, y + 9)], (28, 30, 26, 255), 2.4)
    # 车身
    p.rrect(x + 6, y + 22, w - 12, 84, 10, fill=(232, 170, 62, 255), outline=OUT, width=2.2)
    p.rrect(x + 9, y + 25, w - 18, 70, 8, fill=(246, 188, 82, 255))
    p.line([(x + 16, y + 27.5), (x + w - 16, y + 27.5)], (255, 224, 154, 255), 2.2)
    p.line([(x + 10, y + 50), (x + 22, y + 50)], (198, 134, 42, 255), 2.0)
    p.line([(x + w - 22, y + 50), (x + w - 10, y + 50)], (198, 134, 42, 255), 2.0)
    p.text(x + 28, y + 88, "02", 17, (74, 50, 22, 255), bold=True)
    # 轮胎
    for wx, wy in ((x + 1, y + 40), (x + w - 11, y + 40), (x + 1, y + 82), (x + w - 11, y + 82)):
        p.rrect(wx, wy, 10, 24, 4, fill=(14, 20, 21, 255), outline=(38, 46, 46, 255), width=1.3)
        p.circle(wx + 5, wy + 12, 2.4, fill=(92, 98, 88, 255))
    # 护顶架
    p.rrect(x + 16, y + 30, w - 32, 64, 5, outline=(34, 42, 42, 255), width=5.0)
    p.line([(x + 16, y + 50), (x + w - 16, y + 50)], (34, 42, 42, 255), 4.4)
    p.line([(cx, y + 30), (cx, y + 94)], (34, 42, 42, 255), 4.0)
    p.line([(x + 18, y + 31.6), (x + w - 18, y + 31.6)], (88, 98, 92, 255), 1.4)
    # 座椅 + 方向盘
    p.rrect(cx - 16, y + 54, 32, 28, 7, fill=(24, 34, 36, 255), outline=(52, 62, 60, 255), width=1.8)
    p.rrect(cx - 12, y + 58, 24, 12, 4, fill=(40, 52, 54, 255))
    p.circle(cx, y + 86, 7.5, outline=(28, 36, 36, 255), width=3.2)
    p.circle(cx, y + 86, 2.6, fill=(28, 36, 36, 255))
    # 警示灯
    p.circle(cx, y + 38, 6.2, fill=(72, 52, 24, 255), outline=OUT, width=1.5)
    p.circle(cx, y + 38, 4.2, fill=(255, 198, 104, 255))
    p.circle(cx - 1.2, y + 36.8, 1.7, fill=(255, 246, 214, 255))
    # 门架 + 货叉（朝下）
    p.rrect(x + 22, y + 96, 9, 26, 2, fill=(62, 74, 72, 255), outline=OUT, width=1.6)
    p.rrect(x + w - 31, y + 96, 9, 26, 2, fill=(62, 74, 72, 255), outline=OUT, width=1.6)
    p.line([(x + 26.5, y + 98), (x + 26.5, y + 120)], (128, 142, 134, 255), 1.4)
    p.line([(x + w - 26.5, y + 98), (x + w - 26.5, y + 120)], (128, 142, 134, 255), 1.4)
    p.rect(x + 22, y + 106, w - 44, 7, fill=(42, 52, 52, 255), outline=OUT, width=1.4)
    for k in range(4):
        p.line([(x + 34 + k * 8, y + 107), (x + 34 + k * 8, y + 112)], (96, 108, 102, 255), 2.0)
    p.rrect(x + 18, y + 112, 13, 14, 2.5, fill=(152, 158, 146, 255), outline=OUT, width=1.6)
    p.rrect(x + w - 31, y + 112, 13, 14, 2.5, fill=(152, 158, 146, 255), outline=OUT, width=1.6)
    p.line([(x + 21, y + 114), (x + 28, y + 114)], (214, 216, 198, 255), 1.4)
    p.line([(x + w - 28, y + 114), (x + w - 21, y + 114)], (214, 216, 198, 255), 1.4)


def draw_office(p, s, rng):
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    fh = 28
    ry1 = y + h - fh
    p.rrect(x, y, w, h, 7, fill=(22, 36, 40, 255), outline=OUT, width=2.4)
    # 屋顶
    p.rrect(x, y, w, ry1 - y, 7, fill=(38, 56, 58, 255), outline=OUT, width=2.2)
    p.rrect(x + 5, y + 5, w - 10, ry1 - y - 10, 4, fill=(46, 65, 66, 255), outline=(74, 96, 94, 255), width=2.4)
    for sx in (250, 316, 382, 448, 502):
        p.line([(sx, y + 24), (sx, ry1 - 8)], (38, 54, 56, 255), 2.0)
        p.line([(sx + 1.4, y + 24), (sx + 1.4, ry1 - 8)], (62, 82, 82, 255), 1.0)
    for (px, py, prx, pry) in ((300, 412, 34, 12), (492, 414, 24, 9), (226, 416, 20, 7)):
        p.ellipse(px, py, prx, pry, fill=(38, 54, 56, 255))
        p.ellipse(px - 3, py - 2, prx * 0.6, pry * 0.45, fill=(60, 82, 84, 255))
    # 上方线槽 / 管线
    p.line([(x + 24, y + 22), (x + w - 24, y + 22)], (24, 38, 40, 255), 4.2)
    for bx in (x + 62, x + 150, x + 250, x + 330):
        p.rrect(bx, y + 18.5, 8, 8, 2, fill=(88, 102, 96, 255), outline=OUT, width=1.2)
    p.line([(x + 25, y + 20.6), (x + w - 25, y + 20.6)], (90, 108, 104, 255), 1.2)
    # 招牌
    sx0, sy0, sw, sh = x + 42, y + 36, w - 84, 64
    p.rrect(sx0 - 3, sy0 - 3, sw + 6, sh + 6, 5, fill=(8, 20, 23, 255), outline=(22, 36, 38, 255), width=1.6)
    p.rrect(sx0, sy0, sw, sh, 4, fill=(9, 23, 26, 255), outline=(98, 138, 132, 255), width=2.4)
    p.rrect(sx0 + 5, sy0 + 5, sw - 10, sh - 10, 2, outline=(152, 122, 68, 255), width=1.4)
    p.text(x + w * 0.5 + 1.5, sy0 + 31.5, "调度中心", 37, (12, 18, 18, 255), bold=True)
    p.text(x + w * 0.5, sy0 + 30, "调度中心", 37, (255, 214, 142, 255), bold=True, stroke=0.8, stroke_fill=(96, 68, 34, 255))
    p.text_spaced(x + w * 0.5, sy0 + 52, "DISPATCH CENTER", 9.2, (150, 188, 180, 255), 3.4)
    for bx in (sx0 + 9, sx0 + sw - 12):
        for by in (sy0 + 9, sy0 + sh - 12):
            p.circle(bx + 1.5, by + 1.5, 2.0, fill=(104, 118, 108, 255))
    for dx0 in (sx0 + 16, sx0 + sw - 24):
        p.rrect(dx0, sy0 + sh * 0.5 - 5, 8, 10, 2, fill=(236, 178, 84, 255))
    # 屋顶空调 1
    ax, ay, aw, ah = x + 32, y + 118, 94, 64
    p.rrect(ax, ay, aw, ah, 5, fill=(52, 72, 74, 255), outline=OUT, width=2.0)
    p.rrect(ax, ay, aw, ah - 8, 5, fill=(74, 96, 94, 255), outline=OUT, width=1.8)
    p.line([(ax + 8, ay + 2.6), (ax + aw - 8, ay + 2.6)], (146, 168, 158, 255), 2.0)
    for fx in (ax + 25, ax + 58):
        p.circle(fx, ay + 30, 15.5, fill=(20, 32, 34, 255), outline=(112, 132, 124, 255), width=2.2)
        p.circle(fx, ay + 30, 11.0, fill=(30, 46, 48, 255))
        for k in range(4):
            a = k * math.pi / 2 + 0.5
            p.line([(fx, ay + 30), (fx + math.cos(a) * 10, ay + 30 + math.sin(a) * 10)], (92, 112, 108, 255), 3.0)
        p.circle(fx, ay + 30, 3.2, fill=(126, 142, 134, 255))
    for k in range(3):
        p.line([(ax + 72, ay + 46 + k * 3.6), (ax + 88, ay + 46 + k * 3.6)], (38, 54, 56, 255), 1.8)
    p.rrect(ax + 6, ay + ah - 12, 24, 8, 2, fill=(228, 176, 84, 255))
    # 屋顶空调 2
    bx, by, bw, bh = x + 242, y + 118, 86, 56
    p.rrect(bx, by, bw, bh, 5, fill=(52, 72, 74, 255), outline=OUT, width=2.0)
    p.rrect(bx, by, bw, bh - 7, 5, fill=(72, 94, 92, 255), outline=OUT, width=1.8)
    p.line([(bx + 8, by + 2.6), (bx + bw - 8, by + 2.6)], (146, 168, 158, 255), 2.0)
    p.circle(bx + 28, by + 27, 15.0, fill=(20, 32, 34, 255), outline=(112, 132, 124, 255), width=2.2)
    p.circle(bx + 28, by + 27, 10.5, fill=(30, 46, 48, 255))
    for k in range(4):
        a = k * math.pi / 2 + 0.2
        p.line([(bx + 28, by + 27), (bx + 28 + math.cos(a) * 9.5, by + 27 + math.sin(a) * 9.5)], (92, 112, 108, 255), 3.0)
    p.circle(bx + 28, by + 27, 3.0, fill=(126, 142, 134, 255))
    for k in range(5):
        p.line([(bx + 54, by + 12 + k * 6), (bx + 78, by + 12 + k * 6)], (34, 50, 52, 255), 2.4)
    for k in range(2):
        p.line([(bx + bw - 6, by + 18 + k * 12), (bx + bw + 8, by + 12 + k * 12), (bx + 28, by + 4)], (26, 40, 42, 255), 3.0)
    # 天窗
    kx, ky, kw, kh = x + 152, y + 124, 74, 50
    p.rrect(kx - 3, ky - 3, kw + 6, kh + 6, 4, fill=(58, 76, 74, 255), outline=OUT, width=1.8)
    for ix in range(2):
        for iy in range(2):
            p.rrect(kx + ix * (kw / 2 + 1), ky + iy * (kh / 2 + 1), kw / 2 - 2, kh / 2 - 2, 2, fill=(156, 124, 72, 255))
            p.rrect(kx + ix * (kw / 2 + 1) + 3, ky + iy * (kh / 2 + 1) + 3, kw / 2 - 8, kh / 2 - 8, 1.5, fill=(226, 176, 102, 255))
    p.line([(kx + 4, ky + 5), (kx + 30, ky + 5)], (255, 234, 182, 255), 1.8)
    # 天线 + 红色航标
    p.rrect(x + 18, y + 26, 10, 10, 2, fill=(48, 62, 60, 255), outline=OUT, width=1.4)
    p.line([(x + 23, y + 28), (x + 16, y + 10)], (92, 106, 100, 255), 2.2)
    p.circle(x + 16, y + 9, 3.0, fill=(255, 96, 78, 255), outline=(30, 20, 20, 255), width=1.2)
    p.circle(x + 15.2, y + 8.2, 1.1, fill=(255, 220, 190, 255))
    # 检修口
    p.rrect(x + w - 60, ry1 - 38, 38, 26, 3, fill=(40, 56, 58, 255), outline=(24, 36, 38, 255), width=1.8)
    p.line([(x + w - 55, ry1 - 33), (x + w - 32, ry1 - 33)], (102, 120, 114, 255), 1.8)
    p.line([(x + w - 55, ry1 - 29), (x + w - 32, ry1 - 29)], (72, 88, 86, 255), 1.4)
    # 正面（南立面）：窗 + 门 + 基座
    fy = ry1
    p.rect(x + 4, fy, w - 8, fh - 4, fill=(28, 44, 47, 255))
    p.rect(x + 4, fy, w - 8, 3.5, fill=(74, 96, 94, 255))
    p.rect(x + 4, y + h - 6, w - 8, 3, fill=(56, 72, 68, 255))
    wins = [(x + 18, True, 46), (x + 80, False, 46), (x + 142, True, 46), (x + 204, False, 46)]
    for wx, lit, ww in wins:
        p.rrect(wx, fy + 7, ww, 13, 2, fill=(18, 28, 32, 255), outline=(78, 96, 90, 255), width=1.6)
        if lit:
            p.rrect(wx + 2, fy + 9, ww - 4, 9, 1.5, fill=(255, 208, 128, 255))
            p.rrect(wx + ww * 0.5 - 1, fy + 9, 2, 9, 0.6, fill=(74, 52, 30, 255))
            p.rect(wx + 5, fy + 10.5, ww * 0.36, 2.4, fill=(255, 240, 204, 255))
        else:
            p.rrect(wx + 2, fy + 9, ww - 4, 9, 1.5, fill=(32, 58, 66, 255))
            p.line([(wx + 6, fy + 16), (wx + 18, fy + 10)], (64, 96, 102, 255), 1.6)
    # 入口门 + 雨棚
    dx0 = x + w - 70
    p.rrect(dx0, fy + 4, 44, fh - 6, 3, fill=(12, 26, 30, 255), outline=(86, 104, 96, 255), width=2.0)
    p.rrect(dx0 + 5, fy + 8, 16, 15, 2, fill=(226, 180, 106, 255))
    p.rrect(dx0 + 24, fy + 8, 15, 15, 2, fill=(40, 64, 68, 255))
    p.rect(dx0 - 6, fy - 1, 56, 5, fill=(226, 176, 84, 255))
    p.rect(dx0 + 2, fy + 11, 3, 9, fill=(90, 70, 38, 255))
    p.rect(dx0 + 41, fy + 11, 3, 9, fill=(90, 70, 38, 255))
    # 外墙落水管 + 污渍
    p.line([(x + 6.5, y + 10), (x + 6.5, y + h - 6)], (22, 34, 36, 255), 3.0)
    p.line([(x + 7.8, y + 10), (x + 7.8, y + h - 6)], (82, 100, 96, 255), 1.0)
    p.line([(x + 14, fy + 26), (x + 20, fy + 26), (x + 23, y + h - 7)], (46, 36, 28, 255), 2.6)


def draw_generator(p, s, rng):
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    # 撬装底座
    p.rrect(x, y, w, h, 6, fill=(20, 34, 32, 255), outline=OUT, width=2.2)
    # 机壳
    p.rrect(x + 4, y + 4, w - 8, h - 14, 5, fill=(38, 58, 50, 255), outline=OUT, width=2.0)
    p.rrect(x + 4, y + 4, w - 8, h - 30, 5, fill=(64, 90, 74, 255), outline=OUT, width=2.0)
    p.line([(x + 11, y + 6.4), (x + w - 11, y + 6.4)], (128, 154, 126, 255), 2.2)
    # 顶部散热百叶
    for k in range(5):
        p.rrect(x + 12, y + 13 + k * 5.4, 34, 3.2, 1.2, fill=(24, 38, 34, 255))
        p.line([(x + 13, y + 16.6 + k * 5.4), (x + 45, y + 16.6 + k * 5.4)], (92, 116, 96, 255), 1.0)
    # 排气 / 散热风扇罩
    p.circle(x + w - 20, y + 24, 13, fill=(20, 32, 32, 255), outline=(92, 108, 96, 255), width=2.0)
    for k in range(3):
        p.line([(x + w - 20, y + 13), (x + w - 20, y + 35)], (58, 74, 68, 255), 2.0)
        p.line([(x + w - 31, y + 24), (x + w - 9, y + 24)], (58, 74, 68, 255), 2.0)
    p.circle(x + w - 20, y + 24, 3.4, fill=(140, 148, 128, 255))
    # 控制面板
    p.rrect(x + 10, y + 42, 28, 22, 3, fill=(20, 32, 34, 255), outline=(78, 96, 88, 255), width=1.4)
    p.circle(x + 17, y + 49, 2.2, fill=(116, 244, 170, 255))
    p.circle(x + 25, y + 49, 2.2, fill=(255, 190, 96, 255))
    p.rect(x + 14, y + 55, 20, 4.5, fill=(70, 86, 78, 255))
    p.rect(x + 24, y + 55, 5, 4.5, fill=(238, 184, 86, 255))
    # 警示牌 + 编号
    p.rrect(x + 44, y + 42, 20, 14, 2, fill=(238, 184, 86, 255), outline=OUT, width=1.4)
    p.poly([(x + 54, y + 44), (x + 60, y + 54), (x + 48, y + 54)], fill=(28, 28, 24, 255))
    p.text(x + 54, y + 50.2, "!", 8, (238, 184, 86, 255), bold=True)
    p.text(x + 54, y + 64, "GEN-03", 7.6, (198, 208, 184, 255))
    # 前立面（下）
    fy = y + h - 24
    p.rect(x + 6, fy, w - 12, 22, fill=(28, 44, 38, 255))
    p.rect(x + 6, fy, w - 12, 2.4, fill=(98, 118, 98, 255))
    for k in range(5):
        p.line([(x + 13 + k * 8, fy + 6), (x + 13 + k * 8, fy + 18)], (14, 24, 22, 255), 3.0)
    p.rect(x + w - 26, fy + 7, 16, 8, fill=(238, 184, 86, 255))
    for k in range(2):
        p.line([(x + w - 25 + k * 5, fy + 14), (x + w - 19 + k * 5, fy + 8)], (28, 30, 26, 255), 2.2)
    # 排气烟囱
    p.rrect(x + w - 18, y - 2, 12, 16, 3, fill=(48, 58, 56, 255), outline=OUT, width=1.8)
    p.circle(x + w - 12, y + 3, 4.6, fill=(18, 24, 24, 255), outline=(102, 112, 100, 255), width=1.4)
    p.circle(x + w - 13, y + 2, 1.8, fill=(160, 120, 74, 255))
    # 输出电缆（接到调度中心）
    pts = [(x, y + 70), (x - 10, y + 76), (x - 22, y + 72), (x - 34, y + 80), (x - 40, y + 84)]
    p.line(pts, (12, 20, 20, 255), 4.8, cap=True)
    p.line(pts, (70, 76, 62, 255), 2.0, cap=True)
    p.rrect(x - 46, y + 80, 10, 10, 2, fill=(238, 184, 86, 255), outline=OUT, width=1.4)


def crate(p, x, y, w, h, seed, style="wood", tape=None, label=None, straps=False, marks=True):
    rng = random.Random(seed)
    pal = CRATE_STYLE[style]
    top, hi, lo, side = pal["top"], pal["hi"], pal["lo"], pal["side"]
    side_h = min(9.0, max(5.0, h * 0.18))
    p.rrect(x, y, w, h, 3, fill=side, outline=OUT, width=1.8)
    p.rrect(x, y, w, h - side_h, 2.6, fill=top, outline=OUT, width=1.8)
    th = h - side_h
    if style in ("wood", "steel"):
        n = max(2, int(w // 13))
        for i in range(1, n):
            lx = x + i * w / n
            p.line([(lx, y + 2.5), (lx, y + th - 2.0)], lo + (255,), 1.6)
            p.line([(lx + 1.3, y + 2.5), (lx + 1.3, y + th - 2.0)], hi + (255,), 1.0)
        if w > 42 and h > 42:
            p.line([(x + 5, y + th - 5), (x + w - 6, y + 5)], lo + (255,), 2.0)
            p.line([(x + 5, y + th - 6.6), (x + w - 6, y + 3.4)], hi + (255,), 1.1)
        for cx0, cy0 in ((x + 4, y + 4), (x + w - 6, y + 4), (x + 4, y + th - 6), (x + w - 6, y + th - 6)):
            p.circle(cx0 + 1, cy0 + 1, 1.2, fill=lo + (255,))
    else:
        n = max(2, int(h // 13))
        for i in range(1, n):
            ly = y + i * th / n
            p.line([(x + 2.5, ly), (x + w - 2.5, ly)], lo + (255,), 1.4)
            p.line([(x + 2.5, ly + 1.2), (x + w - 2.5, ly + 1.2)], hi + (255,), 0.9)
    p.line([(x + 3.4, y + 2.4), (x + w - 3.4, y + 2.4)], hi + (255,), 1.8)
    if tape is not None:
        tc = (208, 180, 120) if tape == "tan" else tape
        tw = min(10.0, w * 0.22)
        p.rect(x + w * 0.5 - tw * 0.5, y + 0.8, tw, th - 1.6, fill=tc + (255,))
        p.line([(x + w * 0.5 - tw * 0.5 + 1.2, y + 2), (x + w * 0.5 - tw * 0.5 + 1.2, y + th - 2)], mix(tc, (255, 255, 255), 0.35) + (255,), 1.0)
    if straps:
        for ox in (w * 0.26, w * 0.74):
            p.rect(x + ox - 2.2, y + 0.6, 4.4, th - 1.2, fill=(32, 38, 36, 255))
            p.rect(x + ox - 1.2, y + 1.6, 1.4, th - 3.2, fill=(104, 108, 96, 255))
    if label is not None:
        lx, ly = x + w * 0.5 - min(16, w * 0.28), y + th * 0.52
        lw, lh = min(32, w * 0.56), min(15, th * 0.34)
        p.rrect(lx, ly, lw, lh, 1.6, fill=(222, 214, 190, 255), outline=(70, 62, 46, 255), width=1.0)
        p.line([(lx + 3, ly + 4), (lx + lw - 5, ly + 4)], (70, 62, 46, 255), 1.4)
        p.line([(lx + 3, ly + 7.5), (lx + lw - 10, ly + 7.5)], (92, 82, 60, 255), 1.2)
        p.rect(lx + 3, ly + lh - 4.5, lw * 0.4, 2.6, fill=(214, 158, 62, 255))
    if marks:
        if style in ("wood", "card"):
            p.text(x + w - 9, y + th - 8, "↑", 9.5, lo + (255,), bold=True)
        elif style == "olive":
            p.rect(x + 6, y + th - 11, 14, 5, fill=(232, 180, 84, 255))
        elif style == "teal":
            p.rect(x + 6, y + 6, 12, 4, fill=(240, 198, 112, 255))
    fy = y + th
    for i in range(max(2, int(w // 16))):
        p.line([(x + 5 + i * 16, fy + 2), (x + 5 + i * 16, y + h - 2)], mix(side, (0, 0, 0), 0.25) + (255,), 1.6)
    p.line([(x + 3, fy + 0.8), (x + w - 3, fy + 0.8)], mix(side, (150, 150, 130), 0.32) + (255,), 1.0)
    if w > 36 and h > 30:
        for _ in range(2):
            gx = rng.uniform(x + 8, x + w - 10)
            gy = rng.uniform(y + 8, y + th - 8)
            p.ellipse(gx, gy, rng.uniform(2, 5), rng.uniform(1.4, 3), fill=mix(top, lo, 0.5) + (255,))


def draw_crates(p, s, rng):
    x = s["x"]
    if x == 610:   # crates_office 110x80
        crate(p, 610, 558, 92, 22, 1101, "card", tape="tan", label=False)
        crate(p, 610, 500, 74, 62, 1102, "wood", label=True)
        crate(p, 672, 546, 48, 34, 1103, "card", tape=(196, 168, 110), label=True)
        crate(p, 688, 500, 32, 46, 1104, "olive")
    elif x == 1830:  # crates_wh 80x80
        crate(p, 1872, 520, 38, 44, 1201, "card", tape="tan", label=True)
        crate(p, 1830, 520, 40, 40, 1202, "wood", label=False)
        crate(p, 1830, 562, 44, 38, 1203, "olive")
        crate(p, 1876, 566, 34, 34, 1204, "wood", tape=None, label=False)
    else:          # crate_se 100x90
        crate(p, 2120, 1330, 56, 56, 1301, "wood", straps=True, label=True)
        crate(p, 2178, 1330, 42, 46, 1302, "card", tape="tan", label=True)
        crate(p, 2130, 1388, 62, 32, 1303, "wood", marks=False)
        crate(p, 2196, 1386, 24, 34, 1304, "teal")


def draw_pallet_stack(p, x, y, w, h, seed, load="boxes", palette=None):
    rng = random.Random(seed)
    p.rrect(x, y, w, h, 3, fill=(58, 42, 26, 255), outline=OUT, width=1.8)
    side_h = 7.0
    p.rrect(x, y, w, h - side_h, 2.5, fill=(124, 94, 56, 255), outline=OUT, width=1.6)
    n = max(4, int(w // 12))
    for i in range(n):
        bx = x + 3 + i * (w - 6) / n
        bw = (w - 6) / n - 2.2
        p.rrect(bx, y + 2.5, bw, h - side_h - 5, 1.2, fill=mix((150, 116, 70), (104, 78, 46), (i % 2) * 0.5 + rng.uniform(-0.2, 0.2)) + (255,))
        p.line([(bx + 1, y + 4), (bx + 1, y + h - side_h - 4)], (186, 150, 96, 255), 1.0)
    for k in range(3):
        p.line([(x + 4, y + 6 + k * (h - side_h - 12) / 2), (x + w - 4, y + 6 + k * (h - side_h - 12) / 2)], (66, 48, 28, 255), 2.6)
    fy = y + h - side_h
    for i in range(int(w // 16)):
        p.line([(x + 6 + i * 16, fy + 2), (x + 6 + i * 16, y + h - 2)], (40, 30, 20, 255), 2.8)
    p.line([(x + 3, y + h - 2.2), (x + w - 3, y + h - 2.2)], (10, 16, 16, 255), 1.8)
    if load == "empty":
        return
    ix, iy, iw, ih = x + 7, y + 6, w - 14, h - side_h - 12
    if load == "wrap":
        p.rrect(ix - 2, iy - 1, iw + 4, ih + 2, 4, fill=(72, 104, 102, 255), outline=OUT, width=1.8)
        p.rrect(ix + 1, iy + 2, iw - 2, ih - 4, 3, fill=(98, 132, 126, 255))
        for k in range(2):
            p.line([(ix + 4, iy + 10 + k * (ih * 0.42)), (ix + iw - 4, iy + 10 + k * (ih * 0.42))], (62, 94, 92, 255), 2.2)
        p.line([(ix + iw * 0.5, iy + 3), (ix + iw * 0.5, iy + ih - 3)], (62, 94, 92, 255), 2.4)
        for k in range(4):
            sx = ix + 8 + k * (iw - 16) / 3
            p.line([(sx, iy + 6), (sx + 14, iy + 6), (sx + 5, iy + ih - 8)], (160, 190, 180, 255), 1.5)
            p.line([(sx + 26, iy + 8), (sx + 36, iy + 16)], (214, 228, 214, 255), 2.0)
        p.rrect(ix - 2, iy - 1, iw + 4, ih + 2, 4, outline=(46, 70, 72, 255), width=2.0)
        for ox in (0.24, 0.74):
            p.rect(ix + iw * ox - 2.2, iy - 2, 4.4, ih + 4, fill=(48, 50, 44, 255))
            p.rect(ix + iw * ox - 1.2, iy - 1, 1.4, ih + 2, fill=(148, 140, 112, 255))
        p.rrect(ix + iw * 0.5 - 17, iy + ih * 0.5 - 8, 34, 15, 2, fill=(224, 214, 190, 255))
        p.text(ix + iw * 0.5, iy + ih * 0.5 - 0.5, "ZC-03", 9, (52, 46, 34, 255), bold=True)
    else:
        pal = palette or [(156, 128, 86), (146, 118, 78), (164, 136, 92), (120, 104, 70)]
        if iw >= 56:
            c1w, c1h = iw * 0.52, ih * 0.54
            c2w, c2h = iw - c1w - 3, ih * 0.48
            c3h = ih - c1h - 3
            crate(p, ix, iy, c1w, c1h, seed + 1, "card", tape="tan", label=True)
            crate(p, ix + c1w + 3, iy, c2w, c2h, seed + 2, "wood", label=False)
            crate(p, ix, iy + c1h + 3, iw, c3h, seed + 3, "card", tape=(204, 176, 116), label=True)
            crate(p, ix + c2w * 0.42, iy + c2h + 3, c2w * 0.6, min(c3h, 26), seed + 4, "olive")
        else:
            crate(p, ix, iy, iw, ih * 0.56, seed + 1, "card", tape="tan", label=True)
            crate(p, ix, iy + ih * 0.56 + 3, iw, ih * 0.44 - 3, seed + 2, "wood")
    p.rect(x + 3, y + h - side_h + 2.5, 10, 3, fill=(232, 180, 84, 255))
    p.rect(x + w - 13, y + h - side_h + 2.5, 10, 3, fill=(232, 180, 84, 255))


def draw_pallets(p, s, rng):
    x = s["x"]
    if x == 1080:    # pallets_n 160x130
        draw_pallet_stack(p, 1082, 190, 74, 118, 1401, "boxes")
        draw_pallet_stack(p, 1164, 190, 74, 118, 1402, "wrap")
    elif x == 520:   # pallets_sw 130x84
        draw_pallet_stack(p, 522, 1382, 60, 80, 1411, "boxes")
        draw_pallet_stack(p, 588, 1382, 60, 80, 1412, "wrap")
    else:            # pallets_se 180x100
        draw_pallet_stack(p, 1702, 1392, 82, 92, 1421, "boxes")
        draw_pallet_stack(p, 1792, 1392, 82, 92, 1422, "wrap")
        p.rrect(1712, 1384, 60, 8, 2, fill=(134, 102, 62, 255), outline=OUT, width=1.4)
        p.rrect(1802, 1384, 60, 8, 2, fill=(134, 102, 62, 255), outline=OUT, width=1.4)


def draw_bin(p, s, seed, body, rim, accent):
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    rng = random.Random(seed)
    top_h = h - 26
    p.rrect(x, y, w, h, 6, fill=mix(body, (0, 0, 0), 0.38) + (255,), outline=OUT, width=2.2)
    p.rrect(x, y, w, top_h, 6, fill=body + (255,), outline=OUT, width=2.2)
    p.rrect(x + 4, y + 4, w - 8, top_h - 8, 4, fill=rim + (255,), outline=OUT, width=1.8)
    p.rrect(x + 9, y + 9, w - 18, top_h - 18, 3, fill=(11, 20, 22, 255))
    for _ in range(4):
        gx = rng.uniform(x + 24, x + w - 24)
        gy = rng.uniform(y + 22, y + top_h - 22)
        gr = rng.uniform(9, 15)
        p.ellipse(gx, gy, gr, gr * 0.8, fill=mix((26, 34, 36), (46, 56, 54), rng.random()) + (255,))
        p.ellipse(gx - 2.5, gy - 2.5, gr * 0.42, gr * 0.3, fill=(72, 86, 82, 255))
        p.circle(gx + 2, gy - gr * 0.6, 2.2, fill=(58, 70, 66, 255))
    for _ in range(3):
        gx = rng.uniform(x + 26, x + w - 32)
        gy = rng.uniform(y + 24, y + top_h - 26)
        p.poly([(gx, gy), (gx + 18, gy + 3), (gx + 14, gy + 13), (gx - 3, gy + 9)], fill=mix((146, 118, 76), (182, 154, 104), rng.random()) + (255,), outline=(48, 38, 24, 255), width=1.0)
    for _ in range(5):
        gx = rng.uniform(x + 16, x + w - 18)
        gy = rng.uniform(y + 16, y + top_h - 16)
        p.ellipse(gx, gy, rng.uniform(2, 4), rng.uniform(1.2, 2.4), fill=rng.choice([(206, 198, 170), (154, 148, 120), (226, 220, 196)]) + (255,))
    p.line([(x + 10, y + 2.4), (x + w - 10, y + 2.4)], mix(body, (255, 250, 230), 0.42) + (255,), 2.2)
    p.line([(x + 2.4, y + 10), (x + 2.4, y + top_h - 8)], mix(body, (255, 250, 230), 0.28) + (255,), 1.8)
    fy = y + top_h
    p.rect(x + 3, fy, w - 6, h - top_h - 3, fill=mix(body, (0, 0, 0), 0.34) + (255,))
    for i in range(int((w - 10) // 12)):
        p.line([(x + 9 + i * 12, fy + 3), (x + 9 + i * 12, y + h - 5)], mix(body, (0, 0, 0), 0.56) + (255,), 2.2)
        p.line([(x + 10.6 + i * 12, fy + 3), (x + 10.6 + i * 12, y + h - 5)], mix(body, (160, 180, 170), 0.24) + (255,), 1.0)
    p.rect(x + 12, fy + 7, 34, 7, fill=accent + (255,))
    for k in range(3):
        p.line([(x + 13 + k * 9, fy + 13), (x + 20 + k * 9, fy + 8)], (28, 30, 26, 255), 2.6)
    p.text(x + w - 26, fy + 13, "03", 14, mix(body, (240, 234, 212), 0.72) + (255,), bold=True)
    p.circle(x + 16, y + h - 6, 6.0, fill=(12, 18, 20, 255), outline=(58, 68, 64, 255), width=1.4)
    p.circle(x + w - 16, y + h - 6, 6.0, fill=(12, 18, 20, 255), outline=(58, 68, 64, 255), width=1.4)
    p.line([(x + 4, y + h - 2.4), (x + w - 4, y + h - 2.4)], (8, 14, 15, 255), 2.0)
    for _ in range(3):
        rx = rng.uniform(x + 12, x + w - 16)
        p.line([(rx, fy + 18), (rx + rng.uniform(-2, 2), y + h - 6)], (92, 58, 34, 255), rng.uniform(1.6, 2.6))


def draw_barrier(p, s, seed):
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    fh = 13
    p.rrect(x, y, w, h, 6, fill=(30, 38, 38, 255), outline=OUT, width=2.2)
    p.rrect(x, y, w, h - fh, 6, fill=(118, 126, 112, 255), outline=OUT, width=2.0)
    p.rrect(x + 3, y + 3, w - 6, h - fh - 6, 4, fill=(138, 146, 130, 255))
    p.line([(x + 12, y + 5), (x + w - 12, y + 5)], (188, 194, 172, 255), 2.2)
    p.rrect(x + 38, y + 8, w - 76, 14, 2, fill=(24, 28, 26, 255))
    diag_hatch(p, x + 39, y + 9, w - 78, 12, (238, 184, 86, 255), 13, 4.4, 0.9)
    for rx in (x + 9, x + w - 25):
        p.rrect(rx, y + 8, 16, 12, 2.5, fill=(252, 190, 88, 255), outline=OUT, width=1.6)
        p.rect(rx + 3, y + 10.2, 10, 3.0, fill=(255, 238, 190, 255))
    fy = y + h - fh
    p.rect(x + 4, fy, w - 8, fh - 3, fill=(24, 28, 26, 255))
    diag_hatch(p, x + 4, fy, w - 8, fh - 3, (236, 182, 84, 255), 16, 4.6, 0.9)
    p.rect(x + 2, fy, 14, fh - 4, fill=(54, 62, 58, 255))
    p.rect(x + w - 16, fy, 14, fh - 4, fill=(54, 62, 58, 255))
    p.line([(x + 4, y + h - 2.4), (x + w - 4, y + h - 2.4)], (8, 14, 15, 255), 2.0)
    rng = random.Random(seed)
    for _ in range(4):
        gx = rng.uniform(x + 12, x + w - 12)
        gy = rng.uniform(y + 18, y + h - fh - 5)
        p.ellipse(gx, gy, rng.uniform(3, 8), rng.uniform(1.6, 3.2), fill=(104, 112, 100, 255))


def draw_rack(p, x, y, w, h, seed, style="general"):
    rng = random.Random(seed)
    frame = (62, 78, 80, 255)
    beam = (108, 124, 120, 255)
    p.rrect(x, y, w, h, 3, fill=(28, 38, 40, 255), outline=OUT, width=2.2)
    p.rect(x + 4, y + 4, w - 8, h - 8, fill=(22, 30, 31, 255))
    bay = 72.0
    nb = max(2, int(round(w / bay)))
    posts = [x + 3 + i * (w - 12) / nb for i in range(nb + 1)]
    if style == "loot":
        palettes = [("teal", (26, 66, 64)), ("olive", (58, 66, 44)), ("steel", (58, 68, 68)), ("card", (110, 90, 56))]
    else:
        palettes = [("card", (132, 108, 70)), ("wood", (124, 92, 54)), ("olive", (74, 82, 54)), ("teal", (44, 84, 82))]
    for bi in range(nb):
        lx = posts[bi] + 7
        rx_ = posts[bi + 1] - 1
        cw = rx_ - lx
        p.rect(lx, y + 5, cw, h - 10, fill=(30, 38, 36, 255))
        p.rect(lx, y + 5, cw, 3, fill=(52, 62, 58, 255))
        p.rect(lx, y + h - 9, cw, 3, fill=(44, 52, 48, 255))
        n_items = 2 if cw > 48 else 1
        for k in range(n_items):
            gap = 2.0
            iw = (cw - gap * (n_items - 1)) / n_items
            ix = lx + k * (iw + gap)
            name, col = palettes[(bi * 2 + k + seed) % len(palettes)]
            ih = h - 22 - rng.uniform(0, 5)
            iy = y + 8 + (h - 22 - ih) * 0.5
            hi = mix(col, (240, 226, 180), 0.34)
            lo = mix(col, (0, 0, 0), 0.34)
            p.rrect(ix, iy, iw, ih, 2.2, fill=lo + (255,), outline=OUT, width=1.4)
            p.rrect(ix, iy, iw, ih - 5, 2.0, fill=col + (255,), outline=OUT, width=1.4)
            if name in ("card", "wood"):
                p.rect(ix + iw * 0.5 - 3, iy + 1.5, 6, ih - 7.5, fill=(206, 178, 120, 255))
                p.line([(ix + 4, iy + ih * 0.45), (ix + iw - 4, iy + ih * 0.45)], lo + (255,), 1.2)
                p.rrect(ix + 5, iy + ih * 0.5, min(20, iw - 10), 8, 1.2, fill=(218, 210, 186, 255))
                p.line([(ix + 7, iy + ih * 0.5 + 2.6), (ix + 7 + min(10, iw - 15), iy + ih * 0.5 + 2.6)], (74, 66, 50, 255), 1.0)
            elif name == "teal":
                p.rect(ix + 4, iy + 5, iw - 8, 5, fill=(230, 190, 100, 255))
                p.text(ix + iw * 0.5, iy + ih * 0.56, "ZC", 8.5, (214, 228, 212, 255), bold=True)
            elif name == "olive":
                p.rect(ix + 4, iy + ih - 12, 14, 5, fill=(234, 188, 96, 255))
                p.line([(ix + 4, iy + 5), (ix + iw - 4, iy + 5)], hi + (255,), 1.8)
            else:
                for kk in range(3):
                    p.line([(ix + 5, iy + 7 + kk * 5), (ix + iw - 5, iy + 7 + kk * 5)], hi + (255,), 1.8)
                p.rect(ix + 4, iy + 4, 10, 4, fill=(238, 186, 90, 255))
            p.line([(ix + 2.6, iy + 2.0), (ix + iw - 2.6, iy + 2.0)], hi + (255,), 1.5)
        code = ("S%02d" if style == "loot" else "A%02d") % (bi + 1)
        p.rrect(posts[bi] + 9, y + h - 12.5, 21, 8.5, 1.4, fill=(238, 228, 196, 255))
        p.text(posts[bi] + 19.5, y + h - 8.2, code, 6.6, (44, 42, 34, 255), bold=True)
    for px in posts:
        p.rrect(px, y + 1.5, 7, h - 3, 1.8, fill=frame, outline=OUT, width=1.4)
        p.line([(px + 2, y + 4), (px + 2, y + h - 4)], mix(frame, (255, 248, 220), 0.34) + (255,), 1.4)
    p.rect(x + 3, y + 1.5, w - 6, 6.5, fill=beam)
    p.rect(x + 3, y + 1.5, w - 6, 2.0, fill=(160, 174, 164, 255))
    p.line([(x + 4, y + 8), (x + w - 4, y + 8)], OUT, 1.6)
    p.line([(x + 4, y + h - 2.2), (x + w - 4, y + h - 2.2)], (6, 12, 13, 255), 1.8)
    p.rect(x + w - 12, y + 10, 8, h - 20, fill=(232, 178, 82, 255))
    for k in range(int((h - 20) // 9)):
        p.line([(x + w - 11, y + 15 + k * 9), (x + w - 5, y + 11 + k * 9)], (28, 30, 26, 255), 2.4)


def draw_solid(p, s, rng):
    kind = s["kind"]
    if kind == "container":
        draw_container(p, s, rng)
    elif kind == "trailer":
        draw_trailer(p, s, rng)
    elif kind == "truck":
        draw_truck(p, s, rng)
    elif kind == "forklift":
        draw_forklift(p, s, rng)
    elif kind == "office":
        draw_office(p, s, rng)
    elif kind == "generator":
        draw_generator(p, s, rng)
    elif kind == "crates":
        draw_crates(p, s, rng)
    elif kind == "pallets":
        draw_pallets(p, s, rng)
    elif kind == "bin":
        if s["id"] == "bin_1":
            draw_bin(p, s, 1501, (44, 84, 86), (98, 130, 124), (238, 184, 86))
        else:
            draw_bin(p, s, 1502, (74, 82, 62), (116, 120, 92), (238, 184, 86))
    elif kind == "barrier":
        draw_barrier(p, s, 1601 if s["id"] == "barrier_1" else 1602)
    elif kind == "rack":
        if s["id"] == "rack_loot":
            draw_rack(p, s["x"], s["y"], s["w"], s["h"], 1702, "loot")
        else:
            draw_rack(p, s["x"], s["y"], s["w"], s["h"], 1701, "general")


# ----------------------------------------------------------------------------
# 仓库墙体 / 路灯 / 信标 / 小道具
# ----------------------------------------------------------------------------

def wall_h(p, x, y, w, h, face_h, seed, hazard_ranges=()):
    rng = random.Random(seed)
    cap_h = h - face_h
    p.rrect(x, y, w, h, 2, fill=(42, 56, 56, 255), outline=OUT, width=2.4)
    p.rect(x + 1.6, y + 1.6, w - 3.2, cap_h - 1.6, fill=(74, 90, 88, 255))
    for _ in range(max(2, int(w // 80))):
        gx = rng.uniform(x + 18, x + w - 34)
        gw = rng.uniform(22, 64)
        p.ellipse(gx, y + cap_h * 0.52 + rng.uniform(-4, 4), gw * 0.5, cap_h * 0.24,
                  fill=mix((74, 90, 88), (52, 68, 68), rng.uniform(0.3, 0.8)) + (255,))
    # 顶缘高光 / 内沿线
    p.line([(x + 5, y + 2.4), (x + w - 5, y + 2.4)], (142, 158, 148, 255), 2.2)
    p.line([(x + 2.6, y + 6), (x + 2.6, y + cap_h - 2)], (112, 128, 120, 255), 1.6)
    p.line([(x + 4, y + cap_h - 0.9), (x + w - 4, y + cap_h - 0.9)], (24, 34, 34, 255), 1.8)
    # 分缝 + 螺栓
    jx = x + 46
    while jx < x + w - 20:
        p.line([(jx, y + 4), (jx, y + cap_h - 2)], (38, 52, 52, 255), 2.4)
        p.line([(jx + 1.6, y + 4), (jx + 1.6, y + cap_h - 2)], (108, 124, 116, 255), 1.0)
        p.circle(jx + 10.5, y + 8, 1.5, fill=(38, 50, 50, 255))
        p.circle(jx + 10.5, y + cap_h - 6, 1.5, fill=(38, 50, 50, 255))
        jx += 92
    # 面层（朝室内 / 朝路）
    p.rect(x + 2, y + cap_h, w - 4, face_h - 2, fill=(42, 56, 56, 255))
    for i in range(int(w // 17) + 1):
        bx = x + 12 + i * 17
        if bx < x + w - 8:
            p.line([(bx, y + cap_h + 3), (bx, y + h - 4)], (22, 32, 34, 255), 2.2)
            p.line([(bx + 1.8, y + cap_h + 3), (bx + 1.8, y + h - 4)], (72, 88, 86, 255), 1.0)
    p.line([(x + 4, y + cap_h + 1.2), (x + w - 4, y + cap_h + 1.2)], (100, 116, 110, 255), 1.4)
    # 顶面线槽
    for seg in range(0, int(w - 30), 170):
        sx0 = x + 16 + seg
        sx1 = min(x + w - 16, sx0 + 150)
        p.line([(sx0, y + cap_h - 7.5), (sx1, y + cap_h - 7.5)], (26, 40, 42, 255), 3.0)
        p.line([(sx0, y + cap_h - 8.6), (sx1, y + cap_h - 8.6)], (94, 110, 104, 255), 1.0)
        p.rrect(sx0 - 5, y + cap_h - 11.5, 9, 9, 2, fill=(88, 102, 96, 255), outline=OUT, width=1.2)
    # 裂缝 / 磨损
    if w > 120:
        draw_crack(p, x + w * 0.26, y + 9, 0.75, 34, seed + 5, (42, 56, 56, 255), (106, 122, 114, 255), 1.6, 1)
        draw_crack(p, x + w * 0.72, y + cap_h - 4, -0.8, 28, seed + 6, (42, 56, 56, 255), (106, 122, 114, 255), 1.4, 1)
    for _ in range(max(1, int(w // 150))):
        gx = rng.uniform(x + 16, x + w - 24)
        p.line([(gx, y + cap_h - 5), (gx + rng.uniform(8, 24), y + cap_h - 12)], (54, 68, 66, 255), 1.8)
    # 黄黑警示带（门垛 / 可破坏墙端）
    for (hx0, hx1) in hazard_ranges:
        p.rect(hx0, y + cap_h, hx1 - hx0, face_h - 2, fill=(24, 28, 25, 255))
        diag_hatch(p, hx0, y + cap_h, hx1 - hx0, face_h - 2, (238, 184, 84, 255), 10, 4.4, 0.92)
        p.line([(hx0, y + cap_h + 1.2), (hx1, y + cap_h + 1.2)], (252, 214, 132, 255), 1.4)


def wall_v(p, x, y, w, h, face_w, face_side, seed):
    rng = random.Random(seed)
    if face_side == "right":
        cap_x, cap_w = x, w - face_w
        face_x = x + cap_w
    else:
        face_x = x
        cap_x, cap_w = x + face_w, w - face_w
    p.rrect(x, y, w, h, 2, fill=(42, 56, 56, 255), outline=OUT, width=2.4)
    p.rect(cap_x + 1.4, y + 1.4, cap_w - 2.0, h - 3.2, fill=(74, 90, 88, 255))
    for _ in range(max(2, int(h // 80))):
        gy = rng.uniform(y + 20, y + h - 34)
        gh = rng.uniform(22, 60)
        p.ellipse(cap_x + cap_w * 0.5 + rng.uniform(-4, 4), gy, cap_w * 0.26, gh * 0.5,
                  fill=mix((74, 90, 88), (52, 68, 68), rng.uniform(0.3, 0.8)) + (255,))
    # 高光边（靠外一侧）
    hx = cap_x + 3.4 if face_side == "right" else cap_x + cap_w - 3.4
    p.line([(hx, y + 5), (hx, y + h - 5)], (142, 158, 148, 255), 2.2)
    p.line([(cap_x + 1.4, y + 5), (cap_x + 1.4, y + h - 5)], (112, 128, 120, 255), 1.4)
    p.line([(cap_x + cap_w - 1.4, y + 5), (cap_x + cap_w - 1.4, y + h - 5)], (112, 128, 120, 255), 1.4)
    # 分缝 + 螺栓
    jy = y + 44
    while jy < y + h - 20:
        p.line([(cap_x + 4, jy), (cap_x + cap_w - 2, jy)], (38, 52, 52, 255), 2.4)
        p.line([(cap_x + 4, jy + 1.6), (cap_x + cap_w - 2, jy + 1.6)], (108, 124, 116, 255), 1.0)
        p.circle(cap_x + 9, jy + 8.5, 1.5, fill=(38, 50, 50, 255))
        p.circle(cap_x + cap_w - 7, jy + 8.5, 1.5, fill=(38, 50, 50, 255))
        jy += 92
    # 面层
    p.rect(face_x, y + 2, face_w, h - 4, fill=(42, 56, 56, 255))
    for i in range(int(h // 17) + 1):
        by = y + 12 + i * 17
        if by < y + h - 8:
            p.line([(face_x + 3, by), (face_x + face_w - 3, by)], (22, 32, 34, 255), 2.2)
            p.line([(face_x + 3, by + 1.8), (face_x + face_w - 3, by + 1.8)], (72, 88, 86, 255), 1.0)
    p.line([(face_x + 1.2, y + 5), (face_x + 1.2, y + h - 5)], (100, 116, 110, 255), 1.4)
    # 顶面线槽
    for seg in range(0, int(h - 30), 170):
        sy0 = y + 16 + seg
        sy1 = min(y + h - 16, sy0 + 150)
        p.line([(cap_x + cap_w - 7.5, sy0), (cap_x + cap_w - 7.5, sy1)], (26, 40, 42, 255), 3.0)
        p.line([(cap_x + cap_w - 8.6, sy0), (cap_x + cap_w - 8.6, sy1)], (94, 110, 104, 255), 1.0)
        p.rrect(cap_x + cap_w - 11.5, sy0 - 5, 9, 9, 2, fill=(88, 102, 96, 255), outline=OUT, width=1.2)
    draw_crack(p, cap_x + 14, y + h * 0.3, 1.35, 40, seed + 3, (42, 56, 56, 255), (106, 122, 114, 255), 1.6, 1)
    draw_crack(p, cap_x + cap_w - 16, y + h * 0.7, 1.9, 34, seed + 4, (42, 56, 56, 255), (106, 122, 114, 255), 1.4, 1)


def draw_warehouse_walls(p):
    # 竖墙（先画，顶墙压住上角）
    wall_v(p, 1500, 200, 40, 450, 9, "right", 2011)
    wall_v(p, 2280, 200, 40, 450, 9, "left", 2012)
    # 顶墙（含 “03 号仓” 顶牌）
    wall_h(p, 1500, 160, 820, 40, 10, 2013)
    # 顶牌
    sx, sy, sw, sh = 1846, 167, 150, 24
    p.rrect(sx - 2.5, sy - 2.5, sw + 5, sh + 5, 4, fill=(8, 18, 21, 255), outline=(30, 44, 46, 255), width=1.6)
    p.rrect(sx, sy, sw, sh, 3, fill=(11, 26, 29, 255), outline=(164, 134, 78, 255), width=1.8)
    p.text_spaced(sx + sw * 0.5, sy + sh * 0.5 - 0.5, "03 号仓", 15.5, (255, 214, 142, 255), 3.0, bold=True)
    for bx in (sx + 8, sx + sw - 8):
        p.circle(bx, sy + sh * 0.5, 2.0, fill=(238, 182, 86, 255))
    # 底墙（门洞两侧留 1640..1800）
    wall_h(p, 1500, 610, 140, 40, 12, 2014, hazard_ranges=[(1612, 1640)])
    wall_h(p, 1800, 610, 196, 40, 12, 2015, hazard_ranges=[(1800, 1828), (1968, 1996)])
    wall_h(p, 2160, 610, 120, 40, 12, 2016, hazard_ranges=[(2160, 2188)])
    # 室内墙脚阴影线（贴着墙根的暗色）
    p.line([(1540, 201), (1960, 201)], (40, 38, 31, 255), 2.0)
    p.line([(1540, 201), (1540, 610)], (40, 38, 31, 255), 2.0)
    # 门洞上沿（卷帘门盒 / 门楣）
    p.rrect(1638, 606, 164, 9, 3, fill=(36, 44, 42, 255), outline=OUT, width=1.8)
    p.line([(1644, 608.4), (1796, 608.4)], (122, 134, 122, 255), 1.6)
    for k in range(5):
        p.rect(1656 + k * 30, 609.2, 18, 3.0, fill=(236, 182, 86, 255))
    # 顶墙外侧的落水管 / 电箱小细节
    for px in (1560, 2210):
        p.rrect(px, 158, 18, 12, 2, fill=(46, 60, 58, 255), outline=OUT, width=1.4)
        p.line([(px + 4, 160), (px + 14, 160)], (96, 112, 106, 255), 1.4)
        p.line([(px + 9, 170), (px + 9, 204)], (20, 32, 34, 255), 3.0)
        p.line([(px + 10.2, 170), (px + 10.2, 204)], (78, 94, 90, 255), 1.0)


def draw_lamps(p):
    for i, lamp in enumerate(WORLD["lamps"]):
        x, y, r = lamp["x"], lamp["y"], lamp["r"]
        if 645 <= y <= 692:
            road_dir = 1
        elif 1128 <= y <= 1172:
            road_dir = -1
        else:
            road_dir = 0
        if road_dir != 0:
            p.circle(x + 2.2, y + 3.0, 12.5, fill=(10, 18, 20, 255))
            p.circle(x, y, 11.6, fill=(38, 52, 52, 255), outline=OUT, width=2.0)
            p.circle(x, y, 8.6, fill=(66, 82, 80, 255))
            p.arc(x, y, 8.6, 8.6, 192, 282, (136, 152, 142, 255), 2.0)
            # 黄色警示环
            for k in range(4):
                a0 = 20 + k * 90
                p.arc(x, y, 11.6, 11.6, a0, a0 + 36, (232, 178, 84, 255), 2.2)
            # 灯杆
            p.circle(x, y, 4.6, fill=(28, 40, 42, 255), outline=(96, 112, 108, 255), width=1.6)
            p.circle(x - 1.2, y - 1.2, 1.7, fill=(172, 184, 170, 255))
            # 灯臂伸向路面
            ay0 = y + road_dir * 6
            ay1 = y + road_dir * 23
            p.line([(x, ay0), (x, ay1)], (42, 54, 56, 255), 5.4, cap=True)
            p.line([(x - 1.0, ay0), (x - 1.0, ay1)], (118, 132, 126, 255), 1.4)
            # 灯头
            hy = y + road_dir * 27
            p.rrect(x - 17, hy - 8, 34, 16, 5, fill=(30, 42, 44, 255), outline=OUT, width=2.0)
            p.rrect(x - 13, hy - 5.2, 26, 10.4, 3.5, fill=(255, 212, 132, 255))
            p.rrect(x - 9, hy - 2.8, 18, 5.6, 2.2, fill=(255, 246, 214, 255))
            p.line([(x - 11, hy - 6.0), (x + 11, hy - 6.0)], (96, 110, 102, 255), 1.2)
        else:
            # 室内移动工作灯（三脚架 + 灯头）
            p.circle(x + 2.5, y + 3.5, 13.5, fill=(22, 19, 14, 255))
            for k in range(3):
                a = math.pi * 0.5 + k * 2.094
                p.line([(x, y), (x + math.cos(a) * 13, y + math.sin(a) * 13)], (58, 56, 44, 255), 2.8, cap=True)
                p.circle(x + math.cos(a) * 13, y + math.sin(a) * 13, 2.8, fill=(22, 26, 24, 255))
            p.circle(x, y, 6.6, fill=(50, 52, 44, 255), outline=OUT, width=1.8)
            p.rrect(x - 14, y - 9, 28, 18, 5, fill=(58, 60, 50, 255), outline=OUT, width=2.0)
            p.rrect(x - 11, y - 6, 22, 12, 4, fill=(255, 216, 142, 255))
            p.rrect(x - 7, y - 3.2, 14, 6.4, 2.4, fill=(255, 250, 226, 255))
            p.line([(x - 10, y - 11), (x + 10, y - 11)], (44, 46, 40, 255), 2.4, cap=True)
            # 电缆
            p.line([(x + 8, y + 8), (x + 22, y + 14), (x + 30, y + 26)], (22, 26, 24, 255), 2.4, cap=True)


def draw_beacons(p):
    # 仓门青色信标
    p.circle(1721, 649, 11.5, fill=(8, 16, 18, 255))
    p.circle(1720, 648, 9.8, fill=(28, 48, 50, 255), outline=OUT, width=2.0)
    p.circle(1720, 648, 6.4, fill=(64, 144, 146, 255))
    p.circle(1720, 648, 4.2, fill=(166, 244, 238, 255))
    p.circle(1718.8, 646.8, 1.7, fill=(255, 255, 255, 255))
    for k in range(4):
        a = 45 + k * 90
        p.arc(1720, 648, 9.8, 9.8, a, a + 28, (232, 178, 84, 255), 2.2)
    # 薄墙前的琥珀警示信标
    p.circle(1967, 649, 10.5, fill=(8, 16, 18, 255))
    p.circle(1966, 648, 9.2, fill=(46, 40, 30, 255), outline=OUT, width=2.0)
    p.circle(1966, 648, 6.2, fill=(178, 118, 46, 255))
    p.circle(1966, 648, 4.2, fill=(255, 206, 116, 255))
    p.circle(1964.8, 646.8, 1.8, fill=(255, 248, 224, 255))
    for k in range(4):
        a = 45 + k * 90
        p.arc(1966, 648, 9.2, 9.2, a, a + 28, (24, 26, 22, 255), 2.2)


def draw_cone(p, x, y, r=7.0):
    p.rrect(x - r - 1.5, y - r - 1.5, (r + 1.5) * 2, (r + 1.5) * 2, 3.5, fill=(28, 32, 30, 255), outline=OUT, width=1.6)
    p.circle(x, y, r, fill=(226, 118, 54, 255), outline=OUT, width=1.6)
    p.circle(x, y, r * 0.66, fill=(244, 150, 78, 255))
    p.circle(x, y, r * 0.42, fill=(238, 224, 194, 255))
    p.circle(x, y, r * 0.24, fill=(255, 242, 216, 255))
    p.circle(x - 1.5, y - 1.5, r * 0.18, fill=(255, 250, 232, 255))


def draw_props(p):
    # 仓门两侧防撞柱
    for bx in (1610, 1830):
        p.circle(bx + 1.8, 672.5, 6.8, fill=(10, 18, 20, 255))
        p.circle(bx, 670.5, 5.8, fill=(232, 180, 82, 255), outline=OUT, width=1.8)
        p.circle(bx, 670.5, 3.0, fill=(40, 44, 38, 255))
        p.circle(bx - 1.4, 669.0, 1.6, fill=(255, 230, 164, 255))
    # 锥桶
    draw_cone(p, 676, 724)
    draw_cone(p, 1314, 1118)
    draw_cone(p, 1510, 1114, 6.4)
    # 倒下的锥桶
    p.rrect(1540, 1126, 24, 12, 4, fill=(44, 36, 28, 255), outline=OUT, width=1.6)
    p.rrect(1543, 1128, 18, 8, 3, fill=(228, 122, 58, 255))
    p.rect(1551, 1128, 4, 8, fill=(240, 226, 196, 255))


# ----------------------------------------------------------------------------
# 阴影
# ----------------------------------------------------------------------------

def make_shadow_mask():
    sh = Image.new("L", (W, H), 0)
    d = ImageDraw.Draw(sh)

    def box(x, y, w, h, r=6, dx=5, dy=8, a=200):
        d.rounded_rectangle((int(round(x + dx)), int(round(y + dy)), int(round(x + dx + w)), int(round(y + dy + h))),
                            radius=r, fill=a)

    for s in WORLD["solids"]:
        kind = s["kind"]
        x, y, w, h = s["x"], s["y"], s["w"], s["h"]
        if kind == "warehouse_wall":
            box(x, y, w, h, 4, 5, 8, 205)
        elif kind == "container":
            box(x + 1, y + 2, w, h - 1, 6, 8, 11, 215)
        elif kind in ("office", "trailer", "truck"):
            box(x + 1, y + 2, w, h - 1, 8, 8, 11, 210)
        elif kind == "rack":
            box(x, y + 1, w, h, 4, 5, 8, 190)
        elif kind == "barrier":
            box(x, y, w, h, 6, 4, 6, 160)
        elif kind in ("pallets",):
            box(x + 2, y + 2, w - 4, h - 4, 5, 6, 8, 175)
        elif kind in ("crates",):
            box(x + 2, y + 2, w - 4, h - 4, 5, 5, 8, 180)
        elif kind == "forklift":
            box(x + 4, y + 4, w - 8, h - 8, 8, 6, 8, 180)
        elif kind == "generator":
            box(x + 2, y + 2, w - 4, h - 4, 6, 5, 8, 180)
        elif kind == "bin":
            box(x + 2, y + 2, w - 4, h - 4, 6, 6, 9, 190)
    # 仓库内墙投影（北墙向下、西墙向右、东墙向左）
    d.rectangle((1540, 200, 2280, 211), fill=190)
    d.rectangle((1540, 200, 1550, 610), fill=160)
    d.rectangle((2271, 200, 2280, 610), fill=160)
    # 门洞两侧墙墩投在门槛上的阴影
    d.rectangle((1640, 610, 1650, 650), fill=120)
    d.rectangle((1790, 610, 1800, 650), fill=120)
    # 路灯底座小投影
    for lamp in WORLD["lamps"]:
        d.ellipse((lamp["x"] - 9, lamp["y"] - 8, lamp["x"] + 14, lamp["y"] + 15), fill=130)
    # 防撞柱 / 锥桶
    for (px, py) in ((1610, 670), (1830, 670)):
        d.ellipse((px - 2, py - 2, px + 11, py + 11), fill=140)
    for (px, py) in ((676, 724), (1314, 1118), (1510, 1114)):
        d.ellipse((px - 3, py - 2, px + 12, py + 12), fill=120)
    return sh.filter(ImageFilter.GaussianBlur(5.2))


def draw_objects(pen, rng):
    draw_warehouse_walls(pen)
    for s in WORLD["solids"]:
        if s["kind"] == "warehouse_wall":
            continue
        draw_solid(pen, s, rng)
    draw_lamps(pen)
    draw_beacons(pen)
    draw_props(pen)


# ----------------------------------------------------------------------------
# 灯光 / 泛光 / 调色
# ----------------------------------------------------------------------------

def apply_lighting(img, noise, ground_only=False):
    arr = np.asarray(img.convert("RGB"), np.float32) / 255.0
    light = np.zeros((H, W, 3), np.float32)
    xs = np.arange(W, dtype=np.float32)[None, :]
    ys = np.arange(H, dtype=np.float32)[:, None]

    def add(cx, cy, rx, ry, col, strength, power=2.0):
        x0, x1 = max(0, int(cx - rx)), min(W, int(cx + rx) + 1)
        y0, y1 = max(0, int(cy - ry)), min(H, int(cy + ry) + 1)
        if x1 <= x0 or y1 <= y0:
            return
        dx = (np.arange(x0, x1, dtype=np.float32) - cx) / rx
        dy = (np.arange(y0, y1, dtype=np.float32) - cy) / ry
        d2 = np.sqrt(dx[None, :] ** 2 + dy[:, None] ** 2)
        f = np.clip(1.0 - d2, 0.0, 1.0) ** power
        light[y0:y1, x0:x1] += f[..., None] * (np.array(col, np.float32) * strength)

    def rect_mask(x0, y0, x1, y1, feather=14.0):
        return (smoothstep(x0 - feather, x0 + feather, xs) * (1.0 - smoothstep(x1 - feather, x1 + feather, xs)) *
                smoothstep(y0 - feather, y0 + feather, ys) * (1.0 - smoothstep(y1 - feather, y1 + feather, ys)))

    # 路灯：暖琥珀光池（北侧灯向路内偏，南侧向路内偏；室内为工作灯）
    for lamp in WORLD["lamps"]:
        x, y, r = lamp["x"], lamp["y"], lamp["r"]
        if 640 <= y <= 692:
            add(x, y + 23, r * 0.96, r * 1.18, (1.0, 0.69, 0.34), 0.55, 2.3)
            add(x, y + 28, r * 0.34, r * 0.36, (1.0, 0.84, 0.58), 0.26, 2.0)
        elif 1128 <= y <= 1176:
            add(x, y - 20, r * 0.96, r * 1.18, (1.0, 0.69, 0.34), 0.55, 2.3)
            add(x, y - 26, r * 0.34, r * 0.36, (1.0, 0.84, 0.58), 0.26, 2.0)
        else:
            add(x, y, r * 1.0, r * 1.0, (1.0, 0.72, 0.39), 0.50, 2.25)
            add(x, y, r * 0.30, r * 0.30, (1.0, 0.86, 0.62), 0.24, 2.0)

    # 仓库室内整体暖光（灯光 + 环境反射）
    inter = rect_mask(1540, 200, 2280, 610, 16.0)
    light += inter[..., None] * np.array([1.0, 0.70, 0.38], np.float32) * 0.20
    loot = rect_mask(1996, 200, 2280, 610, 14.0)
    light += loot[..., None] * np.array([1.0, 0.72, 0.42], np.float32) * 0.07
    # 门洞暖光外溢
    yy = np.clip((ys - 650.0) / 235.0, 0.0, 1.0)
    half = 80.0 + yy * 52.0
    inside = np.clip((half - np.abs(xs - 1720.0)) / 30.0, 0.0, 1.0)
    spill = inside * ((1.0 - yy) ** 1.9) * ((ys >= 646.0) & (ys <= 886.0))
    light += spill[..., None] * np.array([1.0, 0.74, 0.42], np.float32) * 0.68
    # 门槛 / 仓门内侧补光
    thr = rect_mask(1638, 606, 1802, 654, 8.0)
    light += thr[..., None] * np.array([1.0, 0.76, 0.46], np.float32) * 0.20

    if not ground_only:
        # 信标
        add(1720, 662, 128, 116, (0.30, 0.82, 0.84), 0.36, 2.4)
        add(1720, 654, 30, 27, (0.50, 0.92, 0.90), 0.22, 2.0)
        add(1966, 654, 104, 96, (1.0, 0.66, 0.30), 0.48, 2.4)
        add(1966, 651, 26, 24, (1.0, 0.82, 0.52), 0.30, 2.0)
        # 货车大灯 / 车顶警示灯
        add(870, 484, 48, 76, (1.0, 0.86, 0.64), 0.42, 2.2)
        add(1000, 484, 48, 76, (1.0, 0.86, 0.64), 0.42, 2.2)
        add(935, 420, 46, 46, (1.0, 0.68, 0.32), 0.32, 2.4)
        # 叉车警示灯 + 前照灯
        add(1178, 486, 50, 50, (1.0, 0.68, 0.32), 0.32, 2.4)
        add(1176, 592, 46, 44, (1.0, 0.84, 0.58), 0.22, 2.2)
        # 调度中心窗光 / 天窗 / 门灯
        add(220, 452, 56, 48, (1.0, 0.74, 0.40), 0.30, 2.3)
        add(345, 452, 54, 46, (1.0, 0.74, 0.40), 0.26, 2.3)
        add(368, 356, 60, 46, (1.0, 0.72, 0.38), 0.24, 2.2)
        add(495, 452, 42, 42, (1.0, 0.76, 0.42), 0.28, 2.3)
        add(360, 278, 170, 54, (1.0, 0.74, 0.42), 0.12, 2.0)   # 招牌微光
        # 发电机状态灯 / 电缆
        add(640, 300, 26, 26, (1.0, 0.72, 0.36), 0.20, 2.4)
        # 大门岗灯（青 / 琥珀）：道路两端闸口 + 上下巷口闸柱
        for (gx, gy) in ((F_L, GR_Y0 - 4), (F_L, GR_Y1 + 4), (F_R, GR_Y0 - 4), (F_R, GR_Y1 + 4)):
            add(gx, gy, 54, 54, (0.36, 0.80, 0.82), 0.28, 2.4)
        for (gx, gy) in ((GA_X0 - 6, F_T), (GA_X1 + 6, F_T), (GA_X0 - 6, F_B), (GA_X1 + 6, F_B)):
            add(gx, gy, 30, 30, (1.0, 0.72, 0.36), 0.26, 2.4)
        # 调度中心入口
        add(495, 468, 40, 24, (1.0, 0.76, 0.42), 0.14, 2.2)
    else:
        # 3D 纯地面：只在巷口通道口留一点引导暖光
        add(ALLEY_CX, 96, 62, 46, (1.0, 0.74, 0.42), 0.24, 2.2)
        add(ALLEY_CX, 1520, 62, 46, (1.0, 0.74, 0.42), 0.24, 2.2)

    L = np.clip(light, 0.0, 0.93)
    arr = 1.0 - (1.0 - arr) * (1.0 - L)

    # --- 泛光（只作用于高亮像素：灯头、车灯、信标、亮窗、反光）--------------
    lum = arr @ np.array([0.2126, 0.7152, 0.0722], np.float32)
    bright = np.clip((arr - 0.66) / 0.34, 0.0, 1.0) * np.clip((lum - 0.42) / 0.34, 0.0, 1.0)[..., None]
    bimg = Image.fromarray((np.clip(bright, 0, 1) * 255).astype(np.uint8), "RGB")
    b1 = np.asarray(bimg.filter(ImageFilter.GaussianBlur(7.0)), np.float32) / 255.0
    b2 = np.asarray(bimg.filter(ImageFilter.GaussianBlur(22.0)), np.float32) / 255.0
    bloom = np.clip(b1 * 0.34 + b2 * 0.26, 0.0, 0.62)
    arr = 1.0 - (1.0 - arr) * (1.0 - bloom)

    # --- 轻微调色：抬一点冷青暗部 + 暖部微增，保持对比 ------------------------
    arr = np.clip(arr, 0.0, 1.0)
    arr[..., 0] = np.clip(arr[..., 0] * 1.02 + 0.004, 0, 1)
    arr[..., 1] = np.clip(arr[..., 1] * 1.015, 0, 1)
    arr[..., 2] = np.clip(arr[..., 2] * 1.015, 0, 1)
    # --- 画面边缘轻微暗角（不压暗可玩区；3D 地面贴图不加暗角以保持四边可平铺）----
    if not ground_only:
        dx = np.abs(xs - W * 0.5) / (W * 0.5)
        dy = np.abs(ys - H * 0.5) / (H * 0.5)
        d = (dx ** 3 + dy ** 3) ** (1.0 / 3.0)
        vig = 1.0 - 0.32 * smoothstep(0.80, 1.22, d)
        arr *= vig[..., None]
    else:
        arr = np.clip(arr * 1.03 + 0.004, 0.0, 1.0)
    # --- 细颗粒 ---------------------------------------------------------------
    arr += (grain(W, H, 911, 1.0)[..., None] * 0.011)
    return Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8), "RGB")


# ----------------------------------------------------------------------------
# 主流程（由后续小节填充）
# ----------------------------------------------------------------------------


# ----------------------------------------------------------------------------
# 独立贴图：小地图 / 可破坏薄墙 / 碎石贴花 / 光晕 / 夜雾
# ----------------------------------------------------------------------------

def _fade_layer(layer, k):
    arr = np.asarray(layer, np.float32)
    arr[..., 3] *= k
    return Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGBA")


def draw_ground_footings(p, rng):
    """ground_tile 专用：3D 建筑/道具位置的水泥基座、巷口通道标线与警示带（纯地面，无本体）。"""
    # 外圈草地上的零星卵石 / 枯叶
    for _ in range(70):
        px, py = rng.uniform(6, 2394), rng.uniform(6, 1594)
        on_band = (px < 100 or px > 2300 or py < 114 or py > 1494)
        if not on_band or (646 < py < 1174) or (GA_X0 - 8 < px < GA_X1 + 8):
            continue
        r = rng.uniform(1.8, 5.2)
        p.ellipse(px + 1.2, py + 1.6, r, r * 0.7, fill=(16, 26, 24, 255))
        p.ellipse(px, py, r, r * 0.7, fill=mix((68, 76, 64), (132, 122, 100), rng.random()) + (255,))

    # 水泥基座：办公室 / 发电机 / 货车位 / 集装箱 ×3 / 拖车 / 垃圾箱位 / 叉车位
    pads = [
        (174, 204, 372, 272),       # office
        (572, 260, 88, 102),        # generator
        (832, 172, 206, 334),       # truck_n
        (110, 1200, 320, 140),      # cont_a
        (450, 1200, 310, 140),      # cont_b
        (160, 1360, 280, 130),      # cont_c
        (972, 1322, 346, 128),      # trailer_s
        (1652, 1232, 296, 108),     # bins
        (1122, 442, 112, 142),      # forklift
    ]
    for (x, y, w, h) in pads:
        p.rrect(x - 2, y - 2, w + 4, h + 4, 8, fill=(33, 47, 48, 255))
        p.rrect(x, y, w, h, 7, fill=(53, 70, 70, 255))
        p.rrect(x + 3.5, y + 3.5, w - 7, h - 7, 5, outline=mix((53, 70, 70), (96, 112, 106), 0.42) + (255,), width=1.6)
        for (ax, ay) in ((x + 10, y + 10), (x + w - 10, y + 10), (x + 10, y + h - 10), (x + w - 10, y + h - 10)):
            p.circle(ax, ay, 3.2, fill=(32, 46, 47, 255), outline=(86, 100, 92, 255), width=1.2)
            p.circle(ax - 0.7, ay - 0.7, 1.2, fill=(132, 144, 130, 255))
        p.line([(x + 12, y + 3.6), (x + w - 12, y + 3.6)], (92, 108, 102, 255), 1.8)
    # 托盘位 / 箱堆位：淡黄色地面角框
    for (x, y, w, h) in ((1078, 188, 164, 134), (518, 1378, 134, 88), (1698, 1388, 184, 104),
                         (611, 501, 108, 78), (1831, 521, 78, 78), (2121, 1331, 98, 88)):
        bracket(p, x, y, w, h, (210, 186, 130, 110), 14, 2.6)

    # ---- 巷口沥青通道（上下边缘 → 场坪）：黄边线 / 导向虚线 / 入口警示带 / 反光钉 ----
    for top_side in (True, False):
        if top_side:
            y_line0, y_line1, hz_y = 0, 108, 92
        else:
            y_line0, y_line1, hz_y = 1510, H, 1512
        p.rrect(GA_X0 + 8, y_line0, 4.5, y_line1 - y_line0, 2, fill=rgba(FLOOR_YELLOW, 172))
        p.rrect(GA_X1 - 12.5, y_line0, 4.5, y_line1 - y_line0, 2, fill=rgba(FLOOR_YELLOW, 172))
        if top_side:
            yy = 6.0
            while yy < 76:
                p.rrect(ALLEY_CX - 3, yy, 6, 16, 2.5, fill=rgba(FLOOR_YELLOW, 190))
                yy += 28
        else:
            yy = 1526.0
            while yy < 1596:
                p.rrect(ALLEY_CX - 3, yy, 6, 16, 2.5, fill=rgba(FLOOR_YELLOW, 190))
                yy += 28
        p.rect(GA_X0, hz_y, GA_X1 - GA_X0, 12, fill=(25, 28, 25, 242))
        diag_hatch(p, GA_X0, hz_y, GA_X1 - GA_X0, 12, (240, 186, 86, 242), 15, 5.6, 0.95)
        p.rect(GA_X0, hz_y - 1.6, GA_X1 - GA_X0, 2.0, fill=(118, 134, 124, 240))
        p.rect(GA_X0, hz_y + 12, GA_X1 - GA_X0, 2.0, fill=(8, 12, 12, 240))
        for ry in ((28, 66) if top_side else (1542, 1580)):
            for rx in (GA_X0 + 6, GA_X1 - 6):
                p.rrect(rx - 3.4, ry - 5.4, 6.8, 10.8, 2.4, fill=(234, 182, 86, 255), outline=(24, 26, 22, 255), width=1.4)
                p.rrect(rx - 1.4, ry - 3.4, 2.8, 6.8, 1.2, fill=(255, 242, 204, 255))


def make_ground_tile(noise):
    """2400×1600 RGB 纯地面贴图（3D 地面 mesh 用；24m×16m，UV 1:1，四边可平铺）。
    只保留地面：道路/路缘/场坪/仓库地坪/喷字/标线/水渍/油渍/落叶/暖色路灯光池；
    不画建筑、围栏、货架、灯杆、车辆、集装箱本体与招牌（地面喷字除外）。"""
    base = make_base(noise, ground_only=True)
    comp = Image.fromarray((np.clip(base, 0, 1) * 255).astype(np.uint8), "RGB").convert("RGBA")
    rng = random.Random(20260312)
    stains, marks, water = new_layer(), new_layer(), new_layer()
    draw_stains(stains)
    draw_marks(marks)
    draw_puddles(water)
    comp.alpha_composite(_fade_layer(stains.filter(ImageFilter.GaussianBlur(2.6)), 0.72))
    comp.alpha_composite(_fade_layer(marks.filter(ImageFilter.GaussianBlur(1.3)), 0.82))
    comp.alpha_composite(water.filter(ImageFilter.GaussianBlur(0.7)))

    paint = Pen()
    draw_paint(paint)
    comp.alpha_composite(apply_paint_wear(paint.finish(), holes_amt=0.70, wear_base=0.55))

    ground = Pen()
    draw_ground(ground, rng, ground_only=True)
    comp.alpha_composite(ground.finish())

    foot = Pen()
    draw_ground_footings(foot, rng)
    comp.alpha_composite(foot.finish())

    out = apply_lighting(comp, noise, ground_only=True)
    return out


# ----------------------------------------------------------------------------
# 独立贴图：小地图 / 可破坏薄墙 / 碎石贴花 / 光晕 / 夜雾
# ----------------------------------------------------------------------------

def write_world_js():
    text = "/* AUTO-GENERATED from config/world.json by tools/gen_map.py — do not hand-edit. */\n"
    text += "export const WORLD = " + json.dumps(WORLD, ensure_ascii=False, indent=2) + ";\n"
    WORLD_JS.parent.mkdir(parents=True, exist_ok=True)
    WORLD_JS.write_text(text, encoding="utf-8", newline="\n")
    # 与源文件做一次往返校验
    json.loads(json.dumps(WORLD, ensure_ascii=False))


def make_minimap():
    """240x160 低对比小地图（4x 超采样后缩小）。"""
    S = 4
    im = Image.new("RGB", (240 * S, 160 * S), (11, 21, 23))
    d = ImageDraw.Draw(im)

    def R(x0, y0, x1, y1):
        return (int(round(x0 * 0.1 * S)), int(round(y0 * 0.1 * S)), int(round(x1 * 0.1 * S)), int(round(y1 * 0.1 * S)))

    def rect(x0, y0, x1, y1, fill=None, outline=None, width=1):
        d.rectangle(R(x0, y0, x1, y1), fill=fill, outline=outline, width=width)

    # 外围荒地 / 场内
    rect(0, 0, 2400, 1600, fill=(10, 19, 21))
    rect(64, 64, 2336, 1536, fill=(14, 28, 29))
    rect(96, 108, 2330, 650, fill=(20, 36, 38))
    rect(96, 1170, 2330, 1508, fill=(19, 34, 36))
    # 路缘 + 道路
    rect(0, 650, 2400, 690, fill=(28, 46, 48))
    rect(0, 1130, 2400, 1170, fill=(28, 46, 48))
    rect(0, 690, 2400, 1130, fill=(33, 53, 56))
    # 车道中线 / 边线（低对比；与 park_bg 同一相位，2400 宽平铺无缝）
    xx = 74
    while xx + 86 <= 2400:
        rect(xx, 884, xx + 86, 896, fill=(86, 76, 48))
        xx += 160
    rect(0, 700, 2400, 705, fill=(46, 66, 68))
    rect(0, 1115, 2400, 1120, fill=(46, 66, 68))
    # 斑马线：小地图上只留 5 条淡横纹，避免读成“路障”
    for k in range(5):
        rect(1238, 716 + k * 82, 1352, 738 + k * 82, fill=(44, 64, 66))

    # 仓库（墙 / 室内 / 补给间 / 门洞 / 可破坏墙）
    wh = WORLD["warehouse"]
    for s in WORLD["solids"]:
        if s["kind"] == "warehouse_wall":
            rect(s["x"], s["y"], s["x"] + s["w"], s["y"] + s["h"], fill=(70, 96, 94))
    inter = wh["interior"]
    rect(inter["x0"], inter["y0"], inter["x1"], inter["y1"], fill=(34, 55, 52))
    lr = wh["lootRoom"]
    rect(lr["x0"], lr["y0"], lr["x1"], lr["y1"], fill=(38, 60, 56))
    door = wh["door"]
    rect(door["x0"], door["y0"], door["x1"], door["y1"], fill=(104, 84, 48))
    for b in WORLD["breakables"]:
        x0, y0, x1, y1 = b["x"], b["y"], b["x"] + b["w"], b["y"] + b["h"]
        if b["orient"] == "h":
            for k in range(0, b["w"], 26):
                rect(x0 + k, y0 + 10, min(x0 + k + 14, x1), y0 + 30, fill=(112, 90, 50))
        else:
            for k in range(0, b["h"], 26):
                rect(x0 + 10, y0 + k, x0 + 26, min(y0 + k + 14, y1), fill=(112, 90, 50))
    # 补给间标识（淡青点）
    rect(2135 - 3, 420 - 3, 2135 + 3, 420 + 3, fill=(64, 104, 98))

    # 建筑 / 障碍
    for s in WORLD["solids"]:
        k = s["kind"]
        if k == "warehouse_wall":
            continue
        x0, y0, x1, y1 = s["x"], s["y"], s["x"] + s["w"], s["y"] + s["h"]
        if k == "container":
            col = {"teal": (44, 82, 78), "rust": (92, 62, 46), "blue": (48, 68, 94)}.get(s.get("color"), (50, 76, 74))
            rect(x0, y0, x1, y1, fill=col, outline=(24, 38, 40), width=1)
        elif k == "office":
            rect(x0, y0, x1, y1, fill=(46, 70, 72), outline=(86, 112, 108), width=2)
            rect(x0 + 42, y0 + 36, x1 - 42, y0 + 100, fill=(30, 50, 54))
        elif k in ("truck",):
            rect(x0, y0, x1, y1, fill=(42, 82, 80), outline=(82, 116, 110), width=2)
            rect(x0 + 8, y0 + 214, x1 - 8, y1 - 8, fill=(56, 98, 94))
        elif k == "trailer":
            rect(x0 + 46, y0 + 4, x1, y1 - 4, fill=(68, 84, 88), outline=(96, 112, 112), width=2)
            rect(x0 + 6, y0 + h_mid(y0, y1) - 4, x0 + 48, y0 + h_mid(y0, y1) + 4, fill=(60, 74, 72))
        elif k in ("barrier", "generator"):
            rect(x0, y0, x1, y1, fill=(106, 98, 68), outline=(132, 120, 82), width=2)
        elif k == "forklift":
            rect(x0 + 6, y0 + 4, x1 - 6, y1 - 4, fill=(138, 104, 52), outline=(164, 128, 66), width=2)
        elif k == "rack":
            rect(x0, y0, x1, y1, fill=(62, 76, 68), outline=(90, 100, 86), width=2)
        elif k in ("crates", "pallets"):
            rect(x0, y0, x1, y1, fill=(86, 70, 46), outline=(108, 90, 60), width=2)
        elif k == "bin":
            rect(x0, y0, x1, y1, fill=(50, 76, 74), outline=(80, 104, 96), width=2)
        else:
            rect(x0, y0, x1, y1, fill=(60, 82, 80), outline=(92, 112, 106), width=2)

    # 围栏（仅道路两端闸口与上下巷口留空；与 world.json gates 对齐）
    fc = (72, 96, 92)
    for xa, xb in ((F_L + 6, GA_X0 - 4), (GA_X1 + 4, F_R - 6)):
        rect(xa, F_T - 3, xb, F_T + 3, fill=fc)
        rect(xa, F_B - 3, xb, F_B + 3, fill=fc)
    for ya, yb in ((F_T + 6, GR_Y0 - 4), (GR_Y1 + 4, F_B - 6)):
        rect(F_L - 3, ya, F_L + 3, yb, fill=fc)
        rect(F_R - 3, ya, F_R + 3, yb, fill=fc)
    # 路灯（微小暖点）
    for lamp in WORLD["lamps"]:
        x, y = lamp["x"], lamp["y"]
        d.ellipse(R(x - 10, y - 10, x + 10, y + 10), fill=(116, 96, 58))
        d.ellipse(R(x - 5, y - 5, x + 5, y + 5), fill=(146, 120, 70))
    for b in WORLD["beacons"]:
        col = (72, 122, 120) if b["kind"] == "cyan" else (132, 102, 56)
        d.ellipse(R(b["x"] - 8, b["y"] - 8, b["x"] + 8, b["y"] + 8), fill=col)
    # 轻微暗角，保持低对比
    arr = np.asarray(im, np.float32) / 255.0
    xs = np.arange(240 * S, dtype=np.float32)[None, :] / (240 * S - 1)
    ys = np.arange(160 * S, dtype=np.float32)[:, None] / (160 * S - 1)
    d2 = ((xs - 0.5) / 0.5) ** 2 + ((ys - 0.5) / 0.5) ** 2
    arr *= (1.0 - 0.18 * np.clip(d2, 0, 1.6) / 1.6)[..., None]
    im = Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8), "RGB")
    return im.resize((240, 160), Image.Resampling.LANCZOS)


def h_mid(y0, y1):
    return (y0 + y1) // 2


# ---------------------------- 可破坏薄墙贴图 --------------------------------

CONC_CAP = (118, 110, 94)
CONC_HI = (178, 170, 148)
CONC_LO = (74, 70, 60)
CONC_FACE = (58, 54, 46)
HAZ_AMBER = (244, 184, 84)
HAZ_DARK = (24, 26, 23)
WALL_OUT = (10, 16, 16)


def _wall_cracks_h(p, rng):
    draw_crack(p, 64, 20, 0.75, 44, 6101, (44, 42, 36, 255), (166, 158, 136, 255), 2.8, 2)
    draw_crack(p, 272, 52, -0.5, 46, 6102, (44, 42, 36, 255), (166, 158, 136, 255), 2.6, 2)
    draw_crack(p, 322, 14, 1.2, 30, 6103, (44, 42, 36, 255), (166, 158, 136, 255), 2.2, 1)
    draw_crack(p, 112, 54, -0.9, 30, 6104, (44, 42, 36, 255), (166, 158, 136, 255), 2.2, 1)
    # 中央冲击：由中心放射的裂缝
    for (ang, ln, sd) in ((0.25, 56, 6111), (2.5, 50, 6112), (1.25, 44, 6113), (-1.1, 48, 6114), (3.5, 40, 6115), (-2.4, 34, 6116)):
        draw_crack(p, 180, 32, ang, ln, sd, (30, 30, 26, 255), (174, 166, 144, 255), 3.0, 2)


def _wall_warn_h(p):
    # 中心爆点：撞击坑 + 喷漆 X + 角标
    p.poly([(168, 26), (178, 21), (189, 25), (192, 36), (184, 43), (171, 41), (165, 34)], fill=(24, 24, 21, 255), outline=(8, 12, 12, 255), width=2.0)
    p.poly([(174, 28), (183, 26), (186, 34), (178, 38), (171, 35)], fill=(12, 14, 13, 255))
    p.line([(170, 39), (177, 42), (185, 41)], (172, 164, 142, 255), 1.8)
    # 喷漆角标
    for (cx, cy, sx, sy) in ((154, 12, 1, 1), (210, 12, -1, 1), (154, 54, 1, -1), (210, 54, -1, -1)):
        p.line([(cx + sx * 14, cy), (cx, cy), (cx, cy + sy * 14)], (252, 192, 92, 255), 4.6, cap=True)
        p.line([(cx + sx * 12, cy - 1.2), (cx, cy - 1.2), (cx - 1.0, cy + sy * 12)], (255, 232, 170, 255), 1.6)
    # X 喷漆
    for (a, b) in (((160, 16), (201, 50)), ((201, 16), (160, 50))):
        p.line([(a[0] + 2.0, a[1] + 2.4), (b[0] + 2.0, b[1] + 2.4)], (34, 28, 20, 255), 8.0, cap=True)
        p.line([a, b], (250, 188, 88, 255), 6.2, cap=True)
        p.line([(a[0] - 0.8, a[1] - 1.0), (b[0] - 0.8, b[1] - 1.0)], (255, 228, 160, 255), 1.8, cap=True)
    # 中心红橙喷点（警示）
    p.circle(180, 33, 5.2, fill=(30, 24, 18, 255))
    p.circle(180, 33, 3.6, fill=(248, 126, 66, 255))
    p.circle(179, 32, 1.4, fill=(255, 224, 170, 255))
    # X 上方再压一条细裂纹，避免标记过于工整
    draw_crack(p, 165, 22, 0.6, 30, 6121, (34, 32, 28, 255), (176, 168, 146, 255), 2.0, 1)


def _wall_rebar_h(p, rng):
    # 两端崩角 + 探出的钢筋
    for side, ex in ((0, 6), (1, 354)):
        sgn = 1 if side == 0 else -1
        # 崩缺
        p.poly([(ex, 62 + (0 if side == 0 else 10)), (ex + 15 * sgn, 60 + (0 if side == 0 else 12)),
                (ex + 20 * sgn, 74 + (0 if side == 0 else 8)), (ex + 8 * sgn, 87), (ex, 86)],
               fill=(38, 38, 33, 255), outline=WALL_OUT + (255,), width=2.2)
        for k in range(3):
            yy = 64 + k * 6 + (0 if side == 0 else 8)
            p.line([(ex + 5 * sgn, yy), (ex + 14 * sgn, yy + (2.4 if k % 2 else -2.0)), (ex + 24 * sgn, yy + (0.5 if k % 2 else 1.6))],
                   (34, 24, 16, 255), 4.0, cap=True)
            p.line([(ex + 5 * sgn, yy - 0.6), (ex + 14 * sgn, yy + (1.8 if k % 2 else -2.6)), (ex + 24 * sgn, yy + (-0.1 if k % 2 else 1.0))],
                   (196, 118, 58, 255), 2.6, cap=True)
            p.line([(ex + 8 * sgn, yy - 1.0), (ex + 15 * sgn, yy + (1.0 if k % 2 else -2.0))], (246, 190, 130, 255), 0.9, cap=True)
        # 掉落的碎块
        for _ in range(4):
            cx = ex + sgn * rng.uniform(6, 26)
            cy = rng.uniform(64, 86)
            r = rng.uniform(2.2, 4.6)
            p.poly([(cx - r, cy + r * 0.4), (cx - r * 0.3, cy - r * 0.7), (cx + r, cy - r * 0.1), (cx + r * 0.5, cy + r * 0.7)],
                   fill=mix((132, 124, 106), (186, 176, 152), rng.random()) + (255,), outline=WALL_OUT + (255,), width=1.2)


def wall_thin_h_draw(p, rng):
    x, y, w, h = 6, 7, 348, 82
    face_y = y + 58
    # 外轮廓（面层）
    p.rrect(x, y, w, h, 6.5, fill=CONC_FACE + (255,), outline=WALL_OUT + (255,), width=2.8)
    # 顶面
    p.rrect(x, y, w, 58, 6.5, fill=CONC_CAP + (255,), outline=WALL_OUT + (255,), width=2.8)
    # 顶面斑驳
    for _ in range(11):
        gx = rng.uniform(x + 18, x + w - 30)
        gy = rng.uniform(y + 12, face_y - 10)
        grx = rng.uniform(9, 34)
        gry = rng.uniform(4, 12)
        p.ellipse(gx, gy, grx, gry, fill=mix(CONC_CAP, CONC_LO if rng.random() < 0.6 else CONC_HI, rng.uniform(0.18, 0.45)) + (255,))
    # 顶缘高光 / 棱线
    p.line([(x + 9, y + 3.4), (x + w - 9, y + 3.4)], (194, 186, 162, 255), 2.8)
    p.line([(x + 3.4, y + 10), (x + 3.4, face_y - 5)], (160, 152, 130, 255), 2.4)
    p.line([(x + w - 3.4, y + 10), (x + w - 3.4, face_y - 5)], (72, 68, 58, 255), 2.0)
    p.line([(x + 8, face_y - 2.0), (x + w - 8, face_y - 2.0)], (48, 44, 36, 255), 2.6)
    # 分缝
    for jx in (x + 74, x + 150, x + 226, x + 300):
        p.line([(jx, y + 7), (jx, face_y - 4)], (58, 54, 46, 255), 2.8)
        p.line([(jx + 1.8, y + 7), (jx + 1.8, face_y - 4)], (170, 162, 140, 255), 1.2)
        p.circle(jx - 9, y + 12, 2.2, fill=(60, 56, 46, 255))
        p.circle(jx - 9, face_y - 10, 2.2, fill=(60, 56, 46, 255))
    # 细裂纹 + 刮痕
    _wall_cracks_h(p, rng)
    for _ in range(7):
        sx = rng.uniform(x + 24, x + w - 34)
        sy = rng.uniform(y + 12, face_y - 10)
        p.line([(sx, sy), (sx + rng.uniform(10, 24), sy + rng.uniform(-5, 5))], mix(CONC_CAP, CONC_HI, 0.5) + (255,), 1.6)
    # 警示喷漆 / 爆点
    _wall_warn_h(p)
    # 端部警示块（顶面）
    for ex in (x + 9, x + w - 41):
        p.rrect(ex, y + 9, 32, 12, 2.5, fill=HAZ_DARK + (255,), outline=WALL_OUT + (255,), width=1.8)
        diag_hatch(p, ex + 2, y + 11, 28, 8, HAZ_AMBER + (255,), 9, 4.4, 0.9)
    p.text(x + 26, y + 38, "03", 15, (56, 50, 40, 255), bold=True)
    p.text(x + w - 26, y + 38, "X", 16, (120, 82, 42, 255), bold=True)
    # 前立面：黑底 + 黄黑警示斜纹
    fy = face_y
    p.rect(x + 3, fy + 1.2, w - 6, 21, fill=HAZ_DARK + (255,))
    diag_hatch(p, x + 8, fy + 3.4, w - 16, 16.5, HAZ_AMBER + (255,), 17, 8.2, 1.0)
    p.line([(x + 9, fy + 2.6), (x + w - 9, fy + 2.6)], (255, 226, 158, 255), 1.8)
    p.line([(x + 6, fy + 22.2), (x + w - 6, fy + 22.2)], (8, 12, 12, 255), 2.0)
    # 端部钢护板
    for ex in (x + 1.5, x + w - 15.5):
        p.rrect(ex, fy + 1.4, 14, 22, 2.5, fill=(66, 72, 68, 255), outline=WALL_OUT + (255,), width=1.8)
        p.circle(ex + 7, fy + 8, 2.0, fill=(156, 164, 148, 255))
        p.circle(ex + 7, fy + 17, 2.0, fill=(156, 164, 148, 255))
        p.line([(ex + 3, fy + 4.2), (ex + 11, fy + 4.2)], (132, 140, 128, 255), 1.4)
    # 崩角 + 钢筋
    _wall_rebar_h(p, rng)
    # 底部积灰 / 小碎屑
    for _ in range(8):
        gx = rng.uniform(x + 22, x + w - 24)
        p.circle(gx, rng.uniform(h - 9, h - 5.5), rng.uniform(1.4, 2.8), fill=mix(CONC_LO, (150, 142, 120), rng.uniform(0.2, 0.6)) + (255,))


def wall_thin_v_draw(p, rng):
    x, y, w, h = 7, 6, 82, 428
    face_x = x + 58
    p.rrect(x, y, w, h, 6.5, fill=CONC_FACE + (255,), outline=WALL_OUT + (255,), width=2.8)
    p.rrect(x, y, 58, h, 6.5, fill=CONC_CAP + (255,), outline=WALL_OUT + (255,), width=2.8)
    for _ in range(12):
        gx = rng.uniform(x + 12, face_x - 10)
        gy = rng.uniform(y + 20, y + h - 30)
        p.ellipse(gx, gy, rng.uniform(4, 12), rng.uniform(10, 36), fill=mix(CONC_CAP, CONC_LO if rng.random() < 0.6 else CONC_HI, rng.uniform(0.18, 0.45)) + (255,))
    # 高光 / 棱线
    p.line([(x + 3.4, y + 9), (x + 3.4, y + h - 9)], (194, 186, 162, 255), 2.8)
    p.line([(x + 10, y + 3.4), (face_x - 5, y + 3.4)], (160, 152, 130, 255), 2.4)
    p.line([(x + 10, y + h - 3.4), (face_x - 5, y + h - 3.4)], (72, 68, 58, 255), 2.0)
    p.line([(face_x - 2.0, y + 8), (face_x - 2.0, y + h - 8)], (48, 44, 36, 255), 2.6)
    # 分缝
    for jy in (y + 84, y + 166, y + 250, y + 334):
        p.line([(x + 7, jy), (face_x - 4, jy)], (58, 54, 46, 255), 2.8)
        p.line([(x + 7, jy + 1.8), (face_x - 4, jy + 1.8)], (170, 162, 140, 255), 1.2)
        p.circle(x + 13, jy - 9, 2.2, fill=(60, 56, 46, 255))
        p.circle(face_x - 10, jy - 9, 2.2, fill=(60, 56, 46, 255))
    # 裂纹
    draw_crack(p, 20, 46, 1.35, 44, 6201, (44, 42, 36, 255), (166, 158, 136, 255), 2.8, 2)
    draw_crack(p, 44, 356, 1.9, 46, 6202, (44, 42, 36, 255), (166, 158, 136, 255), 2.6, 2)
    draw_crack(p, 16, 388, 1.1, 28, 6203, (44, 42, 36, 255), (166, 158, 136, 255), 2.2, 1)
    draw_crack(p, 46, 90, 2.2, 28, 6204, (44, 42, 36, 255), (166, 158, 136, 255), 2.2, 1)
    for (ang, ln, sd) in ((0.15, 46, 6211), (2.95, 44, 6212), (1.55, 48, 6213), (-1.55, 44, 6214), (0.9, 38, 6215), (2.3, 34, 6216)):
        draw_crack(p, 36, 210, ang, ln, sd, (30, 30, 26, 255), (174, 166, 144, 255), 3.0, 2)
    for _ in range(8):
        sx = rng.uniform(x + 12, face_x - 10)
        sy = rng.uniform(y + 20, y + h - 30)
        p.line([(sx, sy), (sx + rng.uniform(-5, 5), sy + rng.uniform(10, 24))], mix(CONC_CAP, CONC_HI, 0.5) + (255,), 1.6)
    # 中央爆点（垂直墙：中心 (36, 214)）
    cx, cy = 36, 214
    p.poly([(cx - 12, cy - 7), (cx - 2, cy - 12), (cx + 9, cy - 8), (cx + 12, cy + 3), (cx + 4, cy + 10), (cx - 9, cy + 8), (cx - 15, cy + 1)],
           fill=(24, 24, 21, 255), outline=(8, 12, 12, 255), width=2.0)
    p.poly([(cx - 6, cy - 5), (cx + 3, cy - 7), (cx + 6, cy + 1), (cx - 2, cy + 5), (cx - 9, cy + 2)], fill=(12, 14, 13, 255))
    p.line([(cx - 10, cy + 6), (cx - 3, cy + 9), (cx + 5, cy + 8)], (172, 164, 142, 255), 1.8)
    for (qx, qy, sx, sy) in ((cx - 26, cy - 22, 1, 1), (cx + 26, cy - 22, -1, 1), (cx - 26, cy + 22, 1, -1), (cx + 26, cy + 22, -1, -1)):
        p.line([(qx + sx * 12, qy), (qx, qy), (qx, qy + sy * 12)], (252, 192, 92, 255), 4.6, cap=True)
        p.line([(qx + sx * 10, qy - 1.2), (qx, qy - 1.2), (qx - 1.0, qy + sy * 10)], (255, 232, 170, 255), 1.6)
    for (a, b) in (((cx - 19, cy - 17), (cx + 19, cy + 17)), ((cx + 19, cy - 17), (cx - 19, cy + 17))):
        p.line([(a[0] + 2.0, a[1] + 2.4), (b[0] + 2.0, b[1] + 2.4)], (34, 28, 20, 255), 8.0, cap=True)
        p.line([a, b], (250, 188, 88, 255), 6.2, cap=True)
        p.line([(a[0] - 0.8, a[1] - 1.0), (b[0] - 0.8, b[1] - 1.0)], (255, 228, 160, 255), 1.8, cap=True)
    p.circle(cx, cy, 5.2, fill=(30, 24, 18, 255))
    p.circle(cx, cy, 3.6, fill=(248, 126, 66, 255))
    p.circle(cx - 1, cy - 1, 1.4, fill=(255, 224, 170, 255))
    draw_crack(p, cx - 16, cy - 20, 0.9, 28, 6221, (34, 32, 28, 255), (176, 168, 146, 255), 2.0, 1)
    # 端部警示块（顶面）
    for ey in (y + 8, y + h - 26):
        p.rrect(x + 8, ey, 33, 16, 2.5, fill=HAZ_DARK + (255,), outline=WALL_OUT + (255,), width=1.8)
        diag_hatch(p, x + 10, ey + 2, 29, 12, HAZ_AMBER + (255,), 10, 4.6, 0.9)
    p.text(x + 22, y + 40, "03", 15, (56, 50, 40, 255), bold=True)
    p.text(x + 22, y + h - 38, "X", 16, (120, 82, 42, 255), bold=True)
    # 右侧立面：黄黑警示斜纹
    p.rect(face_x + 1.2, y + 3, 22, h - 6, fill=HAZ_DARK + (255,))
    diag_hatch(p, face_x + 3.0, y + 8, 17.5, h - 16, HAZ_AMBER + (255,), 17, 8.2, 1.0)
    p.line([(face_x + 2.2, y + 9), (face_x + 2.2, y + h - 9)], (255, 226, 158, 255), 1.8)
    p.line([(face_x + 22.2, y + 6), (face_x + 22.2, y + h - 6)], (8, 12, 12, 255), 2.0)
    for ey in (y + 2, y + h - 22):
        p.rrect(face_x + 1.4, ey, 22, 14, 2.5, fill=(66, 72, 68, 255), outline=WALL_OUT + (255,), width=1.8)
        p.circle(face_x + 8, ey + 7, 2.0, fill=(156, 164, 148, 255))
        p.circle(face_x + 17, ey + 7, 2.0, fill=(156, 164, 148, 255))
        p.line([(face_x + 4.2, ey + 3), (face_x + 4.2, ey + 11)], (132, 140, 128, 255), 1.4)
    # 两端崩角 + 探出钢筋
    for side, ey in ((0, y), (1, y + h)):
        sgn = 1 if side == 0 else -1
        p.poly([(face_x - 10, ey), (face_x + 18, ey + 4 * sgn), (face_x + 21, ey + 24 * sgn), (face_x + 6, ey + 22 * sgn), (face_x - 2, ey + 12 * sgn)],
               fill=(38, 38, 33, 255), outline=WALL_OUT + (255,), width=2.2)
        for k in range(3):
            xx = face_x - 2 + k * 7
            p.line([(xx, ey + 5 * sgn), (xx + (2.4 if k % 2 else -2.0), ey + 14 * sgn), (xx + 1.2, ey + 24 * sgn)],
                   (34, 24, 16, 255), 4.0, cap=True)
            p.line([(xx - 0.6, ey + 5 * sgn), (xx + (1.8 if k % 2 else -2.6), ey + 14 * sgn), (xx + 0.6, ey + 24 * sgn)],
                   (196, 118, 58, 255), 2.6, cap=True)
            p.line([(xx - 1.0, ey + 8 * sgn), (xx + (1.0 if k % 2 else -2.0), ey + 15 * sgn)], (246, 190, 130, 255), 0.9, cap=True)
        for _ in range(4):
            cxx = rng.uniform(x + 62, x + 84)
            cyy = ey + sgn * rng.uniform(8, 28)
            r = rng.uniform(2.2, 4.6)
            p.poly([(cxx - r, cyy + r * 0.4), (cxx - r * 0.3, cyy - r * 0.7), (cxx + r, cyy - r * 0.1), (cxx + r * 0.5, cyy + r * 0.7)],
                   fill=mix((132, 124, 106), (186, 176, 152), rng.random()) + (255,), outline=WALL_OUT + (255,), width=1.2)


def make_wall_thin(orient):
    if orient == "h":
        w, h = 360, 96
        body = (6, 7, 348, 82)
        ss = 3
    else:
        w, h = 96, 440
        body = (7, 6, 82, 428)
        ss = 3
    p = Pen(w=w, h=h, ss=ss)
    rng = random.Random(5101 if orient == "h" else 5102)
    if orient == "h":
        wall_thin_h_draw(p, rng)
    else:
        wall_thin_v_draw(p, rng)
    layer = p.finish()
    # 投影（独立 1x 层）
    sh = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sd = ImageDraw.Draw(sh)
    sd.rounded_rectangle((body[0] + 3, body[1] + 4, body[0] + body[2] + 3, body[1] + body[3] + 4), radius=7, fill=(3, 7, 8, 190))
    sh = sh.filter(ImageFilter.GaussianBlur(2.3))
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    out.alpha_composite(sh)
    out.alpha_composite(layer)
    return out


# ------------------------------- 碎石贴花 ------------------------------------

CHUNK_TONES = ((160, 152, 130), (136, 128, 110), (112, 106, 92), (96, 90, 78), (148, 138, 114))


def _draw_chunk(p, cx, cy, r, rng, stretch=1.0):
    n = rng.randint(5, 8)
    a0 = rng.uniform(0, 6.28)
    pts = []
    for i in range(n):
        a = a0 + 2 * math.pi * i / n
        rr = r * rng.uniform(0.72, 1.12)
        pts.append((cx + math.cos(a) * rr * stretch, cy + math.sin(a) * rr * 0.82))
    # 投影
    p.poly([(px + 1.8, py + 2.6) for px, py in pts], fill=(8, 12, 12, 255))
    # 侧面
    p.poly([(px + 1.4, py + 2.0) for px, py in pts], fill=(40, 38, 32, 255), outline=(12, 16, 16, 255), width=1.2)
    tone = rng.choice(CHUNK_TONES)
    p.poly(pts, fill=tone + (255,), outline=(20, 22, 19, 255), width=1.6)
    # 顶面亮边 + 暗面
    top_i = min(range(len(pts)), key=lambda i: pts[i][1])
    p.line([pts[top_i], pts[(top_i + 1) % len(pts)]], mix(tone, (255, 246, 220), 0.52) + (255,), 1.8)
    p.line([pts[top_i], pts[(top_i - 1) % len(pts)]], mix(tone, (255, 246, 220), 0.38) + (255,), 1.4)
    p.line([pts[(top_i + 2) % len(pts)], pts[(top_i + 3) % len(pts)]], mix(tone, (0, 0, 0), 0.38) + (255,), 1.4)
    p.circle(cx - r * 0.18, cy - r * 0.2, max(0.8, r * 0.13), fill=mix(tone, (238, 226, 196), 0.6) + (255,))


def _draw_hazard_slab(p, cx, cy, hl, hw, ang, rng, seed=0):
    ux, uy = math.cos(ang), math.sin(ang)
    vx, vy = -uy, ux

    def pt(t, s):
        return (cx + ux * t + vx * s, cy + uy * t + vy * s)

    corners = [pt(-hl, -hw), pt(hl, -hw * 0.94), pt(hl * 0.96, hw), pt(-hl * 0.98, hw * 1.04)]
    p.poly([(px + 1.8, py + 2.8) for px, py in corners], fill=(8, 12, 12, 255))
    p.poly([(px + 1.4, py + 2.2) for px, py in corners], fill=(42, 40, 34, 255), outline=(12, 16, 16, 255), width=1.4)
    p.poly(corners, fill=(118, 112, 98, 255), outline=(20, 22, 19, 255), width=1.8)
    # 残存的黄黑警示条
    k = -hl + 4
    while k < hl - 8:
        if rng.random() < 0.82:
            q = [pt(k, -hw + 3.0), pt(k + 5.0, -hw + 3.0), pt(k + 8.0, hw - 3.0), pt(k + 3.0, hw - 3.0)]
            p.poly(q, fill=HAZ_AMBER + (255,))
        k += 10.5
    p.poly(corners, outline=(20, 22, 19, 255), width=2.0)
    top_i = min(range(4), key=lambda i: corners[i][1])
    p.line([corners[top_i], corners[(top_i + 1) % 4]], (214, 206, 182, 255), 1.8)
    # 裂口
    p.line([pt(-hl * 0.4, -hw * 0.2), pt(0, hw * 0.1), pt(hl * 0.35, hw * 0.5)], (36, 34, 28, 255), 2.0)


def _draw_rebar(p, x0, y0, x1, y1, rng, width=2.6):
    pts = [(x0, y0)]
    n = 4
    for i in range(1, n):
        t = i / n
        px = x0 + (x1 - x0) * t + rng.uniform(-5, 5)
        py = y0 + (y1 - y0) * t + rng.uniform(-5, 5)
        pts.append((px, py))
    pts.append((x1, y1))
    # 末端弯钩
    dx, dy = x1 - pts[-2][0], y1 - pts[-2][1]
    ln = math.hypot(dx, dy) + 1e-6
    pts.append((x1 + (dx / ln) * 5 + (-dy / ln) * 6, y1 + (dy / ln) * 5 + (dx / ln) * 6))
    p.line([(px + 1.0, py + 1.8) for px, py in pts], (8, 12, 12, 255), width + 2.0, cap=True)
    p.line(pts, (156, 92, 44, 255), width, cap=True)
    p.line([(px - 0.5, py - 0.7) for px, py in pts], (236, 164, 92, 255), max(0.9, width * 0.42), cap=True)


def make_rubble(orient):
    if orient == "h":
        w, h = 200, 80
        rng = random.Random(5301)
        cx0, cy0 = w * 0.5, h * 0.54
        rx0, ry0 = w * 0.43, h * 0.36
    else:
        w, h = 80, 200
        rng = random.Random(5302)
        cx0, cy0 = w * 0.52, h * 0.5
        rx0, ry0 = w * 0.37, h * 0.42
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))

    # 1) 烟熏 / 焦痕（柔边）
    scorch = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sd = ImageDraw.Draw(scorch)
    pts = blob_points(cx0, cy0, rx0 * 0.96, ry0 * 0.92, 71 + (0 if orient == "h" else 5), 30, 0.22)
    sd.polygon([(int(x), int(y)) for x, y in pts], fill=(9, 13, 14, 150))
    pts = blob_points(cx0, cy0, rx0 * 0.7, ry0 * 0.66, 72 + (0 if orient == "h" else 5), 26, 0.25)
    sd.polygon([(int(x), int(y)) for x, y in pts], fill=(6, 9, 10, 130))
    out.alpha_composite(scorch.filter(ImageFilter.GaussianBlur(3.0)))
    # 2) 浅灰粉尘圈
    dust = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    dd = ImageDraw.Draw(dust)
    pts = blob_points(cx0, cy0, rx0 * 1.06, ry0 * 1.02, 73 + (0 if orient == "h" else 5), 30, 0.18)
    dd.polygon([(int(x), int(y)) for x, y in pts], fill=(146, 138, 118, 44))
    out.alpha_composite(dust.filter(ImageFilter.GaussianBlur(4.0)))

    p = Pen(w=w, h=h, ss=3)

    # 3) 大块残墙碎片（带残存警示条）
    slabs = []
    if orient == "h":
        slabs = [(80, 44, 21, 7.5, -0.18), (124, 34, 17, 6.5, 0.3), (118, 58, 13, 5.0, 1.35), (64, 58, 11, 5.0, -0.9)]
    else:
        slabs = [(40, 92, 7.5, 22, 1.75), (46, 124, 6.5, 16, 1.3), (32, 132, 5.0, 12, 0.5), (38, 64, 5.0, 10, 2.3)]
    for (sx, sy, hl, hw, ang) in slabs:
        _draw_hazard_slab(p, sx, sy, hl, hw, ang, rng)

    # 4) 钢筋 / 弯管
    if orient == "h":
        rebars = [(56, 36, 96, 26), (102, 50, 148, 56), (128, 40, 172, 22), (74, 60, 122, 68), (146, 62, 182, 48), (92, 24, 120, 14), (30, 48, 62, 52)]
    else:
        rebars = [(34, 46, 24, 92), (48, 62, 54, 118), (32, 110, 20, 156), (46, 122, 58, 166), (28, 140, 40, 182), (52, 34, 60, 74), (40, 162, 26, 192)]
    for (x0, y0, x1, y1) in rebars:
        _draw_rebar(p, x0, y0, x1, y1, rng, width=2.6 if orient == "h" else 2.4)

    # 5) 混凝土碎块（中心密、边缘疏）
    n_chunks = 34 if orient == "h" else 28
    for i in range(n_chunks):
        t = rng.random()
        if orient == "h":
            px = cx0 + rng.gauss(0, 0.42) * w * 0.56
            py = cy0 + rng.gauss(0, 0.42) * h * 0.5
            margin_x, margin_y = 12, 9
        else:
            px = cx0 + rng.gauss(0, 0.42) * w * 0.5
            py = cy0 + rng.gauss(0, 0.42) * h * 0.56
            margin_x, margin_y = 9, 12
        px = clamp(px, margin_x, w - margin_x)
        py = clamp(py, margin_y, h - margin_y)
        r = rng.uniform(2.4, 7.2) * (1.15 if t < 0.45 else 0.9)
        _draw_chunk(p, px, py, r, rng, stretch=rng.uniform(0.9, 1.35))

    # 6) 碎屑 / 粉尘 / 余烬
    for _ in range(34):
        px = rng.uniform(10, w - 10)
        py = rng.uniform(9, h - 9)
        if (px - cx0) ** 2 / (rx0 * 1.05) ** 2 + (py - cy0) ** 2 / (ry0 * 1.05) ** 2 > 1.0:
            continue
        rr = rng.uniform(1.0, 2.8)
        p.circle(px, py, rr, fill=rng.choice([(124, 118, 102), (88, 84, 74), (172, 162, 140), (64, 62, 54)]) + (255,))
    for _ in range(5):
        ex = cx0 + rng.uniform(-rx0 * 0.55, rx0 * 0.55)
        ey = cy0 + rng.uniform(-ry0 * 0.45, ry0 * 0.45)
        p.circle(ex + 0.8, ey + 1.0, 2.8, fill=(28, 22, 16, 255))
        p.circle(ex, ey, 2.2, fill=(255, 170, 84, 255))
        p.circle(ex - 0.5, ey - 0.5, 1.0, fill=(255, 236, 190, 255))
    out.alpha_composite(p.finish())
    return out


# ------------------------------- 光晕 / 夜雾 ---------------------------------

def make_lamp_glow():
    n = 256
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float32)
    cx = (n - 1) * 0.5
    r = np.sqrt((xx - cx) ** 2 + (yy - cx) ** 2) / cx
    a = np.clip(1.0 - r, 0.0, 1.0)
    alpha = (a ** 1.72) * 0.96 * smoothstep(0.0, 0.055, a)
    core = a ** 3.8
    outer = np.array([255, 178, 92], np.float32)
    inner = np.array([255, 240, 200], np.float32)
    rgb = outer[None, None, :] * (1.0 - core[..., None]) + inner[None, None, :] * core[..., None]
    out = np.zeros((n, n, 4), np.float32)
    out[..., :3] = rgb
    out[..., 3] = alpha * 255.0
    # 边缘精确归零并消除环状色阶
    edge = np.clip((1.0 - r) / 0.06, 0.0, 1.0)
    out[..., 3] *= edge
    return Image.fromarray(np.clip(out + 0.5, 0, 255).astype(np.uint8), "RGBA")


def make_fog():
    w, h = 512, 256
    rng = np.random.default_rng(4242)
    white = rng.standard_normal((h, w)).astype(np.float32)
    F = np.fft.fft2(white)
    fy = np.fft.fftfreq(h).astype(np.float32)[:, None]
    fx = np.fft.fftfreq(w).astype(np.float32)[None, :]
    # 横向拉长的雾带 + 细碎卷须，全部在频域构造 → 天然无缝平铺
    w1 = np.exp(-((fx / 0.011) ** 2 + (fy / 0.050) ** 2))
    w2 = np.exp(-((fx / 0.028) ** 2 + (fy / 0.105) ** 2)) * 0.55
    w3 = np.exp(-((fx / 0.055) ** 2 + (fy / 0.040) ** 2)) * 0.22
    field = np.real(np.fft.ifft2(F * (w1 + w2 + w3)))
    field = (field - field.mean()) / (field.std() + 1e-6)
    # 低频团块调制，避免均匀
    rng2 = np.random.default_rng(4243)
    F2 = np.fft.fft2(rng2.standard_normal((h, w)).astype(np.float32))
    wl = np.exp(-((fx / 0.006) ** 2 + (fy / 0.016) ** 2))
    low = np.real(np.fft.ifft2(F2 * wl))
    low = (low - low.mean()) / (low.std() + 1e-6)
    f = smoothstep(-0.55, 1.75, field * 0.85 + low * 0.45)
    f = np.clip(f, 0.0, 1.0) ** 1.35
    alpha = f * 62.0
    rgb = np.zeros((h, w, 3), np.float32)
    base = np.array([178, 205, 200], np.float32)
    warm = np.array([206, 198, 176], np.float32)
    t = np.clip(low * 0.5 + 0.5, 0.0, 1.0)[..., None]
    rgb[:] = base[None, None, :] * (1.0 - t * 0.45) + warm[None, None, :] * (t * 0.45)
    out = np.zeros((h, w, 4), np.float32)
    out[..., :3] = rgb
    out[..., 3] = alpha
    return Image.fromarray(np.clip(out + 0.5, 0, 255).astype(np.uint8), "RGBA")


# ----------------------------------------------------------------------------
# 审阅拼图 shots/art_map.png
# ----------------------------------------------------------------------------

# ----------------------------------------------------------------------------
# 4×4 世界接缝贴片：seam_h / seam_v / minimap_world
# ----------------------------------------------------------------------------

def _mini_post(p, x, y, r=6.6, amber=True):
    p.circle(x + 1.6, y + 2.2, r + 1.4, fill=(7, 13, 15, 255))
    p.circle(x, y, r + 0.8, fill=(46, 58, 56, 255), outline=(10, 16, 16, 255), width=1.8)
    body = (228, 176, 82, 255) if amber else (104, 160, 158, 255)
    p.circle(x, y, r - 0.4, fill=body, outline=(24, 28, 24, 255), width=1.4)
    for k in range(2):
        p.line([(x - r * 0.55, y - 2.8 + k * 5.0), (x + r * 0.55, y - 5.2 + k * 5.0)], (28, 30, 26, 255), 2.8)
    p.line([(x - r * 0.42, y - 3.8), (x + r * 0.42, y - 6.2)], (255, 230, 168, 255), 1.2)
    p.circle(x, y, r * 0.40, fill=(255, 238, 196, 255))
    p.circle(x - 0.8, y - 0.8, r * 0.19, fill=(255, 255, 248, 255))


def _mini_pillar(p, x, y, s=15.0, amber=True):
    """巷口闸柱：方形黄黑警示柱 + 顶部信标。"""
    hw = s * 0.5
    p.rrect(x - hw + 1.8, y - hw + 2.6, s, s, 3, fill=(7, 13, 15, 255))
    p.rrect(x - hw, y - hw, s, s, 3, fill=(72, 82, 74, 255), outline=(10, 16, 16, 255), width=2.0)
    for k in range(-1, 2):
        p.line([(x - hw + 2.0, y + k * 4.4 + 2.2), (x + hw - 2.0, y + k * 4.4 - 2.2)], (240, 186, 84, 255), 3.2)
    p.circle(x, y, 4.2, fill=(32, 34, 28, 255), outline=(10, 16, 16, 255), width=1.4)
    p.circle(x, y, 3.2, fill=(255, 212, 126, 255) if amber else (160, 232, 224, 255))
    p.circle(x - 0.9, y - 0.9, 1.3, fill=(255, 252, 236, 255))


def _mini_rebar_line(p, pts, width=2.0):
    p.line([(x + 1.0, y + 1.6) for x, y in pts], (8, 12, 12, 255), width + 1.6, cap=True)
    p.line(pts, (160, 96, 46, 255), width, cap=True)
    p.line([(x - 0.4, y - 0.6) for x, y in pts], (236, 164, 92, 255), max(0.8, width * 0.45), cap=True)


def _apply_mini_light(arr, w, h, lights, bloom=0.26, grain_amp=0.011):
    xs = np.arange(w, dtype=np.float32)[None, :]
    ys = np.arange(h, dtype=np.float32)[:, None]
    light = np.zeros((h, w, 3), np.float32)
    for (cx, cy, rx, ry, col, strength, power) in lights:
        d = np.sqrt(((xs - cx) / rx) ** 2 + ((ys - cy) / ry) ** 2)
        f = np.clip(1.0 - d, 0.0, 1.0) ** power
        light += f[..., None] * (np.array(col, np.float32) * strength)
    L = np.clip(light, 0.0, 0.93)
    arr = 1.0 - (1.0 - arr) * (1.0 - L)
    lum = arr @ np.array([0.2126, 0.7152, 0.0722], np.float32)
    bright = np.clip((arr - 0.66) / 0.34, 0.0, 1.0) * np.clip((lum - 0.42) / 0.34, 0.0, 1.0)[..., None]
    bimg = Image.fromarray((np.clip(bright, 0, 1) * 255).astype(np.uint8), "RGB")
    b1 = np.asarray(bimg.filter(ImageFilter.GaussianBlur(4.0)), np.float32) / 255.0
    arr = 1.0 - (1.0 - arr) * (1.0 - np.clip(b1 * bloom, 0.0, 0.5))
    arr += grain(w, h, 7199, 1.0)[..., None] * grain_amp
    return np.clip(arr, 0.0, 1.0)


def make_seam_h():
    """200×440 横向道路连接段。内容对齐世界 y=690..1130（贴放矩形 seam_x-100, 690, 200, 440）。
    标线相位与 park_bg 完全一致（中线 2314..2400 与 2474..2500；车道虚线 2356..2400 与 2476..2500）。"""
    w, h = int(SEAMS.get("hW", 200)), int(SEAMS.get("hH", 440))
    ry0 = int(WORLD["road"]["y0"])
    xs = np.arange(w, dtype=np.float32)[None, :]
    ys = np.arange(h, dtype=np.float32)[:, None]

    n1 = fbm(w, h, 7101, (3, 6), 3, 0.55)
    n2 = fbm(w, h, 7102, (15, 30), 3, 0.55)
    n3 = fbm(w, h, 7103, (64, 128), 2, 0.6)
    t = np.clip(0.55 + 1.15 * (n2 - 0.5) + 0.65 * (n1 - 0.5), 0.0, 1.0)
    lo = np.array([30, 48, 51], np.float32) / 255.0
    hi = np.array([48, 72, 74], np.float32) / 255.0
    arr = lo[None, None, :] + (hi - lo)[None, None, :] * t[..., None]
    arr *= (1.0 + (n3[..., None] - 0.5) * 0.13)
    for wy, amp, sig in ((46, 0.055, 12), (82, 0.045, 11), (148, 0.05, 11), (178, 0.04, 10),
                         (240, 0.05, 11), (272, 0.04, 10), (348, 0.055, 12), (382, 0.045, 11)):
        arr *= (1.0 + amp * np.exp(-((ys - wy) ** 2) / (2 * sig * sig)))[..., None]
    arr *= (1.0 + grain(w, h, 7104, 1.0)[..., None] * 0.05)
    base = Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8), "RGB").convert("RGBA")

    # 油渍 + 水渍 + 胎痕（柔边 1x）
    soft = Image.new("RGBA", (w, h), (0, 0, 0, 0))

    def add_soft(pts, fill, blur=2.0, width=None):
        tmp = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        td = ImageDraw.Draw(tmp)
        pp = [(int(round(x)), int(round(y))) for x, y in pts]
        if width is None:
            td.polygon(pp, fill=fill)
        else:
            td.line(pp, fill=fill, width=int(round(width)), joint="curve")
        soft.alpha_composite(tmp.filter(ImageFilter.GaussianBlur(blur)))

    for (cx, cy, rx, ry, sd) in ((44, 252, 27, 13, 7211), (156, 60, 22, 11, 7212), (120, 394, 28, 12, 7213)):
        add_soft(blob_points(cx, cy, rx, ry, sd, 22, 0.32), (9, 16, 18, 116), 2.2)
        add_soft(blob_points(cx - rx * 0.2, cy - ry * 0.15, rx * 0.4, ry * 0.3, sd + 2, 16, 0.3), (48, 78, 80, 60), 2.4)
    # 刹车胎痕
    for (pts, alp) in (
        ([(24, 286), (58, 264), (96, 258), (138, 270), (168, 292)], 118),
        ([(30, 302), (64, 280), (100, 274), (140, 286), (166, 306)], 96),
        ([(120, 212), (146, 202), (176, 206), (194, 220)], 84),
    ):
        add_soft(pts, (8, 16, 18, alp), 1.5, width=7.0)
    # 水渍：冷青反光 + 暖灯倒影
    for (cx, cy, rx, ry, sd) in ((72, 338, 38, 12, 7221), (150, 130, 28, 9, 7222)):
        add_soft(blob_points(cx, cy, rx, ry, sd, 26, 0.24), (8, 22, 26, 156), 1.0)
        add_soft(blob_points(cx - rx * 0.1, cy - ry * 0.22, rx * 0.62, ry * 0.48, sd + 3, 22, 0.2), (62, 106, 110, 122), 1.5)
        add_soft(blob_points(cx - rx * 0.28, cy - ry * 0.32, rx * 0.32, ry * 0.26, sd + 5, 16, 0.2), (134, 180, 176, 70), 1.1)
        add_soft([(cx - rx * 0.36 + i * rx * 0.14, cy - ry * 0.32 + math.sin(i * 1.1 + sd) * 2.2) for i in range(6)],
                 (255, 196, 112, 104), 1.2, width=3.2)
        arc = [(cx + math.cos(math.pi * (1.1 + 0.32 * i / 8.0)) * rx * 0.82, cy + math.sin(math.pi * (1.1 + 0.32 * i / 8.0)) * ry * 0.78) for i in range(9)]
        add_soft(arc, (168, 204, 196, 96), 0.8, width=2.0)
    base.alpha_composite(soft)

    # 标线（相位与 park_bg 无缝衔接；应用磨损）
    pp = Pen(w=w, h=h, ss=2)
    pp.rect(0, 12, w, 5, fill=rgba(ROAD_WHITE, 150))
    pp.rect(0, 425, w, 5, fill=rgba(ROAD_WHITE, 150))
    # 中线：2314..2400 → 本地 14..100；2474..2560 → 本地 174..260（裁到 200）
    pp.rrect(14, 194, 86, 12, 5.5, fill=rgba(ROAD_YELLOW, 232))
    pp.rrect(174, 194, 40, 12, 5.5, fill=rgba(ROAD_YELLOW, 232))
    # 车道虚线：2356..2400 → 本地 56..100；2476..2520 → 本地 176..220（裁到 200）
    for ly in (788, 1002):
        pp.rrect(56, ly - 2.5, 44, 5, 2.5, fill=rgba(ROAD_WHITE, 120))
        pp.rrect(176, ly - 2.5, 44, 5, 2.5, fill=rgba(ROAD_WHITE, 120))
    paint = pp.finish()
    parr = np.asarray(paint, np.float32) / 255.0
    fine = fbm(w, h, 7301, (64, 120), 2, 0.6)
    mid = fbm(w, h, 7302, (12, 26), 3, 0.58)
    wear = np.clip(0.52 + 1.3 * (0.5 * mid + 0.5 * fine), 0, 1)
    holes = 1.0 - smoothstep(0.32, 0.44, 0.55 * mid + 0.45 * fine)
    parr[..., 3] *= wear * (1.0 - 0.78 * holes)
    base.alpha_composite(Image.fromarray((np.clip(parr, 0, 1) * 255).astype(np.uint8), "RGBA"))

    # 地面细节：路缘唇边 / 裂缝 / 检修盖 / 纸屑落叶 / 立柱底座
    gp = Pen(w=w, h=h, ss=2)
    # 上下路缘唇（与 park_bg 路缘立面同色，盖住道路带上下边缘 → 接缝处“可见路缘”）
    gp.rect(0, 0, w, 7, fill=(42, 58, 58, 255))
    gp.line([(0, 6.6), (w, 6.6)], (86, 104, 100, 255), 1.6)
    gp.line([(0, 0.8), (w, 0.8)], (24, 36, 38, 255), 1.6)
    gp.rect(0, 433, w, 7, fill=(42, 58, 58, 255))
    gp.line([(0, 433.4), (w, 433.4)], (86, 104, 100, 255), 1.6)
    gp.line([(0, 439.0), (w, 439.0)], (24, 36, 38, 255), 1.6)
    for jx in (46, 136):
        gp.line([(jx, 1.4), (jx, 6.6)], (28, 42, 44, 255), 1.8)
        gp.line([(jx, 433.4), (jx, 438.6)], (28, 42, 44, 255), 1.8)
    # 裂缝
    draw_crack(gp, 38, 300, 0.42, 62, 7401, (20, 33, 36, 255), (52, 74, 76, 255), 2.2, 2)
    draw_crack(gp, 156, 224, -0.32, 70, 7402, (20, 33, 36, 255), (52, 74, 76, 255), 2.2, 2)
    draw_crack(gp, 92, 64, 0.72, 42, 7403, (20, 33, 36, 255), (52, 74, 76, 255), 1.9, 1)
    draw_crack(gp, 168, 398, -0.5, 44, 7404, (20, 33, 36, 255), (52, 74, 76, 255), 1.9, 1)
    # 灌缝黑条
    rr = random.Random(7408)
    pts = [(10 + i * 3.6, 162 + math.sin(i * 0.48) * 4.0 + rr.uniform(-0.8, 0.8)) for i in range(20)]
    gp.line(pts, (13, 23, 25, 255), 5.0)
    gp.line([(x - 0.8, y - 1.6) for x, y in pts], (58, 80, 80, 255), 1.2)
    gp.line(pts, (15, 26, 28, 255), 2.8)
    # 小检修盖
    gp.rrect(148, 356, 22, 15, 2.6, fill=(54, 70, 68, 255), outline=(20, 32, 33, 255), width=1.8)
    gp.line([(152, 361), (166, 361)], (28, 42, 44, 255), 1.6)
    gp.line([(152, 365.5), (166, 365.5)], (28, 42, 44, 255), 1.6)
    gp.line([(151, 358), (167, 358)], (96, 110, 104, 255), 1.2)
    # 纸屑 / 落叶
    rr = random.Random(7411)
    for _ in range(9):
        px, py = rr.uniform(16, w - 18), rr.uniform(28, h - 28)
        if rr.random() < 0.5:
            aw, ah = rr.uniform(4, 8), rr.uniform(4, 8)
            gp.poly([(px - aw, py), (px, py - ah), (px + aw, py), (px, py + ah)], fill=mix((150, 142, 114), (202, 190, 158), rr.random()) + (255,))
        else:
            gp.ellipse(px, py, rr.uniform(3, 6), rr.uniform(1.6, 3.0), fill=rr.choice([(94, 92, 52), (116, 96, 52), (68, 82, 50)]) + (255,))
    # 立柱底座
    for (px, py) in ((20, 25), (180, 25), (20, 415), (180, 415)):
        gp.ellipse(px, py, 10.5, 9.5, fill=(22, 34, 36, 255))
        gp.ellipse(px, py, 7.5, 7.0, fill=(40, 54, 54, 255), outline=(76, 92, 88, 255), width=1.2)
    base.alpha_composite(gp.finish())

    # 小立柱（4 根，位于闸口两端）
    op = Pen(w=w, h=h, ss=2)
    for (px, py) in ((20, 25), (180, 25), (20, 415), (180, 415)):
        _mini_post(op, px, py, 6.6)
    # 两侧小反光道钉
    for (px, py) in ((34, 246), (166, 246), (34, 330), (166, 330)):
        op.rrect(px - 5, py - 3.4, 10, 6.8, 2.4, fill=(234, 182, 86, 255), outline=(24, 26, 22, 255), width=1.4)
        op.rrect(px - 3, py - 1.4, 6, 2.8, 1.2, fill=(255, 242, 204, 255))
    base.alpha_composite(op.finish())

    # 灯光：左侧路灯（世界 2270, 683 → 本地 -30,-7）暖光 + 闸口青灯
    lights = [
        (-30, -7, 182.4, 224.2, (1.0, 0.69, 0.34), 0.55, 2.3),
        (-30, 2, 64.6, 66.0, (1.0, 0.84, 0.58), 0.22, 2.0),
        (16, 16, 46, 46, (0.36, 0.80, 0.82), 0.24, 2.4),
        (16, 434, 46, 46, (0.36, 0.80, 0.82), 0.24, 2.4),
        (180, 16, 46, 46, (0.36, 0.80, 0.82), 0.24, 2.4),
        (180, 434, 46, 46, (0.36, 0.80, 0.82), 0.24, 2.4),
        (20, 25, 24, 24, (1.0, 0.82, 0.52), 0.20, 2.4),
        (180, 25, 24, 24, (1.0, 0.82, 0.52), 0.20, 2.4),
        (20, 415, 24, 24, (1.0, 0.82, 0.52), 0.20, 2.4),
        (180, 415, 24, 24, (1.0, 0.82, 0.52), 0.20, 2.4),
    ]
    rgb = np.asarray(base.convert("RGB"), np.float32) / 255.0
    arr = _apply_mini_light(rgb, w, h, lights, bloom=0.26, grain_amp=0.010)
    # 透明羽化：左右各 10px；上下 2px 轻羽化
    feather = (smoothstep(0.0, 10.0, xs) * (1.0 - smoothstep(190.0, 200.0, xs)) *
               smoothstep(0.0, 2.0, ys) * (1.0 - smoothstep(438.0, 440.0, ys)))
    rgba_arr = np.zeros((h, w, 4), np.float32)
    rgba_arr[..., :3] = arr * 255.0
    rgba_arr[..., 3] = feather * 255.0
    return Image.fromarray(np.clip(rgba_arr + 0.5, 0, 255).astype(np.uint8), "RGBA")


def make_seam_v():
    """180×240 纵向装卸巷口连接段。内容对齐巷口中心 x=1116（gates.alley 1048..1184），
    贴放矩形 (1026, seam_y-120, 180, 240)；含上下两处栅栏闸口（seam_y-86 与 seam_y+80 附近）。"""
    w, h = int(SEAMS.get("vW", 180)), int(SEAMS.get("vH", 240))
    xs = np.arange(w, dtype=np.float32)[None, :]
    ys = np.arange(h, dtype=np.float32)[:, None]
    n1 = fbm(w, h, 7501, (4, 5), 3, 0.55)
    n2 = fbm(w, h, 7502, (18, 24), 3, 0.55)
    n3 = fbm(w, h, 7503, (72, 96), 2, 0.6)

    # 底：围栏外暗地
    arr = np.zeros((h, w, 3), np.float32)
    arr[:] = np.array([23, 36, 35], np.float32) / 255.0
    arr *= (1.0 + (n2[..., None] - 0.5) * 0.22 + (n1[..., None] - 0.5) * 0.16)

    def fill(x0, y0, x1, y1, col, amt=0.14):
        n = (n2[y0:y1, x0:x1] - 0.5) * 1.1 + (n3[y0:y1, x0:x1] - 0.5) * 0.7
        arr[y0:y1, x0:x1] = np.array(col, np.float32) / 255.0 * (1.0 + n[..., None] * amt)

    def fill_mask(x0, y0, x1, y1, col, amt=0.14):
        n = (n2 - 0.5) * 1.1 + (n3 - 0.5) * 0.7
        colv = np.array(col, np.float32) / 255.0 * (1.0 + n[..., None] * amt)
        sl = (slice(y0, y1), slice(x0, x1))
        arr[sl] = arr[sl] * 0.15 + colv[sl] * 0.85

    # 上/下混凝土场坪（与 park_bg 南北场坪同色）；中间泥土 / 荒草带
    fill(0, 0, w, 28, (44, 61, 62))
    fill(0, 228, w, 240, (46, 63, 63))
    fill(0, 28, w, 40, (33, 46, 39), 0.2)
    fill(0, 200, w, 228, (33, 46, 39), 0.2)
    # 巷口通道沥青（整条 22..158）
    fill(22, 0, 158, 240, (32, 50, 52), 0.16)
    # 通道内轮胎磨痕（两条纵向暗带）
    for wx, amp, sig in ((54, 0.07, 9), (126, 0.07, 9), (90, -0.035, 14)):
        arr *= (1.0 + amp * np.exp(-((xs - wx) ** 2) / (2 * sig * sig)))[..., None] * np.ones((h, 1, 1), np.float32)
    arr *= (1.0 + grain(w, h, 7504, 1.0)[..., None] * 0.055)
    base = Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8), "RGB").convert("RGBA")

    # 柔边：油渍 / 胎痕 / 水渍
    soft = Image.new("RGBA", (w, h), (0, 0, 0, 0))

    def add_soft(pts, fill_, blur=2.0, width=None):
        tmp = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        td = ImageDraw.Draw(tmp)
        pp = [(int(round(x)), int(round(y))) for x, y in pts]
        if width is None:
            td.polygon(pp, fill=fill_)
        else:
            td.line(pp, fill=fill_, width=int(round(width)), joint="curve")
        soft.alpha_composite(tmp.filter(ImageFilter.GaussianBlur(blur)))

    add_soft(blob_points(64, 126, 24, 34, 7601, 22, 0.3), (9, 16, 18, 120), 2.4)
    add_soft(blob_points(128, 78, 20, 24, 7602, 20, 0.3), (9, 16, 18, 104), 2.2)
    for (pts, alp) in (([(46, 190), (52, 160), (60, 130), (64, 100)], 108), ([(120, 186), (128, 156), (134, 128), (132, 100)], 96)):
        add_soft(pts, (7, 14, 16, alp), 1.6, width=8.0)
    # 小水洼
    add_soft(blob_points(62, 146, 20, 12, 7605, 22, 0.24), (8, 22, 26, 150), 1.0)
    add_soft(blob_points(59, 143, 12, 6, 7606, 18, 0.2), (62, 106, 110, 118), 1.5)
    add_soft([(50 + i * 5, 144 + math.sin(i * 1.2 + 2) * 2.0) for i in range(6)], (255, 196, 112, 92), 1.2, width=3.0)
    base.alpha_composite(soft)

    # 标线 / 警示：导向箭头 / 虚线 / 黄线 / 闸口警示带 / 侧护边
    pp = Pen(w=w, h=h, ss=2)
    # 通道两侧黄线（贯穿顶底场坪与通道）
    pp.rrect(27, 3, 4.5, 234, 2, fill=rgba(FLOOR_YELLOW, 150))
    pp.rrect(148.5, 3, 4.5, 234, 2, fill=rgba(FLOOR_YELLOW, 150))
    # 短虚线（引导）
    for yy in (48, 62, 180, 194):
        pp.rrect(187 - 2 - 2.2, yy, 4.4, 10, 2, fill=rgba(FLOOR_YELLOW, 190))
    # 双向导向箭头（上：指向北 / 下：指向南）
    arrow(pp, 90, 86, "up", 34, 13, 6.5, 19, rgba((250, 226, 168), 224))
    arrow(pp, 90, 154, "down", 34, 13, 6.5, 19, rgba((250, 226, 168), 224))
    # 闸口警示带（覆盖旧栅栏线：本地 y=30..39 与 195..204）
    for (hy0) in (30, 195):
        pp.rect(22, hy0, 136, 9.4, fill=(24, 27, 24, 238))
        diag_hatch(pp, 22, hy0, 136, 9.4, (240, 186, 86, 238), 13, 5.0, 1.0)
        pp.rect(22, hy0 - 1.2, 136, 1.8, fill=(116, 132, 122, 236))
        pp.rect(22, hy0 + 9.4, 136, 1.6, fill=(8, 12, 12, 236))
    # 上下场坪地面引导黄色斜纹（闸口前）
    diag_hatch(pp, 34, 12, 112, 13, rgba(FLOOR_YELLOW, 95), 18, 4.6, 0.9)
    diag_hatch(pp, 34, 214, 112, 12, rgba(FLOOR_YELLOW, 95), 18, 4.6, 0.9)
    paint = pp.finish()
    parr = np.asarray(paint, np.float32) / 255.0
    fine = fbm(w, h, 7601, (60, 80), 2, 0.6)
    mid = fbm(w, h, 7602, (12, 16), 3, 0.58)
    wear = np.clip(0.54 + 1.25 * (0.5 * mid + 0.5 * fine), 0, 1)
    holes = 1.0 - smoothstep(0.32, 0.44, 0.55 * mid + 0.45 * fine)
    parr[..., 3] *= wear * (1.0 - 0.7 * holes)
    base.alpha_composite(Image.fromarray((np.clip(parr, 0, 1) * 255).astype(np.uint8), "RGBA"))

    # 地面细节：黄黑侧护边（通道两侧的警示路缘块）/ 裂缝 / 栅栏残段 / 杂草 / 碎屑
    gp = Pen(w=w, h=h, ss=2)
    # 通道侧护边块：本地 x=12..22 与 158..168，位于两栅栏之间
    for side_x in (12, 158):
        k = 0
        yy = 43.0
        while yy < 190.0:
            amber = (k % 2 == 0)
            col = (236, 180, 82, 255) if amber else (28, 31, 27, 255)
            gp.rrect(side_x, yy, 10, 11.4, 2.2, fill=col, outline=(10, 16, 16, 255), width=1.8)
            if amber:
                gp.line([(side_x + 2, yy + 2.2), (side_x + 8, yy + 2.2)], (255, 230, 168, 255), 1.4)
                gp.line([(side_x + 2, yy + 9.2), (side_x + 8, yy + 9.2)], (150, 108, 46, 255), 1.4)
            else:
                gp.circle(side_x + 5, yy + 5.7, 1.8, fill=(255, 208, 120, 255))
            yy += 12.0
            k += 1
    # 栅栏残段（本地 y=34 / y=200，位于闸柱外侧，与 park_bg 栅栏线相接）
    for fy in (34, 200):
        for (xa, xb) in ((3, 12), (168, 177)):
            gp.rect(xa, fy - 2.4, xb - xa, 4.8, fill=(25, 38, 38, 255))
            for xx in range(xa, xb, 4):
                gp.line([(xx, fy + 2.4), (xx + 4, fy - 2.4)], (60, 82, 80, 255), 1.0)
            gp.line([(xa, fy - 3.4), (xb, fy - 3.4)], (126, 146, 134, 255), 1.6)
            gp.line([(xa, fy + 3.4), (xb, fy + 3.4)], (60, 82, 80, 255), 1.4)
    # 泥土带上的杂草（通道外侧，避开通道）
    rr = random.Random(7701)
    for _ in range(16):
        gx = rr.choice([rr.uniform(2, 12), rr.uniform(168, 178)])
        gy = rr.uniform(46, 188)
        draw_tuft(gp, gx, gy, rr.uniform(6, 11), rr, (28, 42, 34))
    for (gx, gy) in ((6, 30), (174, 30), (6, 208), (174, 208), (40, 206), (140, 208)):
        draw_tuft(gp, gx, gy, rr.uniform(6, 10), rr, (30, 44, 36))
    # 裂缝
    draw_crack(gp, 74, 118, 0.5, 44, 7702, (19, 31, 34, 255), (52, 72, 74, 255), 2.0, 2)
    draw_crack(gp, 116, 150, -0.6, 38, 7703, (19, 31, 34, 255), (52, 72, 74, 255), 1.9, 1)
    draw_crack(gp, 60, 60, 0.9, 28, 7704, (19, 31, 34, 255), (52, 72, 74, 255), 1.8, 1)
    # 场坪接缝 / 小碎屑
    gp.line([(0, 17), (w, 17)], (34, 47, 47, 255), 1.8)
    gp.line([(0, 18.4), (w, 18.4)], (62, 80, 78, 255), 0.9)
    gp.line([(0, 222), (w, 222)], (34, 47, 47, 255), 1.8)
    gp.line([(0, 223.4), (w, 223.4)], (62, 80, 78, 255), 0.9)
    for _ in range(10):
        px, py = rr.uniform(14, w - 14), rr.uniform(20, h - 20)
        if 24 < px < 156 and (42 < py < 192):
            continue
        gp.ellipse(px, py, rr.uniform(1.6, 3.4), rr.uniform(1.0, 2.2), fill=rr.choice([(142, 132, 104), (164, 150, 116), (96, 90, 72)]) + (255,))
    # 闸柱底座
    for (px, py) in ((18, 34), (162, 34), (18, 200), (162, 200)):
        gp.ellipse(px, py, 12, 11, fill=(16, 26, 27, 255))
        gp.ellipse(px, py, 8.6, 8.0, fill=(42, 56, 54, 255), outline=(82, 98, 92, 255), width=1.2)
    base.alpha_composite(gp.finish())

    # 闸柱 + 反光钉 + 小立柱
    op = Pen(w=w, h=h, ss=2)
    for (px, py) in ((18, 34), (162, 34), (18, 200), (162, 200)):
        _mini_pillar(op, px, py, 15.0, amber=True)
    for (px, py) in ((24, 86), (156, 86), (24, 148), (156, 148)):
        op.rrect(px - 3.4, py - 5.4, 6.8, 10.8, 2.4, fill=(234, 182, 86, 255), outline=(24, 26, 22, 255), width=1.4)
        op.rrect(px - 1.4, py - 3.4, 2.8, 6.8, 1.2, fill=(255, 242, 204, 255))
    # 通道口顶端/底端小立柱
    _mini_post(op, 90, 27, 5.6, amber=True)
    _mini_post(op, 90, 213, 5.6, amber=True)
    base.alpha_composite(op.finish())

    lights = [
        (18, 34, 40, 40, (1.0, 0.70, 0.36), 0.46, 2.3),
        (162, 34, 40, 40, (1.0, 0.70, 0.36), 0.46, 2.3),
        (18, 200, 40, 40, (1.0, 0.70, 0.36), 0.46, 2.3),
        (162, 200, 40, 40, (1.0, 0.70, 0.36), 0.46, 2.3),
        (90, 120, 46, 84, (0.62, 0.84, 0.82), 0.16, 2.0),
        (90, 26, 34, 24, (1.0, 0.78, 0.46), 0.22, 2.2),
        (90, 214, 34, 24, (1.0, 0.78, 0.46), 0.22, 2.2),
    ]
    rgb = np.asarray(base.convert("RGB"), np.float32) / 255.0
    arr = _apply_mini_light(rgb, w, h, lights, bloom=0.28, grain_amp=0.010)
    feather = (smoothstep(0.0, 12.0, ys) * (1.0 - smoothstep(228.0, 240.0, ys)) *
               smoothstep(0.0, 8.0, xs) * (1.0 - smoothstep(172.0, 180.0, xs)))
    rgba_arr = np.zeros((h, w, 4), np.float32)
    rgba_arr[..., :3] = arr * 255.0
    rgba_arr[..., 3] = feather * 255.0
    return Image.fromarray(np.clip(rgba_arr + 0.5, 0, 255).astype(np.uint8), "RGBA")


def make_minimap_world(minimap):
    """480×320 RGB：minimap 4×4 平铺（每块 120×80），带接缝细线 / 道路与巷口闸标。"""
    Wm, Hm = 480, 320
    S = 2
    CW, CH = Wm * S, Hm * S
    tw, th = 120, 80
    canvas = Image.new("RGB", (CW, CH), (10, 19, 21))
    tile = minimap.resize((tw * S, th * S), Image.Resampling.LANCZOS)
    for ty in range(4):
        for tx in range(4):
            canvas.paste(tile, (tx * tw * S, ty * th * S))
    d = ImageDraw.Draw(canvas, "RGBA")
    # 2x 画布下：1 世界像素 = 0.1 画布像素（与 minimap 1× 相同密度）→ 单块 240×160
    k = 0.1

    # 接缝细线（低对比，仅作 4×4 区块提示）
    seam_col = (5, 12, 14, 86)
    for i in range(1, 4):
        d.line((i * tw * S, 0, i * tw * S, CH), fill=seam_col, width=2)
        d.line((0, i * th * S, CW, i * th * S), fill=seam_col, width=2)

    # 纵向接缝（列与列之间）：每行都补道路底色 / 中线短划 / 闸柱点 / 栅栏缺口门标
    for i in range(1, 4):
        sx = i * tw * S
        for ty in range(4):
            oy = ty * th * S
            d.rectangle((sx - 3, oy + 690 * k, sx + 3, oy + 1130 * k), fill=(33, 53, 56, 255))
            d.rectangle((sx - 4.6, oy + 884 * k, sx + 4.0, oy + 896 * k), fill=(92, 80, 50, 255))
            for gy in (706, 1124):
                d.ellipse((sx - 2.4, oy + gy * k - 2.4, sx + 2.4, oy + gy * k + 2.4), fill=(148, 118, 64, 255))
            for gy in (F_T, F_B):
                d.rectangle((sx - 4.5, oy + gy * k - 1.4, sx + 4.5, oy + gy * k + 1.4), fill=(104, 84, 50, 255))

    # 横向接缝（行与行之间）：巷口通道连接段 + 闸柱点
    for j in range(1, 4):
        sy = j * th * S
        for tx in range(4):
            ox = tx * tw * S
            ax0 = ox + GA_X0 * k
            ax1 = ox + GA_X1 * k
            d.rectangle((ax0, sy - 10, ax1, sy + 10), fill=(25, 40, 42, 255))
            # 通道黄线 / 中线
            d.rectangle((ax0 + 2.2, sy - 9, ax0 + 3.6, sy + 9), fill=(96, 82, 50, 255))
            d.rectangle((ax1 - 3.6, sy - 9, ax1 - 2.2, sy + 9), fill=(96, 82, 50, 255))
            d.rectangle(((ax0 + ax1) * 0.5 - 1.0, sy - 8, (ax0 + ax1) * 0.5 + 1.0, sy + 8), fill=(116, 96, 58, 255))
            for px in (ax0 + 1.4, ax1 - 1.4):
                for py in (sy - 9, sy + 9):
                    d.ellipse((px - 2.2, py - 2.2, px + 2.2, py + 2.2), fill=(150, 118, 64, 255))

    # 外框 + 轻微暗角
    arr = np.asarray(canvas, np.float32) / 255.0
    xs = np.arange(CW, dtype=np.float32)[None, :] / (CW - 1)
    ys = np.arange(CH, dtype=np.float32)[:, None] / (CH - 1)
    d2 = ((xs - 0.5) / 0.5) ** 2 + ((ys - 0.5) / 0.5) ** 2
    arr *= (1.0 - 0.14 * np.clip(d2, 0, 1.7) / 1.7)[..., None]
    arr += grain(CW, CH, 7791, 1.0)[..., None] * 0.008
    out = Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8), "RGB").resize((Wm, Hm), Image.Resampling.LANCZOS)
    dd = ImageDraw.Draw(out)
    dd.rectangle((0, 0, Wm - 1, Hm - 1), outline=(22, 40, 42), width=1)
    return out

def _pvf(size, bold=False):
    return load_font(size, bold=bold)


def make_art_map(park_bg, minimap, wall_h, wall_v, rubble_h, rubble_v, glow, fog, seam_h, seam_v, minimap_world, ground_tile=None):
    PW, PH = 1760, 3800 if ground_tile is not None else 2880
    bg_top, bg_bot = (13, 26, 29), (7, 14, 16)
    yy = np.linspace(0.0, 1.0, PH, dtype=np.float32)[:, None, None]
    bg = (np.array(bg_top, np.float32)[None, None, :] * (1 - yy) + np.array(bg_bot, np.float32)[None, None, :] * yy)
    bg = np.broadcast_to(bg, (PH, PW, 3)).copy()
    bg += grain(PW, PH, 771, 1.0)[..., None] * 2.2
    canvas = Image.fromarray(np.clip(bg, 0, 255).astype(np.uint8), "RGB").convert("RGBA")
    d = ImageDraw.Draw(canvas)
    warm = (255, 212, 140)
    cream = (242, 234, 216)
    teal = (155, 190, 184)
    muted = (112, 146, 143)
    amber = (240, 176, 74)
    line_col = (42, 70, 72)

    def txt(x, y, s, size=14, fill=cream, anchor="la", bold=False, spacing=0.0):
        f = _pvf(size, bold=bold)
        if spacing:
            cur = x
            if anchor == "ma":
                total = sum(f.getlength(ch) for ch in s) + spacing * (len(s) - 1)
                cur = x - total * 0.5
            for ch in s:
                d.text((cur, y), ch, font=f, fill=fill, anchor="la")
                cur += f.getlength(ch) + spacing
        else:
            d.text((x, y), s, font=f, fill=fill, anchor=anchor)

    def section(y, num, title, sub=""):
        d.rectangle((32, y + 7, 38, y + 25), fill=amber)
        txt(48, y + 2, f"{num}", 18, amber, bold=True)
        txt(78, y + 2, title, 20, cream, bold=True)
        if sub:
            txt(78 + _pvf(20, True).getlength(title) + 16, y + 8, sub, 13, muted)

    def framed(im, x, y, border=True):
        canvas.alpha_composite(im.convert("RGBA"), (int(x), int(y)))
        if border:
            d.rectangle((x - 1, y - 1, x + im.width, y + im.height), outline=line_col)

    # ---------------- header ----------------
    d.rectangle((32, 28, 38, 64), fill=amber)
    txt(52, 20, "《僵尸危机》 · 夜间物流园场景贴图", 34, cream, bold=True)
    txt(54, 62, "ART MAP REVIEW   ·   2400×1600 RGB   ·   config/world.json 单一布局源   ·   程序化生成 / 固定种子", 13, teal, spacing=0.6)
    txt(PW - 32, 30, "03 号仓 · NIGHT SHIFT", 14, muted, anchor="ra")
    txt(PW - 32, 52, "art_map.png", 13, amber, anchor="ra")
    d.line((32, 86, PW - 32, 86), fill=line_col, width=1)

    # ---------------- section 1: 整图 + 小地图 + 雾 + 光晕 ----------------
    section(96, "01", "park_bg.png", "整图 0.5× 预览 · 仓库 / 道路 / 堆场 / 灯光 / 可破坏墙基槽")
    full = park_bg.resize((1200, 800), Image.Resampling.LANCZOS)
    framed(full, 32, 126)

    rx = 1262
    txt(rx, 100, "minimap.png", 14, cream, bold=True)
    txt(rx + 104, 102, "240×160 · 2× 预览 · 低对比 HUD 底图", 12, muted)
    mm2 = minimap.resize((480, 320), Image.Resampling.LANCZOS)
    framed(mm2, rx, 126)
    # minimap 动态点示意（右侧小标注，不写入贴图）
    txt(rx, 456, "fog.png", 14, cream, bold=True)
    txt(rx + 68, 458, "512×256 · 0.9× · 频域构造可平铺夜雾", 12, muted)
    fog_show = Image.new("RGB", (512, 256), (18, 36, 38))
    fog_layer = Image.new("RGB", (512, 256), (28, 52, 54))
    fog_layer.paste(fog.convert("RGB"), (0, 0), fog.getchannel("A"))
    fog_show.paste(fog_layer, (0, 0))
    framed(fog_show.resize((460, 230), Image.Resampling.LANCZOS), rx + 8, 484)
    txt(rx, 724, "lamp_glow.png", 14, cream, bold=True)
    txt(rx + 108, 726, "256×256 · 直通 alpha 径向光晕", 12, muted)
    gbox = Image.new("RGBA", (156, 156), (13, 26, 28, 255))
    dg = ImageDraw.Draw(gbox)
    dg.ellipse((78 - 48, 78 - 48, 78 + 48, 78 + 48), fill=(31, 48, 48, 255))
    glow160 = glow.resize((156, 156), Image.Resampling.LANCZOS)
    gbox.alpha_composite(glow160, (0, 0))
    framed(gbox, rx, 752)
    txt(rx + 176, 766, "暖琥珀光池叠加 / 闪烁", 13, teal)
    txt(rx + 176, 790, "中心亮 · 边缘 alpha = 0", 12, muted)
    txt(rx + 176, 812, "直通 alpha（非预乘）", 12, muted)
    txt(rx + 176, 834, "建议叠加 alpha 0.2~0.6", 12, muted)
    txt(rx + 176, 866, "配合 park_bg 中已烘焙", 12, muted)
    txt(rx + 176, 886, "的路灯光池与灯头使用", 12, muted)

    # ---------------- section 2: 1:1 裁切 ----------------
    section(944, "02", "1:1 游戏分辨率细节", "以下裁切均为真实 1280×720 画面像素（无缩放）")
    crops = [
        ((1480, 190, 2020, 550), "A · 03 号仓剖面", "货架 / 03 地标 / 补给间 / 暖光门洞 / 薄墙基槽与警示线"),
        ((1180, 640, 1720, 1000), "B · 中央道路与仓门", "斑马线 / 黄色中线 / 箭头 / 胎痕 / 积水反光 / 路灯光池"),
        ((100, 1180, 640, 1540), "C · 西南集装箱堆场", "青 / 锈 / 蓝三色箱体 / 编号 / 托盘 / 围栏荒草"),
    ]
    for i, (box, title, sub) in enumerate(crops):
        cimg = park_bg.crop(box)
        cx = 32 + i * 580
        framed(cimg, cx, 976)
        txt(cx, 1344, title, 14, warm, bold=True)
        txt(cx, 1366, sub, 12, muted)

    # ---------------- section 3: 薄墙 / 碎石 / 对齐演示 ----------------
    section(1400, "03", "可破坏薄墙 · 碎石贴花 · 碰撞对齐演示", "wall_thin 运行时居中覆盖碰撞墙；炸毁后叠加 rubble，底层保留接缝与警示线")

    # --- 左列：横向薄墙（原生 1:1 + 游戏内 176×48）---
    txt(32, 1440, "wall_thin_h.png", 13, cream, bold=True)
    txt(32, 1460, "360×96 原生", 11, muted)
    framed(wall_h, 32, 1482)
    txt(430, 1440, "游戏内显示 176×48", 13, cream, bold=True)
    txt(430, 1460, "居中覆盖 164×40 碰撞墙", 11, muted)
    sw = Image.new("RGB", (206, 78), (92, 83, 64))
    dsd = ImageDraw.Draw(sw)
    for k in range(9):
        dsd.line((0, 8 + k * 8, 206, 8 + k * 8), fill=(100, 90, 68), width=2)
    dsd.rectangle((12, 44, 194, 74), fill=(42, 40, 34))
    sw = sw.convert("RGBA")
    sw.alpha_composite(wall_h.resize((176, 48), Image.Resampling.LANCZOS), (15, 14))
    framed(sw, 430, 1482)
    txt(430, 1572, "投影落在透明边缘内；176×48 下警示条 / X 喷漆 / 放射裂纹仍清晰。", 11, muted)

    # --- 左列第二行：纵向薄墙 / 碎石（按列排布，标题不重叠）---
    for (cx, t1, t2) in (
        (32, "wall_thin_v.png", "96×440 · 0.6× 预览"),
        (140, "游戏内", "48×218"),
        (200, "rubble_v.png", "80×200 原生"),
        (296, "rubble_h.png", "200×80 原生"),
        (530, "rubble_v 贴地演示", "80×200 叠于基槽"),
    ):
        txt(cx, 1606, t1, 12.5, cream, bold=True)
        txt(cx, 1626, t2, 10.5, muted)

    framed(wall_v.resize((58, 264), Image.Resampling.LANCZOS), 32, 1652)          # 0.6× → 到 1916
    framed(wall_v.resize((48, 218), Image.Resampling.LANCZOS), 140, 1652)         # 到 1870
    framed(rubble_v.convert("RGBA"), 200, 1652)                                    # 到 1852
    rbg = Image.new("RGBA", (216, 94), (72, 68, 58, 255))
    drb = ImageDraw.Draw(rbg)
    drb.rectangle((8, 54, 208, 90), fill=(44, 42, 36, 255))
    rbg.alpha_composite(rubble_h, (8, 8))
    framed(rbg, 296, 1652)
    txt(296, 1756, "贴地演示：200×80 叠在旧墙基槽上", 11, muted)
    txt(296, 1778, "碎石 / 钢筋 / 焦痕 / 余烬；中心密、", 11, muted)
    txt(296, 1798, "边缘透明，自然覆盖接缝并衔接地面。", 11, muted)
    # 纵向贴花演示（放在旧墙基槽上）
    vbg = Image.new("RGBA", (124, 224), (72, 68, 58, 255))
    dvb = ImageDraw.Draw(vbg)
    dvb.rectangle((46, 6, 78, 218), fill=(44, 42, 36, 255))
    dvb.line((62, 16, 62, 208), fill=(120, 96, 52), width=4)
    vbg.alpha_composite(rubble_v, (22, 12))
    framed(vbg, 530, 1652)

    # --- 右列：460×300 真实 1:1 叠加演示 ---
    crop_box = (1870, 380, 2330, 680)
    base_crop = park_bg.crop(crop_box).convert("RGBA")
    wv_runtime = wall_v.resize((48, 218), Image.Resampling.LANCZOS)
    wh_runtime = wall_h.resize((176, 48), Image.Resampling.LANCZOS)
    rv_runtime = rubble_v.convert("RGBA")
    rh_runtime = rubble_h.convert("RGBA")

    def panel(x, y, destroyed):
        c = base_crop.copy()
        if not destroyed:
            c.alpha_composite(wv_runtime, (int(round(1978 - 24 - crop_box[0])), int(round(507.5 - 109 - crop_box[1]))))
            c.alpha_composite(wh_runtime, (int(round(2078 - 88 - crop_box[0])), int(round(630 - 24 - crop_box[1]))))
        else:
            c.alpha_composite(rv_runtime, (int(round(1978 - 40 - crop_box[0])), int(round(507.5 - 100 - crop_box[1]))))
            c.alpha_composite(rh_runtime, (int(round(2078 - 100 - crop_box[0])), int(round(630 - 40 - crop_box[1]))))
        framed(c, x, y)
        for (wx, wy, ww, wh2) in ((1978, 507.5, 36, 205), (2078, 630, 164, 40)):
            px = x + wx - ww / 2 - crop_box[0]
            py = y + wy - wh2 / 2 - crop_box[1]
            d.rectangle((px, py, px + ww, py + wh2), outline=(255, 196, 100, 130))
        return c

    panel(760, 1440, False)
    txt(760, 1750, "A · 运行中：wall_thin_v / wall_thin_h 覆盖（1:1 裁切）", 13, warm, bold=True)
    txt(760, 1772, "橙框 = 碰撞矩形 36×205 与 164×40；薄墙居中贴合，仅向外多出少量投影。", 11, muted)
    panel(1240, 1440, True)
    txt(1240, 1750, "B · 炸毁后：rubble_v / rubble_h + 底层接缝（1:1 裁切）", 13, warm, bold=True)
    txt(1240, 1772, "碎石中心密、边缘透明；基槽警示线与余烬自然过渡，无悬空边。", 11, muted)

    # 对齐要点
    d.line((760, 1808, 1700, 1808), fill=line_col, width=1)
    txt(760, 1820, "对齐要点", 13, amber, bold=True)
    notes = [
        "· wall_wh_front  (1996..2160, 610..650)：wall_thin_h 居中于 (2078, 630)，显示 176×48 → 覆盖 164×40；rubble_h 200×80 同中心。",
        "· wall_wh_mid1 / mid2  (1960..1996, 200..405 / 405..610)：wall_thin_v 居中于 (1978, 302.5) / (1978, 507.5)，显示 48×218 → 覆盖 36×205。",
        "· park_bg 仅烘焙“接缝 + 黄黑警示线 + 少量碎石/钢筋头”；薄墙与碎石均为运行时贴图，所有碰撞矩形以 config/world.json 为准。",
        "· 全部贴图为直通 alpha；wall_thin_* 与 rubble_* 的中心、尺寸来自世界坐标，脚本无需额外偏移。",
    ]
    for i, s in enumerate(notes):
        txt(760, 1846 + i * 21, s, 11.5, teal)

    txt(32, 1930, "生成命令：在 games/zombie-crisis 下运行  python tools/gen_map.py（固定种子；同时同步 scripts/gen/world.js）", 11.5, muted)

    # ---------------- section 04: 4×4 世界接缝贴片（新增） ----------------
    section(1996, "04", "4×4 世界接缝贴片 · seam_h / seam_v / minimap_world",
            "16 倍世界（9600×6400 = 4×4 个 2400×1600 货场）；相邻地块经道路闸口与巷口闸口连通")
    # seam_h 原生
    txt(32, 2038, "seam_h.png", 13, cream, bold=True)
    txt(32, 2058, "200×440 · 内容对齐世界 y=690..1130", 11, muted)
    framed(seam_h, 32, 2080)
    txt(32, 2528, "贴放矩形 (seam_x-100, 690, 200, 440)", 11, teal)
    txt(32, 2548, "即中心 (seam_x, 910)；左右 10px 羽化", 11, muted)
    txt(32, 2568, "含路缘唇边 / 4 根闸口立柱 / 中线与车道虚线", 11, muted)
    # seam_v 原生
    txt(264, 2038, "seam_v.png", 13, cream, bold=True)
    txt(264, 2058, "180×240 · 对齐巷口中心 x=1116", 11, muted)
    framed(seam_v, 264, 2080)
    txt(264, 2328, "贴放矩形 (1026, seam_y-120, 180, 240)", 11, teal)
    txt(264, 2348, "即中心 (1116, seam_y)；上下 12px 羽化", 11, muted)
    txt(264, 2368, "深色沥青通道 + 黄黑侧护边 + 闸柱/警示带", 11, muted)
    txt(264, 2388, "+ 双向导向箭头；覆盖上下两处栅栏", 11, muted)

    # seam_h 拼合演示：A 右 300px + B 左 300px + seam_h
    demoH = Image.new("RGBA", (600, 440), (0, 0, 0, 255))
    demoH.alpha_composite(park_bg.crop((2100, 690, 2400, 1130)).convert("RGBA"), (0, 0))
    demoH.alpha_composite(park_bg.crop((0, 690, 300, 1130)).convert("RGBA"), (300, 0))
    demoH.alpha_composite(seam_h, (200, 0))
    framed(demoH, 500, 2080)
    d.line((800, 2080, 800, 2520), fill=(255, 196, 100, 70), width=1)
    txt(500, 2534, "seam_h 拼合演示（1:1）：左块右侧 300px + 右块左侧 300px + seam_h（中缝 x=300）", 12, warm, bold=True)
    txt(500, 2558, "中线 y=890、边线 y=702/1115、车道虚线相位与 park_bg 完全连续；旧闸柱被新立柱覆盖，", 11, muted)
    txt(500, 2578, "两侧 10px 羽化自然融回原路面；无中线错位、无暗缝、无悬空边。", 11, muted)

    # seam_v 拼合演示：A 底部 280×240 + B 顶部 280×240 + seam_v
    demoV = Image.new("RGBA", (280, 480), (0, 0, 0, 255))
    demoV.alpha_composite(park_bg.crop((976, 1360, 1256, 1600)).convert("RGBA"), (0, 0))
    demoV.alpha_composite(park_bg.crop((976, 0, 1256, 240)).convert("RGBA"), (0, 240))
    demoV.alpha_composite(seam_v, (50, 120))
    framed(demoV, 1150, 2080)
    d.line((1150 + 140, 2320, 1150 + 140, 2320), fill=(255, 196, 100, 70), width=1)
    txt(1150, 2572, "seam_v 拼合演示（1:1）：上块底部 280px + 下块顶部 280px", 12, warm, bold=True)
    txt(1150, 2596, "+ seam_v（巷口中心 x=1116，中缝 y=240）", 11, muted)
    txt(1150, 2616, "覆盖两块栅栏并重画闸柱 / 警示带；上下", 11, muted)
    txt(1150, 2636, "12px 羽化与场坪混凝土融接。", 11, muted)

    # minimap_world（0.6× 展示）+ 说明
    txt(32, 2630, "minimap_world.png", 14, cream, bold=True)
    txt(32, 2652, "480×320 RGB · 每块 120×80 平铺 4×4（下图 0.6× 预览）", 12, muted)
    framed(minimap_world.resize((288, 192), Image.Resampling.LANCZOS), 32, 2680)
    txt(348, 2686, "整张世界小地图（HUD 底图）", 13, warm, bold=True)
    txt(348, 2710, "· 16 块 120×80 小地图平铺；接缝处补道路中线 / 闸柱点 / 巷口通道段，", 11.5, teal)
    txt(348, 2732, "  大道贯通、4×4 区块一眼可读；整体低对比，供脚本叠加玩家 / 敌人 / 掉落点。", 11.5, teal)
    txt(348, 2754, "· 纵向接缝补 6px 道路底色 + 中线短划 + 上下闸柱点 + 栅栏缺口门标；", 11.5, teal)
    txt(348, 2776, "  横向接缝在每块 x=1048..1184 画巷口通道、黄边线、中线与闸柱点。", 11.5, teal)
    txt(348, 2806, "世界坐标换算：minimap_world 像素 = 世界坐标 × 0.05（9600×6400 → 480×320）。", 11.5, muted)
    txt(348, 2828, "闸口：道路 y=710..1120（左右）；巷口 x=1048..1184（上下）。", 11.5, muted)

    # ---------------- section 05: 3D 地面纯贴图 ground_tile ----------------
    if ground_tile is not None:
        section(2910, "05", "3D 地面纯贴图 · ground_tile.png",
                "2400×1600 RGB · 24m×16m UV 1:1 · 四边可平铺 · 供 3D 地面 mesh 使用（0.5× 预览）")
        gt = ground_tile.resize((1200, 800), Image.Resampling.LANCZOS)
        framed(gt, 32, 2960)
        txt(32, 3770, "ground_tile.png（0.5×）· 仅地面：道路/路缘/场坪/仓库地坪/喷字/水渍/路灯光池；建筑与道具位置只留水泥基座", 12, warm, bold=True)
        nx = 1266
        txt(nx, 2964, "ground_tile 要点", 14, amber, bold=True)
        lines = [
            "· 尺寸 2400×1600 RGB，24m×16m，UV 1:1。",
            "· 道路 y=690..1130：黄色中线 74..2400（周期",
            "  160，末段止于右缘）；白边线 y=702/1115 贯通",
            "  左右边缘；车道虚线、箭头、斑马线、停止线、",
            "  “慢”字、井盖、积水、胎痕均在。",
            "· 路缘/人行道 y=650..690 与 1130..1170 贯通左右。",
            "· 仓库地坪 x=1500..2320, y=160..650 全覆盖（墙脚",
            "  下方也铺好）；主仓 03 / KEEP CLEAR / 通道线，",
            "  补给间 SUPPLY / 补给间→ / 地面框，补给间略亮。",
            "· 门洞：黄黑警示带 y=597..610 + 门槛钢板 y=610..650。",
            "· 建筑/道具位仅留水泥基座：调度中心、发电机、",
            "  货车、3 个集装箱、拖车、垃圾箱、叉车；其余",
            "  托盘/箱堆位只留淡黄角框。",
            "· 四周仅窄草地/碎石带（顶/底 ~100px、左右",
            "  ~100px，周期场噪声 → 四边无缝平铺）。",
            "· 上下巷口 x=1048..1184 沥青通道直达 y=0/1600，",
            "  含黄边线、中心虚线、入口警示带、反光钉。",
            "· 暖色路灯光池 / 门洞暖光 / 室内暖光已烘焙；",
            "  无暗角、无围栏/灯杆/建筑/货架/车辆/招牌。",
            "· 亮度：road mean (70,88,86)，lum p10/p50/p90",
            "  = 60/71/124（比 park_bg (63,79,76) 略亮更干净）。",
            "· park_bg.png 保留给主菜单/2D 预览；3D 无需 seam。",
        ]
        for i, s in enumerate(lines):
            txt(nx, 2994 + i * 21.5, s, 11.5, teal)

    canvas.convert("RGB").save(SHOTS / "art_map.png")

def main():
    t0 = time.time()
    MAP_DIR.mkdir(parents=True, exist_ok=True)
    SHOTS.mkdir(parents=True, exist_ok=True)
    noise = build_noise()
    base = make_base(noise)
    comp = Image.fromarray((np.clip(base, 0, 1) * 255).astype(np.uint8), "RGB").convert("RGBA")

    rng = random.Random(20260311)
    stains, marks, water = new_layer(), new_layer(), new_layer()
    draw_stains(stains)
    draw_marks(marks)
    draw_puddles(water)
    comp.alpha_composite(stains.filter(ImageFilter.GaussianBlur(2.6)))
    comp.alpha_composite(marks.filter(ImageFilter.GaussianBlur(1.3)))
    comp.alpha_composite(water.filter(ImageFilter.GaussianBlur(0.7)))

    paint = Pen()
    draw_paint(paint)
    comp.alpha_composite(apply_paint_wear(paint.finish()))

    ground = Pen()
    draw_ground(ground, rng)
    comp.alpha_composite(ground.finish())

    # 阴影
    sh = make_shadow_mask()
    shadow_col = Image.new("RGBA", (W, H), (4, 9, 10, 255))
    shadow_col.putalpha(sh)
    comp.alpha_composite(shadow_col)

    # 物体层（2x 超采样）
    objects = Pen()
    draw_objects(objects, rng)
    comp.alpha_composite(objects.finish())

    # 灯光 + 泛光 + 调色
    out = apply_lighting(comp, noise)
    out.save(MAP_DIR / "park_bg.png")
    a = np.asarray(out, np.float32)
    road = a[700:1120, 120:2280]
    print(f"wrote {MAP_DIR / 'park_bg.png'} in {time.time() - t0:.1f}s | "
          f"road mean rgb=({road[..., 0].mean():.0f},{road[..., 1].mean():.0f},{road[..., 2].mean():.0f}) "
          f"lum p10/p50/p90 = {np.percentile(road.mean(axis=2), [10, 50, 90]).round(0)}")

    # ---- 3D 地面纯贴图（3D 场景用；park_bg 保留给主菜单/2D 预览）----
    ground_tile = make_ground_tile(noise)
    ground_tile.save(MAP_DIR / "ground_tile.png")
    ga = np.asarray(ground_tile, np.float32)
    gr = ga[700:1120, 120:2280]
    print(f"wrote {MAP_DIR / 'ground_tile.png'} | "
          f"road mean rgb=({gr[..., 0].mean():.0f},{gr[..., 1].mean():.0f},{gr[..., 2].mean():.0f}) "
          f"lum p10/p50/p90 = {np.percentile(gr.mean(axis=2), [10, 50, 90]).round(0)}")

    # ---- 其余地图贴图 ----
    minimap = make_minimap()
    minimap.save(MAP_DIR / "minimap.png")
    seam_h = make_seam_h()
    seam_h.save(MAP_DIR / "seam_h.png")
    seam_v = make_seam_v()
    seam_v.save(MAP_DIR / "seam_v.png")
    minimap_world = make_minimap_world(minimap)
    minimap_world.save(MAP_DIR / "minimap_world.png")
    wall_h = make_wall_thin("h")
    wall_h.save(MAP_DIR / "wall_thin_h.png")
    wall_v = make_wall_thin("v")
    wall_v.save(MAP_DIR / "wall_thin_v.png")
    rubble_h = make_rubble("h")
    rubble_h.save(MAP_DIR / "rubble_h.png")
    rubble_v = make_rubble("v")
    rubble_v.save(MAP_DIR / "rubble_v.png")
    glow = make_lamp_glow()
    glow.save(MAP_DIR / "lamp_glow.png")
    fog = make_fog()
    fog.save(MAP_DIR / "fog.png")
    write_world_js()

    make_art_map(out, minimap, wall_h, wall_v, rubble_h, rubble_v, glow, fog, seam_h, seam_v, minimap_world, ground_tile)

    # ---- 清单校验 ----
    expected = {
        "park_bg.png": (2400, 1600, "RGB"), "minimap.png": (240, 160, "RGB"),
        "wall_thin_h.png": (360, 96, "RGBA"), "wall_thin_v.png": (96, 440, "RGBA"),
        "rubble_h.png": (200, 80, "RGBA"), "rubble_v.png": (80, 200, "RGBA"),
        "lamp_glow.png": (256, 256, "RGBA"), "fog.png": (512, 256, "RGBA"),
        "seam_h.png": (int(SEAMS.get("hW", 200)), int(SEAMS.get("hH", 440)), "RGBA"),
        "seam_v.png": (int(SEAMS.get("vW", 180)), int(SEAMS.get("vH", 240)), "RGBA"),
        "minimap_world.png": (480, 320, "RGB"),
        "ground_tile.png": (2400, 1600, "RGB"),
    }
    for name, (ew, eh, mode) in expected.items():
        im = Image.open(MAP_DIR / name)
        assert im.size == (ew, eh), f"{name}: size {im.size} != {(ew, eh)}"
        assert im.mode == mode, f"{name}: mode {im.mode} != {mode}"
    print(f"map assets + world.js + shots/art_map.png ready in {time.time() - t0:.1f}s")


if __name__ == "__main__":
    main()
