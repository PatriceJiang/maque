#!/usr/bin/env python3
"""gen_fx.py — 《僵尸危机》道具图标 / HUD 枪械 / 特效贴图 程序化生成器。

用法（在 games/zombie-crisis 下）：
    python tools/gen_fx.py            # 生成全部 items / fx 资源 + shots/art_fx.png
    python tools/gen_fx.py --check    # 额外核对文件清单、尺寸、模式与 alpha 边界

设计：
  * 图标与武器：Pillow + numpy 的“矢量画布”，4× 超采样，预乘 alpha 后 LANCZOS 缩小，
    深色墨线描边（#0a1013）+ 渐变受光 + 倒角高光/暗面 + 金属/木质/发光点缀。
  * 特效：numpy 过程化场（径向/噪声/极坐标星焰/metaball），浮点预乘后缩小。
  * 完全确定性：所有随机数来自固定种子的 numpy Generator / random.Random；不读外部图片。
  * 仅预览拼图读取 scenes/fonts 下的字体（不可用时回退 Windows 字体）。
"""
from __future__ import annotations

import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parent.parent
OUT_ITEMS = ROOT / "assets" / "items"
OUT_FX = ROOT / "assets" / "fx"
OUT_SHOTS = ROOT / "shots"

SS = 4  # 图标/武器超采样倍数


# ════════════════════════════════════════════════════════════════════════════
# 0. 调色板与小工具
# ════════════════════════════════════════════════════════════════════════════
def hx(s: str):
    s = s.lstrip("#")
    return tuple(int(s[i : i + 2], 16) / 255.0 for i in (0, 2, 4))


INK = hx("0a1013")
INK_SOFT = hx("101a1e")
CREAM = hx("f2ead8")
AMBER = hx("f1b45a")
AMBER_HOT = hx("ffd48a")
AMBER_DEEP = hx("b66e2c")
CYAN = hx("9bd6cf")
TEAL = hx("5e8f8c")
ALERT_RED = hx("ff5a4a")
MAGENTA = hx("ff61ae")
VIOLET = hx("b98cff")
BLOOD = hx("b21f2c")
GOLD = hx("ffc25a")

# data.js 颜色语义（0..1）
W_COL = {
    "pistol": hx("f5d185"),
    "uzi": (0.55, 0.86, 1.0),
    "shotgun": (1.0, 0.68, 0.38),
    "mg": (1.0, 0.80, 0.42),
    "rocket": (1.0, 0.48, 0.32),
}
B_COL = {
    "damage": (1.0, 0.56, 0.30),
    "rapid": (0.45, 0.86, 1.0),
    "speed": (0.45, 1.0, 0.72),
    "lifesteal": (1.0, 0.36, 0.48),
    "shield": (0.48, 0.78, 1.0),
}


def clamp(v, a=0.0, b=1.0):
    return max(a, min(b, v))


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0 + 1e-12), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def lerp(a, b, t):
    return a + (b - a) * t


def angdiff(a, b):
    d = (a - b + math.pi) % (2.0 * math.pi) - math.pi
    return d


def mix_rgb(a, b, t):
    """t 为标量数组 (H,W) 或 (H,W,1)，a/b 为 (3,) 或 (H,W,3)。"""
    t = np.asarray(t, dtype=np.float32)
    if t.ndim == 2:
        t = t[..., None]
    a = np.asarray(a, dtype=np.float32)
    b = np.asarray(b, dtype=np.float32)
    return a * (1.0 - t) + b * t


def interp_stops(t, stops):
    stops = sorted(stops, key=lambda s: s[0])
    t = np.clip(t, 0.0, 1.0)
    out = np.empty(t.shape + (3,), dtype=np.float32)
    for k in range(3):
        xs = [s[0] for s in stops]
        ys = [s[1][k] for s in stops]
        out[..., k] = np.interp(t, xs, ys)
    return out


def cst(c):
    if isinstance(c, str):
        return hx(c)
    return tuple(float(v) for v in c)


# ════════════════════════════════════════════════════════════════════════════
# 1. 矢量超采样画布 / 变换 / 材质
# ════════════════════════════════════════════════════════════════════════════
class Tf:
    """局部坐标（默认 128×56 武器空间）→ 画布最终像素坐标的缩放/旋转/平移。"""

    def __init__(self, scale=1.0, angle=0.0, dx=0.0, dy=0.0, cx=0.0, cy=0.0):
        self.scale = float(scale)
        self.rad = math.radians(angle)
        self.c, self.s = math.cos(self.rad), math.sin(self.rad)
        self.cx, self.cy = float(cx), float(cy)
        self.dx, self.dy = float(dx), float(dy)

    def __call__(self, pts):
        out = []
        for x, y in pts:
            lx, ly = x - self.cx, y - self.cy
            out.append(
                (
                    self.cx + self.dx + self.scale * (self.c * lx - self.s * ly),
                    self.cy + self.dy + self.scale * (self.s * lx + self.c * ly),
                )
            )
        return out

    def inv(self, X, Y):
        ux = (X - self.cx - self.dx) / self.scale
        uy = (Y - self.cy - self.dy) / self.scale
        lx = self.c * ux + self.s * uy
        ly = -self.s * ux + self.c * uy
        return lx + self.cx, ly + self.cy

    def w(self, w):
        return w * self.scale


ID_TF = Tf()


def fit_tf(src_bbox, dst_w, dst_h, angle=-34.0, pad=5.0, off=(0.0, 0.0)):
    x0, y0, x1, y1 = src_bbox
    cx, cy = (x0 + x1) * 0.5, (y0 + y1) * 0.5
    rad = math.radians(angle)
    c, s = math.cos(rad), math.sin(rad)
    corners = [(x0 - cx, y0 - cy), (x1 - cx, y0 - cy), (x1 - cx, y1 - cy), (x0 - cx, y1 - cy)]
    rot = [(c * px - s * py, s * px + c * py) for px, py in corners]
    bw = max(p[0] for p in rot) - min(p[0] for p in rot)
    bh = max(p[1] for p in rot) - min(p[1] for p in rot)
    scale = min((dst_w - 2 * pad) / bw, (dst_h - 2 * pad) / bh)
    return Tf(scale=scale, angle=angle, dx=dst_w * 0.5 + off[0] - cx, dy=dst_h * 0.5 + off[1] - cy, cx=cx, cy=cy)


class Canvas:
    """预乘 alpha 的浮点 RGBA 画布；所有公开坐标均为最终像素坐标（内部乘 ss）。"""

    def __init__(self, w, h, ss=SS):
        self.w, self.h, self.ss = int(w), int(h), int(ss)
        self.W, self.H = self.w * ss, self.h * ss
        self.prem = np.zeros((self.H, self.W, 3), np.float32)
        self.alpha = np.zeros((self.H, self.W), np.float32)
        xs = (np.arange(self.W, dtype=np.float32) + 0.5) / ss
        ys = (np.arange(self.H, dtype=np.float32) + 0.5) / ss
        self.X, self.Y = np.meshgrid(xs, ys)

    # ---- masks ----
    def _mask(self, fn):
        im = Image.new("L", (self.W, self.H), 0)
        fn(ImageDraw.Draw(im))
        return np.asarray(im, dtype=np.float32) / 255.0

    def _p(self, pts):
        s = self.ss
        return [(x * s, y * s) for x, y in pts]

    def mask_poly(self, pts):
        p = self._p(pts)
        return self._mask(lambda d: d.polygon(p, fill=255))

    def mask_ellipse(self, cx, cy, rx, ry):
        s = self.ss
        box = [(cx - rx) * s, (cy - ry) * s, (cx + rx) * s, (cy + ry) * s]
        return self._mask(lambda d: d.ellipse(box, fill=255))

    def mask_rrect(self, x0, y0, x1, y1, r):
        s = self.ss
        box = [x0 * s, y0 * s, x1 * s, y1 * s]
        return self._mask(lambda d: d.rounded_rectangle(box, radius=r * s, fill=255))

    def mask_line(self, pts, width, closed=False, cap=True):
        s = self.ss
        p = self._p(pts)
        if closed:
            p = p + [p[0]]
        w = max(1, int(round(width * s)))
        cap_list = list(p) if cap else []

        def fn(d):
            d.line(p, fill=255, width=w, joint="curve")
            rr = w / 2.0
            for x, y in cap_list:
                d.ellipse((x - rr, y - rr, x + rr, y + rr), fill=255)

        return self._mask(fn)

    def mask_capsule(self, ax, ay, bx, by, ra, rb):
        """沿 A→B 的变径胶囊（在最终像素空间给圆的近似；用于火花/铆钉高光等）。"""
        X, Y = self.X, self.Y
        vx, vy = bx - ax, by - ay
        L2 = max(vx * vx + vy * vy, 1e-6)
        t = np.clip(((X - ax) * vx + (Y - ay) * vy) / L2, 0, 1)
        px, py = ax + vx * t, ay + vy * t
        r = ra + (rb - ra) * t
        d = np.hypot(X - px, Y - py) / np.maximum(r, 1e-4)
        return smoothstep(1.0, 0.82, d)

    # ---- mask ops ----
    def dilate(self, mask, px):
        k = max(1, int(round(px * self.ss)))
        if k % 2 == 0:
            k += 1
        im = Image.fromarray(np.clip(mask * 255, 0, 255).astype(np.uint8), "L")
        im = im.filter(ImageFilter.MaxFilter(k))
        return np.asarray(im, dtype=np.float32) / 255.0

    def blur(self, mask, sigma_px):
        im = Image.fromarray(np.clip(mask * 255, 0, 255).astype(np.uint8), "L")
        im = im.filter(ImageFilter.GaussianBlur(sigma_px * self.ss))
        return np.asarray(im, dtype=np.float32) / 255.0

    # ---- painting ----
    def paint(self, mask, color, opacity=1.0):
        a = np.clip(mask * opacity, 0.0, 1.0).astype(np.float32)
        if callable(color):
            rgb = color(self.X, self.Y).astype(np.float32)
        elif isinstance(color, np.ndarray):
            rgb = color.astype(np.float32)
        else:
            rgb = np.asarray(cst(color), dtype=np.float32)
        a3 = a[..., None]
        self.prem = self.prem * (1.0 - a3) + rgb * a3
        self.alpha = self.alpha * (1.0 - a) + a

    def over(self, rgb, alpha):
        a = np.clip(alpha, 0.0, 1.0).astype(np.float32)
        rgb = np.asarray(rgb, dtype=np.float32)
        a3 = a[..., None]
        self.prem = self.prem * (1.0 - a3) + rgb * a3
        self.alpha = self.alpha * (1.0 - a) + a

    def composite(self, other, opacity=1.0):
        """把另一张同尺寸预乘画布叠在本画布之上。"""
        a = np.clip(other.alpha * opacity, 0.0, 1.0).astype(np.float32)
        a3 = a[..., None]
        self.prem = self.prem * (1.0 - a3) + other.prem * opacity
        self.alpha = self.alpha * (1.0 - a) + a

    def fade_edges(self, m=3.0):
        """把画布最外 m 像素平滑淡出到 alpha 0（防止光晕被画布硬切）。"""
        w = border_window(self.X, self.Y, self.w, self.h, m).astype(np.float32)
        self.prem *= w[..., None]
        self.alpha *= w

    def stroke(self, mask, width, color=INK, opacity=1.0):
        """在形状外侧描边（先铺墨线，后续 fill 覆盖内部）。"""
        self.paint(self.dilate(mask, width), color, opacity)

    def rim(self, mask, d=1.0, hi=0.30, lo=0.38, hi_col=(1.0, 1.0, 1.0), lo_col=(0.02, 0.03, 0.04)):
        """形状上缘提亮、下缘压暗（屏幕空间受光，适合所有旋转武器）。"""
        dd = max(1, int(round(d * self.ss)))
        down = np.zeros_like(mask)
        down[dd:, :] = mask[:-dd, :]
        up = np.zeros_like(mask)
        up[:-dd, :] = mask[dd:, :]
        top = mask * (1.0 - down)
        bot = mask * (1.0 - up)
        if hi > 0:
            self.paint(top, hi_col, hi)
        if lo > 0:
            self.paint(bot, lo_col, lo)
        return top, bot

    def glow_under(self, mask, color, sigma=3.0, opacity=0.5):
        g = self.blur(mask, sigma)
        self.paint(np.clip(g * 1.6, 0, 1), color, opacity)

    def finish(self):
        """预乘缩小（避免暗边）→ 反预乘 → RGBA Image。"""
        W, H = self.W, self.H
        a = np.clip(self.alpha, 0.0, 1.0)
        prem = np.clip(self.prem, 0.0, 1.0)
        # 预乘状态已经 = rgb*a；直接缩小预乘值与 alpha
        pm = Image.fromarray(np.clip(prem * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGB").resize(
            (self.w, self.h), Image.Resampling.LANCZOS
        )
        am = Image.fromarray(np.clip(a * 255.0 + 0.5, 0, 255).astype(np.uint8), "L").resize(
            (self.w, self.h), Image.Resampling.LANCZOS
        )
        pa = np.asarray(pm, dtype=np.float32) / 255.0
        aa = np.clip(np.asarray(am, dtype=np.float32) / 255.0, 0.0, 1.0)
        rgb = np.where(aa[..., None] > 1e-6, pa / np.maximum(aa[..., None], 1e-6), 0.0)
        out = np.empty((self.h, self.w, 4), dtype=np.float32)
        out[..., :3] = np.clip(rgb, 0.0, 1.0)
        out[..., 3] = aa
        im = Image.fromarray(np.clip(out * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGBA")
        # 透明像素 RGB 归零，避免后续缩放/采样出现杂色
        arr = np.asarray(im).copy()
        arr[0, :, 3] = 0
        arr[-1, :, 3] = 0
        arr[:, 0, 3] = 0
        arr[:, -1, 3] = 0
        arr[arr[..., 3] == 0, :3] = 0
        return Image.fromarray(arr, "RGBA")


def mat(tf: Tf, x0, y0, x1, y1, stops):
    """局部坐标线性渐变材质。stops: [(pos, '#hex'|(r,g,b)), ...]"""
    st = [(p, cst(c)) for p, c in stops]
    vx, vy = x1 - x0, y1 - y0
    l2 = max(vx * vx + vy * vy, 1e-6)

    def fn(X, Y):
        lx, ly = tf.inv(X, Y)
        t = np.clip(((lx - x0) * vx + (ly - y0) * vy) / l2, 0.0, 1.0)
        return interp_stops(t, st)

    return fn


def mat_radial(tf: Tf, x0, y0, r0, stops):
    st = [(p, cst(c)) for p, c in stops]

    def fn(X, Y):
        lx, ly = tf.inv(X, Y)
        t = np.clip(np.hypot(lx - x0, ly - y0) / r0, 0.0, 1.0)
        return interp_stops(t, st)

    return fn


def mat_scan(tf: Tf, x0, y0, x1, y1, stops, period=2.4, depth=0.16, axis="x"):
    """带细密拉丝/纹路的渐变（金属拉丝或木纹/织纹）。"""
    st = [(p, cst(c)) for p, c in stops]
    vx, vy = x1 - x0, y1 - y0
    l2 = max(vx * vx + vy * vy, 1e-6)

    def fn(X, Y):
        lx, ly = tf.inv(X, Y)
        t = np.clip(((lx - x0) * vx + (ly - y0) * vy) / l2, 0.0, 1.0)
        rgb = interp_stops(t, st)
        u = lx if axis == "x" else ly
        wob = np.sin(u * (2 * math.pi / period)) * 0.5 + 0.25 * np.sin(u * (2 * math.pi / (period * 0.47)) + 1.3)
        return np.clip(rgb * (1.0 + depth * wob[..., None]), 0.0, 1.0)

    return fn


# ════════════════════════════════════════════════════════════════════════════
# 2. 通用形状辅助（用于图标）
# ════════════════════════════════════════════════════════════════════════════
def add(a, b):
    return np.maximum(a, b)


def union(*ms):
    u = ms[0]
    for m in ms[1:]:
        u = np.maximum(u, m)
    return u


def sub(a, b):
    return np.clip(a - b, 0.0, 1.0)


# ════════════════════════════════════════════════════════════════════════════
# 3. 过程化噪声与浮点输出
# ════════════════════════════════════════════════════════════════════════════


def fbm(x, y, seed=0, octaves=4, base=3.0, gain=0.5, lac=2.0):
    """确定性 value-noise FBM；x,y 为任意尺度数组。"""
    rng = np.random.default_rng(seed)
    total = np.zeros_like(x, dtype=np.float32)
    amp = 1.0
    norm = 0.0
    freq = float(base)
    for _ in range(octaves):
        gx = int(math.ceil(freq)) + 2
        gy = int(math.ceil(freq)) + 2
        grid = rng.random((gy, gx), dtype=np.float32)
        u = x * freq
        v = y * freq
        ix = np.floor(u).astype(np.int32)
        iy = np.floor(v).astype(np.int32)
        fx = u - ix
        fy = v - iy
        fx = fx * fx * (3.0 - 2.0 * fx)
        fy = fy * fy * (3.0 - 2.0 * fy)
        ix0 = ix % gx
        ix1 = (ix + 1) % gx
        iy0 = iy % gy
        iy1 = (iy + 1) % gy
        v00 = grid[iy0, ix0]
        v10 = grid[iy0, ix1]
        v01 = grid[iy1, ix0]
        v11 = grid[iy1, ix1]
        val = (v00 * (1 - fx) + v10 * fx) * (1 - fy) + (v01 * (1 - fx) + v11 * fx) * fy
        total += amp * val
        norm += amp
        amp *= gain
        freq *= lac
    return total / max(norm, 1e-6)


def img_from_arrays(rgb, alpha, w, h, ss, border_zero=True):
    """浮点场（超采样分辨率）→ 预乘缩小 RGBA Image。"""
    rgb = np.clip(np.asarray(rgb, dtype=np.float32), 0.0, 1.0)
    alpha = np.clip(np.asarray(alpha, dtype=np.float32), 0.0, 1.0)
    if border_zero:
        alpha[0, :] = 0
        alpha[-1, :] = 0
        alpha[:, 0] = 0
        alpha[:, -1] = 0
    prem = rgb * alpha[..., None]
    pm = Image.fromarray(np.clip(prem * 255 + 0.5, 0, 255).astype(np.uint8), "RGB").resize((w, h), Image.Resampling.LANCZOS)
    am = Image.fromarray(np.clip(alpha * 255 + 0.5, 0, 255).astype(np.uint8), "L").resize((w, h), Image.Resampling.LANCZOS)
    pa = np.asarray(pm, dtype=np.float32) / 255.0
    aa = np.clip(np.asarray(am, dtype=np.float32) / 255.0, 0.0, 1.0)
    out_rgb = np.where(aa[..., None] > 1e-6, pa / np.maximum(aa[..., None], 1e-6), 0.0)
    out = np.empty((h, w, 4), dtype=np.float32)
    out[..., :3] = np.clip(out_rgb, 0, 1)
    out[..., 3] = aa
    arr = np.clip(out * 255 + 0.5, 0, 255).astype(np.uint8)
    arr[0, :, 3] = 0
    arr[-1, :, 3] = 0
    arr[:, 0, 3] = 0
    arr[:, -1, 3] = 0
    arr[arr[..., 3] == 0, :3] = 0
    return Image.fromarray(arr, "RGBA")


def grid(w, h, ss):
    X = (np.arange(w * ss, dtype=np.float32) + 0.5) / ss
    Y = (np.arange(h * ss, dtype=np.float32) + 0.5) / ss
    return np.meshgrid(X, Y)


def border_window(x, y, w, h, m=3.0, p=1.0):
    wx = smoothstep(0.0, m, x) * smoothstep(0.0, m, w - x)
    wy = smoothstep(0.0, m, y) * smoothstep(0.0, m, h - y)
    return (wx * wy) ** p


# ════════════════════════════════════════════════════════════════════════════
# 4. 特效贴图（19 个）
# ════════════════════════════════════════════════════════════════════════════
def fx_glow(size, core, mid, edge, peak=0.98):
    ss = 3
    W = size * ss
    x, y = grid(size, size, ss)
    c = size * 0.5
    r = np.hypot(x - c, y - c) / (c - 0.5)  # 0 中心 → 1 边缘
    win = smoothstep(1.0, 0.60, r) ** 1.15
    a = (0.66 * np.exp(-((r * 2.05) ** 2)) + 0.34 * np.exp(-((r * 1.02) ** 2))) * win
    a = np.clip(a, 0.0, 1.0) * peak
    t1 = smoothstep(0.0, 0.42, r)
    t2 = smoothstep(0.36, 0.92, r)
    rgb = mix_rgb(cst(core), cst(mid), t1)
    rgb = mix_rgb(rgb, cst(edge), t2)
    # 中心热核略微提亮
    rgb = mix_rgb(rgb, np.array([1.0, 0.98, 0.92], np.float32), (np.exp(-((r * 3.6) ** 2)) * 0.35)[..., None])
    return img_from_arrays(rgb, a, size, size, ss)


def build_glows():
    out = {}
    out["glow_amber.png"] = fx_glow(128, (1.0, 0.95, 0.80), (1.0, 0.77, 0.42), (0.82, 0.46, 0.18))
    out["glow_cyan.png"] = fx_glow(128, (0.92, 0.99, 1.0), (0.55, 0.88, 0.98), (0.22, 0.56, 0.72))
    out["glow_red.png"] = fx_glow(128, (1.0, 0.92, 0.82), (1.0, 0.47, 0.34), (0.72, 0.15, 0.11))
    out["glow_green.png"] = fx_glow(128, (0.93, 1.0, 0.94), (0.50, 0.96, 0.68), (0.20, 0.62, 0.40))
    out["glow_purple.png"] = fx_glow(128, (0.98, 0.93, 1.0), (0.81, 0.55, 1.0), (0.46, 0.23, 0.76))
    out["glow_white.png"] = fx_glow(64, (1.0, 0.98, 0.93), (1.0, 0.94, 0.82), (0.92, 0.80, 0.60))
    return out


def fx_muzzle():
    w, h, ss = 96, 64, 3
    x, y = grid(w, h, ss)
    ox, oy = 20.0, 32.0
    dx, dy = x - ox, y - oy
    r = np.hypot(dx, dy)
    th = np.arctan2(dy, dx)

    def lobe(a, length, sd):
        return length * np.exp(-((angdiff(th, a) / sd) ** 2))

    rmax = (
        13.0
        + lobe(0.0, 52.0, 0.19)
        + lobe(0.34, 39.0, 0.135)
        + lobe(-0.36, 41.0, 0.14)
        + lobe(0.68, 29.0, 0.125)
        + lobe(-0.72, 31.0, 0.13)
        + lobe(1.05, 19.0, 0.135)
        + lobe(-1.08, 20.0, 0.14)
        + lobe(1.48, 10.0, 0.17)
        + lobe(-1.50, 11.0, 0.17)
        + lobe(2.55, 7.0, 0.28)
        + lobe(-2.55, 7.0, 0.28)
    )
    jag = 1.0 + 0.11 * np.sin(th * 23.0 + 0.6) + 0.065 * np.sin(th * 41.0 + 1.9) + 0.04 * np.sin(th * 67.0 + 3.7)
    rmax = rmax * np.where(np.cos(th) > 0.10, jag, 1.0)
    rho = r / np.maximum(rmax, 1e-3)
    fa = smoothstep(1.0, 0.50, rho) ** 1.05
    heat = np.clip(1.0 - rho * 0.74, 0.0, 1.0)
    cone = np.exp(-((dy - 0.04 * dx) / (3.0 + 0.11 * np.maximum(dx, 0.0))) ** 2) * smoothstep(52.0, 14.0, dx) * smoothstep(-4.0, 4.0, dx)
    back = np.exp(-((dx + 2.0) ** 2 + dy * dy) / (2.0 * 5.5 * 5.5))
    heat = np.clip(heat * 0.68 + 0.42 * cone + 0.28 * back, 0.0, 1.0) * 0.95
    f_rgb = interp_stops(heat, [(0.0, cst("b22e0c")), (0.28, cst("ff5a16")), (0.54, cst("ff9a2e")), (0.76, cst("ffcc62")),
                               (0.90, cst("fff0bc")), (1.0, cst("fffdf4"))])
    ha = 0.44 * np.exp(-((r / 18.0) ** 2)) + 0.24 * np.exp(-((r / 32.0) ** 2))
    ha = ha * smoothstep(44.0, 5.0, r)
    h_rgb = mix_rgb(cst("ff5214"), cst("ffb046"), np.clip(np.exp(-((r / 16.0) ** 2)), 0, 1)[..., None])
    fa_ = fa * 0.97
    alpha = fa_ + ha * (1.0 - fa_)
    rgb = mix_rgb(h_rgb, f_rgb, np.where(alpha > 1e-5, fa_ / np.maximum(alpha, 1e-5), 0.0))
    alpha *= border_window(x, y, w, h, 4.5)
    for (ex, ey, er, ea) in [(70.0, 13.0, 1.6, 0.85), (80.0, 50.0, 1.9, 0.8), (55.0, 6.5, 1.3, 0.72),
                             (44.0, 57.5, 1.5, 0.75), (87.0, 27.0, 1.2, 0.62), (62.0, 54.0, 1.1, 0.65),
                             (36.0, 7.0, 1.1, 0.6)]:
        d = np.hypot(x - ex, y - ey)
        gg = np.clip(0.85 * np.exp(-((d / (er * 2.6)) ** 2)) + 0.8 * np.exp(-((d / er) ** 2)), 0, 1) * ea
        e_rgb = interp_stops(np.clip(np.exp(-((d / (er * 1.2)) ** 2)), 0, 1), [(0.0, cst("ff7a22")), (0.6, cst("ffc25a")), (1.0, cst("fff2c4"))])
        na = alpha + gg * (1.0 - alpha)
        rgb = mix_rgb(rgb, e_rgb, np.where(na > 1e-5, gg / np.maximum(na, 1e-5), 0.0))
        alpha = na
    alpha *= border_window(x, y, w, h, 2.5)
    return img_from_arrays(rgb, alpha, w, h, ss)

def fx_fireball():
    w = h = 40
    ss = 4
    x, y = grid(w, h, ss)
    hx, hy = 27.4, 19.6
    ux, uy = -0.975, 0.22
    px, py = 0.22, 0.975
    dx, dy = x - hx, y - hy
    s = dx * ux + dy * uy
    tp = dx * px + dy * py
    r = np.hypot(dx, dy)
    th = np.arctan2(dy, dx)
    R = 8.7 * (1 + 0.16 * np.sin(3 * th + 0.9) + 0.07 * np.sin(5 * th + 2.2) + 0.04 * np.sin(8 * th + 0.3))
    fh = 1.0 - r / R
    sn = np.clip(s, 0.0, 27.0)
    w_t = 1.0 + 5.9 * np.clip(1.0 - (sn / 24.5) ** 1.38, 0.0, 1.0)
    tc = 1.5 * np.sin(sn * 0.28) + 0.5 * np.sin(sn * 0.62)
    wob = 1.0 + 0.20 * np.sin(sn * 0.9 + 0.8) + 0.10 * np.sin(tp * 1.6 + 2.0)
    ft = (1.0 - np.abs(tp - tc) / (w_t * wob)) * smoothstep(25.0, 8.5, s)
    ft = np.where(s >= 0.0, ft, 0.0)
    field = np.maximum(fh, ft * 0.96)
    for (bx, by, br, bw) in [(8.4, 20.4, 1.8, 0.88), (12.0, 29.6, 1.9, 0.80), (14.8, 12.8, 1.7, 0.70)]:
        field = np.maximum(field, bw * np.exp(-(((x - bx) ** 2 + (y - by) ** 2) / (2 * br * br))))
    core = np.exp(-((r / 4.3) ** 2))
    heat = np.clip((field + 0.68 * core - 0.02) / 1.24, 0.0, 1.0)
    rgb = interp_stops(heat, [(0.0, cst("a8240a")), (0.22, cst("ff4f14")), (0.45, cst("ff8424")), (0.66, cst("ffb340")),
                              (0.84, cst("ffe27a")), (0.95, cst("fff7cc")), (1.0, cst("fffef4"))])
    body = smoothstep(0.02, 0.20, field)
    glow = 0.42 * smoothstep(-0.14, 0.28, field) * np.exp(-(((x - 23.0) / 16.0) ** 2 + ((y - 22.0) / 15.0) ** 2))
    alpha = np.clip(body * 0.97 + glow * (1.0 - body * 0.97), 0.0, 1.0)
    rgb = mix_rgb(rgb, cst("ff7a22"), ((1.0 - body) * 0.85)[..., None])
    alpha *= border_window(x, y, w, h, 2.6)
    for (ex, ey, er, ea) in [(5.8, 13.0, 1.15, 0.85), (7.2, 32.5, 0.95, 0.72), (33.5, 9.2, 0.85, 0.55), (34.0, 29.8, 0.85, 0.55), (11.0, 36.6, 0.8, 0.5)]:
        d = np.hypot(x - ex, y - ey)
        gg = np.clip(0.85 * np.exp(-((d / (er * 2.2)) ** 2)) + 0.75 * np.exp(-((d / er) ** 2)), 0, 1) * ea
        e_rgb = interp_stops(np.clip(np.exp(-((d / (er * 1.1)) ** 2)), 0, 1), [(0.0, cst("ff6a1a")), (0.6, cst("ffc25a")), (1.0, cst("fff4c8"))])
        na = alpha + gg * (1.0 - alpha)
        rgb = mix_rgb(rgb, e_rgb, np.where(na > 1e-5, gg / np.maximum(na, 1e-5), 0.0))
        alpha = na
    alpha *= border_window(x, y, w, h, 2.2)
    return img_from_arrays(rgb, alpha, w, h, ss)

def fx_rocket():
    w, h = 64, 24
    c = Canvas(w, h, ss=4)
    # ---- 尾焰（先画，位于弹体后方）----
    X, Y = c.X, c.Y
    cy = 12.0
    x = X
    # 外层焰：越靠近喷口越宽
    outer_env = smoothstep(0.6, 9.5, x)
    outer_h = 2.6 + 0.20 * (24.0 - x)
    wob = 1.0 + 0.16 * np.sin((24.0 - x) * 1.25 + Y * 0.9)
    outer = outer_env * np.exp(-(((Y - cy) / (outer_h * wob)) ** 2)) * np.where(x < 24.0, 1.0, 0.0)
    mid_env = smoothstep(2.0, 13.0, x) * np.where(x < 24.0, 1.0, 0.0)
    mid_h = 1.7 + 0.10 * (24.0 - x)
    mid = mid_env * np.exp(-(((Y - cy) / (mid_h * wob)) ** 2))
    core_env = smoothstep(8.0, 18.5, x) * np.where(x < 24.0, 1.0, 0.0)
    core = core_env * np.exp(-(((Y - cy) / 1.65) ** 2))
    glow = 0.55 * np.exp(-(((X - 16.0) / 11.0) ** 2 + ((Y - cy) / 6.2) ** 2)) * border_window(X, Y, w, h, 3.0)
    fa = np.clip(outer * 0.80 + mid * 0.55 + core * 0.9 + glow * 0.42, 0.0, 1.0) * border_window(X, Y, w, h, 3.0)
    frgb = interp_stops(np.clip(np.maximum.reduce([outer * 0.65, mid * 0.85, core * 1.1, glow * 0.4]), 0, 1),
                        [(0.0, cst("d24010")), (0.35, cst("ff7a22")), (0.62, cst("ffb03c")), (0.82, cst("ffdd7a")), (1.0, cst("fffbe0"))])
    c.over(frgb, fa)

    # ---- 弹体 ----
    steel = mat(ID_TF, 26, 8, 26, 16, [(0.0, "#f2f5ee"), (0.16, "#c4d0ce"), (0.42, "#8c9c9d"), (0.72, "#505f62"), (1.0, "#222d31")])
    dark = mat(ID_TF, 24, 4, 24, 20, [(0.0, "#8b9a9c"), (0.35, "#4c5b5f"), (0.72, "#28343a"), (1.0, "#131b1f")])
    nose = mat(ID_TF, 40, 7, 40, 17, [(0.0, "#ffe0c0"), (0.14, "#ffb07a"), (0.36, "#ff6a40"), (0.62, "#e63822"), (0.86, "#9a1e16"), (1.0, "#4e0e0c")])
    amber = mat(ID_TF, 28, 8, 28, 16, [(0.0, "#fff0bc"), (0.3, "#ffc95e"), (0.65, "#e88f2a"), (1.0, "#8f4a12")])
    fin = mat(ID_TF, 24, 4, 24, 20, [(0.0, "#ffb27a"), (0.32, "#f06a3a"), (0.68, "#b2341c"), (1.0, "#5c140e")])

    # 喷口
    m_noz = c.mask_rrect(19.0, 9.0, 25.0, 15.0, 1.6)
    # 弹体
    m_body = c.mask_rrect(24.5, 8.0, 40.5, 16.0, 1.2)
    # 尾翼（上下）
    m_fin_t = c.mask_poly([(25.0, 8.4), (31.0, 3.6), (37.6, 3.6), (40.0, 8.4)])
    m_fin_b = c.mask_poly([(25.0, 15.6), (31.0, 20.4), (37.6, 20.4), (40.0, 15.6)])
    # 弹头（ogive）
    m_nose = c.mask_poly([(40.0, 7.7), (47.0, 8.0), (54.0, 9.6), (59.0, 11.4), (60.4, 12.0), (59.0, 12.6), (54.0, 14.4), (47.0, 16.0), (40.0, 16.3)])
    allm = union(m_noz, m_body, m_fin_t, m_fin_b, m_nose)
    c.stroke(allm, 1.05, INK)
    c.paint(m_fin_t, fin)
    c.paint(m_fin_b, fin)
    c.rim(m_fin_t, 0.8, hi=0.34, lo=0.30)
    c.rim(m_fin_b, 0.8, hi=0.18, lo=0.34)
    c.paint(m_body, steel)
    c.paint(m_noz, dark)
    c.paint(m_nose, nose)
    # 金环
    m_ring = c.mask_rrect(40.0, 7.6, 42.2, 16.4, 0.8)
    c.paint(m_ring, amber)
    # 提亮与压暗
    c.rim(m_body, 0.7, hi=0.42, lo=0.34)
    c.rim(m_nose, 0.8, hi=0.42, lo=0.36)
    c.rim(m_noz, 0.7, hi=0.25, lo=0.30)
    # 弹体高光条与铆钉
    c.paint(c.mask_line([(27.5, 10.0), (38.5, 10.0)], 0.9), (1.0, 1.0, 0.96), 0.55)
    c.paint(c.mask_line([(27.0, 13.9), (39.0, 13.9)], 0.7), (0.02, 0.03, 0.04), 0.45)
    c.paint(c.mask_ellipse(31.6, 10.9, 0.7, 0.7), (0.95, 0.98, 0.95), 0.65)
    # 弹头高光弧线
    c.paint(c.mask_capsule(44.0, 9.6, 55.0, 11.1, 0.55, 0.35), (1.0, 0.96, 0.84), 0.62)
    c.paint(c.mask_capsule(55.8, 11.4, 58.8, 12.0, 0.35, 0.2), (1.0, 0.98, 0.9), 0.65)
    # 尾翼高光
    c.paint(c.mask_capsule(27.0, 6.8, 36.0, 4.8, 0.45, 0.35), (1.0, 0.9, 0.7), 0.45)
    return c.finish()


def _chain_a(x, y, chain):
    fa = np.zeros_like(x)
    for i in range(len(chain) - 1):
        ax, ay, ra = chain[i]
        bx, by, rb = chain[i + 1]
        vx, vy = bx - ax, by - ay
        l2 = max(vx * vx + vy * vy, 1e-6)
        t = np.clip(((x - ax) * vx + (y - ay) * vy) / l2, 0.0, 1.0)
        px, py = ax + vx * t, ay + vy * t
        rr = ra + (rb - ra) * t
        d = np.hypot(x - px, y - py) / np.maximum(rr, 1e-3)
        fa = np.maximum(fa, smoothstep(1.06, 0.84, d))
    return fa

def _drop_a(x, y, cx, cy, rx, ry, ang, seed=0.0):
    ca, sa = math.cos(ang), math.sin(ang)
    u = (x - cx) * ca + (y - cy) * sa
    v = -(x - cx) * sa + (y - cy) * ca
    d = np.hypot(u / rx, v / ry) * (1.0 + 0.16 * np.sin(np.arctan2(v, u) * 3.0 + seed))
    return smoothstep(1.08, 0.82, d)

def fx_blood(kind=1):
    w, h, ss = 96, 72, 3
    x, y = grid(w, h, ss)
    if kind == 1:
        seed = 1101
        deep, mid, edge, hi = cst("3c0c12"), cst("8a171b"), cst("b22a24"), cst("ffd6bd")
        pools = [(42, 39, 20, 13, -0.08), (54, 42, 14, 10, 0.25), (33, 35, 10, 8, 0.3), (47, 32, 10, 6.5, 0.1), (30, 44, 7, 5, 0.2)]
        chains = [
            [(55, 36, 4.2), (62, 33, 3.2), (67, 31, 2.0)],
            [(60, 42, 4.0), (67, 44, 3.0), (73, 46, 2.0)],
            [(46, 29, 3.8), (48, 24, 2.8), (50, 20, 1.9)],
            [(29, 45, 3.8), (23, 50, 2.8), (18, 55, 1.9)],
            [(52, 49, 3.6), (57, 55, 2.6), (61, 60, 1.8)],
            [(30, 32, 3.4), (25, 27, 2.5), (20, 23, 1.7)],
            [(25, 39, 3.4), (19, 38, 2.5), (14, 37, 1.7)],
        ]
        blobs = [(76, 26, 3.2, 1.9, -0.45), (82, 22, 1.7, 1.1, -0.45), (85, 18, 1.1, 0.8, 0.0),
                 (80, 48, 2.6, 1.6, -0.15), (87, 50, 1.4, 0.95, 0.0),
                 (52, 11, 2.8, 1.7, 1.35), (54, 6.5, 1.3, 0.9, 0.0),
                 (11, 60, 2.6, 1.6, 0.55), (7, 64, 1.2, 0.85, 0.0),
                 (68, 63, 2.4, 1.5, 0.45), (75, 66, 1.2, 0.8, 0.0),
                 (13, 17, 2.4, 1.5, -0.7), (8, 12, 1.2, 0.8, 0.0),
                 (8, 36, 1.9, 1.2, 0.05),
                 (72, 21, 1.3, 0.9, 0.0), (62, 8, 1.2, 0.8, 0.0), (26, 8, 1.3, 0.85, 0.0), (88, 38, 1.1, 0.8, 0.0),
                 (15, 50, 1.2, 0.85, 0.0), (36, 65, 1.3, 0.85, 0.0), (87, 59, 1.1, 0.8, 0.0), (67, 24, 1.1, 0.8, 0.0)]
        sheen = [(38.0, 35.5, 9.0, 1.8, -0.22, 0.42), (50.0, 40.0, 5.0, 1.2, -0.28, 0.36), (32.0, 41.0, 3.4, 0.9, 0.2, 0.3), (61.0, 44.0, 2.8, 0.8, -0.2, 0.32)]
        embers = None
    elif kind == 2:
        seed = 2202
        deep, mid, edge, hi = cst("300a3a"), cst("7c1266"), cst("e043a0"), cst("ffd0f0")
        pools = [(47, 36, 17, 10.5, -0.45), (38, 40, 10, 7, 0.2), (56, 31, 9, 6, -0.5)]
        chains = [
            [(58, 28, 3.6), (66, 23, 2.7), (72, 19, 1.8)],
            [(60, 33, 3.4), (68, 29, 2.5), (75, 25, 1.7)],
            [(36, 43, 3.6), (29, 48, 2.6), (23, 53, 1.8)],
            [(40, 46, 3.2), (36, 52, 2.3), (33, 57, 1.6)],
            [(38, 31, 3.0), (33, 26, 2.2), (28, 21, 1.5)],
            [(54, 42, 3.2), (61, 48, 2.3), (67, 53, 1.6)],
            [(45, 45, 3.0), (43, 52, 2.2), (41, 58, 1.5)],
        ]
        blobs = [(80, 15, 3.2, 1.9, -0.5), (87, 11, 1.9, 1.2, -0.5), (90, 7, 1.1, 0.8, 0.0),
                 (81, 22, 2.8, 1.7, -0.45), (87, 19, 1.4, 0.95, 0.0),
                 (19, 57, 2.8, 1.7, 0.55), (13, 62, 1.7, 1.1, 0.55), (8, 65, 1.1, 0.8, 0.0),
                 (24, 17, 2.6, 1.6, -0.75), (17, 12, 1.4, 0.95, 0.0),
                 (72, 57, 2.5, 1.5, 0.5), (78, 62, 1.3, 0.85, 0.0),
                 (40, 63, 2.2, 1.4, 1.4), (42, 67, 1.1, 0.8, 0.0),
                 (68, 41, 2.0, 1.3, 0.1), (30, 33, 2.0, 1.3, -0.3),
                 (78, 31, 1.4, 0.95, 0.0), (86, 36, 1.3, 0.9, 0.0), (22, 27, 1.3, 0.85, 0.0), (12, 34, 1.3, 0.85, 0.0),
                 (9, 44, 1.2, 0.85, 0.0), (28, 60, 1.3, 0.85, 0.0), (55, 63, 1.3, 0.85, 0.0), (66, 12, 1.3, 0.85, 0.0),
                 (50, 7, 1.2, 0.8, 0.0), (34, 10, 1.2, 0.8, 0.0), (62, 62, 1.1, 0.8, 0.0), (82, 44, 1.1, 0.8, 0.0), (16, 22, 1.1, 0.8, 0.0)]
        sheen = [(43.0, 34.0, 7.0, 1.6, -0.42, 0.5), (52.5, 34.0, 4.4, 1.05, -0.36, 0.42), (38.0, 42.0, 2.8, 0.85, 0.2, 0.3)]
        embers = None
    else:
        seed = 3303
        deep, mid, edge, hi = cst("3a050a"), cst("a31016"), cst("e02a1c"), cst("ffc6a0")
        pools = [(47, 38, 26, 17, 0.06), (62, 43, 15, 11, -0.2), (31, 35, 13, 10, 0.3), (46, 27, 13, 8, 0.05), (38, 50, 13, 7.5, -0.05)]
        chains = [
            [(63, 34, 5.0), (72, 29, 3.8), (79, 24, 2.6)],
            [(67, 43, 4.6), (77, 48, 3.4), (85, 52, 2.3)],
            [(46, 28, 4.4), (48, 20, 3.2), (50, 14, 2.1)],
            [(28, 44, 4.4), (22, 52, 3.3), (17, 58, 2.2)],
            [(38, 26, 4.0), (31, 20, 3.0), (25, 15, 2.0)],
            [(31, 50, 4.0), (27, 57, 3.0), (24, 62, 2.0)],
            [(52, 50, 4.2), (58, 57, 3.1), (63, 63, 2.1)],
            [(24, 36, 3.8), (17, 34, 2.8), (11, 32, 1.9)],
        ]
        blobs = [(86, 19, 3.6, 2.2, -0.5), (92, 15, 2.0, 1.3, -0.5), (91, 56, 2.8, 1.8, 0.35),
                 (52, 8, 3.0, 1.9, 1.3), (11, 62, 2.8, 1.8, 0.55),
                 (20, 9, 2.8, 1.7, -0.7), (68, 65, 2.8, 1.7, 0.5),
                 (82, 10, 2.4, 1.5, -0.4), (88, 8, 1.4, 0.95, 0.0),
                 (8, 34, 2.2, 1.4, 0.05), (88, 35, 2.4, 1.5, 0.0),
                 (76, 63, 2.0, 1.3, 0.3), (34, 6, 2.0, 1.3, 0.1), (26, 63, 2.0, 1.2, 0.4), (66, 12, 2.0, 1.3, -0.3),
                 (84, 42, 1.5, 1.0, 0.0), (79, 16, 1.4, 0.95, 0.0), (64, 7, 1.4, 0.9, 0.0), (40, 7, 1.3, 0.9, 0.0),
                 (12, 18, 1.4, 0.9, 0.0), (7, 25, 1.2, 0.85, 0.0), (15, 52, 1.3, 0.85, 0.0), (34, 67, 1.4, 0.9, 0.0),
                 (58, 67, 1.3, 0.85, 0.0), (79, 60, 1.2, 0.85, 0.0), (89, 46, 1.2, 0.85, 0.0), (70, 20, 1.2, 0.85, 0.0)]
        sheen = [(40.0, 33.0, 10.5, 2.1, -0.3, 0.42), (55.0, 40.0, 6.0, 1.4, -0.3, 0.36), (33.0, 43.0, 3.8, 1.0, 0.2, 0.3), (65.0, 45.0, 3.2, 0.9, -0.2, 0.3)]
        embers = [(36, 31, 1.25, 0.85), (51, 42, 1.05, 0.8), (60, 38, 1.15, 0.75), (42, 47, 1.0, 0.8), (30, 39, 1.1, 0.7),
                  (56, 30, 0.95, 0.75), (65, 46, 1.0, 0.7), (46, 54, 0.9, 0.7), (71, 39, 0.9, 0.6), (33, 48, 0.85, 0.6)]
    nn = fbm(x / 96.0, y / 72.0, seed, 4, base=2.2)
    nn2 = fbm(x / 96.0, y / 72.0, seed + 17, 3, base=6.5)
    wx = x + 3.2 * (nn - 0.5)
    wy = y + 2.6 * (nn2 - 0.5)
    f = np.full_like(x, -2.0)  # 负初值：血泊外 f 保持为负，噪声不会把 alpha 抬成整片灰雾
    for (cx, cy, rx, ry, ang) in pools:
        ca, sa = math.cos(ang), math.sin(ang)
        u = (wx - cx) * ca + (wy - cy) * sa
        v = -(wx - cx) * sa + (wy - cy) * ca
        d = np.hypot(u / rx, v / ry)
        f = np.maximum(f, 1.0 - d)
    pool_a = smoothstep(0.0, 0.14, f + 0.10 * (nn2 - 0.5))
    drop_a_ = np.zeros_like(x)
    for ch in chains:
        drop_a_ = np.maximum(drop_a_, _chain_a(x, y, ch))
    for i, (cx, cy, rx, ry, ang) in enumerate(blobs):
        drop_a_ = np.maximum(drop_a_, _drop_a(x, y, cx, cy, rx, ry, ang, seed=1.7 + i))
    alpha = np.maximum(pool_a * 0.94, drop_a_ * 0.94)
    tone = np.clip(0.32 + 0.58 * np.clip(f * 1.15, 0, 1) + 0.28 * (nn - 0.5), 0.0, 1.0)
    rgb = mix_rgb(deep, mid, np.clip(tone * (0.45 + 0.55 * pool_a), 0, 1)[..., None])
    rim = smoothstep(0.26, 0.03, f) * pool_a
    rgb = mix_rgb(rgb, edge, (rim * 0.42)[..., None])
    fresh = np.clip(drop_a_ * (1.0 - pool_a), 0, 1)
    rgb = mix_rgb(rgb, mix_rgb(edge, mid, (0.35 + 0.5 * nn)[..., None]), (fresh * 0.62)[..., None])
    fres_hi = smoothstep(0.55, 0.92, drop_a_) * smoothstep(0.45, 0.8, nn2) * (1.0 - pool_a) * 0.45
    rgb = mix_rgb(rgb, hi, fres_hi[..., None])
    for (hx0, hy0, hrx, hry, hang, ha) in sheen:
        ca, sa = math.cos(hang), math.sin(hang)
        u = (x - hx0) * ca + (y - hy0) * sa
        v = -(x - hx0) * sa + (y - hy0) * ca
        d = np.hypot(u / hrx, v / hry)
        gg = smoothstep(1.05, 0.35, d) * ha * np.clip((nn2 - 0.30) * 2.4, 0.25, 1.0) * smoothstep(0.25, 0.55, f)
        rgb = mix_rgb(rgb, hi, gg[..., None])
        alpha = np.maximum(alpha, gg * 0.75)
    if embers:
        for (ex, ey, er, ea) in embers:
            d = np.hypot(x - ex, y - ey)
            core = np.exp(-((d / er) ** 2)) * ea
            halo = np.exp(-((d / (er * 2.8)) ** 2)) * ea * 0.55
            ring_a = np.clip(core + halo, 0, 1)
            e_rgb = interp_stops(np.clip(core, 0, 1), [(0.0, cst("c83012")), (0.5, cst("ff7624")), (0.82, cst("ffc65e")), (1.0, cst("fff6cc"))])
            rgb = mix_rgb(rgb, e_rgb, np.clip(core * 1.6 + halo * 0.5, 0, 1)[..., None])
            alpha = np.clip(alpha + ring_a * 0.85 * (1.0 - alpha), 0, 1)
    alpha *= border_window(x, y, w, h, 4.5)
    return img_from_arrays(rgb, alpha, w, h, ss)

def fx_scorch():
    w = h = 180
    ss = 2
    x, y = grid(w, h, ss)
    dx, dy = x - 90.0, y - 90.0
    r = np.hypot(dx, dy)
    th = np.arctan2(dy, dx)
    nn = fbm(x / 180.0, y / 180.0, 904, 4, base=2.4)
    nn2 = fbm(x / 180.0, y / 180.0, 211, 4, base=7.0)
    R = 57.0 + 5.0 * np.sin(5 * th + 0.6) + 3.2 * np.sin(9 * th + 1.7) + 2.0 * np.sin(15 * th + 0.2) + 1.4 * np.sin(23 * th + 1.0)
    R = R + 6.0 * (nn - 0.5)
    spikes = [(0.28, 11, 0.075), (1.42, 8, 0.070), (2.66, 12, 0.078), (3.55, 7, 0.070), (4.46, 9, 0.075),
              (5.48, 8, 0.070), (0.92, 6, 0.10), (2.06, 5, 0.105), (3.98, 6, 0.095), (5.96, 6, 0.10)]
    for a, L, wd in spikes:
        ga = np.exp(-((np.array([angdiff(t, a) for t in th.ravel()]).reshape(th.shape) / wd) ** 2))
        R = R + L * ga
    R = np.minimum(R, 84.0)
    rho = r / R
    core = 1.0 - smoothstep(0.24, 1.0, rho + 0.13 * (nn - 0.5) + 0.06 * (nn2 - 0.5))
    alpha = np.clip(core, 0.0, 1.0) ** 1.25
    alpha *= 0.80 + 0.20 * nn2
    rng = np.random.default_rng(4242)
    ray_dark = np.zeros_like(x)
    ray_ash = np.zeros_like(x)
    for i in range(22):
        a = rng.uniform(0, 2 * math.pi)
        wd = rng.uniform(0.022, 0.065)
        r0 = rng.uniform(28, 46)
        r1 = rng.uniform(68, 82)
        ga = np.exp(-((np.array([angdiff(t, a) for t in th.ravel()]).reshape(th.shape) / wd) ** 2))
        rr = smoothstep(r1, r0 + 8, r) * smoothstep(12.0, 30.0, r)
        if i % 3 == 0:
            ray_ash = np.maximum(ray_ash, ga * rr * rng.uniform(0.35, 0.55))
        else:
            ray_dark = np.maximum(ray_dark, ga * rr * rng.uniform(0.35, 0.65))
    alpha = np.clip(np.maximum.reduce([alpha, ray_dark * 0.56, ray_ash * 0.30]), 0.0, 1.0)
    haze = (1.0 - smoothstep(0.55, 1.0, r / (R * 1.20))) * 0.22 * (0.55 + 0.45 * nn2)
    alpha = np.clip(alpha + haze * (1.0 - alpha), 0.0, 1.0)
    base_t = np.clip(0.16 + 0.66 * np.clip(1.0 - rho, 0, 1) ** 0.85 + 0.24 * (nn - 0.5), 0.0, 1.0)
    rgb = interp_stops(base_t, [(0.0, cst("3a3028")), (0.22, cst("28221d")), (0.55, cst("141416")), (0.82, cst("0c0d0f")), (1.0, cst("08090a"))])
    rgb = mix_rgb(rgb, cst("6a5a48"), (ray_ash * 0.65)[..., None])
    rgb = mix_rgb(rgb, cst("1c1614"), (ray_dark * 0.55)[..., None])
    rgb = mix_rgb(rgb, cst("4a4038"), (haze * 0.9)[..., None])
    ang_ember = (0.5 + 0.5 * np.cos(th * 3.0 + 1.1)) * (0.5 + 0.5 * np.cos(th * 5.0 - 0.6))
    ember_zone = smoothstep(0.45, 0.76, rho) * smoothstep(1.02, 0.80, rho) * ang_ember * (0.30 + 0.70 * nn2) * smoothstep(0.30, 0.62, nn)
    rgb = mix_rgb(rgb, cst("a8441a"), (ember_zone * 1.2 * alpha)[..., None])
    ash = np.zeros_like(x)
    for _ in range(34):
        a = rng.uniform(0, 2 * math.pi)
        rad = rng.uniform(8, 74)
        ax, ay = 90 + math.cos(a) * rad, 90 + math.sin(a) * rad
        ar = rng.uniform(0.6, 2.0)
        d = np.hypot(x - ax, y - ay) / ar
        ash = np.maximum(ash, smoothstep(1.15, 0.5, d) * rng.uniform(0.25, 0.55))
    ash *= smoothstep(0.98, 0.55, r / 86.0)
    rgb = mix_rgb(rgb, cst("a89c8a"), (ash * 0.8)[..., None])
    alpha = np.clip(alpha + ash * 0.26 * (1.0 - alpha), 0.0, 1.0)
    for _ in range(6):
        a = rng.uniform(0, 2 * math.pi)
        rad = rng.uniform(28, 60)
        ex, ey = 90 + math.cos(a) * rad, 90 + math.sin(a) * rad
        er = rng.uniform(0.7, 1.3)
        d = np.hypot(x - ex, y - ey)
        gg = np.clip(0.7 * np.exp(-((d / (er * 2.8)) ** 2)) + 0.8 * np.exp(-((d / er) ** 2)), 0, 1) * rng.uniform(0.5, 0.8)
        e_rgb = interp_stops(gg, [(0.0, cst("a03210")), (0.5, cst("ff7426")), (0.82, cst("ffc45e")), (1.0, cst("fff0c0"))])
        alpha = np.clip(alpha + gg * 0.8 * (1.0 - alpha), 0.0, 1.0)
        rgb = mix_rgb(rgb, e_rgb, np.clip(gg * 1.05, 0, 1)[..., None])
    alpha *= smoothstep(89.0, 83.0, r)
    alpha *= border_window(x, y, w, h, 2.0)
    return img_from_arrays(rgb, alpha, w, h, ss)

def fx_ring():
    w = h = 128
    ss = 3
    x, y = grid(w, h, ss)
    cx = cy = 64.0
    r = np.hypot(x - cx, y - cy)
    th = np.arctan2(y - cy, x - cx)
    R0 = 45.0
    d = r - R0
    # 亮环细核 + 内外柔光
    hot = 1.0 + 0.16 * np.exp(-((np.array([angdiff(t, 0.55) for t in th.ravel()]).reshape(th.shape) / 0.42) ** 2))
    hot += 0.14 * np.exp(-((np.array([angdiff(t, 2.6) for t in th.ravel()]).reshape(th.shape) / 0.36) ** 2))
    hot += 0.10 * np.exp(-((np.array([angdiff(t, 4.5) for t in th.ravel()]).reshape(th.shape) / 0.40) ** 2))
    wob = 1.0 + 0.06 * np.sin(th * 3.0 + 0.7) + 0.04 * np.sin(th * 5.0 - 0.5)
    core = np.exp(-((d / (1.55 * wob)) ** 2)) * hot
    glow = 0.34 * np.exp(-((d / 6.5) ** 2))
    inner = 0.12 * np.exp(-(((r - 37.0) / 3.0) ** 2))
    a = core + glow + inner
    a = np.clip(a, 0.0, 1.0)
    # 中心与边缘严格透明
    a *= smoothstep(14.0, 34.0, r) * smoothstep(63.0, 52.0, r)
    a *= border_window(x, y, w, h, 3.0)
    a = np.clip(a * 0.98, 0.0, 1.0)
    t = np.clip(core * 1.15 + glow * 0.35, 0.0, 1.0)
    rgb = interp_stops(t, [(0.0, cst("ffb062")), (0.35, cst("ffd28c")), (0.72, cst("fff3d2")), (1.0, (1.0, 0.99, 0.95))])
    return img_from_arrays(rgb, a, w, h, ss)


def fx_particle():
    w = h = 12
    ss = 4
    x, y = grid(w, h, ss)
    r = np.hypot(x - 6.0, y - 6.0)
    a = 0.72 * np.exp(-((r / 1.85) ** 2)) + 0.28 * np.exp(-((r / 3.5) ** 2))
    a *= smoothstep(6.0, 3.6, r)
    a = np.clip(a, 0.0, 1.0)
    rgb = mix_rgb(cst("ffd48a"), cst("fffbf0"), np.clip(np.exp(-((r / 2.0) ** 2)), 0, 1)[..., None])
    return img_from_arrays(rgb, a, w, h, ss)


def fx_spark():
    w = h = 16
    ss = 5
    x, y = grid(w, h, ss)
    ax = np.abs(x - 8.0)
    ay = np.abs(y - 8.0)
    a_h = np.exp(-((ay / 0.82) ** 2)) * np.clip(1.0 - ax / 7.85, 0.0, 1.0) ** 1.35
    a_v = np.exp(-((ax / 0.82) ** 2)) * np.clip(1.0 - ay / 7.85, 0.0, 1.0) ** 1.35
    u = (ax + ay) / math.sqrt(2.0)
    v = np.abs(ax - ay) / math.sqrt(2.0)
    a_d = np.exp(-((v / 0.72) ** 2)) * np.clip(1.0 - u / 4.6, 0.0, 1.0) ** 1.4 * 0.62
    core = np.exp(-((ax * ax + ay * ay) / 2.0 ** 2)) * 1.05
    a = np.clip(np.maximum.reduce([a_h, a_v, a_d, core]), 0.0, 1.0)
    a *= smoothstep(7.95, 5.6, np.maximum(ax, ay))
    a *= border_window(x, y, w, h, 0.7)
    t = np.clip(np.maximum.reduce([a_h, a_v, a_d, core]), 0.0, 1.0)
    rgb = interp_stops(np.clip(core + t * 0.55, 0, 1), [(0.0, cst("ffa63c")), (0.45, cst("ffd48a")), (0.8, cst("fff4d2")), (1.0, (1.0, 0.995, 0.95))])
    return img_from_arrays(rgb, a, w, h, ss)


def fx_smoke():
    w = h = 64
    ss = 2
    x, y = grid(w, h, ss)
    u = x / w
    v = y / h
    n1 = fbm(u, v, 551, 4, base=2.4, gain=0.52)
    n2 = fbm(u, v, 772, 3, base=5.5, gain=0.5)
    rr = np.hypot((x - 32.0) / 31.5, (y - 32.5) / 30.5)
    turbo = 0.20 * np.sin(x * 0.40 + y * 0.22 + 1.0) + 0.12 * np.sin(x * 0.20 - y * 0.46 + 2.4)
    rad = rr + 0.42 * (n1 - 0.5) + turbo * 0.42
    dens = smoothstep(1.04, 0.06, rad) * (0.44 + 0.78 * n2)
    alpha = np.clip(dens * 0.70, 0.0, 0.64)
    alpha = smoothstep(0.0, 0.35, alpha) * 0.65
    lit = np.clip(0.40 + 0.70 * (0.80 - v) + 0.40 * (n1 - 0.5), 0.0, 1.0)
    rgb = mix_rgb(cst("666e72"), cst("e2e5e0"), lit[..., None])
    alpha *= border_window(x, y, w, h, 4.5)
    return img_from_arrays(rgb, alpha, w, h, ss)

def ellipse_ring_px(x, y, cx, cy, rx, ry):
    """返回 (d1, 像素距离近似)：d1=1 在椭圆上，dpx 为正表示在椭圆外。"""
    u = (x - cx) / rx
    v = (y - cy) / ry
    d1 = np.hypot(u, v)
    g = np.hypot(u / rx, v / ry)
    dpx = (d1 - 1.0) / np.maximum(g, 1e-5)
    return d1, dpx, u, v


def fx_shield_ring():
    w = h = 96
    ss = 3
    x, y = grid(w, h, ss)
    gcx, gcy, grx, gry = 48.0, 58.0, 40.0, 20.0
    d1, dpx, u, v = ellipse_ring_px(x, y, gcx, gcy, grx, gry)
    phi = np.arctan2(v, u)  # 椭圆参数角（下方 y>gcy 为前半）
    front = smoothstep(-0.5, 0.9, np.sin(phi))

    # 地面椭圆主环：细核 + 柔光，前后亮度不同，带少量断口
    gap = 0.62 + 0.38 * smoothstep(-0.35, 0.25, np.cos(phi * 5.0 + 0.55))
    core_g = np.exp(-((dpx / 1.45) ** 2))
    glow_g = np.exp(-((dpx / 5.4) ** 2))
    ring_g = core_g * (0.72 + 0.42 * front) * gap
    glow_g = glow_g * (0.55 + 0.45 * front)

    # 护盾穹顶：竖直椭圆弧（从地面环左右端升起），两段能量弧 + 虚线
    dcx, dcy, drx, dry = 48.0, 58.0, 40.0, 45.0
    _, ddpx, du, dv = ellipse_ring_px(x, y, dcx, dcy, drx, dry)
    dphi = np.arctan2(dv, du)
    upper = smoothstep(60.5, 52.0, y)  # 只保留地面环以上的部分
    seg = 0.30 + 0.70 * smoothstep(-0.55, 0.05, np.cos(dphi * 5.0 + 0.2))
    core_d = np.exp(-((ddpx / 1.35) ** 2)) * upper * seg
    glow_d = np.exp(-((ddpx / 4.8) ** 2)) * upper * seg * 0.8
    # 内层弧（更细、更淡，做成虚线感）
    _, idpx, iu, iv = ellipse_ring_px(x, y, 48.0, 58.0, 34.5, 39.0)
    iphi = np.arctan2(iv, iu)
    iseg = smoothstep(0.05, 0.45, np.cos(iphi * 8.0 + 0.8))
    core_i = np.exp(-((idpx / 1.05) ** 2)) * smoothstep(58.0, 50.0, y) * iseg * 0.75

    # 节点：地面环上的能量节点 + 竖直光柱
    node = np.zeros_like(x)
    pillar = np.zeros_like(x)
    node_centers = []
    for ang in (0.25, 0.95, 1.62, 2.30, 3.0, 3.90, 4.75, 5.62):
        nx = gcx + grx * math.cos(ang)
        ny = gcy + gry * math.sin(ang)
        node_centers.append((nx, ny, math.sin(ang)))
        dd = np.hypot(x - nx, y - ny)
        node = np.maximum(node, np.clip(0.75 * np.exp(-((dd / 3.6) ** 2)) + 0.85 * np.exp(-((dd / 1.55) ** 2)), 0, 1))
        if math.sin(ang) > 0.1:
            # 朝上的短能量柱
            py0, py1 = ny - 0.5, ny - 9.5
            t = np.clip((y - py1) / (py0 - py1), 0.0, 1.0)
            pxa = nx
            dh = np.abs(x - pxa)
            pillar = np.maximum(pillar, np.exp(-((dh / 0.85) ** 2)) * smoothstep(-0.5, 2.0, y - py1) * smoothstep(py0 + 0.5, py0 - 2.0, y) * 0.7)
    # 顶部节点（穹顶顶点）
    tdx, tdy = 48.0, 13.0
    ddt = np.hypot((x - tdx) / 1.2, y - tdy)
    node = np.maximum(node, np.clip(0.7 * np.exp(-((ddt / 4.0) ** 2)) + 0.9 * np.exp(-((ddt / 1.8) ** 2)), 0, 1))

    # 整体柔光（蓝色穹顶氛围）
    amb = np.exp(-((((x - 48.0) / 39.0) ** 2 + ((y - 47.0) / 39.0) ** 2) ** 1.2)) * 0.26
    amb = amb * smoothstep(93.0, 74.0, np.hypot(x - 48.0, y - 48.0))

    ring_l = np.clip(ring_g + core_d + core_i + pillar * 0.65, 0.0, 2.0)
    glow_l = np.clip(glow_g * 0.5 + glow_d * 0.45 + ring_g * 0.25, 0.0, 1.0)

    alpha = np.clip(ring_l * 0.9 + glow_l * 0.55 + node * 0.95 + amb, 0.0, 1.0)
    alpha = np.clip(np.maximum.reduce([ring_l * 0.92, glow_l * 0.62, node, amb]), 0.0, 1.0)
    heat = np.clip(ring_l * 0.65 + glow_l * 0.42 + node * 1.25 + amb * 0.6, 0.0, 1.0)
    rgb = interp_stops(
        heat,
        [(0.0, cst("0c3fb4")), (0.28, cst("1d66e0")), (0.52, cst("3fa2ff")), (0.74, cst("7fd4ff")), (0.90, cst("c2f1ff")), (1.0, (0.97, 1.0, 1.0))],
    )
    alpha *= border_window(x, y, w, h, 5.0)
    return img_from_arrays(rgb, alpha, w, h, ss)


def fx_player_ring():
    w = h = 72
    ss = 3
    x, y = grid(w, h, ss)
    cx, cy = 36.0, 38.0
    # 外环
    _, dpx, u, v = ellipse_ring_px(x, y, cx, cy, 29.0, 16.5)
    phi = np.arctan2(v, u)
    gap_ang = [0.62, 2.62, 4.45]
    gap = np.ones_like(x)
    for a in gap_ang:
        gap *= 1.0 - 0.92 * np.exp(-((np.array([angdiff(t, a) for t in phi.ravel()]).reshape(phi.shape) / 0.17) ** 2))
    # 前端（下方）更亮
    front = 0.72 + 0.28 * smoothstep(-0.6, 0.8, np.sin(phi))
    outer = np.exp(-((dpx / 1.35) ** 2)) * gap * front
    glow_o = np.exp(-((dpx / 5.0) ** 2)) * gap
    # 内环（更细、更淡、断口错位）
    _, idpx, iu, iv = ellipse_ring_px(x, y, cx, cy, 23.5, 12.6)
    iphi = np.arctan2(iv, iu)
    igap = np.ones_like(x)
    for a in (0.10, 1.72, 3.35, 5.10):
        igap *= 1.0 - 0.92 * np.exp(-((np.array([angdiff(t, a) for t in iphi.ravel()]).reshape(iphi.shape) / 0.22) ** 2))
    inner = np.exp(-((idpx / 1.05) ** 2)) * igap * 0.62
    glow_i = np.exp(-((idpx / 3.6) ** 2)) * igap * 0.45

    # 前方三颗小刻度/节点
    node = np.zeros_like(x)
    for ang in (1.05, 1.57, 2.10):
        nx = cx + 29.0 * math.cos(ang)
        ny = cy + 16.5 * math.sin(ang)
        dd = np.hypot(x - nx, y - ny)
        node = np.maximum(node, np.clip(0.7 * np.exp(-((dd / 2.8) ** 2)) + 0.8 * np.exp(-((dd / 1.2) ** 2)), 0, 1))

    amb = 0.20 * np.exp(-((((x - cx) / 28.0) ** 2 + ((y - cy) / 16.0) ** 2) ** 1.3))
    ring = np.clip(outer * 0.92 + inner + node, 0.0, 1.5)
    alpha = np.clip(np.maximum.reduce([outer * 0.94, inner, node, glow_o * 0.46, glow_i * 0.4, amb]), 0.0, 1.0)
    heat = np.clip(outer * 0.95 + inner * 0.7 + node * 1.1 + glow_o * 0.3 + amb * 0.5, 0.0, 1.0)
    rgb = interp_stops(
        heat,
        [(0.0, cst("0d5a4a")), (0.3, cst("169c7c")), (0.58, cst("3fe0b6")), (0.82, cst("a4ffe0")), (1.0, (0.97, 1.0, 0.96))],
    )
    alpha *= border_window(x, y, w, h, 4.5)
    return img_from_arrays(rgb, alpha, w, h, ss)


def build_fx():
    out = {}
    out.update(build_glows())
    out["muzzle_flash.png"] = fx_muzzle()
    out["rocket.png"] = fx_rocket()
    out["fireball.png"] = fx_fireball()
    out["blood_1.png"] = fx_blood(1)
    out["blood_2.png"] = fx_blood(2)
    out["blood_3.png"] = fx_blood(3)
    out["scorch.png"] = fx_scorch()
    out["ring.png"] = fx_ring()
    out["particle.png"] = fx_particle()
    out["smoke.png"] = fx_smoke()
    out["spark.png"] = fx_spark()
    out["shield_ring.png"] = fx_shield_ring()
    out["player_ring.png"] = fx_player_ring()
    return out


# ════════════════════════════════════════════════════════════════════════════
# ════════════════════════════════════════════════════════════════════════════
# 5. 几何辅助（图标 / 武器共用）
# ════════════════════════════════════════════════════════════════════════════
def rr_pts(x0, y0, x1, y1, r, seg=5):
    r = min(r, (x1 - x0) * 0.5, (y1 - y0) * 0.5)
    pts = []
    for (cx, cy, a0) in ((x1 - r, y0 + r, -90), (x1 - r, y1 - r, 0), (x0 + r, y1 - r, 90), (x0 + r, y0 + r, 180)):
        for i in range(seg + 1):
            a = math.radians(a0 + 90.0 * i / seg)
            pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    return pts


def capsule_pts(ax, ay, bx, by, ra, rb, seg=7):
    ang = math.atan2(by - ay, bx - ax)
    pts = []
    for i in range(seg + 1):
        a = ang - math.pi / 2 + math.pi * i / seg
        pts.append((bx + rb * math.cos(a), by + rb * math.sin(a)))
    for i in range(seg + 1):
        a = ang + math.pi / 2 + math.pi * i / seg
        pts.append((ax + ra * math.cos(a), ay + ra * math.sin(a)))
    return pts


def arc_pts(cx, cy, rx, ry, a0, a1, n=16):
    pts = []
    for i in range(n + 1):
        a = math.radians(a0 + (a1 - a0) * i / n)
        pts.append((cx + rx * math.cos(a), cy + ry * math.sin(a)))
    return pts


def star_pts(cx, cy, n, r_out, r_in, rot=0.0, radial=None):
    pts = []
    for i in range(n * 2):
        a = rot + math.pi * i / n
        if i % 2 == 0:
            r = r_out * (radial[i // 2] if radial is not None else 1.0)
        else:
            r = r_in * (radial[i // 2] if radial is not None else 1.0)
        pts.append((cx + math.cos(a) * r, cy + math.sin(a) * r))
    return pts


def heart_pts(cx, cy, sx, sy, n=64):
    pts = []
    for i in range(n):
        t = 2 * math.pi * i / n
        x = 16 * math.sin(t) ** 3
        y = 13 * math.cos(t) - 5 * math.cos(2 * t) - 2 * math.cos(3 * t) - math.cos(4 * t)
        pts.append((cx + x * sx, cy - y * sy))
    return pts


def gdot(c, tf, x, y, r, color, opacity=1.0):
    cx, cy = tf([(x, y)])[0]
    m = c.mask_ellipse(cx, cy, r * tf.scale, r * tf.scale)
    c.paint(m, color, opacity)
    return m


def gfill(c, tf, pts, mat_fn, ink=1.1, hi=0.28, lo=0.36, rim_d=0.9, opacity=1.0):
    m = c.mask_poly(tf(pts))
    if ink > 0:
        c.stroke(m, tf.w(ink * getattr(tf, "ink_boost", 1.0)), INK)
    c.paint(m, mat_fn, opacity)
    if hi > 0 or lo > 0:
        c.rim(m, max(0.55, tf.w(rim_d)), hi=hi, lo=lo)
    return m


def gtube(c, tf, path, width, mat_fn, ink=1.2, hi=0.32, lo=0.35, cap=True, rim_d=0.75):
    m = c.mask_line(tf(path), tf.w(width), cap=cap)
    if ink > 0:
        c.stroke(m, tf.w(ink * getattr(tf, "ink_boost", 1.0)), INK)
    c.paint(m, mat_fn)
    if hi > 0 or lo > 0:
        c.rim(m, max(0.55, tf.w(rim_d)), hi=hi, lo=lo)
    return m


# ════════════════════════════════════════════════════════════════════════════
# 6. HUD 侧视武器（128×56，枪口朝右；同一套矢量函数复用于 72×72 斜向掉落图标）
# ════════════════════════════════════════════════════════════════════════════
def draw_pistol(c: Canvas, tf: Tf):
    """守夜手枪：紧凑、暖金套筒 + 钢灰框架 + 木握把。"""
    L = lambda x0, y0, x1, y1, stops: mat(tf, x0, y0, x1, y1, stops)
    steel = lambda y0, y1: L(0, y0, 0, y1, [(0, "#eef2ec"), (0.22, "#bccaca"), (0.52, "#7f9193"), (0.8, "#3d4d52"), (1, "#1b262b")])

    # 击锤
    gfill(c, tf, [(34.2, 14.4), (41.6, 14.4), (43.2, 19.6), (40.2, 22.4), (35.0, 21.8), (33.4, 18.6)],
          L(34, 14, 34, 23, [(0, "#d3dcd6"), (0.35, "#7c8b8e"), (0.75, "#3c4a4f"), (1, "#1b2429")]), ink=1.05, hi=0.3, lo=0.3)
    gfill(c, tf, [(36.0, 14.2), (41.0, 14.2), (41.8, 15.9), (35.6, 15.9)],
          L(36, 14, 36, 16, [(0, "#ffe8b0"), (0.5, "#f1b45a"), (1, "#a8641f")]), ink=0.65, hi=0.28, lo=0.2)

    # 套筒（暖钢）
    slide_pts = rr_pts(40.0, 13.0, 118.0, 27.0, 3.2)
    slide = gfill(c, tf, slide_pts,
                  L(40, 13, 40, 27, [(0, "#f2ead0"), (0.14, "#d6c8a0"), (0.4, "#9e8e64"), (0.68, "#665a3d"), (0.88, "#3c3728"), (1, "#26251f")]),
                  ink=1.3, hi=0.42, lo=0.42)
    # 金色顶肋
    gfill(c, tf, rr_pts(50.0, 13.4, 113.0, 17.0, 1.5),
          L(50, 13.4, 50, 17, [(0, "#fff5d2"), (0.35, "#ffd885"), (0.7, "#e9a546"), (1, "#9a5a20")]), ink=0.85, hi=0.45, lo=0.3)
    c.paint(c.mask_line(tf([(46.0, 15.0), (110.0, 15.0)]), tf.w(0.75)) * slide, (1.0, 0.99, 0.9), 0.42)
    # 后部防滑纹
    for sx in (45.5, 49.0, 52.5, 56.0, 59.5):
        c.paint(c.mask_line(tf([(sx, 15.2), (sx - 2.2, 26.0)]), tf.w(1.0)) * slide, INK, 0.55)
        c.paint(c.mask_line(tf([(sx + 1.15, 15.2), (sx - 1.05, 26.0)]), tf.w(0.55)) * slide, (1.0, 0.95, 0.78), 0.28)
    # 抛壳窗与弹壳
    port = c.mask_poly(tf(rr_pts(82.0, 16.2, 100.5, 23.4, 1.8)))
    c.paint(port, L(82, 16.2, 82, 23.4, [(0, "#05090b"), (0.5, "#0e171b"), (1, "#1d2a2f")]))
    c.rim(port, tf.w(0.75), hi=0.0, lo=0.42, lo_col=(1.0, 0.88, 0.62))
    shell = c.mask_poly(tf([(86.2, 18.4), (97.0, 18.4), (96.4, 21.6), (86.8, 21.6)]))
    c.paint(shell, L(86, 18.4, 86, 21.6, [(0, "#ffeab4"), (0.4, "#f0c064"), (0.75, "#b57a2e"), (1, "#6a4216")]))
    c.paint(c.mask_line(tf([(87.2, 19.0), (96.0, 19.0)]), tf.w(0.55)) * shell, (1.0, 0.99, 0.86), 0.6)
    # 金色徽记（双斜线）
    for k in range(2):
        g = c.mask_line(tf([(64.0 + k * 3.4, 23.8), (68.2 + k * 3.4, 19.8)]), tf.w(1.25))
        c.stroke(g, tf.w(0.55), INK)
        c.paint(g, L(64, 19.8, 64, 23.8, [(0, "#ffeeb8"), (0.5, "#f1b45a"), (1, "#a8641f")]))

    # 准星 / 照门
    gfill(c, tf, [(109.0, 8.8), (116.2, 8.8), (117.0, 13.2), (109.0, 13.2)],
          L(109, 8.8, 109, 13.2, [(0, "#eef2ec"), (0.4, "#9cabac"), (0.75, "#4f5f63"), (1, "#222d32")]), ink=1.05, hi=0.35, lo=0.3)
    gdot(c, tf, 112.6, 10.9, 1.5, (1.0, 0.86, 0.5))
    gdot(c, tf, 112.2, 10.5, 0.55, (1.0, 0.99, 0.92), 0.9)
    gfill(c, tf, [(41.6, 8.6), (50.0, 8.6), (50.8, 13.2), (41.6, 13.2)],
          L(41.6, 8.6, 41.6, 13.2, [(0, "#dfe7e2"), (0.4, "#93a2a4"), (0.75, "#49585c"), (1, "#212b30")]), ink=1.05, hi=0.35, lo=0.3)
    c.paint(c.mask_poly(tf([(44.8, 9.4), (47.0, 9.4), (47.0, 11.2), (44.8, 11.2)])), INK, 0.9)

    # 枪管 / 枪口
    gfill(c, tf, rr_pts(115.0, 17.0, 124.0, 23.6, 1.7), steel(17, 23.6), ink=1.15, hi=0.35, lo=0.32)
    c.paint(c.mask_poly(tf(rr_pts(120.8, 19.0, 124.0, 21.6, 0.9))), cst("#04080a"))
    c.paint(c.mask_line(tf([(121.0, 19.6), (121.0, 21.0)]), tf.w(0.6)), (1.0, 0.84, 0.5), 0.8)

    # 框架（下机匣 + 导轨）
    frame = gfill(c, tf, [(44.0, 27.0), (116.0, 27.0), (116.0, 33.0), (103.0, 33.0), (99.0, 35.2), (52.0, 35.2), (47.0, 33.2), (44.0, 31.0)],
                  L(44, 27, 44, 35.2, [(0, "#c8d3cf"), (0.28, "#86979a"), (0.6, "#4c5d61"), (0.86, "#27343a"), (1, "#141d21")]), ink=1.25, hi=0.4, lo=0.4)
    gfill(c, tf, rr_pts(100.0, 33.4, 114.0, 36.6, 1.0), L(100, 33.4, 100, 36.6, [(0, "#718287"), (0.5, "#3a4a4f"), (1, "#161f24")]), ink=0.95, hi=0.28, lo=0.25)
    for nx in (103.5, 107.0, 110.5):
        c.paint(c.mask_line(tf([(nx, 34.2), (nx, 36.0)]), tf.w(0.8)), INK, 0.7)

    # 扳机护圈 + 金色扳机
    tg = [(72.5, 33.0), (72.5, 40.5), (75.5, 45.5), (81.5, 47.4), (93.0, 47.4), (99.2, 45.0), (102.0, 39.8), (102.0, 33.0)]
    gtube(c, tf, tg, 2.3, L(72, 33, 72, 47.4, [(0, "#aebcbc"), (0.4, "#607277"), (0.8, "#2c3a40"), (1, "#141d21")]), ink=1.2, hi=0.38, lo=0.42)
    gtube(c, tf, [(88.6, 32.6), (87.4, 37.4), (84.8, 41.4)], 2.6,
          L(84, 33, 84, 41, [(0, "#fff2c0"), (0.35, "#ffcf72"), (0.72, "#dc9638"), (1, "#8a4d18")]), ink=1.0, hi=0.45, lo=0.35)

    # 木握把
    grip_pts = [(45.0, 31.5), (70.5, 31.5), (64.2, 51.6), (36.0, 51.6), (37.2, 41.0)]
    grip = gfill(c, tf, grip_pts,
                 L(36, 31.5, 70, 31.5, [(0, "#3a2114"), (0.22, "#744525"), (0.52, "#b27642"), (0.76, "#8a552e"), (1, "#482917")]),
                 ink=1.35, hi=0.4, lo=0.42)
    # 木纹
    for (x0, y0, x1, y1) in ((40, 49, 46, 34), (47, 50.5, 55, 35), (55, 51, 62, 38)):
        g = c.mask_line(tf([(x0, y0), ((x0 + x1) / 2 - 1.2, (y0 + y1) / 2 + 1.0), (x1, y1)]), tf.w(0.85))
        c.paint(g * grip, (0.19, 0.09, 0.045), 0.40)
        g2 = c.mask_line(tf([(x0 + 1.5, y0 - 0.3), ((x0 + x1) / 2 + 0.3, (y0 + y1) / 2 + 1.0), (x1 + 1.2, y1)]), tf.w(0.5))
        c.paint(g2 * grip, (1.0, 0.8, 0.52), 0.22)
    # 防滑格纹
    for i in range(-2, 10):
        g = c.mask_line(tf([(36.0 + i * 3.7, 33.0), (33.0 + i * 3.5, 51.0)]), tf.w(0.78))
        c.paint(g * grip, (0.15, 0.075, 0.04), 0.42)
        g = c.mask_line(tf([(37.3 + i * 3.7, 33.0), (34.3 + i * 3.5, 51.0)]), tf.w(0.5))
        c.paint(g * grip, (1.0, 0.84, 0.58), 0.15)
    # 背脊钢条
    gtube(c, tf, [(36.2, 51.4), (37.4, 41.0), (45.2, 31.8)], 1.5, L(36, 31.8, 36, 51.4, [(0, "#8b9a98"), (0.5, "#445257"), (1, "#1b2428")]), ink=0.95, hi=0.25, lo=0.3)
    # 金色圆形徽章
    gdot(c, tf, 52.6, 41.0, 3.5, INK)
    gdot(c, tf, 52.6, 41.0, 2.6, L(50, 38.4, 55, 43.6, [(0, "#fff0bc"), (0.4, "#ffc95e"), (0.78, "#d18b2c"), (1, "#7a4412")]))
    gdot(c, tf, 51.8, 40.2, 0.85, (1.0, 0.99, 0.9), 0.85)
    # 弹匣底板
    gfill(c, tf, [(35.0, 51.2), (64.6, 51.2), (63.8, 53.8), (34.2, 53.8)],
          L(34, 51.2, 34, 53.8, [(0, "#c3cfcb"), (0.35, "#78898c"), (0.75, "#35444a"), (1, "#161f24")]), ink=1.15, hi=0.35, lo=0.35)
    c.paint(c.mask_line(tf([(38.0, 52.2), (61.0, 52.2)]), tf.w(0.6)), (1.0, 0.86, 0.56), 0.65)
    # 尾部挂环
    gtube(c, tf, [(32.8, 44.2), (30.6, 46.2), (31.2, 49.4), (34.0, 50.0), (36.2, 48.2)], 1.15, (0.72, 0.8, 0.8), ink=0.8, hi=0.2, lo=0.2)


def draw_uzi(c: Canvas, tf: Tf):
    """乌兹冲锋枪：紧凑方盒、冰蓝点缀、下插弹匣、折叠钢丝托。"""
    L = lambda x0, y0, x1, y1, stops: mat(tf, x0, y0, x1, y1, stops)
    ice = lambda: L(0, 0, 0, 1, [(0, "#f2fdff"), (0.3, "#bdefff"), (0.6, "#62ccf5"), (0.85, "#2a92cf"), (1, "#12507e")])
    darksteel = L(0, 12, 0, 44, [(0, "#b9c6c6"), (0.3, "#6d7e82"), (0.65, "#354549"), (1, "#131c20")])

    # 折叠托：底板 + 上下钢丝
    gfill(c, tf, rr_pts(7.0, 12.5, 13.2, 43.5, 2.4),
          L(7, 12.5, 7, 43.5, [(0, "#a9b8b9"), (0.3, "#5d6e72"), (0.7, "#2b383d"), (1, "#11181c")]), ink=1.25, hi=0.35, lo=0.35)
    c.paint(c.mask_poly(tf(rr_pts(9.2, 19.0, 11.3, 34.0, 1.0))), ice(), 0.95)
    for sx in (15.2, 18.0, 20.8, 23.6):
        c.paint(c.mask_line(tf([(sx, 31.5), (sx, 40.5)]), tf.w(0.8)) * c.mask_poly(tf(rr_pts(7, 12.5, 13.2, 43.5, 2.4))), INK, 0.5)
    gtube(c, tf, [(12.0, 16.6), (30.0, 16.8), (47.5, 17.6)], 3.0, darksteel, ink=1.2, hi=0.3, lo=0.36)
    gtube(c, tf, [(12.0, 40.0), (30.0, 39.0), (48.5, 38.0)], 3.0, darksteel, ink=1.2, hi=0.3, lo=0.36)
    gdot(c, tf, 46.8, 17.8, 2.7, INK)
    gdot(c, tf, 46.8, 17.8, 1.9, L(45, 16, 49, 19.5, [(0, "#d5e1e0"), (0.5, "#6e8084"), (1, "#27343a")]))
    gdot(c, tf, 47.2, 17.2, 0.7, ice())

    # 弹匣（下插，略前倾）
    mag_pts = [(68.6, 29.0), (83.0, 29.0), (78.8, 51.4), (63.8, 51.4)]
    mag = gfill(c, tf, mag_pts,
                L(64, 29, 82, 29, [(0, "#d9e4e1"), (0.25, "#9badae"), (0.58, "#566a6f"), (0.84, "#29383e"), (1, "#131c20")]),
                ink=1.3, hi=0.35, lo=0.4)
    gfill(c, tf, [(66.4, 34.2), (81.2, 34.2), (80.4, 39.6), (65.8, 39.6)], ice(), ink=0.9, hi=0.45, lo=0.35)
    gfill(c, tf, [(64.0, 36.8), (81.4, 36.8), (81.0, 39.4), (63.8, 39.4)], L(63, 36.8, 63, 39.4, [(0, "#ffe8b0"), (0.5, "#e9a546"), (1, "#7a4412")]), ink=0.55, hi=0.2, lo=0.25, opacity=0.92)
    c.paint(c.mask_line(tf([(71.0, 42.0), (68.2, 50.2)]), tf.w(0.8)) * mag, (1.0, 1.0, 0.95), 0.3)
    c.paint(c.mask_line(tf([(74.0, 42.0), (71.2, 50.2)]), tf.w(0.7)) * mag, INK, 0.35)
    gfill(c, tf, [(62.6, 50.4), (79.6, 50.4), (79.0, 53.0), (61.9, 53.0)], L(62, 50.4, 62, 53.0, [(0, "#b9c6c6"), (0.4, "#5d6e72"), (0.8, "#2b383d"), (1, "#11181c")]), ink=1.15, hi=0.3, lo=0.35)
    c.paint(c.mask_line(tf([(66.0, 51.3), (76.0, 51.3)]), tf.w(0.65)), ice(), 0.85)

    # 握把
    grip_pts = [(51.5, 31.0), (65.4, 31.0), (60.4, 50.6), (45.2, 48.0)]
    grip = gfill(c, tf, grip_pts,
                 L(45, 31, 62, 48, [(0, "#72858a"), (0.3, "#3f5056"), (0.68, "#222e33"), (1, "#0f161a")]),
                 ink=1.3, hi=0.35, lo=0.4)
    gfill(c, tf, [(54.2, 33.4), (59.6, 33.6), (56.4, 47.4), (50.8, 45.8)], ice(), ink=0.75, hi=0.4, lo=0.3)
    for i in range(4):
        y = 35.6 + i * 2.7
        c.paint(c.mask_line(tf([(51.2 + i * 0.35, y), (60.0 - i * 0.95, y + 0.9)]), tf.w(0.65)) * grip, INK, 0.5)
    # 扳机护圈 + 扳机
    gtube(c, tf, [(65.6, 31.0), (65.6, 37.6), (69.4, 41.6), (79.0, 41.8), (83.4, 38.8), (83.6, 31.0)], 2.2,
          L(66, 31, 66, 42, [(0, "#b3c1c1"), (0.42, "#66787c"), (0.82, "#2d3b40"), (1, "#131c20")]), ink=1.2, hi=0.38, lo=0.42)
    gtube(c, tf, [(74.2, 31.6), (73.1, 35.6), (71.6, 38.8)], 2.4,
          L(71, 31.6, 71, 38.8, [(0, "#fff0bc"), (0.4, "#ffc95e"), (0.8, "#cf8a2c"), (1, "#7a4412")]), ink=0.95, hi=0.42, lo=0.35)

    # 机匣主体
    recv_pts = rr_pts(46.0, 13.2, 104.0, 31.2, 2.8)
    recv = gfill(c, tf, recv_pts,
                 L(46, 13.2, 46, 31.2, [(0, "#e6f5f8"), (0.16, "#b3d9e2"), (0.42, "#6f97a2"), (0.7, "#3b5660"), (0.9, "#1d2e35"), (1, "#111c21")]),
                 ink=1.35, hi=0.42, lo=0.42)
    # 机匣上部拉丝高光
    c.paint(c.mask_line(tf([(52.0, 15.2), (98.0, 15.2)]), tf.w(0.8)) * recv, (1.0, 1.0, 0.97), 0.45)
    # 机匣分割线
    c.paint(c.mask_line(tf([(52.0, 27.4), (100.0, 27.4)]), tf.w(0.85)) * recv, INK, 0.5)
    c.paint(c.mask_line(tf([(52.0, 28.3), (100.0, 28.3)]), tf.w(0.55)) * recv, (1.0, 1.0, 0.95), 0.28)
    # 冰蓝侧板（暗底 + 发光条）
    panel_pts = [(68.0, 17.4), (97.0, 17.4), (93.2, 25.6), (64.6, 25.6)]
    gfill(c, tf, panel_pts, L(64, 17.4, 64, 25.6, [(0, "#122630"), (0.6, "#0c1b23"), (1, "#08131a")]), ink=0.95, hi=0.0, lo=0.0)
    for i, bx in enumerate((70.5, 74.6, 78.7, 82.8)):
        g = c.mask_poly(tf([(bx, 19.2), (bx + 2.0, 19.2), (bx + 1.0, 23.8), (bx - 1.0, 23.8)]))
        c.paint(g, L(70, 19.2, 70, 23.8, [(0, "#f2fdff"), (0.35, "#a8ecff"), (0.75, "#46baf2"), (1, "#166a9e")]))
    c.paint(c.mask_line(tf([(87.6, 21.6), (93.2, 21.6)]), tf.w(1.2)), L(87, 21.0, 87, 22.4, [(0, "#f2fdff"), (0.5, "#7fdcff"), (1, "#1f7fb8")]))
    gdot(c, tf, 90.4, 19.9, 0.85, (0.75, 0.95, 1.0), 0.95)
    # 拉机柄
    gfill(c, tf, rr_pts(50.6, 15.2, 59.0, 20.6, 1.8), L(50, 15.2, 50, 20.6, [(0, "#dbe8e8"), (0.35, "#7f9599"), (0.72, "#3a4d53"), (1, "#182329")]), ink=1.1, hi=0.35, lo=0.35)
    c.paint(c.mask_poly(tf([(52.4, 17.2), (57.0, 17.2), (56.4, 18.6), (51.9, 18.6)])), ice(), 0.95)
    # 抛壳窗
    gfill(c, tf, rr_pts(85.0, 14.0, 98.2, 17.8, 1.2), cst("#070c0f"), ink=0.9, hi=0.0, lo=0.35)
    c.paint(c.mask_line(tf([(87.0, 15.8), (96.2, 15.8)]), tf.w(0.7)), (1.0, 0.83, 0.42), 0.8)

    # 顶部导轨 / 照门
    gfill(c, tf, rr_pts(55.0, 9.6, 93.0, 13.8, 1.3), L(55, 9.6, 55, 13.8, [(0, "#b4c2c2"), (0.35, "#63757a"), (0.75, "#2c3a40"), (1, "#111a1f")]), ink=1.15, hi=0.35, lo=0.35)
    for nx in (60.0, 64.0, 68.0, 72.0, 76.0):
        c.paint(c.mask_line(tf([(nx, 10.4), (nx, 12.6)]), tf.w(0.8)) * c.mask_poly(tf(rr_pts(55.0, 9.6, 93.0, 13.8, 1.3))), INK, 0.55)
    gfill(c, tf, [(56.6, 7.6), (64.4, 7.6), (64.4, 10.4), (56.6, 10.4)], L(56.6, 7.6, 56.6, 10.4, [(0, "#c4d1d1"), (0.4, "#6e8084"), (1, "#1e2a2f")]), ink=1.0, hi=0.3, lo=0.3)
    c.paint(c.mask_poly(tf([(59.6, 8.3), (61.6, 8.3), (61.6, 9.4), (59.6, 9.4)])), INK, 1.0)
    gfill(c, tf, [(101.2, 7.2), (106.6, 7.2), (107.4, 14.0), (101.2, 14.0)], L(101.2, 7.2, 101.2, 14.0, [(0, "#d0dcdc"), (0.4, "#788b8f"), (0.8, "#2e3c42"), (1, "#141d22")]), ink=1.05, hi=0.35, lo=0.32)
    gdot(c, tf, 104.0, 9.0, 1.15, ice())
    # 前握把/护木下缘（小凸块）
    gfill(c, tf, rr_pts(91.6, 29.4, 101.0, 33.0, 1.2), L(91, 29.4, 91, 33, [(0, "#8ea1a5"), (0.5, "#43555b"), (1, "#1a252a")]), ink=1.0, hi=0.3, lo=0.3)

    # 枪管护罩 + 枪口
    gfill(c, tf, rr_pts(102.0, 18.2, 114.0, 27.4, 2.0), L(102, 18.2, 102, 27.4, [(0, "#c6d4d5"), (0.3, "#778b90"), (0.68, "#3b4d53"), (1, "#161f24")]), ink=1.25, hi=0.38, lo=0.38)
    for sx in (105.0, 108.4, 111.8):
        c.paint(c.mask_poly(tf(rr_pts(sx - 0.9, 20.6, sx + 0.9, 25.2, 0.9))), INK, 0.88)
    gfill(c, tf, rr_pts(113.0, 16.4, 121.8, 29.0, 2.4), L(113, 16.4, 113, 29.0, [(0, "#e2eded"), (0.25, "#99abad"), (0.58, "#566a6f"), (0.85, "#28373d"), (1, "#121b20")]), ink=1.3, hi=0.4, lo=0.4)
    gfill(c, tf, rr_pts(117.6, 17.6, 120.0, 27.8, 0.9), ice(), ink=0.6, hi=0.4, lo=0.3)
    c.paint(c.mask_poly(tf(rr_pts(120.0, 20.6, 122.2, 24.8, 1.0))), cst("#04080a"))
    c.paint(c.mask_ellipse(*tf([(121.2, 22.6)])[0], 0.8 * tf.scale, 1.5 * tf.scale), (0.35, 0.75, 0.95), 0.6)


def draw_shotgun(c: Canvas, tf: Tf):
    """防暴霰弹枪：长枪管 + 管式弹仓 + 橙色泵动护木 + 木托 + 弹壳。"""
    L = lambda x0, y0, x1, y1, stops: mat(tf, x0, y0, x1, y1, stops)

    # 木托
    stock_pts = [(37.0, 14.4), (14.0, 16.0), (9.5, 17.4), (8.0, 21.0), (8.0, 38.6), (11.0, 42.0), (17.0, 42.6), (26.0, 39.2), (35.0, 34.6), (39.5, 30.5)]
    stock = gfill(c, tf, stock_pts,
                  L(8, 14.4, 8, 43, [(0, "#e6b47c"), (0.16, "#c48952"), (0.42, "#9a6338"), (0.72, "#6d4224"), (0.92, "#452819"), (1, "#2d1c14")]),
                  ink=1.35, hi=0.4, lo=0.42)
    for (p0, p1, p2) in (((13, 22.5), (24, 24.5), (36, 22.0)), ((12, 29.0), (23, 30.5), (35, 28.0)), ((12, 36.0), (20, 36.8), (30, 34.0))):
        gm = c.mask_line(tf([p0, p1, p2]), tf.w(0.8))
        c.paint(gm * stock, (0.22, 0.11, 0.06), 0.36)
        gm2 = c.mask_line(tf([(p0[0], p0[1] + 1.2), (p1[0], p1[1] + 1.2), (p2[0], p2[1] + 1.2)]), tf.w(0.5))
        c.paint(gm2 * stock, (1.0, 0.83, 0.58), 0.2)
    # 托底橡胶垫（橙色）
    gfill(c, tf, [(6.4, 17.4), (10.4, 16.2), (10.0, 42.6), (6.2, 41.0), (5.2, 37.0), (5.2, 21.0)],
          L(5.2, 16.2, 5.2, 42.6, [(0, "#ffcc8f"), (0.3, "#f79a4a"), (0.68, "#c9641f"), (0.9, "#7e3510"), (1, "#4a1e0a")]),
          ink=1.2, hi=0.35, lo=0.38)
    for ry in (21.5, 26.5, 31.5, 36.5):
        c.paint(c.mask_line(tf([(6.0, ry), (9.6, ry + 0.2)]), tf.w(0.9)) * c.mask_poly(tf([(6.4, 17.4), (10.4, 16.2), (10.0, 42.6), (6.2, 41.0), (5.2, 37.0), (5.2, 21.0)])), INK, 0.45)

    # 管式弹仓
    tube = gfill(c, tf, rr_pts(63.0, 22.0, 116.6, 28.2, 2.6),
                 L(63, 22.0, 63, 28.2, [(0, "#dbe5e1"), (0.22, "#9cacab"), (0.55, "#5a6c70"), (0.84, "#2b393f"), (1, "#131d22")]),
                 ink=1.25, hi=0.4, lo=0.4)
    c.paint(c.mask_line(tf([(67.0, 23.7), (104.0, 23.7)]), tf.w(0.8)) * tube, (1.0, 1.0, 0.95), 0.42)
    gfill(c, tf, rr_pts(114.4, 21.0, 119.8, 29.2, 2.2), L(114, 21, 114, 29.2, [(0, "#f2c07f"), (0.35, "#e08a3a"), (0.72, "#a04c18"), (1, "#4a200c")]), ink=1.2, hi=0.38, lo=0.36)
    gfill(c, tf, rr_pts(104.6, 13.6, 108.2, 29.4, 1.2), L(104, 13.6, 104, 29.4, [(0, "#b9c6c6"), (0.35, "#697b80"), (0.75, "#2d3b41"), (1, "#121b20")]), ink=1.15, hi=0.32, lo=0.32)

    # 枪管
    barrel = gfill(c, tf, rr_pts(65.0, 14.4, 120.2, 20.6, 2.2),
                   L(65, 14.4, 65, 20.6, [(0, "#f6f8f2"), (0.2, "#ccd8d4"), (0.5, "#8d9e9d"), (0.8, "#4c5e62"), (1, "#222f34")]),
                   ink=1.3, hi=0.45, lo=0.42)
    c.paint(c.mask_line(tf([(69.0, 16.0), (114.0, 16.0)]), tf.w(0.85)) * barrel, (1.0, 1.0, 0.96), 0.5)
    # 枪管散热小孔
    for hx0 in (85.0, 89.5, 94.0):
        c.paint(c.mask_poly(tf(rr_pts(hx0, 17.2, hx0 + 2.4, 18.6, 0.7))), INK, 0.8)
    # 枪口制退器
    gfill(c, tf, rr_pts(119.0, 13.0, 123.8, 22.0, 2.0), L(119, 13, 119, 22, [(0, "#eef2ec"), (0.3, "#96a6a7"), (0.65, "#4c5e62"), (1, "#1a252a")]), ink=1.3, hi=0.4, lo=0.38)
    c.paint(c.mask_poly(tf(rr_pts(119.2, 15.6, 122.8, 16.8, 0.5))), INK, 0.9)
    c.paint(c.mask_poly(tf(rr_pts(119.2, 18.2, 122.8, 19.4, 0.5))), INK, 0.9)
    c.paint(c.mask_ellipse(*tf([(122.2, 17.5)])[0], 0.9 * tf.scale, 1.7 * tf.scale), cst("#04080a"))
    # 准星（金色珠）
    c.stroke(c.mask_ellipse(*tf([(116.6, 11.6)])[0], 1.9 * tf.scale, 1.9 * tf.scale), tf.w(1.0), INK)
    gdot(c, tf, 116.6, 11.6, 1.55, L(115.2, 10.2, 118, 13, [(0, "#fff3c0"), (0.45, "#ffcb5e"), (1, "#b06a20")]))

    # 泵动护木（橙色，带防滑槽）
    fore_pts = rr_pts(78.0, 22.2, 103.0, 35.8, 3.2)
    fore = gfill(c, tf, fore_pts,
                 L(78, 22.2, 78, 35.8, [(0, "#ffe1ae"), (0.16, "#ffc47a"), (0.42, "#f79a48"), (0.68, "#cf6a24"), (0.88, "#8a3c12"), (1, "#58240c")]),
                 ink=1.35, hi=0.45, lo=0.42)
    c.paint(c.mask_line(tf([(81.5, 24.6), (99.5, 24.6)]), tf.w(0.9)) * fore, (1.0, 0.98, 0.88), 0.45)
    for gx in (83.6, 87.8, 92.0, 96.2, 100.0):
        g = c.mask_poly(tf(rr_pts(gx - 1.1, 26.8, gx + 1.1, 33.4, 1.0)))
        c.paint(g * fore, (0.25, 0.09, 0.03), 0.62)
        c.paint((c.mask_line(tf([(gx + 1.7, 27.2), (gx + 1.7, 33.0)]), tf.w(0.6))) * fore, (1.0, 0.9, 0.7), 0.3)
    # 动作连杆
    gtube(c, tf, [(67.0, 29.6), (79.0, 29.8)], 1.9, L(67, 28.6, 67, 30.8, [(0, "#b9c6c6"), (0.5, "#64767a"), (1, "#1c272c")]), ink=1.05, hi=0.3, lo=0.35)

    # 机匣
    recv_pts = rr_pts(35.0, 12.0, 68.0, 31.2, 2.8)
    recv = gfill(c, tf, recv_pts,
                 L(35, 12.0, 35, 31.2, [(0, "#f0f4ee"), (0.18, "#c8d4d1"), (0.44, "#899a9a"), (0.72, "#4a5c60"), (0.9, "#243136"), (1, "#131c21")]),
                 ink=1.35, hi=0.44, lo=0.42)
    c.paint(c.mask_line(tf([(39.0, 14.6), (64.0, 14.6)]), tf.w(0.8)) * recv, (1.0, 1.0, 0.96), 0.48)
    # 机匣侧面橙色识别条
    gfill(c, tf, [(38.2, 26.0), (45.0, 26.0), (44.0, 29.0), (37.2, 29.0)], L(37, 26, 37, 29, [(0, "#ffd08f"), (0.45, "#f79a48"), (1, "#a04a18")]), ink=0.7, hi=0.35, lo=0.3)
    # 抛壳窗 + 弹壳
    port = c.mask_poly(tf(rr_pts(48.0, 16.0, 63.0, 25.2, 1.6)))
    c.paint(port, L(48, 16, 48, 25.2, [(0, "#05090b"), (0.5, "#0d161a"), (1, "#1e2b30")]))
    c.rim(port, tf.w(0.8), hi=0.0, lo=0.42, lo_col=(1.0, 0.9, 0.68))
    shell_hull = c.mask_poly(tf(rr_pts(51.4, 17.6, 61.4, 23.6, 1.4)))
    c.stroke(shell_hull, tf.w(0.5), INK)
    c.paint(shell_hull, L(51.4, 17.6, 51.4, 23.6, [(0, "#ffd9a8"), (0.3, "#ff9a4e"), (0.65, "#dc5a24"), (0.88, "#8e2f12"), (1, "#4e180a")]))
    shell_base = c.mask_poly(tf(rr_pts(48.0, 17.4, 52.4, 23.8, 1.2)))
    c.stroke(shell_base, tf.w(0.5), INK)
    c.paint(shell_base, L(48, 17.4, 48, 23.8, [(0, "#fff0b8"), (0.35, "#f3c260"), (0.7, "#b57a2c"), (1, "#6a4216")]))
    c.paint(c.mask_line(tf([(53.0, 18.8), (60.2, 18.8)]), tf.w(0.6)) * shell_hull, (1.0, 0.98, 0.86), 0.6)

    # 枪托颈部缠带（防滑）
    wrap_pts = [(37.4, 29.6), (47.2, 29.6), (48.6, 35.2), (43.2, 39.8), (37.2, 36.8)]
    wrap = gfill(c, tf, wrap_pts, L(37, 29.6, 37, 39.8, [(0, "#786456"), (0.35, "#4a382d"), (0.72, "#2a1f1a"), (1, "#140f0d")]), ink=1.15, hi=0.32, lo=0.38)
    for i in range(4):
        c.paint(c.mask_line(tf([(39.0 + i * 2.4, 30.8), (38.2 + i * 2.2, 37.8)]), tf.w(0.75)) * wrap, INK, 0.55)
        c.paint(c.mask_line(tf([(40.2 + i * 2.4, 30.8), (39.4 + i * 2.2, 37.8)]), tf.w(0.5)) * wrap, (1.0, 0.82, 0.62), 0.25)

    # 扳机护圈 + 扳机
    gtube(c, tf, [(46.5, 31.0), (46.5, 38.4), (49.2, 42.6), (56.6, 44.6), (65.0, 44.0), (70.6, 40.6), (71.2, 31.0)], 2.3,
          L(47, 31, 47, 45, [(0, "#bccaca"), (0.42, "#6b7d81"), (0.82, "#2e3c42"), (1, "#131c21")]), ink=1.25, hi=0.38, lo=0.42)
    gtube(c, tf, [(55.6, 31.8), (54.6, 36.8), (52.2, 40.8)], 2.5,
          L(52, 32, 52, 41, [(0, "#fff0bc"), (0.4, "#ffc95e"), (0.8, "#cf8a2c"), (1, "#7a4412")]), ink=0.95, hi=0.42, lo=0.35)
    # 背带环
    gtube(c, tf, [(17.5, 42.0), (17.0, 45.2), (19.8, 46.8), (22.6, 45.0), (22.2, 42.4)], 1.1, (0.72, 0.8, 0.8), ink=0.8, hi=0.2, lo=0.2)


def draw_mg(c: Canvas, tf: Tf):
    """重机枪：骨架托、长枪管/散热罩、弹链 + 弹箱、脚架、琥珀金。"""
    L = lambda x0, y0, x1, y1, stops: mat(tf, x0, y0, x1, y1, stops)
    gold = lambda y0, y1: L(0, y0, 0, y1, [(0, "#fff5cc"), (0.24, "#ffd881"), (0.52, "#eda94a"), (0.78, "#a86826"), (1, "#5e3612")])

    # 骨架托（上/下梁 + 托底）
    gfill(c, tf, [(5.2, 15.0), (12.0, 13.2), (13.0, 20.5), (6.0, 21.5), (4.8, 19.0)], L(5, 13.2, 5, 21.5, [(0, "#c6d0c6"), (0.35, "#76857e"), (0.72, "#36443f"), (1, "#141d1b")]), ink=1.2, hi=0.35, lo=0.35)
    gfill(c, tf, [(4.8, 35.2), (6.2, 32.2), (13.0, 33.2), (12.2, 41.2), (5.4, 42.2)], L(4.8, 32.2, 4.8, 42.2, [(0, "#c6d0c6"), (0.35, "#76857e"), (0.72, "#36443f"), (1, "#141d1b")]), ink=1.2, hi=0.35, lo=0.35)
    gfill(c, tf, rr_pts(5.4, 18.5, 11.0, 37.5, 2.0), L(5.4, 18.5, 5.4, 37.5, [(0, "#3f4d48"), (0.5, "#1d2724"), (1, "#0b1110")]), ink=1.2, hi=0.2, lo=0.3)
    c.paint(c.mask_poly(tf(rr_pts(7.2, 24.0, 9.3, 33.0, 0.9))), gold(24, 33), 0.95)
    gtube(c, tf, [(11.5, 18.6), (26.0, 19.4), (36.0, 20.0)], 4.6, L(11, 18, 11, 23, [(0, "#d9e0d6"), (0.3, "#84948b"), (0.68, "#42514a"), (1, "#18211e")]), ink=1.25, hi=0.35, lo=0.38)
    gtube(c, tf, [(11.5, 36.6), (26.0, 35.2), (36.0, 33.0)], 4.4, L(11, 33, 11, 40, [(0, "#d9e0d6"), (0.3, "#84948b"), (0.68, "#42514a"), (1, "#18211e")]), ink=1.25, hi=0.35, lo=0.38)
    gdot(c, tf, 35.2, 21.8, 3.4, INK)
    gdot(c, tf, 35.2, 21.8, 2.5, L(33, 19.5, 37.5, 24, [(0, "#ffeab2"), (0.45, "#e8a54a"), (1, "#7a4618")]))
    gdot(c, tf, 34.6, 21.2, 0.8, (1.0, 0.99, 0.9), 0.85)

    # 弹箱（左后下方）
    box_pts = rr_pts(21.0, 35.6, 49.6, 53.6, 3.4)
    box = gfill(c, tf, box_pts,
                L(21, 35.6, 21, 53.6, [(0, "#c3c9a8"), (0.18, "#949c78"), (0.46, "#667050"), (0.74, "#3d4633"), (0.92, "#252c20"), (1, "#151a13")]),
                ink=1.4, hi=0.42, lo=0.42)
    c.paint(c.mask_line(tf([(25.0, 38.6), (45.5, 38.6)]), tf.w(0.8)) * box, (1.0, 0.98, 0.86), 0.42)
    gfill(c, tf, rr_pts(24.0, 42.0, 47.0, 46.6, 1.2), L(24, 42.0, 24, 46.6, [(0, "#ffe9b4"), (0.3, "#ffc65c"), (0.68, "#e09232"), (1, "#8c4d16")]), ink=0.85, hi=0.4, lo=0.35)
    for tx in range(27, 46, 4):
        c.paint(c.mask_line(tf([(tx, 42.6), (tx + 1.8, 46.0)]), tf.w(0.95)) * box, INK, 0.72)
    # 箱盖卡扣 & 提手
    gfill(c, tf, rr_pts(32.4, 34.4, 39.0, 37.6, 1.1), L(32, 34.4, 32, 37.6, [(0, "#f5d38c"), (0.45, "#c98a35"), (1, "#6a3e14")]), ink=0.95, hi=0.35, lo=0.3)
    gtube(c, tf, [(25.0, 48.6), (29.0, 50.6), (41.0, 50.6), (45.0, 48.6)], 1.2, (0.72, 0.79, 0.78), ink=0.8, hi=0.2, lo=0.25)
    gdot(c, tf, 24.6, 48.0, 1.0, (0.95, 0.88, 0.68), 0.8)
    gdot(c, tf, 46.0, 48.0, 1.0, (0.95, 0.88, 0.68), 0.8)

    # 握把
    grip_pts = [(34.0, 33.0), (47.4, 33.0), (44.2, 49.8), (33.2, 47.8)]
    grip = gfill(c, tf, grip_pts, L(33, 33, 45, 48, [(0, "#7a8a82"), (0.3, "#43534c"), (0.68, "#25302c"), (1, "#111815")]), ink=1.3, hi=0.35, lo=0.4)
    gfill(c, tf, [(36.8, 35.6), (42.2, 35.6), (39.8, 46.6), (35.4, 45.4)], gold(35, 46), ink=0.75, hi=0.4, lo=0.3)
    for i in range(4):
        y = 37.6 + i * 2.3
        c.paint(c.mask_line(tf([(34.0 + i * 0.3, y), (42.0 - i * 0.8, y + 0.8)]), tf.w(0.6)) * grip, INK, 0.48)
    # 扳机护圈
    gtube(c, tf, [(47.2, 33.0), (47.2, 39.4), (50.2, 43.4), (57.4, 44.0), (61.6, 41.6), (63.0, 36.0), (63.4, 33.0)], 2.2,
          L(47, 33, 47, 44, [(0, "#c3cfc7"), (0.42, "#72837c"), (0.82, "#33413c"), (1, "#131b19")]), ink=1.2, hi=0.38, lo=0.42)
    gtube(c, tf, [(55.4, 33.6), (54.0, 38.2), (51.8, 41.2)], 2.4, gold(33.6, 41.2), ink=0.95, hi=0.42, lo=0.35)

    # 机匣
    recv_pts = rr_pts(31.8, 14.6, 78.2, 33.2, 3.0)
    recv = gfill(c, tf, recv_pts,
                 L(31.8, 14.6, 31.8, 33.2, [(0, "#e6eadf"), (0.18, "#b7c1b6"), (0.44, "#77867f"), (0.72, "#3f4d48"), (0.9, "#202a27"), (1, "#111816")]),
                 ink=1.4, hi=0.42, lo=0.42)
    c.paint(c.mask_line(tf([(36.0, 24.0), (74.0, 24.0)]), tf.w(0.85)) * recv, INK, 0.5)
    c.paint(c.mask_line(tf([(36.0, 24.9), (74.0, 24.9)]), tf.w(0.55)) * recv, (1.0, 0.96, 0.82), 0.3)
    # 金色机匣饰条 + 铆钉
    gfill(c, tf, rr_pts(36.6, 26.8, 62.0, 29.6, 1.0), gold(26.8, 29.6), ink=0.75, hi=0.35, lo=0.3)
    for rx0 in (40.0, 44.5, 49.0, 53.5, 58.0):
        gdot(c, tf, rx0, 28.2, 0.8, INK, 0.9)
    for rx0 in (39.4, 43.9, 48.4, 52.9, 57.4):
        gdot(c, tf, rx0, 27.8, 0.35, (1.0, 0.97, 0.82), 0.85)
    # 供弹口
    gfill(c, tf, rr_pts(64.0, 15.2, 79.2, 24.4, 1.8), L(64, 15.2, 64, 24.4, [(0, "#2b3634"), (0.45, "#131c1c"), (1, "#070b0c")]), ink=1.1, hi=0.0, lo=0.35)

    # 弹链：从弹箱弯入供弹口
    cols_seg = [(40.0, 37.5), (47.5, 34.8), (55.0, 31.6), (62.0, 27.8), (67.8, 23.8)]
    # 背景链带
    gtube(c, tf, cols_seg, 2.4, L(40, 24, 68, 38, [(0, "#67553a"), (0.5, "#3a3022"), (1, "#1a1611")]), ink=1.0, hi=0.2, lo=0.3)
    belt_rounds = []
    # 沿二次贝塞尔采样 8 发
    P0, P1, P2 = (39.0, 38.6), (52.0, 34.0), (67.4, 23.6)
    for i in range(9):
        t = i / 8.0
        x = (1 - t) ** 2 * P0[0] + 2 * (1 - t) * t * P1[0] + t ** 2 * P2[0]
        y = (1 - t) ** 2 * P0[1] + 2 * (1 - t) * t * P1[1] + t ** 2 * P2[1]
        tx = 2 * (1 - t) * (P1[0] - P0[0]) + 2 * t * (P2[0] - P1[0])
        ty = 2 * (1 - t) * (P1[1] - P0[1]) + 2 * t * (P2[1] - P1[1])
        ln = math.hypot(tx, ty)
        nx, ny = -ty / ln, tx / ln
        belt_rounds.append((x, y, nx, ny))
    for (bx, by, nx, ny) in belt_rounds:
        # 弹壳：沿法线方向（指向左上外侧）
        ax_, ay_ = bx - nx * 2.6, by - ny * 2.6
        cx_, cy_ = bx + nx * 3.8, by + ny * 3.8
        cap = capsule_pts(ax_, ay_, cx_, cy_, 1.7, 1.7, seg=5)
        tip = capsule_pts(bx + nx * 2.4, by + ny * 2.4, bx + nx * 5.2, by + ny * 5.2, 1.55, 0.5, seg=5)
        u = union(c.mask_poly(tf(tip)), c.mask_poly(tf(cap)))
        c.stroke(u, tf.w(0.95), INK)
        c.paint(c.mask_poly(tf(tip)), L(bx, by, cx_, cy_, [(0, "#ffd8a0"), (0.35, "#f59a48"), (0.72, "#c2601e"), (1, "#6e2c0e")]))
        c.paint(c.mask_poly(tf(cap)), L(bx - 6, by - 6, bx + 6, by + 6, [(0, "#fff2c0"), (0.3, "#ffd06c"), (0.62, "#d99838"), (0.86, "#8f5a1e"), (1, "#51300e")]))
        c.paint(c.mask_line(tf([(bx - 4.5, by - 4.6), (bx + 1.0, by - 1.6)]), tf.w(0.5)) * c.mask_poly(tf(cap)), (1.0, 1.0, 0.9), 0.5)

    # 顶盖（琥珀金）
    cover_pts = rr_pts(37.0, 9.4, 73.0, 15.8, 2.2)
    cover = gfill(c, tf, cover_pts, gold(9.4, 15.8), ink=1.3, hi=0.45, lo=0.42)
    c.paint(c.mask_line(tf([(41.0, 11.0), (69.0, 11.0)]), tf.w(0.75)) * cover, (1.0, 1.0, 0.9), 0.55)
    for rx0 in (42.0, 50.5, 59.0, 68.0):
        gdot(c, tf, rx0, 13.2, 0.95, INK, 0.85)
        gdot(c, tf, rx0 - 0.35, 12.85, 0.42, (1.0, 0.98, 0.86), 0.85)
    # 提把
    gtube(c, tf, [(43.0, 10.8), (46.0, 7.4), (52.0, 6.7), (58.0, 6.7), (62.0, 7.6), (65.0, 10.8)], 2.4,
          L(43, 5.8, 43, 11, [(0, "#ffeab2"), (0.35, "#f3b656"), (0.7, "#b8732a"), (1, "#5c3410")]), ink=1.3, hi=0.42, lo=0.38)
    gdot(c, tf, 43.4, 10.4, 1.5, INK)
    gdot(c, tf, 43.4, 10.4, 0.9, (0.95, 0.88, 0.62))
    gdot(c, tf, 64.6, 10.4, 1.5, INK)
    gdot(c, tf, 64.6, 10.4, 0.9, (0.95, 0.88, 0.62))

    # 枪管 + 散热罩
    gfill(c, tf, rr_pts(78.0, 20.6, 113.0, 27.0, 2.2), L(78, 20.6, 78, 27.0, [(0, "#eef1e7"), (0.24, "#b7c2b4"), (0.55, "#75847b"), (0.82, "#3c4a44"), (1, "#1a2220")]), ink=1.3, hi=0.42, lo=0.4)
    c.paint(c.mask_line(tf([(104.0, 22.0), (111.6, 22.0)]), tf.w(0.75)), (1.0, 0.99, 0.9), 0.5)
    shroud_pts = rr_pts(72.4, 17.2, 103.0, 30.2, 3.0)
    shroud = gfill(c, tf, shroud_pts,
                   L(72.4, 17.2, 72.4, 30.2, [(0, "#f4e9c0"), (0.18, "#dcc98f"), (0.44, "#ac9556"), (0.7, "#6d5c32"), (0.9, "#3b321a"), (1, "#211c0e")]),
                   ink=1.35, hi=0.45, lo=0.42)
    for hx0 in (76.4, 82.4, 88.4, 94.4, 99.0):
        c.paint(c.mask_poly(tf(rr_pts(hx0, 20.0, hx0 + 3.4, 27.4, 1.6))), L(hx0, 20, hx0, 27.4, [(0, "#0a1012"), (0.6, "#05090b"), (1, "#101a1e")]))
        c.paint(c.mask_line(tf([(hx0 + 0.4, 26.6), (hx0 + 3.0, 26.6)]), tf.w(0.6)), (1.0, 0.84, 0.52), 0.55)
    gfill(c, tf, rr_pts(71.2, 17.2, 75.0, 30.2, 1.8), gold(17.2, 30.2), ink=1.15, hi=0.42, lo=0.38)
    gfill(c, tf, rr_pts(102.0, 17.2, 105.6, 30.2, 1.8), gold(17.2, 30.2), ink=1.15, hi=0.42, lo=0.38)

    # 枪口消焰器
    gfill(c, tf, rr_pts(111.4, 18.4, 122.6, 29.6, 2.8), L(111.4, 18.4, 111.4, 29.6, [(0, "#f0f2e8"), (0.22, "#b3bfb4"), (0.52, "#6e7d76"), (0.82, "#34423e"), (1, "#141c1b")]), ink=1.35, hi=0.42, lo=0.4)
    c.paint(c.mask_poly(tf(rr_pts(112.4, 21.2, 120.4, 22.6, 0.6))), INK, 0.9)
    c.paint(c.mask_poly(tf(rr_pts(112.4, 25.0, 120.4, 26.4, 0.6))), INK, 0.9)
    c.paint(c.mask_poly(tf(rr_pts(115.0, 18.6, 117.2, 29.4, 0.9))), gold(18.6, 29.4), 0.95)
    c.paint(c.mask_poly(tf(rr_pts(120.6, 21.8, 122.6, 25.8, 1.0))), cst("#04080a"))
    gdot(c, tf, 120.4, 20.2, 0.75, (1.0, 0.86, 0.5), 0.9)

    # 前准星
    gfill(c, tf, [(105.8, 10.2), (109.8, 10.2), (110.6, 18.2), (105.0, 18.2)], L(105.8, 10.2, 105.8, 18.2, [(0, "#d3dcd2"), (0.35, "#7a8a84"), (0.72, "#37453f"), (1, "#131b19")]), ink=1.1, hi=0.32, lo=0.32)
    c.paint(c.mask_poly(tf([(106.6, 12.2), (109.4, 12.4), (108.2, 15.2), (106.4, 14.6)])), gold(12.2, 15.2), 0.95)

    # 两脚架
    gfill(c, tf, rr_pts(95.0, 28.4, 102.6, 33.2, 1.8), L(95, 28.4, 95, 33.2, [(0, "#b9c5ba"), (0.4, "#64746d"), (0.8, "#2b3834"), (1, "#121917")]), ink=1.15, hi=0.32, lo=0.34)
    for (ax, ay, bx, by) in ((98.4, 31.4, 86.6, 51.8), (99.4, 31.4, 109.6, 51.8)):
        gtube(c, tf, [(ax, ay), ((ax + bx) / 2 - 1.0, (ay + by) / 2), (bx, by)], 2.1, L(86, 30, 100, 52, [(0, "#d5ded4"), (0.35, "#84948d"), (0.72, "#3d4b45"), (1, "#18211e")]), ink=1.2, hi=0.34, lo=0.36)
    gfill(c, tf, rr_pts(83.0, 50.6, 90.4, 53.6, 1.4), L(83, 50.6, 83, 53.6, [(0, "#b7c2b8"), (0.4, "#5f6f68"), (0.8, "#28342f"), (1, "#101715")]), ink=1.15, hi=0.3, lo=0.32)
    gfill(c, tf, rr_pts(106.2, 50.6, 113.6, 53.6, 1.4), L(106, 50.6, 106, 53.6, [(0, "#b7c2b8"), (0.4, "#5f6f68"), (0.8, "#28342f"), (1, "#101715")]), ink=1.15, hi=0.3, lo=0.32)


def draw_rocket(c: Canvas, tf: Tf):
    """火箭筒：发射筒 + 外露橙红弹头 + 瞄具 + 握把 + 肩托 + 尾焰扩张口。"""
    L = lambda x0, y0, x1, y1, stops: mat(tf, x0, y0, x1, y1, stops)

    # 尾部扩张口
    flare = [(24.0, 19.0), (24.0, 33.4), (11.0, 40.2), (6.2, 39.4), (4.6, 35.0), (4.6, 21.2), (6.2, 16.6), (11.0, 15.8)]
    flare_m = gfill(c, tf, flare,
                    L(4.6, 15.8, 4.6, 40.2, [(0, "#d3d5bf"), (0.2, "#9aa08a"), (0.48, "#656c57"), (0.74, "#3a4032"), (0.92, "#20251c"), (1, "#11140f")]),
                    ink=1.4, hi=0.42, lo=0.42)
    # 尾口内壁（发光余温）
    mouth = c.mask_ellipse(*tf([(7.8, 28.0)])[0], 2.9 * tf.scale, 9.2 * tf.scale)
    c.stroke(mouth, tf.w(1.1), INK)
    c.paint(mouth, L(5, 18, 11, 38, [(0, "#3a2a1c"), (0.45, "#211610"), (0.8, "#5a2c12"), (1, "#d2702a")]))
    c.paint(c.mask_ellipse(*tf([(8.4, 28.0)])[0], 1.25 * tf.scale, 4.6 * tf.scale), L(8, 23, 8, 33, [(0, "#ffb04a"), (0.5, "#e06a24"), (1, "#7a2c10")]), 0.9)
    # 尾口加强筋
    for (py0, py1) in ((19.6, 20.6), (27.6, 28.6), (35.4, 36.4)):
        c.paint(c.mask_line(tf([(11.0, py0), (23.6, py1)]), tf.w(0.8)) * flare_m, INK, 0.4)

    # 肩托
    rest_pts = [(24.0, 33.4), (39.6, 33.4), (43.4, 40.2), (39.6, 46.2), (27.6, 46.4), (20.2, 42.2), (19.4, 37.6)]
    rest = gfill(c, tf, rest_pts,
                 L(19, 33.4, 19, 46.4, [(0, "#c2c6ad"), (0.2, "#8c9377"), (0.5, "#586049"), (0.78, "#30362a"), (1, "#151a13")]),
                 ink=1.35, hi=0.4, lo=0.42)
    # 肩垫（橙色橡胶）
    pad_pts = [(17.6, 38.0), (22.4, 42.2), (28.0, 47.8), (23.4, 48.2), (14.2, 43.0), (13.4, 40.4)]
    gfill(c, tf, pad_pts, L(13.4, 38, 28, 48.2, [(0, "#ffd39a"), (0.3, "#f79a4a"), (0.68, "#c9641f"), (0.9, "#7e3510"), (1, "#4a1e0a")]), ink=1.25, hi=0.36, lo=0.38)
    for i in range(3):
        c.paint(c.mask_line(tf([(16.2 + i * 2.6, 41.0 + i * 1.3), (22.6 + i * 2.4, 46.2 + i * 0.6)]), tf.w(0.8)) * c.mask_poly(tf(pad_pts)), INK, 0.42)

    # 发射筒
    tube_pts = rr_pts(23.6, 19.4, 106.6, 33.2, 3.4)
    tube = gfill(c, tf, tube_pts,
                 L(23.6, 19.4, 23.6, 33.2, [(0, "#dfe1c6"), (0.16, "#b9bd9c"), (0.4, "#838b6a"), (0.66, "#505840"), (0.86, "#2d3324"), (1, "#171b12")]),
                 ink=1.4, hi=0.45, lo=0.42)
    c.paint(c.mask_line(tf([(31.0, 21.6), (102.0, 21.6)]), tf.w(0.85)) * tube, (1.0, 0.99, 0.88), 0.42)
    # 后警示带（琥珀斜纹）
    band = rr_pts(27.6, 19.4, 34.6, 33.2, 1.2)
    c.paint(c.mask_poly(tf(band)), L(27.6, 19.4, 27.6, 33.2, [(0, "#fff0bc"), (0.32, "#ffd06e"), (0.68, "#d99334"), (1, "#7a4614")]))
    for k in range(6):
        x0 = 28.0 + k * 2.0
        c.paint(c.mask_line(tf([(x0, 32.6), (x0 + 4.2, 20.0)]), tf.w(1.1)) * c.mask_poly(tf(band)), INK, 0.62)
    # 前橙红识别环
    gfill(c, tf, rr_pts(93.4, 19.4, 99.4, 33.2, 1.2), L(93.4, 19.4, 93.4, 33.2, [(0, "#ffe0c8"), (0.28, "#ff9a66"), (0.6, "#f04a2c"), (0.86, "#9a2216"), (1, "#4a0d0a")]), ink=1.05, hi=0.42, lo=0.38)
    # 隔热木护套
    wood_pts = rr_pts(51.6, 18.6, 74.0, 34.0, 3.2)
    wood = gfill(c, tf, wood_pts,
                 L(51.6, 18.6, 51.6, 34.0, [(0, "#f0c48e"), (0.16, "#d09b62"), (0.42, "#a36c3c"), (0.7, "#744826"), (0.9, "#4a2c18"), (1, "#2e1c11")]),
                 ink=1.35, hi=0.42, lo=0.42)
    for wx in (57.0, 62.6, 68.2):
        c.paint(c.mask_line(tf([(wx, 19.6), (wx - 0.4, 33.0)]), tf.w(0.85)) * wood, INK, 0.5)
        c.paint(c.mask_line(tf([(wx + 1.0, 19.8), (wx + 0.6, 32.8)]), tf.w(0.55)) * wood, (1.0, 0.88, 0.68), 0.28)
    for rx0 in (54.6, 71.2):
        gdot(c, tf, rx0, 21.4, 0.95, INK, 0.85)
        gdot(c, tf, rx0 - 0.35, 21.0, 0.42, (1.0, 0.95, 0.82), 0.85)

    # 前箍
    gfill(c, tf, rr_pts(102.6, 18.2, 109.4, 34.4, 2.4), L(102.6, 18.2, 102.6, 34.4, [(0, "#eef0e2"), (0.22, "#b2bba6"), (0.54, "#6c7663"), (0.82, "#364032"), (1, "#151b14")]), ink=1.35, hi=0.42, lo=0.4)

    # 外露弹头
    nose_pts = [(109.6, 20.8), (114.0, 21.0), (118.4, 22.6), (122.0, 24.8), (124.0, 26.2), (124.0, 26.8), (122.0, 28.2), (118.4, 30.4), (114.0, 32.0), (109.6, 32.2)]
    nose = gfill(c, tf, nose_pts,
                 L(109.6, 20.8, 109.6, 32.2, [(0, "#fff2e2"), (0.14, "#ffd0b4"), (0.34, "#ff9670"), (0.54, "#ff6444"), (0.74, "#e23a26"), (0.9, "#9a2018"), (1, "#4c0c0a")]),
                 ink=1.4, hi=0.48, lo=0.45)
    c.paint(c.mask_capsule(*tf([(114.0, 23.0)])[0], *tf([(120.4, 25.5)])[0], 0.75 * tf.scale, 0.4 * tf.scale), (1.0, 0.97, 0.88), 0.62)
    gfill(c, tf, rr_pts(109.6, 20.6, 113.0, 32.4, 1.0), L(109.6, 20.6, 109.6, 32.4, [(0, "#fff4c8"), (0.35, "#ffd47a"), (0.72, "#e09a3a"), (1, "#7a4614")]), ink=1.0, hi=0.42, lo=0.35)
    gdot(c, tf, 116.6, 24.0, 0.85, (1.0, 0.98, 0.9), 0.85)

    # 瞄具（镜筒 + 琥珀镜片）
    gfill(c, tf, rr_pts(41.0, 13.0, 60.0, 19.2, 1.8), L(41, 13, 41, 19.2, [(0, "#c9d3cb"), (0.35, "#76857f"), (0.72, "#37443f"), (1, "#131b19")]), ink=1.2, hi=0.35, lo=0.35)
    gtube(c, tf, [(44.6, 15.8), (55.0, 15.8)], 5.4, L(44, 13, 44, 19, [(0, "#e3e9e0"), (0.28, "#98a6a1"), (0.6, "#4f5e5a"), (1, "#1c2624")]), ink=1.25, hi=0.38, lo=0.38)
    # 镜片
    c.stroke(c.mask_ellipse(*tf([(56.6, 15.8)])[0], 3.0 * tf.scale, 3.0 * tf.scale), tf.w(1.1), INK)
    lens_m = c.mask_ellipse(*tf([(56.6, 15.8)])[0], 2.3 * tf.scale, 2.3 * tf.scale)
    c.paint(lens_m, L(54, 13.4, 59, 18.6, [(0, "#fff3c4"), (0.35, "#ffc65c"), (0.7, "#c9781f"), (1, "#5e3410")]))
    gdot(c, tf, 55.9, 15.0, 0.75, (1.0, 0.99, 0.9), 0.9)
    gdot(c, tf, 46.0, 14.2, 0.7, (1.0, 0.9, 0.62), 0.8)
    # 前准星柱
    gfill(c, tf, [(95.8, 9.4), (100.4, 9.4), (101.6, 19.0), (95.0, 19.0)], L(95.8, 9.4, 95.8, 19, [(0, "#d6ded5"), (0.35, "#7c8b86"), (0.72, "#37443f"), (1, "#131b19")]), ink=1.15, hi=0.34, lo=0.32)
    c.paint(c.mask_poly(tf([(96.6, 11.6), (99.8, 11.8), (98.6, 15.0), (96.4, 14.4)])), L(96, 11.6, 96, 15, [(0, "#fff0b8"), (0.5, "#ffc25a"), (1, "#a05a1c")]))

    # 握把（深色 + 木侧板）
    grip_pts = [(50.0, 33.0), (63.2, 33.0), (59.0, 50.0), (47.0, 48.2)]
    grip = gfill(c, tf, grip_pts, L(47, 33, 60, 49, [(0, "#7f8874"), (0.3, "#46503f"), (0.68, "#252c22"), (1, "#10140f")]), ink=1.35, hi=0.34, lo=0.4)
    gfill(c, tf, [(53.0, 35.8), (59.2, 35.8), (56.0, 47.6), (50.4, 46.2)], L(50, 35.8, 56, 47.6, [(0, "#f0c48e"), (0.2, "#d09b62"), (0.5, "#9c6638"), (0.8, "#6a4022"), (1, "#3c2414")]), ink=0.8, hi=0.42, lo=0.34)
    for i in range(4):
        y = 38.2 + i * 2.3
        c.paint(c.mask_line(tf([(51.6 + i * 0.2, y), (59.2 - i * 0.7, y + 0.8)]), tf.w(0.6)) * grip, INK, 0.48)
    # 扳机护圈 + 扳机
    gtube(c, tf, [(63.0, 33.0), (63.0, 39.2), (66.0, 43.6), (73.4, 44.0), (79.2, 41.4), (81.2, 36.8), (81.4, 33.0)], 2.2,
          L(63, 33, 63, 44, [(0, "#c9d1c4"), (0.42, "#72806f"), (0.82, "#333f33"), (1, "#131a12")]), ink=1.2, hi=0.38, lo=0.42)
    gtube(c, tf, [(71.6, 33.8), (70.4, 38.4), (68.2, 41.2)], 2.4, L(68, 33.8, 68, 41.2, [(0, "#fff0bc"), (0.4, "#ffc95e"), (0.8, "#cf8a2c"), (1, "#7a4412")]), ink=0.95, hi=0.42, lo=0.35)

    # 筒身铆钉
    for rx0 in (37.4, 47.0, 88.4, 100.2):
        gdot(c, tf, rx0, 30.0, 1.05, INK, 0.9)
        gdot(c, tf, rx0 - 0.35, 29.6, 0.45, (1.0, 0.95, 0.8), 0.85)



# # ════════════════════════════════════════════════════════════════════════════
# 7. 掉落武器图标（72×72，斜向 + 同色系微光，无底框）
# ════════════════════════════════════════════════════════════════════════════
def sparkle(c, x, y, r, color=(1.0, 0.97, 0.86), glow_col=None, peak=0.95):
    pts = [(x, y - r), (x + r * 0.16, y - r * 0.16), (x + r, y), (x + r * 0.16, y + r * 0.16),
           (x, y + r), (x - r * 0.16, y + r * 0.16), (x - r, y), (x - r * 0.16, y - r * 0.16)]
    m = c.mask_poly(pts)
    if glow_col is not None:
        c.paint(np.clip(c.blur(m, max(0.8, r * 0.42)) * 2.3, 0, 1), glow_col, 0.78)
    c.paint(m, color, peak)
    c.paint(c.mask_ellipse(x, y, r * 0.27, r * 0.27), (1.0, 1.0, 0.97), min(1.0, peak + 0.05))


def make_weapon_pickup(draw_fn, src_bbox, color, angle=-34.0, pad=4.2):
    W = H = 72
    tf = fit_tf(src_bbox, W, H, angle=angle, pad=pad)
    tf.ink_boost = 1.14
    gun = Canvas(W, H, ss=4)
    draw_fn(gun, tf)
    c = Canvas(W, H, ss=4)
    col = tuple(float(v) for v in color)
    hot = tuple(min(1.0, v + 0.22) for v in col)
    # 1) 背后柔和同色光
    rr = np.hypot((c.X - 36.0) / 33.5, (c.Y - 36.4) / 33.5)
    c.paint(smoothstep(1.0, 0.0, np.clip(rr, 0.0, 1.0)) ** 1.7, col, 0.36)
    # 2) 由武器轮廓模糊出的色晕
    aura = c.blur(gun.alpha, 4.4)
    c.paint(np.clip(aura * 2.1, 0, 1), col, 0.66)
    c.paint(np.clip(c.blur(gun.alpha, 1.8) * 1.6, 0, 1), hot, 0.40)
    # 3) 武器本体
    c.composite(gun)
    # 4) 微光星点（枪口附近 + 枪托附近 + 右上角小点）
    pm = tf([(src_bbox[2] - 2.0, (src_bbox[1] + src_bbox[3]) * 0.5)])[0]
    ps = tf([(src_bbox[0] + 6.0, src_bbox[3] - 5.0)])[0]
    mx, my = clamp(pm[0] + 1.0, 8.0, 64.0), clamp(pm[1] - 1.5, 8.0, 64.0)
    sparkle(c, mx, my, 5.2, (1.0, 0.98, 0.9), hot, 0.95)
    ox, oy = clamp(ps[0] + 2.0, 8.0, 64.0), clamp(ps[1] + 2.0, 8.0, 64.0)
    sparkle(c, ox, oy, 3.0, (1.0, 0.99, 0.94), hot, 0.85)
    tx, ty = clamp(36.0 - 21.0, 8.0, 64.0), clamp(36.0 - 24.0, 8.0, 64.0)
    sparkle(c, tx, ty, 2.2, (1.0, 0.98, 0.92), hot, 0.7)
    c.paint(c.mask_ellipse(60.0, 58.0, 1.2, 1.2), hot, 0.85)
    c.paint(c.mask_ellipse(10.0, 33.0, 0.9, 0.9), hot, 0.7)
    c.fade_edges(3.2)
    return c.finish()


def build_pickup_weapons():
    specs = [
        ("pickup_uzi.png", draw_uzi, (6.0, 5.5, 123.0, 53.8), W_COL["uzi"], -33.0),
        ("pickup_shotgun.png", draw_shotgun, (4.0, 8.0, 125.0, 47.4), W_COL["shotgun"], -34.0),
        ("pickup_mg.png", draw_mg, (4.0, 4.6, 123.4, 54.0), W_COL["mg"], -31.0),
        ("pickup_rocket.png", draw_rocket, (3.2, 8.0, 125.2, 50.0), W_COL["rocket"], -35.0),
    ]
    out = {}
    for name, fn, bbox, col, ang in specs:
        out[name] = make_weapon_pickup(fn, bbox, col, angle=ang)
    return out


# ════════════════════════════════════════════════════════════════════════════
# 8. 增益 / 补给徽章（64×64，强轮廓 + 高饱和色彩编码 + 深色描边 + 受光）
# ════════════════════════════════════════════════════════════════════════════
def icon_glow(c, cx, cy, rx, ry, color, peak=0.42, power=1.8):
    d = np.clip(np.hypot((c.X - cx) / rx, (c.Y - cy) / ry), 0.0, 1.0)
    c.paint(smoothstep(1.0, 0.0, d) ** power, tuple(color), peak)


def ellipse_poly(cx, cy, rx, ry, rot=0.0, n=36):
    ca, sa = math.cos(rot), math.sin(rot)
    pts = []
    for i in range(n):
        a = 2 * math.pi * i / n
        x, y = rx * math.cos(a), ry * math.sin(a)
        pts.append((cx + x * ca - y * sa, cy + x * sa + y * ca))
    return pts


def drop_pts(cx, cy, r, ang=-math.pi / 2, n=22):
    """水滴：尖端朝 ang 方向。"""
    ca, sa = math.cos(ang), math.sin(ang)
    pts = [(cx + ca * r * 2.8, cy + sa * r * 2.8)]
    for i in range(n + 1):
        a = ang + math.pi * 0.72 + (2 * math.pi - math.pi * 1.44) * i / n
        pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    return pts


def _icon_ammo():
    c = Canvas(64, 64)
    icon_glow(c, 32.0, 38.0, 33.0, 32.0, cst("#ffb347"), 0.36)

    def bullet(cx, top, bottom, w=3.05, tip_h=8.0):
        tip = [(cx - w, top + tip_h), (cx - w, top + 3.8), (cx - w * 0.84, top + 2.0), (cx - w * 0.5, top + 0.6),
               (cx, top), (cx + w * 0.5, top + 0.6), (cx + w * 0.84, top + 2.0), (cx + w, top + 3.8), (cx + w, top + tip_h)]
        case = rr_pts(cx - w, top + tip_h - 1.1, cx + w, bottom, 1.2)
        u = union(c.mask_poly(tip), c.mask_poly(case))
        c.stroke(u, 1.95, INK)
        c.paint(c.mask_poly(tip), mat(ID_TF, 0, top, 0, top + tip_h + 1.0,
                                       [(0, "#fff0c0"), (0.28, "#ffc868"), (0.58, "#e09036"), (0.84, "#a05a20"), (1, "#5c3210")]))
        c.paint(c.mask_poly(case), mat(ID_TF, cx - w, 0, cx + w, 0,
                                       [(0, "#8a5a24"), (0.16, "#d9a650"), (0.36, "#ffecb8"), (0.58, "#e2b25c"), (0.82, "#9c6c2e"), (1, "#5c3a16")]))
        c.rim(c.mask_poly(case), 0.9, hi=0.32, lo=0.34)
        c.paint(c.mask_line([(cx - w + 1.2, top + tip_h + 0.8), (cx - w + 1.2, bottom - 1.6)], 0.8),
                (1.0, 0.99, 0.88), 0.55)
        c.paint(c.mask_line([(cx - w, top + tip_h), (cx + w, top + tip_h)], 0.9), (0.35, 0.22, 0.08), 0.6)

    # 弹箱后方的三发子弹
    bullet(19.4, 9.2, 31.0)
    bullet(35.6, 9.2, 31.0)
    bullet(27.5, 5.4, 31.0)

    # 提手
    gtube(c, ID_TF, [(24.2, 29.6), (24.2, 24.8), (26.8, 22.2), (37.2, 22.2), (39.8, 24.8), (39.8, 29.6)], 2.7,
          mat(ID_TF, 24, 22, 40, 30, [(0, "#c7d2cc"), (0.3, "#7f908f"), (0.66, "#3f4f53"), (1, "#172126")]),
          ink=1.95, hi=0.4, lo=0.4)

    # 弹药箱
    box_pts = rr_pts(7.5, 27.4, 56.5, 56.6, 4.2, seg=7)
    box = gfill(c, ID_TF, box_pts,
                mat(ID_TF, 0, 27.4, 0, 56.6, [(0, "#c0c7a6"), (0.14, "#99a182"), (0.38, "#69735f"), (0.64, "#414b43"), (0.86, "#242d2b"), (1, "#101615")]),
                ink=2.3, hi=0.45, lo=0.45, rim_d=1.3)
    # 顶盖
    gfill(c, ID_TF, rr_pts(8.2, 28.0, 55.8, 35.4, 3.2, seg=6),
          mat(ID_TF, 0, 28.0, 0, 35.4, [(0, "#e2e5c2"), (0.22, "#b5bd9c"), (0.55, "#7d8871"), (0.82, "#4b564d"), (1, "#2c3531")]),
          ink=1.55, hi=0.5, lo=0.36, rim_d=1.0)
    c.paint(c.mask_line([(13.0, 30.2), (51.0, 30.2)], 1.0), (1.0, 0.99, 0.9), 0.42)
    for (rx, ry) in ((12.6, 32.2), (51.4, 32.2), (12.2, 52.8), (51.8, 52.8)):
        c.paint(c.mask_ellipse(rx, ry, 1.65, 1.65), INK, 0.92)
        c.paint(c.mask_ellipse(rx - 0.35, ry - 0.4, 0.7, 0.7), (0.95, 0.93, 0.82), 0.85)
    # 琥珀标签牌
    plate = gfill(c, ID_TF, rr_pts(14.4, 38.6, 49.6, 53.2, 2.4, seg=6),
                  mat(ID_TF, 0, 38.6, 0, 53.2, [(0, "#1b2b30"), (0.5, "#101c21"), (1, "#081014")]), ink=1.35, hi=0.0, lo=0.0)
    ring = sub(c.mask_poly(rr_pts(14.4, 38.6, 49.6, 53.2, 2.4, seg=6)), c.mask_poly(rr_pts(16.0, 40.2, 48.0, 51.6, 1.6, seg=6)))
    c.paint(ring, mat(ID_TF, 0, 39, 0, 53, [(0, "#fff0bc"), (0.35, "#ffd06e"), (0.72, "#e39a38"), (1, "#9a5a1c")]))
    # 标签上的金色子弹徽记 + 两条斜杠
    e_tip = [(21.6, 45.2), (22.2, 42.8), (23.6, 41.4), (24.7, 41.1), (25.8, 41.4), (27.2, 42.8), (27.8, 45.2)]
    e_case = rr_pts(21.6, 44.4, 27.8, 51.2, 0.9)
    u = union(c.mask_poly(e_tip), c.mask_poly(e_case))
    c.stroke(u, 1.2, INK)
    c.paint(c.mask_poly(e_tip), mat(ID_TF, 0, 41.0, 0, 45.4, [(0, "#fff6cc"), (0.45, "#ffd06e"), (1, "#c27a26")]))
    c.paint(c.mask_poly(e_case), mat(ID_TF, 21.6, 0, 27.8, 0, [(0, "#b57a2a"), (0.3, "#ffe6a2"), (0.6, "#f2b656"), (0.85, "#b57828"), (1, "#744612")]))
    for k, bx in enumerate((34.4, 39.8)):
        bar = [(bx, 42.2), (bx + 2.8, 42.2), (bx + 4.6, 50.0), (bx + 1.8, 50.0)]
        gfill(c, ID_TF, bar, mat(ID_TF, 0, 42.2, 0, 50.0, [(0, "#fff2c0"), (0.4, "#ffd06e"), (0.78, "#e09732"), (1, "#9a5a1c")]), ink=1.05, hi=0.35, lo=0.3)
    c.paint(c.mask_line([(17.0, 49.2), (20.0, 49.2)], 0.9), (1.0, 0.8, 0.45), 0.65)
    sparkle(c, 53.6, 12.2, 4.6, (1.0, 0.97, 0.88), cst("#ffc45e"), 0.95)
    c.paint(c.mask_ellipse(9.2, 19.0, 1.2, 1.2), cst("#ffe3a8"), 0.8)
    c.fade_edges(2.2)
    return c.finish()


def _icon_medkit():
    c = Canvas(64, 64)
    icon_glow(c, 32.0, 36.0, 33.0, 32.0, cst("#4fe58a"), 0.36)
    # 提手
    hpath = [(22.0, 25.4), (22.0, 18.0), (24.0, 13.8), (27.8, 12.4), (36.2, 12.4), (40.0, 13.8), (42.0, 18.0), (42.0, 25.4)]
    gtube(c, ID_TF, hpath, 2.9, mat(ID_TF, 22, 12.4, 42, 25.4, [(0, "#1c6a44"), (0.35, "#35a266"), (0.62, "#2a8a56"), (1, "#0f3a28")]), ink=2.0, hi=0.42, lo=0.4)
    c.paint(c.mask_line([(24.2, 24.4), (24.2, 19.0), (25.6, 16.0), (28.6, 14.6), (35.4, 14.6), (38.2, 16.0), (39.6, 19.0), (39.6, 24.4)], 0.85),
            (0.76, 1.0, 0.84), 0.6)
    # 包体
    body = gfill(c, ID_TF, rr_pts(6.0, 21.6, 58.0, 56.8, 7.0, seg=8),
                 mat(ID_TF, 0, 21.6, 0, 56.8, [(0, "#c6ffd6"), (0.12, "#8cf3ae"), (0.32, "#54d98a"), (0.52, "#36b671"), (0.72, "#228a54"), (0.88, "#155e3c"), (1, "#0b3728")]),
                 ink=2.4, hi=0.45, lo=0.45, rim_d=1.4)
    # 包盖
    flap = gfill(c, ID_TF, rr_pts(7.0, 22.6, 57.0, 36.0, 6.0, seg=7),
                 mat(ID_TF, 0, 22.6, 0, 36.0, [(0, "#d6ffdf"), (0.18, "#9cf7b8"), (0.44, "#62e094"), (0.72, "#34b271"), (0.9, "#1e8251"), (1, "#12593a")]),
                 ink=1.7, hi=0.47, lo=0.32, rim_d=1.0)
    c.paint(c.mask_line([(10.0, 34.2), (54.0, 34.2)], 1.0), (0.05, 0.26, 0.16), 0.55)
    c.paint(c.mask_line([(10.0, 35.4), (54.0, 35.4)], 0.7), (0.86, 1.0, 0.9), 0.32)
    for sx in range(12, 52, 5):
        c.paint(c.mask_line([(sx, 32.4), (sx + 2.4, 32.4)], 0.85) * flap, (0.05, 0.28, 0.17), 0.55)
    # 包体侧光
    c.paint(c.mask_line([(10.0, 40.6), (10.0, 52.0)], 1.0) * body, (0.86, 1.0, 0.9), 0.32)
    c.paint(c.mask_line([(54.0, 39.0), (54.0, 52.4)], 1.2) * body, (0.02, 0.15, 0.09), 0.38)
    # 搭扣带
    for (x0, x1) in ((9.6, 15.2), (48.8, 54.4)):
        strap = gfill(c, ID_TF, rr_pts(x0, 22.4, x1, 39.0, 1.8, seg=5),
                      mat(ID_TF, x0, 0, x1, 0, [(0, "#0c3a27"), (0.3, "#1f6e48"), (0.6, "#175538"), (0.85, "#0d3a27"), (1, "#072218")]),
                      ink=1.7, hi=0.34, lo=0.36, rim_d=0.9)
        bk = gfill(c, ID_TF, rr_pts(x0 + 0.9, 29.0, x1 - 0.9, 34.6, 1.2, seg=4),
                   mat(ID_TF, 0, 29.0, 0, 34.6, [(0, "#fff2c0"), (0.32, "#ffd06e"), (0.68, "#d89232"), (1, "#7c4a16")]),
                   ink=1.15, hi=0.42, lo=0.34)
        c.paint(c.mask_ellipse((x0 + x1) * 0.5, 31.8, 0.7, 0.7), (0.24, 0.14, 0.04), 0.85)
    # 白色十字（略带金属塑料高光）
    vbar = rr_pts(27.0, 33.8, 37.0, 55.8, 2.0, seg=6)
    hbar = rr_pts(20.6, 40.2, 43.4, 50.2, 2.0, seg=6)
    cross_m = union(c.mask_poly(vbar), c.mask_poly(hbar))
    c.stroke(cross_m, 2.25, INK)
    c.paint(cross_m, mat(ID_TF, 20, 33.8, 44, 55.8, [(0, "#ffffff"), (0.3, "#f8fbf1"), (0.62, "#e3eedd"), (0.86, "#c3d6c2"), (1, "#9fb8a4")]))
    c.rim(cross_m, 1.25, hi=0.62, lo=0.42, hi_col=(1.0, 1.0, 1.0), lo_col=(0.08, 0.17, 0.13))
    c.paint(c.mask_line([(28.6, 36.0), (28.6, 53.8)], 0.85) * cross_m, (1.0, 1.0, 1.0), 0.75)
    c.paint(c.mask_line([(22.4, 42.0), (41.6, 42.0)], 0.85) * cross_m, (1.0, 1.0, 1.0), 0.55)
    # 右下小药丸？——保持简洁，只加两颗小闪光
    sparkle(c, 52.2, 13.0, 4.6, (0.98, 1.0, 0.94), cst("#7dffb0"), 0.95)
    sparkle(c, 11.0, 44.0, 2.2, (0.94, 1.0, 0.95), cst("#7dffb0"), 0.75)
    c.paint(c.mask_ellipse(9.6, 27.6, 1.1, 1.1), (0.9, 1.0, 0.92), 0.75)
    c.fade_edges(2.2)
    return c.finish()


def _icon_damage():
    c = Canvas(64, 64)
    icon_glow(c, 32.0, 32.0, 33.0, 33.0, cst("#ff6a2a"), 0.44)
    # 背后爆裂星芒
    radial = [1.0, 0.86, 0.95, 0.82, 0.98, 0.88, 1.0, 0.84, 0.94, 0.9, 0.99, 0.86, 0.93, 0.88]
    burst = star_pts(31.5, 32.2, 14, 26.0, 15.6, rot=-0.16, radial=radial)
    bm = gfill(c, ID_TF, burst, mat_radial(ID_TF, 31.5, 32.2, 27.0, [(0, "#ffd680"), (0.28, "#ff9238"), (0.52, "#f45224"), (0.76, "#b52c16"), (1, "#68140c")]),
               ink=2.3, hi=0.38, lo=0.42, rim_d=1.15)
    # 内部放射暗纹
    for ang in (0.4, 1.05, 1.72, 2.4, 3.05, 3.75, 4.4, 5.15, 5.85):
        g = c.mask_line([(31.5 + math.cos(ang) * 14.0, 32.2 + math.sin(ang) * 14.0), (31.5 + math.cos(ang) * 24.5, 32.2 + math.sin(ang) * 24.5)], 0.9)
        c.paint(g * bm, (0.30, 0.06, 0.03), 0.45)
    # 爆裂箭（橙红 → 白热刃尖）
    inv = 1.0 / math.sqrt(2.0)
    dx_, dy_ = inv, -inv
    px_, py_ = inv, inv
    T = (55.2, 7.0)
    bh_, bw_, sw_ = 10.2, 11.0, 4.3
    B = (T[0] - bh_ * dx_, T[1] - bh_ * dy_)
    Lp = (B[0] - bw_ * px_, B[1] - bw_ * py_)
    Rp = (B[0] + bw_ * px_, B[1] + bw_ * py_)
    NL = (B[0] - sw_ * px_, B[1] - sw_ * py_)
    NR = (B[0] + sw_ * px_, B[1] + sw_ * py_)
    Q = (12.2, 50.2)
    QL = (Q[0] - sw_ * px_, Q[1] - sw_ * py_)
    QR = (Q[0] + sw_ * px_, Q[1] + sw_ * py_)
    arrow = [T, Lp, NL, QL, QR, NR, Rp]
    am = gfill(c, ID_TF, arrow,
               mat(ID_TF, 12.2, 50.2, 55.2, 7.0, [(0, "#8e1410"), (0.22, "#d4301a"), (0.46, "#ff7226"), (0.68, "#ffa63a"), (0.87, "#ffd874"), (1, "#fff8d0")]),
               ink=2.4, hi=0.42, lo=0.42, rim_d=1.1)
    # 右半暗面
    facet = [NR, QR, (QR[0] - 2.6 * px_, QR[1] - 2.6 * py_), (NR[0] - 2.6 * px_, NR[1] - 2.6 * py_)]
    c.paint(c.mask_poly(facet) * am, (0.30, 0.05, 0.035), 0.42)
    # 刃面高光
    c.paint(c.mask_line([(Lp[0] + 1.5 * px_, Lp[1] + 1.5 * py_), (T[0] + 0.8 * px_, T[1] + 0.8 * py_)], 1.15) * am, (1.0, 0.99, 0.9), 0.72)
    c.paint(c.mask_capsule(20.0, 44.0, 42.0, 22.0, 0.85, 0.55) * am, (1.0, 0.88, 0.45), 0.62)
    # 箭尖白热高光
    c.paint(c.mask_capsule(50.2, 10.2, 54.2, 7.7, 1.0, 0.45) * am, (1.0, 0.99, 0.92), 0.85)
    # 余烬
    for (ex, ey, er, ea) in ((8.6, 18.6, 2.0, 0.9), (57.0, 50.6, 2.2, 0.9), (12.8, 22.2, 1.3, 0.75), (50.0, 57.0, 1.3, 0.7), (58.4, 14.0, 1.1, 0.65)):
        c.paint(np.clip(c.blur(c.mask_ellipse(ex, ey, er * 1.7, er * 1.7), 1.6) * 1.7, 0, 1), cst("#ff7a22"), 0.8)
        c.paint(c.mask_ellipse(ex, ey, er * 0.78, er * 0.78), cst("#ffe9ad"), 0.95)
    sparkle(c, 54.4, 9.8, 4.4, (1.0, 0.97, 0.86), cst("#ffd070"), 0.96)
    sparkle(c, 8.5, 45.0, 2.4, (1.0, 0.94, 0.8), cst("#ffb04a"), 0.8)
    c.fade_edges(2.2)
    return c.finish()


def _icon_rapid():
    c = Canvas(64, 64)
    icon_glow(c, 32.0, 33.0, 33.0, 33.0, cst("#3fc4ff"), 0.42)
    # 能量环（三段弧 + 柔光）
    rr = np.hypot(c.X - 32.0, c.Y - 32.6)
    th = np.arctan2(c.Y - 32.6, c.X - 32.0)
    seg = np.clip(np.cos(th * 3.0 + 0.75), 0.0, 1.0) ** 0.8
    ring = np.exp(-(((rr - 25.2) / 1.55) ** 2)) * smoothstep(0.04, 0.5, seg)
    c.paint(np.clip(c.blur(ring, 2.6) * 2.0, 0, 1), cst("#27a8ff"), 0.6)
    c.paint(ring, mat_radial(ID_TF, 32, 33, 30, [(0, "#e8fdff"), (0.5, "#86e2ff"), (0.82, "#2eaef5"), (1, "#1768c0")]), 0.92)
    # 环上小节点
    for ang in (0.15, 1.25, 2.5, 3.6, 4.75, 5.7):
        nx, ny = 32.0 + 25.2 * math.cos(ang), 32.6 + 25.2 * math.sin(ang)
        if seg[int(np.clip(ny * c.ss, 0, c.H - 1)), int(np.clip(nx * c.ss, 0, c.W - 1))] > 0.35:
            c.paint(np.clip(c.blur(c.mask_ellipse(nx, ny, 2.4, 2.4), 1.4) * 1.7, 0, 1), cst("#7fe0ff"), 0.8)
            c.paint(c.mask_ellipse(nx, ny, 1.25, 1.25), (0.96, 1.0, 1.0), 0.95)
    # 闪电
    bolt = [(42.0, 6.4), (20.0, 35.0), (33.0, 35.0), (26.4, 54.4), (54.0, 29.0), (40.0, 29.0), (54.0, 6.4)]
    bm0 = c.mask_poly(bolt)
    c.paint(np.clip(c.blur(bm0, 2.8) * 1.9, 0, 1), cst("#2ab8ff"), 0.60)
    bm = gfill(c, ID_TF, bolt,
               mat(ID_TF, 42.0, 6.0, 26.0, 56.0, [(0, "#f8feff"), (0.18, "#d8f9ff"), (0.4, "#9be8ff"), (0.62, "#58c8fa"), (0.82, "#2a92e2"), (1, "#145aa6")]),
               ink=2.35, hi=0.48, lo=0.42, rim_d=1.1)
    # 内部暗面（右半）
    dark_side = [(54.0, 6.0), (40.0, 29.0), (54.0, 29.0), (26.0, 56.0), (33.0, 35.0), (42.0, 6.0)]
    c.paint(c.mask_poly(dark_side) * bm, (0.06, 0.32, 0.62), 0.35)
    # 高光棱线
    c.paint(c.mask_capsule(39.2, 10.6, 24.8, 30.4, 0.8, 0.55) * bm, (1.0, 1.0, 1.0), 0.85)
    c.paint(c.mask_capsule(35.6, 37.2, 29.6, 47.4, 0.7, 0.45) * bm, (1.0, 1.0, 1.0), 0.72)
    c.paint(c.mask_capsule(45.4, 10.2, 38.4, 21.0, 0.6, 0.4) * bm, (1.0, 0.99, 0.92), 0.55)
    # 星点
    sparkle(c, 12.6, 16.4, 3.6, (0.96, 1.0, 1.0), cst("#6fdcff"), 0.92)
    sparkle(c, 54.6, 44.0, 3.2, (0.96, 1.0, 1.0), cst("#6fdcff"), 0.9)
    sparkle(c, 10.6, 45.0, 2.4, (0.9, 0.99, 1.0), cst("#6fdcff"), 0.8)
    c.paint(c.mask_ellipse(56.6, 20.5, 1.2, 1.2), (0.92, 0.99, 1.0), 0.85)
    c.fade_edges(2.2)
    return c.finish()


def _icon_speed():
    c = Canvas(64, 64)
    icon_glow(c, 32.0, 34.0, 33.0, 33.0, cst("#39f2c2"), 0.38)
    wing_mat = mat(ID_TF, 22.0, 36.0, 52.0, 8.0, [(0, "#0b6b5e"), (0.3, "#17a58a"), (0.58, "#3cd8b6"), (0.82, "#8cf7da"), (1, "#f0fffa")])
    mid = [(20.8, 35.8), (23.4, 28.4), (29.2, 21.6), (37.0, 16.6), (45.6, 13.2), (53.4, 12.8), (53.8, 15.6), (49.2, 20.4), (42.4, 25.6), (34.6, 30.8), (27.0, 35.2)]
    top = [(20.6, 35.2), (21.2, 27.6), (25.4, 19.2), (32.6, 12.2), (41.6, 7.6), (50.2, 5.8), (53.4, 7.6), (49.2, 13.2), (43.4, 19.4), (36.4, 25.8), (29.4, 31.4), (24.4, 35.6)]
    low = [(21.2, 36.4), (25.6, 31.6), (32.6, 27.8), (40.4, 25.0), (48.6, 23.8), (53.6, 25.2), (52.0, 28.2), (45.6, 31.6), (37.6, 34.6), (29.4, 37.2)]
    for fpts, rib in ((mid, ((23.4, 33.2), (50.0, 14.6))), (top, ((23.8, 33.0), (49.0, 8.8))), (low, ((24.6, 34.8), (49.8, 26.0)))):
        fm = gfill(c, ID_TF, fpts, wing_mat, ink=2.05, hi=0.42, lo=0.4, rim_d=1.05)
        c.paint(c.mask_line([rib[0], rib[1]], 0.85) * fm, (0.92, 1.0, 0.98), 0.55)
        c.paint(c.mask_line([(rib[0][0] + 1.2, rib[0][1] + 0.8), (rib[1][0] + 1.2, rib[1][1] + 0.9)], 0.55) * fm, (0.05, 0.3, 0.26), 0.4)
    # 靴子
    boot = [(15.0, 27.0), (33.2, 25.6), (34.4, 32.4), (39.6, 35.8), (46.6, 37.2), (54.6, 39.6), (58.2, 43.2), (58.2, 47.8), (55.6, 51.4), (12.4, 51.4), (9.8, 48.4), (11.2, 43.4), (14.2, 39.4)]
    bm = gfill(c, ID_TF, boot,
               mat(ID_TF, 14, 26, 56, 52, [(0, "#d2fff2"), (0.14, "#9bf8de"), (0.36, "#55e5c2"), (0.6, "#28bd9c"), (0.82, "#147e69"), (1, "#0a4a42")]),
               ink=2.3, hi=0.44, lo=0.44, rim_d=1.2)
    # 靴筒亮面
    c.paint(c.mask_line([(17.4, 29.6), (24.0, 29.0)], 1.2) * bm, (0.94, 1.0, 0.98), 0.55)
    c.paint(c.mask_line([(16.4, 43.6), (14.8, 48.0)], 1.1) * bm, (0.94, 1.0, 0.98), 0.35)
    # 靴口
    cuff = [(13.4, 24.6), (34.8, 23.0), (35.4, 28.6), (15.0, 30.4)]
    gfill(c, ID_TF, cuff, mat(ID_TF, 13, 23, 35, 30, [(0, "#2a9a80"), (0.35, "#1a7a66"), (0.72, "#0e5a4c"), (1, "#083a34")]), ink=2.0, hi=0.42, lo=0.38, rim_d=1.0)
    c.paint(c.mask_line([(16.0, 26.0), (32.6, 24.8)], 0.8), (0.8, 1.0, 0.94), 0.55)
    gdot(c, ID_TF, 18.6, 27.2, 1.2, cst("#ffd47a"))
    gdot(c, ID_TF, 17.9, 26.6, 0.45, (1.0, 1.0, 0.94), 0.9)
    # 鞋底
    sole = [(9.6, 47.6), (58.2, 46.4), (58.4, 49.2), (55.8, 52.6), (12.6, 52.6), (9.2, 49.8)]
    sm = gfill(c, ID_TF, sole, mat(ID_TF, 0, 46.4, 0, 52.6, [(0, "#3c5a5a"), (0.3, "#213838"), (0.7, "#101e20"), (1, "#070d0f")]), ink=2.15, hi=0.42, lo=0.4, rim_d=1.0)
    c.paint(c.mask_line([(13.4, 48.6), (56.4, 47.6)], 0.8) * sm, (0.72, 1.0, 0.9), 0.42)
    for tx in (17.0, 24.0, 31.0, 38.0, 45.0, 52.0, 56.0):
        c.paint(c.mask_line([(tx, 49.6), (tx - 1.2, 52.0)], 1.05) * sm, (0.01, 0.03, 0.04), 0.7)
    # 鞋头
    toe = [(47.0, 38.6), (54.6, 39.8), (58.2, 43.2), (58.2, 47.8), (50.2, 48.2), (46.2, 43.2)]
    tm = gfill(c, ID_TF, toe, mat(ID_TF, 46, 38.6, 54, 48.2, [(0, "#d8fff4"), (0.25, "#8df7db"), (0.55, "#4bdcbc"), (0.82, "#22ab90"), (1, "#116c5c")]), ink=1.75, hi=0.46, lo=0.36, rim_d=0.95)
    c.paint(c.mask_capsule(50.0, 41.2, 56.0, 44.0, 0.9, 0.6) * tm, (1.0, 1.0, 0.98), 0.8)
    # 鞋带
    for (p0, p1) in (((19.8, 31.2), (28.8, 32.8)), ((19.4, 34.4), (27.8, 36.0)), ((19.8, 37.6), (27.0, 39.2))):
        gm = c.mask_line([p0, p1], 1.45)
        c.stroke(gm, 0.85, INK)
        c.paint(gm, mat(ID_TF, 0, p0[1] - 1, 0, p1[1] + 1, [(0, "#f2fff8"), (0.5, "#b8f7e2"), (1, "#5fd4b8")]))
    # 翼根金色铆扣
    c.paint(c.mask_poly(ellipse_poly(24.2, 36.2, 2.7, 2.7)), INK)
    c.paint(c.mask_poly(ellipse_poly(24.2, 36.2, 1.9, 1.9)), mat(ID_TF, 22, 34, 26, 38, [(0, "#fff2c0"), (0.45, "#ffc95e"), (1, "#a05e1c")]))
    c.paint(c.mask_poly(ellipse_poly(23.6, 35.6, 0.62, 0.62)), (1.0, 1.0, 0.92), 0.9)
    # 速度线（无描边发光短划）
    for (x0, y0, x1, y1, r0, r1, a) in ((5.8, 30.2, 12.0, 29.2, 1.0, 0.5, 0.85), (5.0, 36.0, 11.4, 35.6, 1.1, 0.55, 0.95), (6.0, 42.0, 12.0, 41.4, 0.95, 0.5, 0.82)):
        pts = capsule_pts(x0, y0, x1, y1, r0, r1, seg=6)
        m = c.mask_poly(pts)
        c.paint(np.clip(c.blur(m, 1.4) * 1.8, 0, 1), cst("#4ff0c4"), 0.65)
        c.paint(m, mat(ID_TF, x0, 0, x1, 0, [(0, "#3fe6be"), (0.45, "#9bffe2"), (1, "#f4fffb")]), a)
    sparkle(c, 49.2, 10.6, 4.6, (0.97, 1.0, 0.99), cst("#7dffd8"), 0.94)
    sparkle(c, 57.4, 21.0, 2.2, (0.96, 1.0, 0.98), cst("#7dffd8"), 0.8)
    c.fade_edges(2.2)
    return c.finish()


def _icon_lifesteal():
    c = Canvas(64, 64)
    icon_glow(c, 32.0, 32.0, 33.0, 33.0, cst("#ff2f52"), 0.44)
    # 背景血环（两段弧）
    rr = np.hypot(c.X - 32.0, c.Y - 32.4)
    th = np.arctan2(c.Y - 32.4, c.X - 32.0)
    seg = np.clip(np.cos(th * 2.0 + 0.95), 0.0, 1.0) ** 0.8
    ring = np.exp(-(((rr - 24.6) / 1.7) ** 2)) * smoothstep(0.05, 0.55, seg)
    c.paint(np.clip(c.blur(ring, 2.0) * 1.9, 0, 1), cst("#c2143a"), 0.55)
    c.paint(ring, cst("#d22a4c"), 0.72)
    # 小血滴
    for (cx, cy, r, ang) in ((52.6, 15.4, 2.35, -math.pi / 2), (11.4, 21.8, 1.95, -math.pi / 2), (56.2, 31.0, 1.55, -math.pi / 2 - 0.4), (8.0, 46.4, 1.4, -math.pi / 2)):
        dp = drop_pts(cx, cy, r, ang)
        dm = gfill(c, ID_TF, dp, mat(ID_TF, cx - r, cy - r * 2.8, cx + r, cy + r, [(0, "#ffe0e2"), (0.25, "#ff90a4"), (0.5, "#f83c5c"), (0.76, "#c4143a"), (1, "#6c0a22")]),
                   ink=1.75, hi=0.42, lo=0.4, rim_d=0.9)
        c.paint(c.mask_ellipse(cx - r * 0.35, cy - r * 0.3, r * 0.35, r * 0.5), (1.0, 0.94, 0.94), 0.85)
        if r > 2.0:
            sparkle(c, cx + r * 1.1, cy - r * 2.9, 2.2, (1.0, 0.95, 0.95), cst("#ff5a7a"), 0.8)
    # 心形血滴
    heart = heart_pts(32.0, 25.4, 1.30, 1.62, n=72)
    hm = gfill(c, ID_TF, heart,
               mat(ID_TF, 15.0, 10.0, 49.0, 54.0, [(0, "#fff2f4"), (0.12, "#ffbcc8"), (0.28, "#ff6e86"), (0.46, "#fb3154"), (0.64, "#de163c"), (0.82, "#a00d2e"), (1, "#5c081e")]),
               ink=2.5, hi=0.44, lo=0.46, rim_d=1.25)
    # 立体明暗：右下压暗、左上提亮
    X, Y = c.X, c.Y
    shade = np.clip((X - 16.0) / 38.0 + (Y - 12.0) / 46.0 - 0.62, 0.0, 1.0)
    c.paint(hm * shade, (0.26, 0.02, 0.07), 0.42)
    lit = np.clip(0.62 - ((X - 16.0) / 36.0 + (Y - 14.0) / 42.0), 0.0, 1.0)
    c.paint(hm * lit, (1.0, 0.82, 0.82), 0.18)
    # 光泽高光
    for (cx, cy, rx, ry, rot, a) in ((22.6, 21.8, 4.8, 2.35, -0.65, 0.86), (28.4, 17.0, 1.7, 1.5, 0.0, 0.78), (39.2, 17.6, 2.5, 1.15, 0.62, 0.55)):
        em = c.mask_poly(ellipse_poly(cx, cy, rx, ry, rot, 28)) * hm
        c.paint(np.clip(c.blur(em, 0.5) * 1.5, 0, 1), (1.0, 0.97, 0.97), a)
    c.paint(c.mask_capsule(30.6, 43.0, 31.4, 48.6, 0.8, 0.35) * hm, (1.0, 0.8, 0.82), 0.4)
    # 底部滴落感（心尖下方小滴）
    dp = drop_pts(32.0, 55.6, 1.7, math.pi / 2)
    gfill(c, ID_TF, dp, mat(ID_TF, 0, 52.4, 0, 57.8, [(0, "#ff8096"), (0.4, "#e02044"), (1, "#7a0c26")]), ink=1.7, hi=0.35, lo=0.35)
    sparkle(c, 47.0, 8.2, 4.2, (1.0, 0.95, 0.95), cst("#ff6a8a"), 0.92)
    sparkle(c, 10.0, 36.0, 2.2, (1.0, 0.9, 0.92), cst("#ff5a7a"), 0.75)
    c.fade_edges(2.2)
    return c.finish()


def _icon_shield():
    c = Canvas(64, 64)
    icon_glow(c, 32.0, 32.0, 33.0, 33.0, cst("#3f8cff"), 0.44)
    outer = [(8.6, 11.2), (15.0, 8.8), (24.0, 7.2), (32.0, 6.4), (40.0, 7.2), (49.0, 8.8), (55.4, 11.2),
             (56.0, 22.0), (54.2, 30.6), (50.4, 39.0), (44.4, 47.0), (38.6, 52.6), (32.0, 56.6),
             (25.4, 52.6), (19.6, 47.0), (13.6, 39.0), (9.8, 30.6), (8.0, 22.0)]
    om = gfill(c, ID_TF, outer,
               mat(ID_TF, 8.0, 8.0, 56.0, 56.0, [(0, "#f4fcff"), (0.14, "#c0e7ff"), (0.32, "#78c0fb"), (0.52, "#3b8cec"), (0.72, "#1c5fc8"), (0.88, "#0e3a92"), (1, "#08225c")]),
               ink=2.4, hi=0.48, lo=0.44, rim_d=1.25)
    # 内盾面
    inner = [(32.0 + (x - 32.0) * 0.80, 31.5 + (y - 31.5) * 0.80) for x, y in outer]
    im = gfill(c, ID_TF, inner,
               mat(ID_TF, 12.8, 11.5, 51.2, 52.0, [(0, "#a6dcff"), (0.18, "#6cb8fb"), (0.42, "#3a86ea"), (0.66, "#1f5fd0"), (0.86, "#123b9a"), (1, "#0a2870")]),
               ink=1.75, hi=0.4, lo=0.46, rim_d=1.05)
    # 左上光泽斜带
    X, Y = c.X, c.Y
    sheen = c.mask_poly([(13.0, 16.0), (21.0, 10.4), (42.0, 39.0), (34.6, 44.6)]) * im
    c.paint(sheen, (0.94, 0.99, 1.0), 0.16)
    sheen2 = c.mask_poly([(18.0, 10.4), (21.6, 9.0), (44.6, 41.6), (41.6, 43.4)]) * im
    c.paint(sheen2, (0.94, 0.99, 1.0), 0.14)
    # 内盾径向亮部
    glow_in = np.exp(-(((X - 26.0) ** 2 + (Y - 21.0) ** 2) / (2 * 12.0 ** 2)))
    c.paint(im * np.clip(glow_in, 0, 1), (0.74, 0.94, 1.0), 0.28)
    # 双 V 徽记
    for (pts, inkw) in (
        ([(32.0, 20.4), (44.8, 31.2), (44.8, 36.0), (32.0, 25.2), (19.2, 36.0), (19.2, 31.2)], 1.85),
        ([(32.0, 33.4), (40.2, 40.2), (40.2, 44.4), (32.0, 37.6), (23.8, 44.4), (23.8, 40.2)], 1.75),
    ):
        gfill(c, ID_TF, pts, mat(ID_TF, 0, 20.0, 0, 45.0, [(0, "#ffffff"), (0.4, "#f2fbff"), (0.74, "#c2e7ff"), (1, "#8ec9f8")]), ink=inkw, hi=0.55, lo=0.38, rim_d=0.95)
    # 外圈铆钉与高光
    for rx0 in (15.6, 48.4):
        c.paint(c.mask_poly(ellipse_poly(rx0, 11.8, 1.7, 1.7)), INK)
        c.paint(c.mask_poly(ellipse_poly(rx0, 11.8, 1.1, 1.1)), mat(ID_TF, rx0 - 1, 10.4, rx0 + 1, 13.2, [(0, "#ffffff"), (0.5, "#b6dcfa"), (1, "#4c88c8")]))
        c.paint(c.mask_poly(ellipse_poly(rx0 - 0.35, 11.4, 0.45, 0.45)), (1.0, 1.0, 1.0), 0.9)
    c.paint(c.mask_capsule(11.2, 13.4, 10.4, 21.0, 0.95, 0.7) * om, (1.0, 1.0, 1.0), 0.62)
    c.paint(c.mask_capsule(9.8, 24.6, 11.8, 31.0, 0.7, 0.55) * om, (0.9, 0.98, 1.0), 0.4)
    c.paint(c.mask_capsule(32.0, 51.6, 32.0, 55.0, 0.75, 0.4) * om, (0.9, 0.98, 1.0), 0.45)
    sparkle(c, 52.6, 10.0, 3.8, (0.97, 0.99, 1.0), cst("#7fcaff"), 0.94)
    sparkle(c, 8.6, 40.4, 2.0, (0.94, 0.98, 1.0), cst("#7fcaff"), 0.75)
    c.paint(c.mask_ellipse(57.0, 23.0, 1.2, 1.2), (0.9, 0.97, 1.0), 0.82)
    c.fade_edges(2.2)
    return c.finish()


def build_badge_icons():
    return {
        "pickup_ammo.png": _icon_ammo(),
        "pickup_medkit.png": _icon_medkit(),
        "pickup_damage.png": _icon_damage(),
        "pickup_rapid.png": _icon_rapid(),
        "pickup_speed.png": _icon_speed(),
        "pickup_lifesteal.png": _icon_lifesteal(),
        "pickup_shield.png": _icon_shield(),
    }


def build_hud_icons():
    specs = [
        ("icon_pistol.png", draw_pistol),
        ("icon_uzi.png", draw_uzi),
        ("icon_shotgun.png", draw_shotgun),
        ("icon_mg.png", draw_mg),
        ("icon_rocket.png", draw_rocket),
    ]
    out = {}
    for name, fn in specs:
        c = Canvas(128, 56, ss=4)
        fn(c, ID_TF)
        out[name] = c.finish()
    return out


def build_items():
    out = {}
    out.update(build_pickup_weapons())
    out.update(build_badge_icons())
    out.update(build_hud_icons())
    return out


# ════════════════════════════════════════════════════════════════════════════
# 9. 验收清单与自检
# ════════════════════════════════════════════════════════════════════════════
ITEM_SPECS = {
    "pickup_uzi.png": (72, 72), "pickup_shotgun.png": (72, 72), "pickup_mg.png": (72, 72), "pickup_rocket.png": (72, 72),
    "pickup_ammo.png": (64, 64), "pickup_medkit.png": (64, 64), "pickup_damage.png": (64, 64), "pickup_rapid.png": (64, 64),
    "pickup_speed.png": (64, 64), "pickup_lifesteal.png": (64, 64), "pickup_shield.png": (64, 64),
    "icon_pistol.png": (128, 56), "icon_uzi.png": (128, 56), "icon_shotgun.png": (128, 56),
    "icon_mg.png": (128, 56), "icon_rocket.png": (128, 56),
}
FX_SPECS = {
    "glow_amber.png": (128, 128), "glow_cyan.png": (128, 128), "glow_red.png": (128, 128),
    "glow_green.png": (128, 128), "glow_purple.png": (128, 128), "glow_white.png": (64, 64),
    "muzzle_flash.png": (96, 64), "rocket.png": (64, 24), "fireball.png": (40, 40),
    "blood_1.png": (96, 72), "blood_2.png": (96, 72), "blood_3.png": (96, 72),
    "scorch.png": (180, 180), "ring.png": (128, 128), "particle.png": (12, 12),
    "smoke.png": (64, 64), "spark.png": (16, 16), "shield_ring.png": (96, 96), "player_ring.png": (72, 72),
}


def verify_all(verbose=True):
    """核对清单/尺寸/模式/alpha 边界；返回 (ok, problems, stats)。"""
    problems = []
    stats = []
    for folder, specs in ((OUT_ITEMS, ITEM_SPECS), (OUT_FX, FX_SPECS)):
        # 清单中不应有额外 PNG
        present = {p.name for p in folder.glob("*.png")}
        for extra in sorted(present - set(specs)):
            problems.append(f"unexpected extra file: {folder.name}/{extra}")
        for name, (sw, sh) in specs.items():
            p = folder / name
            if not p.exists():
                problems.append(f"missing: {folder.name}/{name}")
                continue
            im = Image.open(p)
            arr = np.asarray(im.convert("RGBA"))
            a = arr[..., 3]
            if im.size != (sw, sh):
                problems.append(f"size mismatch {folder.name}/{name}: {im.size} != {(sw, sh)}")
            if im.mode != "RGBA":
                problems.append(f"mode mismatch {folder.name}/{name}: {im.mode}")
            border = int(max(a[0].max(), a[-1].max(), a[:, 0].max(), a[:, -1].max()))
            if border != 0:
                problems.append(f"border alpha != 0: {folder.name}/{name} max={border}")
            if int(a.max()) < 120:
                problems.append(f"too faint: {folder.name}/{name} amax={int(a.max())}")
            ys, xs = np.where(a > 8)
            if len(xs) == 0:
                problems.append(f"empty: {folder.name}/{name}")
                bbox = (0, 0, 0, 0)
            else:
                bbox = (int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max()))
                if bbox[0] < 1 or bbox[1] < 1 or bbox[2] > sw - 2 or bbox[3] > sh - 2:
                    problems.append(f"content touches edge: {folder.name}/{name} bbox={bbox}")
            stats.append((folder.name, name, im.size, int(a.max()), round(float(a.mean()), 1), bbox, p.stat().st_size))
    # 辉光专项：中心亮、边缘透明、平滑衰减
    for name in ("glow_amber.png", "glow_cyan.png", "glow_red.png", "glow_green.png", "glow_purple.png", "glow_white.png"):
        p = OUT_FX / name
        if p.exists():
            a = np.asarray(Image.open(p).convert("RGBA"))[..., 3].astype(np.float32)
            n = a.shape[0]
            c = n // 2
            center = float(a[c - 1 : c + 1, c - 1 : c + 1].max())
            if center < 240:
                problems.append(f"glow not bright at center: {name} {center:.0f}")
            ring_vals = []
            for frac in (0.25, 0.5, 0.75, 0.95, 1.0):
                rr = frac * (n / 2 - 0.5)
                if rr < 2:
                    continue
                yy, xx = np.mgrid[0:n, 0:n]
                d = np.hypot(xx - (c - 0.5), yy - (c - 0.5))
                m = np.abs(d - rr) < 1.2
                ring_vals.append(round(float(a[m].mean()), 1))
            if not all(ring_vals[i] >= ring_vals[i + 1] - 1.0 for i in range(len(ring_vals) - 1)):
                problems.append(f"glow not monotonic: {name} {ring_vals}")
    # 冲击环专项：中心透明、亮环存在
    p = OUT_FX / "ring.png"
    if p.exists():
        arr = np.asarray(Image.open(p).convert("RGBA"))
        a = arr[..., 3].astype(np.float32)
        if a[62:66, 62:66].max() > 2:
            problems.append(f"ring center not transparent: {a[62:66, 62:66].max():.0f}")
        if a.max() < 200:
            problems.append("ring too faint")
    ok = len(problems) == 0
    if verbose:
        for row in stats:
            print(f"  {row[0]:<6} {row[1]:<22} {row[2][0]}x{row[2][1]}  amax={row[3]:>3}  meanA={row[4]:>5}  bbox={row[5]}  {row[6]/1024:.1f}KB")
        if problems:
            print("PROBLEMS:")
            for msg in problems:
                print("  -", msg)
        else:
            print(f"CHECK OK: {len(ITEM_SPECS)} items + {len(FX_SPECS)} fx, all RGBA, sizes match, borders transparent, content inside canvas.")
    return ok, problems, stats


# ════════════════════════════════════════════════════════════════════════════
# 10. 预览拼图 shots/art_fx.png（深色沥青底 + 浅色底各一块，含全部资源）
# ════════════════════════════════════════════════════════════════════════════
FONT_REG = ROOT.parent.parent / "scenes" / "fonts" / "AlibabaPuHuiTi-3-55-Regular.ttf"
FONT_BOLD_CANDIDATES = [Path("C:/Windows/Fonts/msyhbd.ttc"), Path("C:/Windows/Fonts/simhei.ttf"), FONT_REG]
_FONT_CACHE = {}


def _font(size, bold=False):
    key = (size, bold)
    if key in _FONT_CACHE:
        return _FONT_CACHE[key]
    cands = (FONT_BOLD_CANDIDATES if bold else [FONT_REG, Path("C:/Windows/Fonts/msyh.ttc")])
    f = None
    for p in cands:
        try:
            f = ImageFont.truetype(str(p), size)
            break
        except Exception:
            continue
    if f is None:
        try:
            f = ImageFont.load_default(size)
        except Exception:
            f = ImageFont.load_default()
    _FONT_CACHE[key] = f
    return f


def _scale_rgba(im, w, h):
    """预乘 alpha 的 LANCZOS 缩放（避免直通 alpha 缩放产生暗边/光晕）。"""
    arr = np.asarray(im.convert("RGBA")).astype(np.float32) / 255.0
    rgb = arr[..., :3]
    a = arr[..., 3:4]
    prem = rgb * a
    pim = Image.fromarray(np.clip(prem * 255 + 0.5, 0, 255).astype(np.uint8), "RGB").resize((w, h), Image.Resampling.LANCZOS)
    aim = Image.fromarray(np.clip(a[..., 0] * 255 + 0.5, 0, 255).astype(np.uint8), "L").resize((w, h), Image.Resampling.LANCZOS)
    pa = np.asarray(pim, dtype=np.float32) / 255.0
    aa = np.clip(np.asarray(aim, dtype=np.float32) / 255.0, 0.0, 1.0)
    out_rgb = np.where(aa[..., None] > 1e-6, pa / np.maximum(aa[..., None], 1e-6), 0.0)
    out = np.dstack([np.clip(out_rgb, 0, 1), aa[..., None]])
    return Image.fromarray(np.clip(out * 255 + 0.5, 0, 255).astype(np.uint8), "RGBA")


def _mock_panel(items, fx, dark=True):
    """把特效/掉落叠到一段沥青（或浅色混凝土）地面上，1:1 像素展示实战观感。"""
    pw, ph = 520, 184
    base = (34, 54, 56) if dark else (206, 202, 190)
    panel = Image.new("RGBA", (pw, ph), base + (255,))
    rng = np.random.default_rng(88)
    arr = np.asarray(panel).astype(np.float32)
    noise = rng.normal(0, 1, (ph, pw, 1)).astype(np.float32) * (2.6 if dark else 2.0)
    arr[..., :3] = np.clip(arr[..., :3] + noise, 0, 255)
    panel = Image.fromarray(arr.astype(np.uint8), "RGBA")
    d = ImageDraw.Draw(panel)
    # 地面标线（警示虚线）/ 地缝
    for x in range(14, pw, 62):
        d.rectangle((x, ph - 20, x + 30, ph - 15), fill=(168, 136, 66, 120) if dark else (150, 120, 60, 95))
    d.line((0, 118, pw, 118), fill=(26, 42, 44, 90) if dark else (160, 154, 140, 90), width=1)

    def put(im, cx, cy, sc=1.0, op=1.0, rot=0.0):
        w, h = max(1, int(round(im.width * sc))), max(1, int(round(im.height * sc)))
        s = im if (w == im.width and h == im.height) else _scale_rgba(im, w, h)
        if rot:
            s = s.rotate(rot, resample=Image.Resampling.BICUBIC, expand=True)
        if op < 1.0:
            s = s.copy()
            s.putalpha(s.getchannel("A").point(lambda v: int(v * op)))
        x, y = int(round(cx - s.width / 2)), int(round(cy - s.height / 2))
        x, y = max(0, min(pw - s.width, x)), max(0, min(ph - s.height, y))
        panel.alpha_composite(s, (x, y))

    # 焦痕 + 血渍
    put(fx["scorch.png"], 122, 96, 0.74, 0.95)
    put(fx["blood_1.png"], 258, 132, 1.45)
    put(fx["blood_2.png"], 452, 50, 0.95)
    put(fx["glow_red.png"], 452, 50, 0.5, 0.35)
    # 玩家环 + 护盾环
    put(fx["glow_cyan.png"], 122, 118, 0.86, 0.4)
    put(fx["player_ring.png"], 122, 122, 1.0)
    put(fx["shield_ring.png"], 122, 114, 1.0, 0.95)
    # 掉落物（各自叠同色辉光）
    put(fx["glow_amber.png"], 218, 138, 0.72, 0.75)
    put(items["pickup_ammo.png"], 218, 138, 0.78)
    put(fx["glow_green.png"], 398, 128, 0.66, 0.65)
    put(items["pickup_medkit.png"], 398, 128, 0.76)
    put(fx["glow_red.png"], 322, 110, 0.56, 0.62)
    put(items["pickup_damage.png"], 322, 110, 0.72)
    put(fx["glow_cyan.png"], 366, 34, 0.42, 0.5)
    put(items["pickup_rapid.png"], 366, 34, 0.58)
    # 火焰 / 火箭 / 枪口焰 / 烟雾 / 火花
    put(fx["glow_amber.png"], 474, 104, 0.5, 0.8)
    put(fx["fireball.png"], 474, 104, 1.1)
    put(fx["rocket.png"], 66, 46, 1.55)
    put(fx["muzzle_flash.png"], 44, 46, 0.82)
    put(fx["smoke.png"], 64, 82, 0.92, 0.82)
    put(fx["spark.png"], 470, 146, 2.2)
    put(fx["spark.png"], 494, 134, 1.7)
    put(fx["spark.png"], 452, 160, 1.3)
    put(fx["particle.png"], 490, 70, 1.8, 0.9)
    put(fx["particle.png"], 82, 150, 1.5, 0.85)
    return panel.convert("RGB")


def _render_block(W, dark, items, fx, block_tag):
    """深/浅底各渲染一整块：标题 + 7 个分区。返回 RGB Image。"""
    M = 22
    bx0, bx1 = M, W - M
    inner_x = bx0 + 40
    right = bx1 - 40
    bg = (34, 54, 56) if dark else (216, 212, 200)
    head_bg = (23, 38, 40) if dark else (202, 196, 182)
    text_col = (242, 234, 216) if dark else (22, 34, 36)
    dim = (156, 178, 172) if dark else (86, 97, 92)
    accent = (241, 180, 90) if dark else (150, 86, 22)
    line_col = (52, 80, 80) if dark else (184, 177, 160)

    f_title = _font(30, True)
    f_sub = _font(13)
    f_sec = _font(19, True)
    f_en = _font(12)
    f_label = _font(13, True)
    f_small = _font(11)
    f_tag = _font(13, True)

    Hmax = 2200
    im = Image.new("RGB", (W, Hmax), (10, 17, 19))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((bx0, 12, bx1, Hmax - 12), 20, fill=bg)

    def section(title, en):
        nonlocal y
        d.text((inner_x, y), title, font=f_sec, fill=accent)
        tw = d.textlength(title, font=f_sec)
        d.text((inner_x + tw + 12, y + 8), en, font=f_en, fill=dim)
        y += 30
        d.line((inner_x, y - 2, right, y - 2), fill=line_col, width=1)
        y += 8

    def paste(im2, x, y2, sc=1.0, op=1.0, rot=0.0):
        w, h = int(round(im2.width * sc)), int(round(im2.height * sc))
        s = im2 if (sc == 1.0 and not rot) else _scale_rgba(im2, w, h)
        if rot:
            s = s.rotate(rot, resample=Image.Resampling.BICUBIC, expand=True)
        if op < 1.0:
            s = s.copy()
            s.putalpha(s.getchannel("A").point(lambda v: int(v * op)))
        im.paste(s, (int(x), int(y2)), s)
        return s.width, s.height

    def lab(x, y2, name, extra="", desc=""):
        d.text((x, y2), name, font=f_label, fill=text_col)
        if extra:
            tw = d.textlength(name, font=f_label)
            d.text((x + tw + 8, y2 + 3), extra, font=f_small, fill=dim)
        if desc:
            d.text((x, y2 + 19), desc, font=f_small, fill=dim)

    # ── 头部标题 ──
    y = 32
    d.rounded_rectangle((inner_x - 14, y, right + 14, y + 86), 14, fill=head_bg)
    d.text((inner_x, y + 12), "《僵尸危机》道具图标 × 特效贴图", font=f_title, fill=text_col)
    d.text((inner_x + 2, y + 54), "ZOMBIE CRISIS  ·  PROP ICONS & FX ATLAS  ·  items ×16  +  fx ×19  ·  tools/gen_fx.py", font=f_sub, fill=accent)
    tag = block_tag
    tw = d.textlength(tag, font=f_tag)
    d.rounded_rectangle((right - tw - 30, y + 22, right, y + 56), 17, fill=(16, 27, 29) if dark else (72, 66, 54))
    d.text((right - tw - 15, y + 30), tag, font=f_tag, fill=(255, 214, 138) if dark else (240, 232, 214))
    y += 100

    # ── 01 HUD 侧视武器 ──
    section("01 · HUD 侧视武器", "HUD WEAPONS · 128×56 · 枪口朝右 · 1× 与 0.6× 缩放对照")
    guns = [
        ("icon_pistol.png", "守夜手枪 · 暖金套筒 / 钢灰框架 / 木握把"),
        ("icon_uzi.png", "乌兹 · 冰蓝点阵 / 下插弹匣 / 折叠钢丝托"),
        ("icon_shotgun.png", "防暴霰弹枪 · 长枪管 / 橙色泵动护木 / 木托"),
        ("icon_mg.png", "重机枪 · 散热罩 / 弹链弹箱 / 脚架 / 琥珀金"),
        ("icon_rocket.png", "火箭筒 · 外露橙红弹头 / 瞄具 / 肩托"),
    ]
    colw = (right - inner_x) / 5.0
    top = y
    for i, (name, desc) in enumerate(guns):
        cx = int(inner_x + i * colw)
        lab(cx + 2, top, name, "128×56")
        paste(items[name], cx + 2, top + 22, 1.0)
        paste(items[name], cx + 2 + 128 + 12, top + 22 + 11, 0.6)
        d.text((cx + 2, top + 22 + 56 + 6), "1×", font=f_small, fill=dim)
        d.text((cx + 2 + 128 + 12, top + 22 + 34 + 6), "0.6×", font=f_small, fill=dim)
        d.text((cx + 2, top + 22 + 56 + 24), desc, font=f_small, fill=dim)
    y = top + 22 + 56 + 50

    # ── 02 掉落武器图标 ──
    section("02 · 掉落武器图标", "DROP WEAPONS · 72×72 · 斜向摆放 + 同色系微光 · 无底框 · 1× 与 0.6×")
    drops = [
        ("pickup_uzi.png", "乌兹 · 冰蓝微光", (0.55, 0.86, 1.0)),
        ("pickup_shotgun.png", "霰弹枪 · 橙微光", (1.0, 0.68, 0.38)),
        ("pickup_mg.png", "重机枪 · 琥珀金微光", (1.0, 0.80, 0.42)),
        ("pickup_rocket.png", "火箭筒 · 橙红微光", (1.0, 0.48, 0.32)),
    ]
    colw = (right - inner_x) / 4.0
    top = y
    for i, (name, desc, col) in enumerate(drops):
        cx = int(inner_x + i * colw)
        lab(cx + 2, top, name, "72×72")
        paste(items[name], cx + 2, top + 20, 1.0)
        paste(items[name], cx + 2 + 72 + 16, top + 20 + 14, 0.6)
        d.text((cx + 2, top + 20 + 72 + 5), "1×", font=f_small, fill=dim)
        d.text((cx + 2 + 72 + 16, top + 20 + 43 + 5), "0.6×", font=f_small, fill=dim)
        d.text((cx + 2, top + 20 + 72 + 22), desc, font=f_small, fill=dim)
    y = top + 20 + 72 + 46

    # ── 03 增益 / 补给徽章 ──
    section("03 · 增益 / 补给徽章", "BUFF & SUPPLY BADGES · 64×64 · 1× 与 0.6×")
    badges = [
        ("pickup_ammo.png", "弹药箱 · 琥珀标记"),
        ("pickup_medkit.png", "医疗包 · 绿底白十字"),
        ("pickup_damage.png", "伤害强化 · 橙红爆裂箭"),
        ("pickup_rapid.png", "急速射击 · 青蓝闪电"),
        ("pickup_speed.png", "疾跑 · 青绿羽靴"),
        ("pickup_lifesteal.png", "吸血 · 猩红心滴"),
        ("pickup_shield.png", "应急护盾 · 蓝盾"),
    ]
    colw = (right - inner_x) / 7.0
    top = y
    for i, (name, desc) in enumerate(badges):
        cx = int(inner_x + i * colw)
        lab(cx + 2, top, name, "64×64")
        paste(items[name], cx + 2, top + 20, 1.0)
        paste(items[name], cx + 2 + 64 + 14, top + 20 + 13, 0.6)
        d.text((cx + 2, top + 20 + 64 + 5), "1×", font=f_small, fill=dim)
        d.text((cx + 2 + 64 + 14, top + 20 + 38 + 5), "0.6×", font=f_small, fill=dim)
        d.text((cx + 2, top + 20 + 64 + 22), desc, font=f_small, fill=dim)
    y = top + 20 + 64 + 46

    # ── 04 径向辉光 ──
    section("04 · 径向辉光", "RADIAL GLOWS · 128×128 / glow_white 64×64 · 中心亮、边缘 alpha 严格归零")
    glows = [("glow_amber.png", "#f1b45a 琥珀"), ("glow_cyan.png", "#9bd6cf 冷青"), ("glow_red.png", "#ff5a4a 警示红"),
             ("glow_green.png", "#6cf2a8 绿"), ("glow_purple.png", "#c78cff 紫"), ("glow_white.png", "暖白 · 64×64")]
    colw = (right - inner_x) / 6.0
    top = y
    for i, (name, desc) in enumerate(glows):
        cx = int(inner_x + i * colw)
        im2 = fx[name]
        paste(im2, cx + 2 + (128 - im2.width) // 2, top + 2 + (128 - im2.height) // 2, 1.0)
        lab(cx + 2, top + 134, name, f"{im2.width}×{im2.height}")
        d.text((cx + 2, top + 153), desc, font=f_small, fill=dim)
    y = top + 128 + 54

    # ── 05 战斗特效 ──
    section("05 · 战斗特效", "COMBAT FX · 枪口焰 / 火箭 / 火球 / 冲击环 / 护盾环 / 烟雾 / 火花 / 粒子 · 含叠加示意")

    def cell(x, top, label, sub, sub2=None):
        d.text((x, top + 132), label, font=f_label, fill=text_col)
        d.text((x, top + 149), sub, font=f_small, fill=dim)
        if sub2:
            d.text((x, top + 164), sub2, font=f_small, fill=dim)

    top = y
    x = inner_x
    # muzzle_flash
    paste(fx["muzzle_flash.png"], x, top + 32, 1.0)
    cell(x, top, "muzzle_flash.png", "96×64 · 朝右 · 星焰")
    x += 134
    # rocket 2x + 1x
    paste(fx["rocket.png"], x, top + 42, 2.0)
    paste(fx["rocket.png"], x + 138, top + 54, 1.0)
    cell(x, top, "rocket.png", "64×24 · 2× / 1× · 朝右")
    x += 236
    # fireball 2x + 1x
    paste(fx["fireball.png"], x, top + 24, 2.0)
    paste(fx["fireball.png"], x + 90, top + 46, 1.0)
    cell(x, top, "fireball.png", "40×40 · 2× / 1× · 拖尾火球")
    x += 154
    # ring
    paste(fx["ring.png"], x, top, 1.0)
    cell(x, top, "ring.png", "128×128 · 细冲击环")
    x += 152
    # shield ring
    paste(fx["shield_ring.png"], x, top + 16, 1.0)
    cell(x, top, "shield_ring.png", "96×96 · 青蓝护盾环")
    x += 128
    # player ring
    paste(fx["player_ring.png"], x, top + 28, 1.0)
    cell(x, top, "player_ring.png", "72×72 · 淡青绿识别环")
    x += 126
    # combo 1: player + shield
    d.rounded_rectangle((x - 4, top - 2, x + 130, top + 128), 12, fill=(28, 46, 50) if dark else (206, 202, 190))
    paste(fx["glow_cyan.png"], x, top, 0.92, 0.34)
    paste(fx["player_ring.png"], x + 24, top + 28, 1.0)
    paste(fx["shield_ring.png"], x + 12, top + 16, 1.0, 0.96)
    cell(x, top, "合成 1 · 护盾 + 玩家环", "player_ring + shield_ring")
    x += 170
    # combo 2: glow + rocket + smoke
    d.rounded_rectangle((x - 4, top - 2, x + 196, top + 128), 12, fill=(28, 46, 50) if dark else (206, 202, 190))
    paste(fx["smoke.png"], x + 52, top + 8, 0.86, 0.75)
    paste(fx["glow_amber.png"], x + 20, top + 4, 0.95, 0.7)
    paste(fx["rocket.png"], x + 46, top + 44, 1.75)
    paste(fx["spark.png"], x + 176, top + 36, 2.2)
    paste(fx["spark.png"], x + 186, top + 56, 1.5)
    paste(fx["particle.png"], x + 28, top + 26, 1.5, 0.85)
    cell(x, top, "合成 2 · 火箭 + 辉光 + 烟", "glow_amber + rocket + smoke + spark")
    y = top + 178

    top = y
    x = inner_x
    # smoke
    paste(fx["smoke.png"], x, top + 30, 1.0)
    paste(fx["smoke.png"], x + 72, top + 14, 1.5)
    cell(x, top, "smoke.png", "64×64 · 1× / 1.5× · 柔烟低 alpha")
    x += 188
    # spark
    paste(fx["spark.png"], x + 4, top + 54, 1.0)
    paste(fx["spark.png"], x + 26, top + 38, 3.0)
    paste(fx["spark.png"], x + 84, top + 12, 6.0)
    cell(x, top, "spark.png", "16×16 · 1× / 3× / 6× · 火花十字")
    x += 200
    # particle
    paste(fx["particle.png"], x + 4, top + 58, 1.0)
    paste(fx["particle.png"], x + 24, top + 48, 3.0)
    paste(fx["particle.png"], x + 68, top + 34, 6.0)
    cell(x, top, "particle.png", "12×12 · 1× / 3× / 6× · 柔边粒子")
    x += 170
    # explosion combo
    d.rounded_rectangle((x - 4, top - 2, x + 130, top + 128), 12, fill=(28, 46, 50) if dark else (206, 202, 190))
    paste(fx["glow_red.png"], x + 2, top, 1.0, 0.85)
    paste(fx["glow_amber.png"], x + 2, top, 1.0, 0.9)
    paste(fx["ring.png"], x + 14, top + 12, 0.82, 0.9)
    paste(fx["smoke.png"], x + 36, top + 36, 0.95, 0.82)
    for (sx, sy, sc) in ((22, 26, 2.2), (96, 30, 2.0), (36, 96, 2.4), (98, 88, 1.8), (66, 12, 1.6)):
        paste(fx["spark.png"], x + sx, top + sy, sc)
    for (px_, py_, sc) in ((16, 58, 2.0), (104, 58, 1.8), (60, 108, 2.0), (76, 28, 1.5)):
        paste(fx["particle.png"], x + px_, top + py_, sc, 0.9)
    cell(x, top, "合成 3 · 爆炸", "glow_red + glow_amber + ring", "+ smoke + spark + particle")
    x += 172
    # pickup over glow
    d.rounded_rectangle((x - 4, top - 2, x + 146, top + 128), 12, fill=(28, 46, 50) if dark else (206, 202, 190))
    paste(fx["glow_cyan.png"], x + 6, top, 0.9, 0.85)
    paste(fx["glow_white.png"], x + 38, top + 32, 0.95, 0.5)
    paste(items["pickup_uzi.png"], x + 28, top + 24, 1.0)
    cell(x, top, "合成 4 · 掉落 + 辉光", "glow_cyan + pickup_uzi")
    x += 176
    # 使用提示
    d.text((x + 10, top + 20), "使用提示 / USAGE NOTES", font=f_label, fill=accent)
    for i, s in enumerate((
        "· glow_* / ring / spark 适叠加混合；smoke / fireball 用普通混合。",
        "· muzzle_flash / rocket / fireball 朝右（+X）绘制，可按速度方向旋转。",
        "· blood_* / scorch 先于角色与特效绘制在地面层，可旋转/缩放。",
        "· 全部贴图边缘 alpha 已归零，可任意缩放叠加不出硬边。",
    )):
        d.text((x + 10, top + 44 + i * 22), s, font=f_small, fill=dim)
    y = top + 194

    # ── 06 地面贴花 ──
    section("06 · 地面贴花", "GROUND DECALS · blood 96×72 · scorch 180×180 · 可旋转/缩放 · 边缘前 alpha 归零")
    top = y
    x = inner_x
    for name, desc in (("blood_1.png", "暗红血泊 + 飞溅（感染者/搬运工）"),
                       ("blood_2.png", "品红/紫红喷溅（猎手/祭司）"),
                       ("blood_3.png", "更烈猩红 + 余烬（狂王）")):
        paste(fx[name], x, top + 12, 1.5)
        paste(fx[name], x + 152, top + 32, 1.0)
        d.text((x, top + 126), "1.5×", font=f_small, fill=dim)
        d.text((x + 152, top + 108), "1×", font=f_small, fill=dim)
        lab(x, top + 144, name, "96×72")
        d.text((x, top + 163), desc, font=f_small, fill=dim)
        x += 280
    paste(fx["scorch.png"], x, top, 1.0)
    paste(fx["scorch.png"], x + 190, top + 27, 0.7)
    d.text((x, top + 186), "1×", font=f_small, fill=dim)
    d.text((x + 190, top + 160), "0.7×", font=f_small, fill=dim)
    lab(x + 338, top + 108, "scorch.png", "180×180")
    d.text((x + 338, top + 128), "炭黑中心 + 放射烧灼纹", font=f_small, fill=dim)
    d.text((x + 338, top + 146), "灰烬 / 暗橙边 + 少量余烬", font=f_small, fill=dim)
    y = top + 186 + 36

    # ── 07 实战合成示意 ──
    section("07 · 实战合成示意（1:1 像素）", "IN-CONTEXT MOCK · 掉落 / 护盾环 / 火焰 / 爆炸 / 血渍 / 焦痕 叠在地面上")
    mock = _mock_panel(items, fx, dark=dark)
    im.paste(mock, (inner_x, y))
    d.text((inner_x + 520 + 20, y + 6), "沥青 + 夜战组合预览" if dark else "浅色混凝土 + 组合预览", font=f_label, fill=text_col)
    notes = [
        "· 贴花先落地（scorch、blood_1/2/3），再叠角色与环",
        "· shield_ring 套在玩家外圈，player_ring 贴地",
        "· 掉落物 = pickup 图标 + glow_* 同色光晕",
        "· 爆炸 = glow_red + glow_amber + ring + smoke + spark",
        "· 火球 / 火箭均朝右绘制，可随速度方向旋转",
    ]
    for i, s in enumerate(notes):
        d.text((inner_x + 520 + 20, y + 32 + i * 22), s, font=f_small, fill=dim)
    y += 184 + 22

    # 裁剪
    used = y + 18
    out = im.crop((0, 0, W, used + 12))
    return out


def build_preview():
    items = {p.name: Image.open(p).convert("RGBA") for p in sorted(OUT_ITEMS.glob("*.png"))}
    fx = {p.name: Image.open(p).convert("RGBA") for p in sorted(OUT_FX.glob("*.png"))}
    for need in list(ITEM_SPECS) + list(FX_SPECS):
        if need not in items and need not in fx:
            raise RuntimeError(f"preview missing asset: {need}")
    W = 1920
    dark_block = _render_block(W, True, items, fx, "DARK CHECK · 沥青底 #223638")
    light_block = _render_block(W, False, items, fx, "LIGHT CHECK · 浅色底 #d8d4c8")
    gap = 14
    H = dark_block.height + gap + light_block.height
    sheet = Image.new("RGB", (W, H), (10, 17, 19))
    sheet.paste(dark_block, (0, 0))
    sheet.paste(light_block, (0, dark_block.height + gap))
    return sheet


# ════════════════════════════════════════════════════════════════════════════
# 11. 入口
# ════════════════════════════════════════════════════════════════════════════
def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    OUT_ITEMS.mkdir(parents=True, exist_ok=True)
    OUT_FX.mkdir(parents=True, exist_ok=True)
    OUT_SHOTS.mkdir(parents=True, exist_ok=True)

    items = build_items()
    for name, im in items.items():
        im.save(OUT_ITEMS / name)
    fx = build_fx()
    for name, im in fx.items():
        im.save(OUT_FX / name)

    preview = build_preview()
    preview.save(OUT_SHOTS / "art_fx.png", optimize=True)

    print(f"gen_fx: items {len(items)} -> assets/items/   fx {len(fx)} -> assets/fx/   preview {preview.width}x{preview.height} -> shots/art_fx.png")
    if "--check" in argv or "--verify" in argv:
        ok, problems, _ = verify_all(verbose=True)
        return 0 if ok else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
