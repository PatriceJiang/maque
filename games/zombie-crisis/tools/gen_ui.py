#!/usr/bin/env python3
"""《僵尸危机》UI 贴图生成器（程序化、确定性、可重复运行）。

用法（在 games/zombie-crisis 下）：
    python tools/gen_ui.py

产物：
    assets/ui/*.png        22 张 UI 贴图（九宫格 / 准星 / 全屏叠加层 / 标题字标）
    shots/art_ui.png       审阅拼图：1280×720 主菜单实景模拟 + 九宫格拉伸验证 + 全量清单

约定：
  * 全部 PNG 为 **unpremultiplied straight alpha**（直通 alpha）；内部用预乘浮点叠加、
    超采样（4×）、LANCZOS 缩小后再反预乘，避免透明边缘发黑。
  * 九宫格贴图在绘制完成后做一次 "weld"：四条边带严格沿拉伸轴常量、中心严格单色，
    并把圆角块内侧 2px 与边带焊死，因此 9-slice 任意拉伸都不会出现接缝或圆角变形。
  * 所有随机量来自固定种子；不读取时间戳，不下载任何外部素材。
  * 菜单模拟优先使用 assets/map/park_bg.png（按菜单取景 (700,350)-(2300,1250) × 0.8）；
    若缺失或尺寸不符则回退到程序化夜景；地图重绘后重跑本脚本即可刷新拼图。
"""
from __future__ import annotations

import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parent.parent
UI_DIR = ROOT / "assets" / "ui"
MAP_DIR = ROOT / "assets" / "map"
SHOTS_DIR = ROOT / "shots"
FONT_PATH = ROOT.parent.parent / "scenes" / "fonts" / "AlibabaPuHuiTi-3-55-Regular.ttf"

SEED = 20261231
W, H = 1280, 720


# ----------------------------------------------------------------------------
# 基础工具
# ----------------------------------------------------------------------------

def C(h: str) -> np.ndarray:
    """hex → float RGB (0..1)。"""
    h = h.lstrip("#")
    return np.array([int(h[i:i + 2], 16) / 255.0 for i in (0, 2, 4)], dtype=np.float32)


def clamp(v, lo=0.0, hi=1.0):
    return lo if v < lo else hi if v > hi else v


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0 + 1e-12), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def expand_box(box, e, dy=0.0):
    return (box[0] - e, box[1] - e + dy, box[2] + e, box[3] + e + dy)


def inset_box(box, e):
    return (box[0] + e, box[1] + e, box[2] - e, box[3] - e)


def shift_mask(m: np.ndarray, dx: float, dy: float) -> np.ndarray:
    dx, dy = int(round(dx)), int(round(dy))
    out = np.zeros_like(m)
    h, w = m.shape
    ys0, ys1 = max(0, dy), min(h, h + dy)
    xs0, xs1 = max(0, dx), min(w, w + dx)
    if ys0 < ys1 and xs0 < xs1:
        out[ys0:ys1, xs0:xs1] = m[ys0 - dy:ys1 - dy, xs0 - dx:xs1 - dx]
    return out


def blur_mask(m: np.ndarray, radius_final: float, ss: int) -> np.ndarray:
    if radius_final <= 0:
        return m
    im = Image.fromarray(np.clip(m * 255.0, 0, 255).astype(np.uint8), "L")
    im = im.filter(ImageFilter.GaussianBlur(radius_final * ss))
    return np.asarray(im, dtype=np.float32) / 255.0


def _resize_f(a: np.ndarray, w: int, h: int) -> np.ndarray:
    im = Image.fromarray(a.astype(np.float32), mode="F")
    return np.asarray(im.resize((w, h), Image.Resampling.LANCZOS), dtype=np.float32)


class Canvas:
    """4× 超采样、预乘浮点画布。最终输出直通 alpha。"""

    def __init__(self, w: int, h: int, ss: int = 4):
        self.w, self.h, self.ss = int(w), int(h), int(ss)
        self.W, self.H = self.w * self.ss, self.h * self.ss
        self.p = np.zeros((self.H, self.W, 3), dtype=np.float32)  # premultiplied rgb
        self.a = np.zeros((self.H, self.W), dtype=np.float32)

    # ---- 坐标网格 ----
    def xs(self):
        return (np.arange(self.W, dtype=np.float32) + 0.5) / self.ss

    def ys(self):
        return (np.arange(self.H, dtype=np.float32) + 0.5) / self.ss

    # ---- 绘制 ----
    def paint(self, mask, rgb, alpha=1.0):
        if isinstance(mask, np.ndarray):
            m = mask.astype(np.float32, copy=True)
        else:
            m = np.full((self.H, self.W), float(mask), dtype=np.float32)
        if isinstance(alpha, np.ndarray):
            a = alpha.astype(np.float32)
            if a.ndim == 1:
                a = a[:, None]
            m = m * a
        else:
            m = m * float(alpha)
        np.clip(m, 0.0, 1.0, out=m)
        if isinstance(rgb, str):
            col = C(rgb)[None, None, :]
        elif isinstance(rgb, np.ndarray):
            col = rgb.astype(np.float32)
            if col.ndim == 2:
                col = col[:, None, :]
            elif col.ndim == 1:
                col = col[None, None, :]
        else:
            col = np.asarray(rgb, dtype=np.float32)[None, None, :]
        m3 = m[..., None]
        self.p = col * m3 + self.p * (1.0 - m3)
        self.a = m + self.a * (1.0 - m)

    def to_rgba(self, bg_hint="#030809") -> np.ndarray:
        """LANCZOS 缩小（预乘域）→ 反预乘 → 直通 alpha float RGBA。"""
        p = np.stack([_resize_f(self.p[..., i], self.w, self.h) for i in range(3)], axis=-1)
        a = _resize_f(self.a, self.w, self.h)
        a = np.clip(a, 0.0, 1.0)
        p = np.clip(p, 0.0, None)
        hint = C(bg_hint) if isinstance(bg_hint, str) else np.asarray(bg_hint, dtype=np.float32)
        rgb = np.where(a[..., None] > 1e-5, p / np.maximum(a[..., None], 1e-5), hint[None, None, :])
        rgb = np.clip(rgb, 0.0, 1.0)
        return np.concatenate([rgb, a[..., None]], axis=-1).astype(np.float32)

    def border_fade(self, width: float = 1.2) -> np.ndarray:
        xs = self.xs()
        ys = self.ys()
        dx = np.minimum(xs, self.w - xs)
        dy = np.minimum(ys, self.h - ys)
        d = np.minimum(dx[None, :], dy[:, None])
        return smoothstep(0.0, 1.0, np.clip(d / max(width, 1e-6), 0.0, 1.0)).astype(np.float32)


# ---- 掩码 ----

def _mask_from(c: Canvas, fn) -> np.ndarray:
    im = Image.new("L", (c.W, c.H), 0)
    fn(ImageDraw.Draw(im), c.ss)
    return np.asarray(im, dtype=np.float32) / 255.0


def m_rr(c: Canvas, box, r: float) -> np.ndarray:
    x0, y0, x1, y1 = box
    s = c.ss

    def fn(d, ss):
        d.rounded_rectangle((x0 * ss, y0 * ss, x1 * ss - 1, y1 * ss - 1), radius=max(0.0, r * ss), fill=255)

    return _mask_from(c, fn)


def m_ellipse(c: Canvas, cx, cy, rx, ry) -> np.ndarray:
    s = c.ss

    def fn(d, ss):
        d.ellipse(((cx - rx) * ss, (cy - ry) * ss, (cx + rx) * ss - 1, (cy + ry) * ss - 1), fill=255)

    return _mask_from(c, fn)


def m_ring(c: Canvas, cx, cy, r_out, r_in) -> np.ndarray:
    s = c.ss

    def fn(d, ss):
        d.ellipse(((cx - r_out) * ss, (cy - r_out) * ss, (cx + r_out) * ss - 1, (cy + r_out) * ss - 1), fill=255)
        d.ellipse(((cx - r_in) * ss, (cy - r_in) * ss, (cx + r_in) * ss - 1, (cy + r_in) * ss - 1), fill=0)

    return _mask_from(c, fn)


def m_poly(c: Canvas, pts) -> np.ndarray:
    s = c.ss

    def fn(d, ss):
        d.polygon([(x * ss, y * ss) for x, y in pts], fill=255)

    return _mask_from(c, fn)


def m_line(c: Canvas, pts, width: float) -> np.ndarray:
    s = c.ss

    def fn(d, ss):
        d.line([(x * ss, y * ss) for x, y in pts], fill=255, width=max(1, int(round(width * ss))), joint="curve")
        rr = width * ss * 0.5
        for x, y in pts:
            d.ellipse((x * ss - rr, y * ss - rr, x * ss + rr, y * ss + rr), fill=255)

    return _mask_from(c, fn)


def vgrad(c: Canvas, y0: float, y1: float, stops) -> np.ndarray:
    """纵向渐变：(H,3) 数组，stops=[(t, hex)]。"""
    ys = c.ys()
    t = np.clip((ys - y0) / max(1e-6, (y1 - y0)), 0.0, 1.0)
    ts = np.array([s[0] for s in stops], dtype=np.float32)
    cols = np.stack([C(s[1]) for s in stops], axis=0)
    out = np.stack([np.interp(t, ts, cols[:, i]) for i in range(3)], axis=-1).astype(np.float32)
    return out


def hgrad(c: Canvas, x0: float, x1: float, stops) -> np.ndarray:
    """横向渐变：(W,3) 数组。"""
    xs = c.xs()
    t = np.clip((xs - x0) / max(1e-6, (x1 - x0)), 0.0, 1.0)
    ts = np.array([s[0] for s in stops], dtype=np.float32)
    cols = np.stack([C(s[1]) for s in stops], axis=0)
    return np.stack([np.interp(t, ts, cols[:, i]) for i in range(3)], axis=-1).astype(np.float32)


# ----------------------------------------------------------------------------
# 圆角面板 / 按钮通用绘制
# ----------------------------------------------------------------------------

def paint_rounded(c: Canvas, *, box, r, fill, fill_alpha=1.0,
                  border_w=0.0, border=None, border_alpha=1.0,
                  contour_w=0.0, contour_rgb="#040a0b", contour_alpha=0.8,
                  top_hi=None, top_soft=None, bottom_lo=None,
                  shadow=None, glow=None, sheens=None, extra=None):
    """按 背景辉光 → 投影 → 外轮廓 → 填充 → 高光/内阴影 → 边框 → 额外层 的顺序绘制。

    所有圆角、边框、阴影都严格位于九宫格 margin 之内；最后再经 weld_nine_patch 规范化。
    """
    x0, y0, x1, y1 = box
    fade = c.border_fade(1.2)
    fillmask = m_rr(c, box, r)
    outside = 1.0 - fillmask  # 投影/外发光只留在主体之外，避免把半透明主体的 alpha 抬高

    if glow is not None:
        e, bl, rgb, alpha = glow
        gm = blur_mask(m_rr(c, expand_box(box, e), r + e), bl, c.ss) * fade * outside
        c.paint(gm, rgb, alpha)
    if shadow is not None:
        dy, bl, rgb, alpha = shadow
        sm = blur_mask(m_rr(c, expand_box(box, 0.0, dy=dy), r), bl, c.ss) * fade * outside
        c.paint(sm, rgb, alpha)
    if contour_w > 0:
        # 仅画外圈（外扩形状减去主体），绝不可整块覆盖内部，否则会抬高内部 alpha
        outer = m_rr(c, expand_box(box, contour_w), r + contour_w)
        c.paint(np.clip(outer - fillmask, 0.0, 1.0), contour_rgb, contour_alpha)

    c.paint(fillmask, vgrad(c, y0, y1, fill), fill_alpha)

    if sheens:
        xs, ys = c.xs(), c.ys()
        for ((cx, cy, rad), rgb, alpha, power) in sheens:
            d = np.sqrt((xs[None, :] - cx) ** 2 + (ys[:, None] - cy) ** 2) / rad
            c.paint(np.clip(1.0 - d, 0.0, 1.0) ** power * fillmask, rgb, alpha)

    if top_soft is not None:
        rgb, alpha, w, bl = top_soft
        band = np.clip(fillmask - shift_mask(fillmask, 0, w * c.ss), 0.0, 1.0)
        c.paint(blur_mask(band, bl, c.ss), rgb, alpha)
    if top_hi is not None:
        rgb, alpha, w, bl = top_hi
        band = np.clip(fillmask - shift_mask(fillmask, 0, w * c.ss), 0.0, 1.0)
        c.paint(blur_mask(band, bl, c.ss), rgb, alpha)
    if bottom_lo is not None:
        rgb, alpha, w, bl = bottom_lo
        band = np.clip(fillmask - shift_mask(fillmask, 0, -w * c.ss), 0.0, 1.0)
        c.paint(blur_mask(band, bl, c.ss), rgb, alpha)

    if border_w > 0 and border is not None:
        inner = m_rr(c, inset_box(box, border_w), max(0.05, r - border_w))
        band = np.clip(fillmask - inner, 0.0, 1.0)
        c.paint(band, vgrad(c, y0, y1, border), border_alpha)

    if extra is not None:
        extra(c, fillmask)


# ----------------------------------------------------------------------------
# 九宫格安全：固化边带 / 中心，并焊接圆角内边界
# ----------------------------------------------------------------------------

def weld_nine_patch(rgba: np.ndarray, m: int) -> np.ndarray:
    """rgba: float straight-alpha (H,W,4) 最终分辨率。返回规范化后的副本。

    规范化后：
      * 上/下边带沿 x 恒定、左/右边带沿 y 恒定（由角块内侧像素延拓）；
      * 中心单色；
      * 边带与中心交界 2px 取中心色，圆角块内侧 2px 与边带精确一致 → 线性采样无接缝。
    """
    img = rgba.astype(np.float32, copy=True)
    h, w = img.shape[:2]
    center = img[m, m].copy()
    top = img[:m, m].copy()
    bottom = img[h - m:, m].copy()
    left = img[m, :m].copy()
    right = img[m, w - m:].copy()
    top[-2:] = center
    bottom[:2] = center
    left[-2:] = center
    right[:2] = center
    img[:m, m:w - m] = top[:, None, :]
    img[h - m:, m:w - m] = bottom[:, None, :]
    img[m:h - m, :m] = left[None, :, :]
    img[m:h - m, w - m:] = right[None, :, :]
    img[m:h - m, m:w - m] = center
    for k in (1, 2):
        img[:m, m - k] = top
        img[:m, w - m + k - 1] = top
        img[h - m:, m - k] = bottom
        img[h - m:, w - m + k - 1] = bottom
        img[m - k, :m] = left
        img[m - k, w - m:] = right
        img[h - m + k - 1, :m] = left
        img[h - m + k - 1, w - m:] = right
    return img


def quantize(rgba: np.ndarray) -> Image.Image:
    a = np.clip(rgba, 0.0, 1.0)
    arr = np.empty(a.shape[:2] + (4,), dtype=np.uint8)
    arr[..., :3] = np.rint(a[..., :3] * 255.0).astype(np.uint8)
    arr[..., 3] = np.rint(a[..., 3] * 255.0).astype(np.uint8)
    return Image.fromarray(arr, "RGBA")


def finish(c: Canvas, name: str, margin: int | None = None, bg_hint="#030809") -> Image.Image:
    rgba = c.to_rgba(bg_hint)
    if margin is not None:
        rgba = weld_nine_patch(rgba, margin)
        # 规范化后再次确保透明像素颜色提示一致（不影响可见像素）
        zero = rgba[..., 3] < 1e-5
        rgba[zero, :3] = C(bg_hint)
    im = quantize(rgba)
    UI_DIR.mkdir(parents=True, exist_ok=True)
    im.save(UI_DIR / name, optimize=True)
    return im


# ----------------------------------------------------------------------------
# 各 UI 资源
# ----------------------------------------------------------------------------

def build_panel(name: str, light: bool) -> Image.Image:
    c = Canvas(64, 64, 4)
    box, r = (1.8, 1.8, 62.2, 62.0), 10.0
    if not light:
        fill = [(0.0, "#172d30"), (0.07, "#102226"), (0.15, "#0c181b"), (0.20, "#0b1518"),
                (0.82, "#0b1518"), (0.94, "#091315"), (1.0, "#070f11")]
        border = [(0.0, "#507b7d"), (0.22, "#3c5f62"), (0.55, "#2e4a4c"), (0.80, "#2b4749"), (1.0, "#213a3c")]
        top_hi = ("#d7f1ec", 0.13, 2.0, 0.55)
        top_soft = ("#9bd6cf", 0.05, 4.8, 1.4)
        bottom_lo = ("#010405", 0.55, 3.2, 1.0)
        shadow = (1.4, 1.3, "#010405", 0.52)
        sheens = [((5.5, 5.0, 12.0), "#bfe8e2", 0.07, 2.2)]
        fill_alpha = 0.94
        contour_rgb, contour_alpha = "#020708", 0.70
        bg_hint = "#030809"
    else:
        fill = [(0.0, "#2a4c51"), (0.08, "#1e3b40"), (0.15, "#162d31"), (0.20, "#13272b"),
                (0.82, "#13272b"), (0.94, "#102226"), (1.0, "#0b1a1d")]
        border = [(0.0, "#84b5b4"), (0.22, "#5d8f91"), (0.55, "#3f6669"), (0.80, "#3a5f62"), (1.0, "#2a4a4d")]
        top_hi = ("#e0faf5", 0.22, 2.0, 0.5)
        top_soft = ("#a9e0d9", 0.08, 4.8, 1.4)
        bottom_lo = ("#010405", 0.50, 3.2, 1.0)
        shadow = (1.4, 1.3, "#010405", 0.52)
        sheens = [((5.5, 5.0, 12.0), "#d7f5f0", 0.12, 2.2)]
        fill_alpha = 0.95
        contour_rgb, contour_alpha = "#020708", 0.72
        bg_hint = "#040b0c"
    paint_rounded(c, box=box, r=r, fill=fill, fill_alpha=fill_alpha,
                  border_w=1.8, border=border,
                  contour_w=0.9, contour_rgb=contour_rgb, contour_alpha=contour_alpha,
                  top_hi=top_hi, top_soft=top_soft, bottom_lo=bottom_lo,
                  shadow=shadow, sheens=sheens)
    return finish(c, name, margin=14, bg_hint=bg_hint)


def build_button(name: str, style: str) -> Image.Image:
    c = Canvas(64, 64, 4)
    box, r = (3.0, 2.0, 61.0, 60.0), 8.0
    if style == "amber":
        fill = [(0.0, "#ffcb70"), (0.08, "#fbc063"), (0.16, "#f4b352"), (0.235, "#f1ab49"),
                (0.80, "#eda43f"), (0.93, "#e29535"), (1.0, "#d2852a")]
        border = [(0.0, "#fff2cb"), (0.22, "#ffdfa2"), (0.55, "#f8c878"), (0.82, "#eeb256"), (1.0, "#d48c34")]
        contour_w, contour_rgb, contour_alpha = 0.95, "#8a521b", 0.86
        top_hi = ("#fff8e2", 0.82, 1.9, 0.42)
        top_soft = ("#ffeac0", 0.22, 3.6, 1.1)
        bottom_lo = ("#8c4c12", 0.46, 2.6, 0.8)
        shadow = (2.0, 1.7, "#020405", 0.58)
        glow = (0.45, 1.5, "#ffb955", 0.15)
        sheens = [((box[0] + 2.6, box[1] + 3.3, 9.0), "#fffbe8", 0.42, 2.2),
                  ((box[2] - 3.0, box[1] + 3.0, 6.0), "#fff5d6", 0.16, 2.0)]
        border_w = 2.0
        bg_hint = "#060809"
    elif style == "amber_hover":
        fill = [(0.0, "#ffe7ac"), (0.07, "#ffd68a"), (0.16, "#ffc96c"), (0.235, "#ffc05c"),
                (0.80, "#fab34b"), (0.93, "#ee9f3a"), (1.0, "#e09130")]
        border = [(0.0, "#fffbe9"), (0.22, "#ffedc4"), (0.55, "#ffd992"), (0.82, "#f6b75c"), (1.0, "#dc9639")]
        contour_w, contour_rgb, contour_alpha = 0.95, "#9a5c1e", 0.82
        top_hi = ("#fffdf5", 0.95, 2.0, 0.40)
        top_soft = ("#ffe9b3", 0.34, 3.6, 1.2)
        bottom_lo = ("#8a4a12", 0.40, 2.6, 0.8)
        shadow = (2.0, 1.7, "#020405", 0.50)
        glow = (0.9, 2.0, "#ffc266", 0.42)
        sheens = [((box[0] + 2.6, box[1] + 3.3, 9.5), "#fffbe9", 0.50, 2.2),
                  ((box[2] - 3.0, box[1] + 3.0, 6.5), "#fff5d6", 0.20, 2.0)]
        border_w = 2.0
        bg_hint = "#060809"
    elif style == "dark":
        fill = [(0.0, "#2b4d52"), (0.09, "#1f3b40"), (0.19, "#162d31"), (0.25, "#152c30"),
                (0.80, "#142a2e"), (0.92, "#0f2226"), (1.0, "#0a181b")]
        border = [(0.0, "#72a3a4"), (0.22, "#548083"), (0.55, "#3d6467"), (0.80, "#35585b"), (1.0, "#254346")]
        contour_w, contour_rgb, contour_alpha = 0.95, "#020809", 0.85
        top_hi = ("#d6f5f0", 0.22, 1.8, 0.42)
        top_soft = ("#8fd0c9", 0.06, 3.4, 1.1)
        bottom_lo = ("#010405", 0.60, 3.0, 0.9)
        shadow = (2.0, 1.8, "#010405", 0.58)
        glow = None
        sheens = [((box[0] + 2.6, box[1] + 3.2, 8.5), "#cdf3ef", 0.13, 2.2)]
        border_w = 2.0
        bg_hint = "#04090a"
    elif style == "dark_hover":
        fill = [(0.0, "#3c696e"), (0.09, "#2c5358"), (0.19, "#214247"), (0.25, "#1f3e43"),
                (0.80, "#1b373c"), (0.92, "#152b2f"), (1.0, "#0e2024")]
        border = [(0.0, "#a8dad7"), (0.22, "#7fb4b4"), (0.55, "#5f9597"), (0.80, "#4c7d80"), (1.0, "#376164")]
        contour_w, contour_rgb, contour_alpha = 0.95, "#020809", 0.85
        top_hi = ("#e6fbf7", 0.34, 1.9, 0.42)
        top_soft = ("#9edbd5", 0.10, 3.4, 1.1)
        bottom_lo = ("#010405", 0.55, 3.0, 0.9)
        shadow = (2.0, 1.8, "#010405", 0.52)
        glow = (0.8, 1.9, "#69b9b3", 0.30)
        sheens = [((box[0] + 2.6, box[1] + 3.2, 9.0), "#e0faf6", 0.20, 2.2)]
        border_w = 2.0
        bg_hint = "#04090a"
    elif style == "ghost":
        fill = [(0.0, "#1a3034"), (0.18, "#12262a"), (0.26, "#0e1c20"),
                (0.80, "#0d1b1f"), (0.94, "#0a1619"), (1.0, "#081214")]
        border = [(0.0, "#8ab8b8"), (0.35, "#5c8a8c"), (0.70, "#456b6e"), (1.0, "#35585b")]
        contour_w, contour_rgb, contour_alpha = 0.6, "#020607", 0.45
        top_hi = ("#d5f2ee", 0.12, 1.7, 0.40)
        top_soft = ("#9bd6cf", 0.04, 3.2, 1.1)
        bottom_lo = ("#010405", 0.35, 2.6, 0.9)
        shadow = (1.8, 1.6, "#010405", 0.36)
        glow = None
        sheens = [((box[0] + 2.6, box[1] + 3.0, 8.0), "#d5f2ee", 0.08, 2.2)]
        border_w = 1.5
        bg_hint = "#04090a"
    else:  # ghost_hover
        fill = [(0.0, "#29484d"), (0.18, "#1d3a3f"), (0.26, "#183135"),
                (0.80, "#162e33"), (0.94, "#112529"), (1.0, "#0e1f23")]
        border = [(0.0, "#bfe9e5"), (0.30, "#8abfbd"), (0.68, "#6d9fa0"), (1.0, "#4f7e81")]
        contour_w, contour_rgb, contour_alpha = 0.6, "#020607", 0.50
        top_hi = ("#e3faf7", 0.24, 1.8, 0.40)
        top_soft = ("#a5ded8", 0.07, 3.2, 1.1)
        bottom_lo = ("#010405", 0.40, 2.6, 0.9)
        shadow = (1.8, 1.6, "#010405", 0.34)
        glow = (0.7, 1.7, "#69b9b3", 0.18)
        sheens = [((box[0] + 2.6, box[1] + 3.0, 8.5), "#e3faf7", 0.14, 2.2)]
        border_w = 1.8
        bg_hint = "#04090a"
    fill_alpha = 0.62 if style == "ghost" else (0.82 if style == "ghost_hover" else 1.0)
    paint_rounded(c, box=box, r=r, fill=fill, fill_alpha=fill_alpha,
                  border_w=border_w, border=border,
                  contour_w=contour_w, contour_rgb=contour_rgb, contour_alpha=contour_alpha,
                  top_hi=top_hi, top_soft=top_soft, bottom_lo=bottom_lo,
                  shadow=shadow, glow=glow, sheens=sheens)
    return finish(c, name, margin=12, bg_hint=bg_hint)


def build_pill(name: str, on: bool) -> Image.Image:
    c = Canvas(64, 40, 4)
    box, r = (2.0, 1.8, 62.0, 38.2), 7.0

    def inner_glow(cc, fm):
        inner = m_rr(cc, inset_box(box, 1.6), max(0.1, r - 1.6))
        deep = m_rr(cc, inset_box(box, 5.2), max(0.1, r - 5.2))
        band = blur_mask(np.clip(inner - deep, 0.0, 1.0), 1.1, cc.ss) * inner
        cc.paint(band, "#ffc25a", 0.30)

    if not on:
        fill = [(0.0, "#1e383c"), (0.14, "#162d31"), (0.24, "#12262a"),
                (0.82, "#112327"), (0.94, "#0d1c1f"), (1.0, "#0a1719")]
        border = [(0.0, "#5b888a"), (0.35, "#3f6568"), (0.70, "#35575a"), (1.0, "#284649")]
        top_hi = ("#d0f2ee", 0.13, 1.6, 0.38)
        top_soft = ("#9bd6cf", 0.04, 3.0, 1.0)
        bottom_lo = ("#010405", 0.42, 2.4, 0.8)
        shadow = (1.3, 1.3, "#010405", 0.46)
        glow = None
        fill_alpha = 0.93
        contour_rgb, contour_alpha = "#020708", 0.68
        extra = None
        bg_hint = "#04090a"
    else:
        fill = [(0.0, "#6b4a20"), (0.12, "#573c1a"), (0.22, "#453016"), (0.28, "#3c2a13"),
                (0.82, "#362511"), (0.94, "#2d1f0e"), (1.0, "#24170a")]
        border = [(0.0, "#ffe5ab"), (0.28, "#ffd07e"), (0.58, "#f6b856"), (0.82, "#e7a043"), (1.0, "#c88630")]
        top_hi = ("#fff2ce", 0.34, 1.7, 0.38)
        top_soft = ("#ffd48a", 0.10, 3.0, 1.0)
        bottom_lo = ("#3a1f06", 0.45, 2.2, 0.8)
        shadow = (1.3, 1.4, "#010405", 0.52)
        glow = (0.45, 1.5, "#ffb44a", 0.20)
        fill_alpha = 0.97
        contour_rgb, contour_alpha = "#3a220a", 0.75
        extra = inner_glow
        bg_hint = "#0a0805"
    paint_rounded(c, box=box, r=r, fill=fill, fill_alpha=fill_alpha,
                  border_w=1.8, border=border,
                  contour_w=0.8, contour_rgb=contour_rgb, contour_alpha=contour_alpha,
                  top_hi=top_hi, top_soft=top_soft, bottom_lo=bottom_lo,
                  shadow=shadow, glow=glow, extra=extra)
    return finish(c, name, margin=10, bg_hint=bg_hint)


def build_slot() -> Image.Image:
    c = Canvas(64, 64, 4)
    box, r = (2.0, 2.0, 62.0, 62.0), 7.0
    fill = [(0.0, "#2c4e52"), (0.09, "#223f43"), (0.18, "#1a3438"), (0.26, "#172f33"),
            (0.82, "#162d31"), (0.94, "#112428"), (1.0, "#0c1c1f")]
    border = [(0.0, "#82b3b2"), (0.22, "#5d8c8e"), (0.55, "#446e71"), (0.80, "#3a6164"), (1.0, "#2a4a4d")]
    paint_rounded(c, box=box, r=r, fill=fill, fill_alpha=0.96,
                  border_w=1.8, border=border,
                  contour_w=0.9, contour_rgb="#020708", contour_alpha=0.78,
                  top_hi=("#def9f4", 0.22, 1.8, 0.42),
                  top_soft=("#9bd6cf", 0.07, 3.6, 1.2),
                  bottom_lo=("#010405", 0.52, 2.8, 0.9),
                  shadow=(1.6, 1.5, "#010405", 0.56),
                  sheens=[((box[0] + 2.8, box[1] + 3.2, 9.5), "#dcf7f2", 0.13, 2.2)])
    return finish(c, "slot.png", margin=10, bg_hint="#040a0b")


def build_keycap() -> Image.Image:
    c = Canvas(36, 36, 6)
    box, r = (2.0, 2.0, 34.0, 33.0), 7.0

    def lip(cc, fm):
        # 底部厚边（键帽侧面）+ 侧面顶缘细高光；全部位于底部 margin(10px) 条带与角块内
        ys = cc.ys()
        lip_top = 26.6
        lipmask = np.clip((ys - lip_top) / 0.8, 0.0, 1.0)[:, None] * fm
        lipmask = np.broadcast_to(lipmask, fm.shape).astype(np.float32)
        cc.paint(lipmask, vgrad(cc, lip_top, 33.0, [(0.0, "#0d1e21"), (0.45, "#0a181b"), (1.0, "#071214")]), 0.96)
        # 侧面顶缘的受光细线
        line = np.exp(-((ys - lip_top - 0.2) / 0.55) ** 2)[:, None] * fm
        cc.paint(np.broadcast_to(line, fm.shape), "#8fc2bf", 0.42)
        # 顶部面板下缘的暗压线，强调台阶
        shade = np.exp(-((ys - (lip_top - 1.0)) / 0.9) ** 2)[:, None] * fm
        cc.paint(np.broadcast_to(shade, fm.shape), "#061113", 0.35)

    fill = [(0.0, "#3b6165"), (0.10, "#2e4f53"), (0.20, "#264549"), (0.28, "#213e42"),
            (0.68, "#1c363a"), (0.78, "#152b2f"), (0.84, "#0c1c1f"), (1.0, "#071214")]
    border = [(0.0, "#a9d9d6"), (0.22, "#7fb0b0"), (0.52, "#578588"), (0.72, "#3d6669"),
              (0.82, "#254548"), (1.0, "#1b3538")]
    paint_rounded(c, box=box, r=r, fill=fill, fill_alpha=1.0,
                  border_w=1.8, border=border,
                  contour_w=0.85, contour_rgb="#020809", contour_alpha=0.85,
                  top_hi=("#e8fcf8", 0.34, 1.5, 0.36),
                  top_soft=("#9bd6cf", 0.09, 3.0, 1.0),
                  shadow=(1.7, 1.3, "#010405", 0.58),
                  sheens=[((box[0] + 2.8, box[1] + 3.2, 8.0), "#e6fbf7", 0.20, 2.2)],
                  extra=lip)
    return finish(c, "keycap.png", margin=10, bg_hint="#04090a")


def build_bars():
    # ---- bar_bg 16×16 ----
    c = Canvas(16, 16, 8)
    box, r = (0.6, 0.6, 15.4, 15.4), 5.0

    def tray_shadow(cc, fm):
        inner = m_rr(cc, inset_box(box, 1.3), max(0.1, r - 1.3))
        band = blur_mask(np.clip(inner - shift_mask(inner, 0, 2.2 * cc.ss), 0.0, 1.0), 0.5, cc.ss) * inner
        cc.paint(band, "#010304", 0.62)
        bot = blur_mask(np.clip(inner - shift_mask(inner, 0, -0.9 * cc.ss), 0.0, 1.0), 0.35, cc.ss) * inner
        cc.paint(bot, "#7fb0ad", 0.16)

    paint_rounded(c, box=box, r=r,
                  fill=[(0.0, "#14282b"), (0.30, "#0e1c1f"), (0.72, "#102124"), (1.0, "#13272a")],
                  fill_alpha=0.98,
                  border_w=1.3, border=[(0.0, "#79aaaa"), (0.30, "#4f7e80"), (0.65, "#365d60"), (1.0, "#274649")],
                  contour_w=0.55, contour_rgb="#020607", contour_alpha=0.75,
                  shadow=(0.9, 0.8, "#010405", 0.42), extra=tray_shadow)
    finish(c, "bar_bg.png", bg_hint="#04090a")

# ---- bar_fill 16×16：纯白 255,255,255 + 圆角 alpha，约 1px 透明边距 ----
    c2 = Canvas(16, 16, 8)
    fm = m_rr(c2, (1.5, 1.5, 14.5, 14.5), 4.2)
    a = np.clip(fm, 0.0, 1.0)
    h, w = c2.h, c2.w
    # 在最终分辨率用解析 SDF 生成圆角 alpha（RGB 恒为 255,255,255；约 1px 透明边距）
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    px, py = xx + 0.5, yy + 0.5
    x0, y0, x1, y1, rad = 1.0, 1.0, 15.0, 15.0, 4.3
    cx = np.clip(px, x0 + rad, x1 - rad)
    cy = np.clip(py, y0 + rad, y1 - rad)
    dist = np.sqrt((px - cx) ** 2 + (py - cy) ** 2) - rad
    alpha = np.clip(0.5 - dist, 0.0, 1.0)  # 1px 抗锯齿过渡，外缘透明
    arr = np.zeros((h, w, 4), dtype=np.uint8)
    arr[..., :3] = 255
    arr[..., 3] = np.rint(np.clip(alpha, 0, 1) * 255).astype(np.uint8)
    Image.fromarray(arr, "RGBA").save(UI_DIR / "bar_fill.png", optimize=True)

    # ---- white.png 8×8 纯白不透明 ----
    Image.fromarray(np.full((8, 8, 4), 255, dtype=np.uint8), "RGBA").save(UI_DIR / "white.png", optimize=True)


def build_hazard() -> Image.Image:
    c = Canvas(512, 16, 4)
    xs, ys = c.xs(), c.ys()
    rng = np.random.default_rng(SEED + 31)

    # 周期 32px，512=16 个周期，且 x+y 的相位在 x=0/512 处连续 → 横向无缝平铺
    s = (xs[None, :] + ys[:, None]) % 32.0
    stripes = (s < 16.2).astype(np.float32)

    # 行向明暗：顶部受光、底部压暗
    top_l = np.exp(-((ys - 1.6) / 2.2) ** 2)
    bottom_d = smoothstep(10.2, 16.0, ys)

    dark_rows = np.clip(C("#151c1c")[None, :] * (1.0 - 0.30 * bottom_d)[:, None] + 0.06 * top_l[:, None], 0.0, 1.0)
    yel_base = C("#efad46")
    yel_rows = np.clip(yel_base[None, :] * (1.0 - 0.34 * bottom_d)[:, None] + np.array([0.16, 0.12, 0.06], np.float32)[None, :] * top_l[:, None], 0.0, 1.0)

    c.paint(1.0, dark_rows)
    c.paint(stripes, yel_rows)

    # 轻微磨损：划痕 / 掉漆斑点（避开 x 两端，保证平铺接缝干净）
    scuffs = Image.new("L", (c.W, c.H), 0)
    d = ImageDraw.Draw(scuffs)
    ss = c.ss
    for _ in range(34):
        x = rng.uniform(7, 505)
        y = rng.uniform(2.5, 13.5)
        ln = rng.uniform(2.5, 11.0)
        ang = rng.uniform(-0.35, 0.35)
        d.line([((x) * ss, y * ss), ((x + math.cos(ang) * ln) * ss, (y + math.sin(ang) * ln) * ss)],
               fill=255, width=max(1, int(round(rng.uniform(0.55, 1.25) * ss))))
    for _ in range(18):
        x = rng.uniform(7, 505)
        y = rng.uniform(2.5, 13.5)
        rx = rng.uniform(0.5, 1.5)
        ry = rng.uniform(0.4, 1.0)
        d.ellipse(((x - rx) * ss, (y - ry) * ss, (x + rx) * ss, (y + ry) * ss), fill=255)
    sm = np.asarray(scuffs, dtype=np.float32) / 255.0
    # 一部分磨痕压暗、一部分提亮
    wear_dark = sm * stripes * 0.38
    c.paint(wear_dark, "#7a5220", 1.0)
    wear_light = sm * (1.0 - stripes) * 0.30
    c.paint(wear_light, "#ffdd9a", 1.0)
    # 黄色漆面上少量露底刮擦
    chip = blur_mask(sm, 0.2, c.ss) * stripes
    c.paint(np.clip(chip - 0.55, 0, 1) * 1.8, "#5e4520", 0.55)

    # 上下边缘收口：顶部细高光 + 底部暗边（圆角不适用，保持直边可平铺）
    c.paint(np.clip(1.0 - ys / 0.85, 0, 1)[:, None] * np.ones((1, c.W), np.float32), "#fff1c8", 0.38)
    c.paint(smoothstep(15.0, 16.0, ys)[:, None] * np.ones((1, c.W), np.float32), "#050909", 0.62)
    c.paint(np.clip(1.0 - ys / 0.42, 0, 1)[:, None] * np.ones((1, c.W), np.float32), "#060b0c", 0.55)

    rgba = c.to_rgba("#151c1c")
    rgba[..., 3] = 1.0  # 不透明
    rgba[..., :3] = np.clip(rgba[..., :3], 0.0, 1.0)
    im = quantize(rgba)
    im.save(UI_DIR / "hazard_strip.png", optimize=True)
    return im


def build_crosshair(name: str, rgb: str, ss: int = 6) -> Image.Image:
    c = Canvas(40, 40, ss)
    cx = cy = 20.0
    dark = "#061012"

    # 外圈细环：亮环 r=13.8 ±0.9，暗描边 ±1.0 额外
    dark_parts = [
        m_ring(c, cx, cy, 13.8 + 0.9 + 1.0, 13.8 - 0.9 - 1.0),
        m_ellipse(c, cx, cy, 3.75, 3.75),
    ]
    bright_parts = [
        m_ring(c, cx, cy, 13.8 + 0.9, 13.8 - 0.9),
        m_ellipse(c, cx, cy, 2.05, 2.05),
    ]
    # 四段短线（圆头）：亮段半径 5.6..16.6，粗 2.4；暗描边粗 4.4、半径 5.15..17.0
    for r0, r1, half, rad in ((5.15, 17.0, 2.2, 2.2), (5.6, 16.6, 1.2, 1.2)):
        parts = dark_parts if half > 2.0 else bright_parts
        parts.append(m_rr(c, (cx - r1, cy - half, cx - r0, cy + half), rad))
        parts.append(m_rr(c, (cx + r0, cy - half, cx + r1, cy + half), rad))
        parts.append(m_rr(c, (cx - half, cy - r1, cx + half, cy - r0), rad))
        parts.append(m_rr(c, (cx - half, cy + r0, cx + half, cy + r1), rad))

    dark_mask = np.zeros((c.H, c.W), dtype=np.float32)
    for p in dark_parts:
        np.maximum(dark_mask, p, out=dark_mask)
    bright_mask = np.zeros((c.H, c.W), dtype=np.float32)
    for p in bright_parts:
        np.maximum(bright_mask, p, out=bright_mask)

    # 深色细描边（略柔化）+ 亮色主体；中心点顶部一点高光
    c.paint(blur_mask(dark_mask, 0.22, ss), dark, 0.90)
    c.paint(bright_mask, rgb, 1.0)
    if name == "crosshair.png":
        # 暖白准星：轻微竖向渐变（上亮下暖），增加质感
        ys = c.ys()
        t = np.clip((ys - 5.0) / 30.0, 0.0, 1.0)
        cols = np.stack([np.interp(t, [0, 1], [C("#fff8e8")[i], C("#eadfc4")[i]]) for i in range(3)], axis=-1)
        c.paint(bright_mask, cols, 0.55)
    else:
        ys = c.ys()
        t = np.clip((ys - 5.0) / 30.0, 0.0, 1.0)
        cols = np.stack([np.interp(t, [0, 1], [C("#ff7a64")[i], C("#ff4a3a")[i]]) for i in range(3)], axis=-1)
        c.paint(bright_mask, cols, 0.6)
    rgba = c.to_rgba(dark)
    im = quantize(rgba)
    im.save(UI_DIR / name, optimize=True)
    return im


# ---- 全屏叠加层 ----

BAYER8 = np.array([
    [0, 32, 8, 40, 2, 34, 10, 42],
    [48, 16, 56, 24, 50, 18, 58, 26],
    [12, 44, 4, 36, 14, 46, 6, 38],
    [60, 28, 52, 20, 62, 30, 54, 22],
    [3, 35, 11, 43, 1, 33, 9, 41],
    [51, 19, 59, 27, 49, 17, 57, 25],
    [15, 47, 7, 39, 13, 45, 5, 37],
    [63, 31, 55, 23, 61, 29, 53, 21],
], dtype=np.float32) / 64.0


def bayer_tile(h: int, w: int) -> np.ndarray:
    reps = ((h + 7) // 8, (w + 7) // 8)
    return np.tile(BAYER8, reps)[:h, :w]


def dither_u8(alpha: np.ndarray) -> np.ndarray:
    h, w = alpha.shape
    v = alpha * 255.0 + bayer_tile(h, w) + 0.5
    return np.clip(np.floor(v), 0, 255).astype(np.uint8)


def save_flat_rgba(name: str, rgb: np.ndarray, alpha: np.ndarray):
    """rgb: (3,) or (H,W,3) 0..1, alpha: (H,W) 0..1 → 直通 alpha PNG（alpha 用 Bayer 抖动防色带）。"""
    h, w = alpha.shape
    arr = np.empty((h, w, 4), dtype=np.uint8)
    if rgb.ndim == 1:
        arr[..., :3] = np.rint(np.clip(rgb, 0, 1) * 255).astype(np.uint8)[None, None, :]
    else:
        arr[..., :3] = np.rint(np.clip(rgb, 0, 1) * 255).astype(np.uint8)
    arr[..., 3] = dither_u8(np.clip(alpha, 0.0, 1.0))
    Image.fromarray(arr, "RGBA").save(UI_DIR / name, optimize=True)


def vignette_field():
    x = (np.arange(W, dtype=np.float32) + 0.5) / W * 2.0 - 1.0
    y = (np.arange(H, dtype=np.float32) + 0.5) / H * 2.0 - 1.0
    e = (np.abs(x)[None, :] ** 2.3 + np.abs(y)[:, None] ** 2.3) ** (1.0 / 2.3)
    return x, y, e


def build_vignettes():
    x, y, e = vignette_field()
    # 普通暗角：中心透明，四边 0.55 左右，四角略深
    a = 0.56 * smoothstep(0.30, 1.0, e)
    a = np.clip(a, 0.0, 0.60)
    save_flat_rgba("vignette.png", C("#020506"), a)

    # 受击红晕：边缘红 alpha≈0.8，中心透明；颜色由内向外由暗红→警示红
    ar = 0.82 * smoothstep(0.30, 1.02, e) ** 1.18
    ar = np.clip(ar, 0.0, 0.82)
    t = smoothstep(0.45, 1.0, e)[..., None]
    rgb = C("#b31912")[None, None, :] * (1.0 - t) + C("#ec3a2c")[None, None, :] * t
    save_flat_rgba("vignette_red.png", rgb, ar)


def build_menu_grade():
    x = (np.arange(W, dtype=np.float32) + 0.5)
    y = (np.arange(H, dtype=np.float32) + 0.5)
    _, _, e = vignette_field()

    xfade = smoothstep(520.0, 1240.0, x)          # 左侧平顶 0.92 → 右缘 0.15（1240 之后保持 0.15）
    a_left = 0.92 + (0.15 - 0.92) * xfade
    a_left = np.broadcast_to(a_left[None, :], (H, W)).copy()

    vig = 0.55 * smoothstep(0.32, 1.02, e) * 0.13   # 叠加暗角（弱权重：右缘基础 0.15 + 暗角 ≈ 0.21）
    bottom = 0.32 * smoothstep(540.0, 720.0, y)[:, None] * np.ones((1, W), np.float32)
    top = 0.08 * smoothstep(90.0, 0.0, y)[:, None] * np.ones((1, W), np.float32)

    a = 1.0 - (1.0 - a_left) * (1.0 - vig) * (1.0 - bottom) * (1.0 - top)
    a = np.clip(a, 0.0, 0.97)
    # 深黑青：左侧纯，向右下略偏青
    base = C("#040d10")
    rgb = np.broadcast_to(base[None, None, :], (H, W, 3)).copy()
    save_flat_rgba("menu_grade.png", rgb, a)
    return a


# ---- 标题字标 ----

def _text_mask_at(c: Canvas, chars, font_ss: float, xs_ss, y_ss: float, stroke_ss: int, tracking_ss: float):
    """把字串按字距逐字画进掩码。xs_ss 为每个字的笔位；返回 (mask, 实际笔位列表)。"""
    s = c.ss
    im = Image.new("L", (c.W, c.H), 0)
    d = ImageDraw.Draw(im)
    font = ImageFont.truetype(str(FONT_PATH), int(round(font_ss)))
    pen = 0.0
    for ch in chars:
        d.text((pen, y_ss), ch, font=font, fill=255, stroke_width=int(stroke_ss), stroke_fill=255)
        pen += font.getlength(ch) + tracking_ss
    return np.asarray(im, dtype=np.float32) / 255.0


def _align_mask(mask: np.ndarray, target_x0: float, target_y0: float, anchor_mask: np.ndarray | None = None):
    """把 mask 平移，使 anchor_mask（默认自身）的墨迹包围盒左上角落到 target（超采样像素）。"""
    am = mask if anchor_mask is None else anchor_mask
    ys, xs = np.nonzero(am > 0.02)
    bx0, by0 = int(xs.min()), int(ys.min())
    dx = int(round(target_x0 - bx0))
    dy = int(round(target_y0 - by0))
    out = np.zeros_like(mask)
    h, w = mask.shape
    ys0, ys1 = max(0, dy), min(h, h + dy)
    xs0, xs1 = max(0, dx), min(w, w + dx)
    out[ys0:ys1, xs0:xs1] = mask[ys0 - dy:ys1 - dy, xs0 - dx:xs1 - dx]
    return out


def build_title_logo() -> Image.Image:
    ss = 4
    c = Canvas(760, 200, ss)
    Ws, Hs = c.W, c.H
    rng = np.random.default_rng(SEED + 77)
    probe_main = ImageFont.truetype(str(FONT_PATH), 588)
    text = "僵尸危机"
    bold_ss = 20          # 5.0px 加粗（膨胀）
    outline_extra = 26    # 6.5px 深色描边
    track_ss = 112        # 28px 字距

    # 估算墨迹宽度以确定居中（稍偏左，给右侧留出压暗过渡区的余量）
    adv = [probe_main.getlength(ch) for ch in text]
    ink_w_est = sum(adv) + track_ss * (len(text) - 1) + bold_ss * 2
    ink_w_fin = ink_w_est / ss
    left_fin = max(31.0, (760.0 - ink_w_fin) * 0.5 - 6.0)
    top_fin = 9.5

    def pen_list(font_ss, track):
        f = ImageFont.truetype(str(FONT_PATH), int(round(font_ss)))
        pens = []
        p = 0.0
        for ch in text:
            pens.append(p)
            p += f.getlength(ch) + track
        return pens

    y_anchor = 40.0  # 画在画布上部，保证墨迹完整落在 3040×800 超采样画布内，再整体平移到目标位置
    # 主字：填充掩码（加粗）
    def main_mask(stroke_ss: int):
        im = Image.new("L", (Ws, Hs), 0)
        d = ImageDraw.Draw(im)
        f = ImageFont.truetype(str(FONT_PATH), 588)
        for ch, pen in zip(text, pen_list(588, track_ss)):
            d.text((pen, y_anchor), ch, font=f, fill=255, stroke_width=stroke_ss, stroke_fill=255)
        return np.asarray(im, dtype=np.float32) / 255.0

    M_raw = main_mask(bold_ss)
    O_raw = main_mask(bold_ss + outline_extra)
    tx0, ty0 = left_fin * ss, top_fin * ss
    M = _align_mask(M_raw, tx0, ty0)
    O = _align_mask(O_raw, tx0, ty0, anchor_mask=M_raw)

    # 主字墨迹包围盒
    ys, xs = np.nonzero(M > 0.02)
    main_x0, main_x1 = xs.min() / ss, (xs.max() + 1) / ss
    main_y0, main_y1 = ys.min() / ss, (ys.max() + 1) / ss
    # 每个字的墨迹区间（用于血迹定位）
    glyph_boxes = []
    for ch, pen in zip(text, pen_list(588, track_ss)):
        bb = probe_main.getbbox(ch, stroke_width=bold_ss)
        gx0 = (pen + bb[0] - (M_raw[:, :].nonzero()[1].min() if False else 0)) / ss
        glyph_boxes.append((gx0, gx0 + (bb[2] - bb[0]) / ss))
    # 用位移后的坐标修正字形区间
    raw_xs = np.nonzero(M_raw > 0.02)[1]
    shift_fin = (tx0 - raw_xs.min()) / ss
    glyph_boxes = [(a + shift_fin, b + shift_fin) for a, b in glyph_boxes]

    # 副标
    sub_text = "ZOMBIE CRISIS"
    sub_font_ss = 104     # 26px
    sub_track_ss = 44     # 11px
    sub_bold = 3
    sub_outline = 7       # 1.75px
    fsub = ImageFont.truetype(str(FONT_PATH), sub_font_ss)
    sub_adv = [fsub.getlength(ch) for ch in sub_text]
    sub_w_est = sum(sub_adv) + sub_track_ss * (len(sub_text) - 1) + sub_bold * 2
    sub_center_target = (main_x0 + main_x1) * 0.5
    sub_left_ss = int(round((sub_center_target - (sub_w_est / ss) * 0.5) * ss))
    sub_top_fin = main_y1 + 7.5

    def sub_mask(stroke_ss: int):
        im = Image.new("L", (Ws, Hs), 0)
        d = ImageDraw.Draw(im)
        pen = 0.0
        for ch in sub_text:
            d.text((pen, 170.0), ch, font=fsub, fill=255, stroke_width=int(stroke_ss), stroke_fill=255)
            pen += fsub.getlength(ch) + sub_track_ss
        return np.asarray(im, dtype=np.float32) / 255.0

    SM_raw = sub_mask(sub_bold)
    SO_raw = sub_mask(sub_bold + sub_outline)
    # 用自身包围盒左上角对齐到 (sub_left_ss, sub_top_fin*ss)
    SM = _align_mask(SM_raw, sub_left_ss, sub_top_fin * ss)
    SO = _align_mask(SO_raw, sub_left_ss, sub_top_fin * ss, anchor_mask=SM_raw)
    sy, sx = np.nonzero(SM > 0.02)
    sub_x0, sub_x1 = sx.min() / ss, (sx.max() + 1) / ss
    sub_y0, sub_y1 = sy.min() / ss, (sy.max() + 1) / ss

    # ---------------- 阴影 ----------------
    fade = c.border_fade(1.6)
    sh = blur_mask(shift_mask(O, 2.2 * ss, 11.0 * ss), 2.6, ss)
    c.paint(sh * fade, "#020708", 0.72)
    sh2 = blur_mask(shift_mask(SO, 1.8 * ss, 7.0 * ss), 1.8, ss)
    c.paint(sh2 * fade, "#020708", 0.70)
    sh3 = blur_mask(shift_mask(M, 1.2 * ss, 7.0 * ss), 2.2, ss)
    c.paint(sh3 * fade, "#020708", 0.35)

    # ---------------- 深色描边（带极轻的上下明暗） ----------------
    out_grad = vgrad(c, main_y0, main_y1, [(0.0, "#102426"), (0.35, "#0a1819"), (0.75, "#061011"), (1.0, "#040b0c")])
    c.paint(O, out_grad, 1.0)
    c.paint(SO, vgrad(c, sub_y0, sub_y1, [(0.0, "#0d1e20"), (1.0, "#050d0f")]), 1.0)

    # ---------------- 主字填充：暖白 → 暖金 → 琥珀 ----------------
    grad = vgrad(c, main_y0, main_y1, [
        (0.00, "#fff6da"),
        (0.10, "#ffeab6"),
        (0.24, "#ffdb90"),
        (0.42, "#ffc66a"),
        (0.60, "#fbb24c"),
        (0.78, "#eb9c35"),
        (0.91, "#d88729"),
        (1.00, "#c17520"),
    ])
    c.paint(M, grad, 1.0)

    # 字面内：顶部边缘高光 & 底部边缘暗部（轻微斜面）
    hi_band = blur_mask(np.clip(M - shift_mask(M, 0, 2.8 * ss), 0.0, 1.0), 0.45, ss)
    c.paint(hi_band, "#fffbe9", 0.72)
    hi_soft = blur_mask(np.clip(M - shift_mask(M, 0, 6.5 * ss), 0.0, 1.0), 1.8, ss)
    c.paint(hi_soft, "#fff3cc", 0.20)
    lo_band = blur_mask(np.clip(M - shift_mask(M, 0, -3.0 * ss), 0.0, 1.0), 0.55, ss)
    c.paint(lo_band, "#8a4712", 0.50)
    lo_soft = blur_mask(np.clip(M - shift_mask(M, 0, -7.0 * ss), 0.0, 1.0), 2.0, ss)
    c.paint(lo_soft, "#a75a1a", 0.22)

    # 字面中段微弱的竖向内反光（只落在字内，保持干净）
    xs_grid, ys_grid = c.xs(), c.ys()
    sheen = np.exp(-((ys_grid[:, None] - (main_y0 + 22.0)) / 11.0) ** 2) * M
    c.paint(sheen, "#fff6dc", 0.10)

    # ---------------- 副标填充 ----------------
    c.paint(SM, vgrad(c, sub_y0, sub_y1, [(0.0, "#fff7e6"), (0.45, "#f2ead8"), (1.0, "#cfc5ab")]), 1.0)
    c.paint(blur_mask(np.clip(SM - shift_mask(SM, 0, 1.4 * ss), 0.0, 1.0), 0.3, ss), "#ffffff", 0.42)

    # ---------------- 副标两侧装饰线与菱形 ----------------
    mid_y = (sub_y0 + sub_y1) * 0.5
    gap = 16.0
    lx0, lx1 = 58.0, sub_x0 - gap
    rx0, rx1 = sub_x1 + gap, 704.0
    for (a0, a1, flip) in ((lx0, lx1, False), (rx0, rx1, True)):
        if a1 - a0 < 12:
            continue
        tline = m_rr(c, (a0, mid_y - 0.75, a1, mid_y + 0.75), 0.75)
        xs_ = c.xs()
        if not flip:
            alpha_line = smoothstep(a0, a0 + 26.0, xs_) * (0.25 + 0.65 * smoothstep(a0, a1, xs_))
        else:
            alpha_line = smoothstep(a1, a1 - 26.0, xs_) * (0.25 + 0.65 * smoothstep(a1, a0, xs_))
        alpha_line = np.clip(alpha_line, 0.0, 1.0)[None, :]
        c.paint(tline, "#ffc25a", alpha_line)
        # 菱形点缀（靠文字一侧）
        dcx = a1 - (2.0 if not flip else 2.0)
        if flip:
            dcx = a0 + 2.0
        dm = m_poly(c, [(dcx, mid_y - 3.6), (dcx + 3.6, mid_y), (dcx, mid_y + 3.6), (dcx - 3.6, mid_y)])
        c.paint(dm, "#ffc25a", 0.90)

    # ---------------- 轻微磨损：边缘小缺口 + 字面细刮痕 ----------------
    eroded = M * shift_mask(M, 7 * ss, 0) * shift_mask(M, -7 * ss, 0) * shift_mask(M, 0, 7 * ss) * shift_mask(M, 0, -7 * ss)
    edge = np.clip(M - eroded, 0.0, 1.0)
    ey, ex = np.nonzero((edge > 0.6) & (M > 0.85))
    if len(ex):
        picks = rng.choice(len(ex), size=min(9, len(ex)), replace=False)
        wear = Image.new("L", (Ws, Hs), 0)
        dw = ImageDraw.Draw(wear)
        for i in picks:
            px_, py_ = ex[i] / ss, ey[i] / ss
            rr = rng.uniform(0.5, 1.3)
            dw.ellipse(((px_ - rr) * ss, (py_ - rr * 0.8) * ss, (px_ + rr) * ss, (py_ + rr * 0.8) * ss), fill=255)
        wm = np.asarray(wear, dtype=np.float32) / 255.0
        c.paint(wm * M, "#0a1718", 0.76)

    # 细刮痕（浅色/深色各几条，限制在字面内）
    scratch_light = Image.new("L", (Ws, Hs), 0)
    dl = ImageDraw.Draw(scratch_light)
    scratch_dark = Image.new("L", (Ws, Hs), 0)
    dd = ImageDraw.Draw(scratch_dark)
    for _ in range(7):
        gx0, gx1 = glyph_boxes[int(rng.integers(0, 4))]
        x = rng.uniform(gx0 + 14, gx1 - 16)
        y = rng.uniform(main_y0 + 16, main_y1 - 18)
        ln = rng.uniform(10.0, 30.0)
        ang = rng.uniform(-0.32, -0.06)
        dl.line([(x * ss, y * ss), ((x + math.cos(ang) * ln) * ss, (y + math.sin(ang) * ln) * ss)],
                fill=255, width=max(1, int(round(rng.uniform(0.55, 1.0) * ss))))
    for _ in range(5):
        gx0, gx1 = glyph_boxes[int(rng.integers(0, 4))]
        x = rng.uniform(gx0 + 14, gx1 - 16)
        y = rng.uniform(main_y0 + 20, main_y1 - 20)
        ln = rng.uniform(7.0, 20.0)
        ang = rng.uniform(-0.25, 0.15)
        dd.line([(x * ss, y * ss), ((x + math.cos(ang) * ln) * ss, (y + math.sin(ang) * ln) * ss)],
                fill=255, width=max(1, int(round(rng.uniform(0.5, 0.9) * ss))))
    c.paint(blur_mask(np.asarray(scratch_light, dtype=np.float32) / 255.0, 0.16, ss) * M, "#fff5d8", 0.30)
    c.paint(blur_mask(np.asarray(scratch_dark, dtype=np.float32) / 255.0, 0.16, ss) * M, "#7e4314", 0.36)

    # ---------------- 血迹点缀（克制：3 处垂滴 + 少量飞溅，叠在描边上） ----------------
    def bottom_at(x_fin: float, y_limit: float):
        ix = int(round(x_fin * ss))
        col = M[: int(y_limit * ss), max(0, min(Ws - 1, ix))]
        idx = np.nonzero(col > 0.5)[0]
        return (idx.max() / ss) if len(idx) else None

    def make_drip(x, y_top, length, r_top, r_bot, wobble=1.2):
        im = Image.new("L", (Ws, Hs), 0)
        d = ImageDraw.Draw(im)
        n = 26
        for i in range(n + 1):
            t = i / n
            yy = y_top + (length + r_bot) * t
            xx = x + math.sin(t * math.pi * 1.2) * wobble * t
            rr = r_top * (1.0 - 0.60 * t) + r_bot * smoothstep(0.70, 0.97, t)
            d.ellipse(((xx - rr) * ss, (yy - rr) * ss, (xx + rr) * ss, (yy + rr) * ss), fill=255)
        return np.asarray(im, dtype=np.float32) / 255.0

    blood_specs = []
    # 在指定字的窗口内找最低的墨迹点（最靠近底部的笔画），挂上垂滴
    for gi, frac, ln, rt, rb, root in ((0, 0.34, 9.0, 1.7, 1.8, 2.4), (0, 0.72, 13.0, 1.8, 1.9, 2.6), (3, 0.82, 11.0, 1.8, 1.9, 2.6)):
        gx0, gx1 = glyph_boxes[gi]
        target_x = gx0 + (gx1 - gx0) * frac
        best = None
        for dx_ in range(-14, 15, 2):
            yy = bottom_at(target_x + dx_, main_y1 - 2.0)
            if yy is not None and (best is None or yy > best[0]):
                best = (yy, target_x + dx_)
        if best is not None:
            blood_specs.append(("drip", best[1], best[0], ln, rt, rb, root))

    # 飞溅小点（位于主字右下方 / 机字旁）
    gx0, gx1 = glyph_boxes[3]
    for (dx_, dy_, rr) in ((gx1 - 8.0, main_y1 + 5.0, 1.7), (gx1 + 4.0, main_y1 + 10.0, 1.3), (gx1 - 18.0, main_y1 + 11.0, 1.1)):
        blood_specs.append(("dot", dx_, dy_, rr, 0.0, 0.0, 0.0))

    # 先画深色边缘，再画红色主体与高光；裁到画布内
    blood_fill = Image.new("L", (Ws, Hs), 0)
    blood_edge = Image.new("L", (Ws, Hs), 0)
    bf = ImageDraw.Draw(blood_fill)
    be = ImageDraw.Draw(blood_edge)
    for spec in blood_specs:
        if spec[0] == "drip":
            _, x, y_edge, ln, rt, rb, root = spec
            # 扁平的根部压住笔画下缘，使血滴与字连接自然（避免"图钉"感）
            for d_, grow, target in ((be, 1.5, "edge"), (bf, 0.0, "fill")):
                rx = root * 1.7 + grow
                ry = root * 0.55 + grow
                d_.ellipse(((x - rx) * ss, (y_edge - ry - 0.6) * ss, (x + rx) * ss, (y_edge + ry) * ss), fill=255)
            # 垂滴主体
            m_drip = make_drip(x, y_edge + 1.0, ln, rt, rb)
            core = np.asarray(Image.fromarray(np.clip(m_drip * 255, 0, 255).astype(np.uint8), "L").filter(ImageFilter.MaxFilter(3)), dtype=np.float32) / 255.0
            # 用膨胀近似描边（更稳定）
            dil = np.asarray(Image.fromarray(np.clip(m_drip * 255, 0, 255).astype(np.uint8), "L").filter(ImageFilter.MaxFilter(int(round(1.6 * 2 * ss)) | 1)), dtype=np.float32) / 255.0
            bf_np = np.maximum(np.asarray(blood_fill, dtype=np.float32) / 255.0, m_drip)
            be_np = np.maximum(np.asarray(blood_edge, dtype=np.float32) / 255.0, dil)
            blood_fill = Image.fromarray(np.clip(bf_np * 255, 0, 255).astype(np.uint8), "L")
            blood_edge = Image.fromarray(np.clip(be_np * 255, 0, 255).astype(np.uint8), "L")
            bf = ImageDraw.Draw(blood_fill)
            be = ImageDraw.Draw(blood_edge)
        else:
            _, x, y, rr, _, _, _ = spec
            for d_, grow in ((be, 1.2), (bf, 0.0)):
                d_.ellipse(((x - rr - grow) * ss, (y - rr * 0.9 - grow) * ss, (x + rr + grow) * ss, (y + rr * 0.9 + grow) * ss), fill=255)
            # 一点拖尾
            for d_, grow in ((be, 1.2), (bf, 0.0)):
                d_.ellipse(((x - rr * 0.6 - grow) * ss, (y - rr * 2.4 - grow) * ss, (x + rr * 0.2 + grow) * ss, (y - rr * 0.4 + grow) * ss), fill=255)

    bf_np = np.asarray(blood_fill, dtype=np.float32) / 255.0
    be_np = np.asarray(blood_edge, dtype=np.float32) / 255.0
    # 描边只保留在血滴外侧
    edge_only = np.clip(be_np - bf_np, 0.0, 1.0)
    c.paint(edge_only, "#1c0706", 0.92)
    blood_grad = vgrad(c, main_y1 - 4.0, main_y1 + 18.0, [(0.0, "#cc2f23"), (0.45, "#a81c17"), (1.0, "#7c110e")])
    c.paint(bf_np, blood_grad, 0.93)
    # 血滴高光小点
    hi_dots = Image.new("L", (Ws, Hs), 0)
    hd = ImageDraw.Draw(hi_dots)
    for spec in blood_specs:
        if spec[0] == "drip":
            _, x, y_edge, ln, rt, rb, root = spec
            yy = y_edge + 1.0 + (ln + rb) * 0.78
            hd.ellipse(((x - rb * 0.45) * ss, (yy - rb * 0.55) * ss, (x + rb * 0.15) * ss, (yy - rb * 0.05) * ss), fill=255)
    c.paint(np.asarray(hi_dots, dtype=np.float32) / 255.0, "#ff9a80", 0.45)

    rgba = c.to_rgba("#061011")
    im = quantize(rgba)
    UI_DIR.mkdir(parents=True, exist_ok=True)
    im.save(UI_DIR / "title_logo.png", optimize=True)
    info = dict(main_bbox=(round(float(main_x0), 1), round(float(main_y0), 1), round(float(main_x1), 1), round(float(main_y1), 1)),
                sub_bbox=(round(float(sub_x0), 1), round(float(sub_y0), 1), round(float(sub_x1), 1), round(float(sub_y1), 1)),
                glyph_boxes=[(round(a, 1), round(b, 1)) for a, b in glyph_boxes])
    return im, info


# ============================================================================
# 预览拼图：九宫格合成器 + 主菜单实景 + 资源清单
# ============================================================================

_FONT_CACHE: dict = {}


def F(size: float):
    key = int(round(size))
    if key not in _FONT_CACHE:
        _FONT_CACHE[key] = ImageFont.truetype(str(FONT_PATH), key)
    return _FONT_CACHE[key]


def parse_col(c):
    if isinstance(c, str):
        h = c.lstrip("#")
        if len(h) == 6:
            return (int(h[0:2], 16), int(h[2:4], 16), int(h[4:6], 16))
        if len(h) == 8:
            return (int(h[0:2], 16), int(h[2:4], 16), int(h[4:6], 16), int(h[6:8], 16))
    return tuple(c)


def text_w(s: str, size: float, tracking: float = 0.0, bold: int = 0) -> float:
    f = F(size)
    if tracking:
        return sum(f.getlength(ch) for ch in s) + tracking * (len(s) - 1) + (bold if bold else 0)
    return f.getlength(s) + (bold if bold else 0)


def draw_text(d: ImageDraw.ImageDraw, x, y, s, size, color, anchor="la", bold=0, tracking=0.0):
    """在 RGB 画布上绘制文字（支持字距与伪装粗体）。anchor: l/m/r + a/m/s/b。"""
    f = F(size)
    col = parse_col(color)
    if not tracking:
        d.text((x, y), s, font=f, fill=col, anchor=anchor, stroke_width=bold if bold else 0,
               stroke_fill=col if bold else None)
        return
    tw = sum(f.getlength(ch) for ch in s) + tracking * (len(s) - 1) + (bold if bold else 0)
    px = x
    if anchor[0] == "m":
        px = x - tw * 0.5
    elif anchor[0] == "r":
        px = x - tw
    asc, desc = f.getmetrics()
    if anchor[1] == "a":
        base = y + asc
    elif anchor[1] == "m":
        base = y + (asc - desc) * 0.5
    elif anchor[1] == "s":
        base = y
    else:  # 'b'
        base = y - desc
    for ch in s:
        d.text((px, base), ch, font=f, fill=col, anchor="ls", stroke_width=bold if bold else 0,
               stroke_fill=col if bold else None)
        px += f.getlength(ch) + tracking


def paste_rgba(base: Image.Image, im: Image.Image, x, y):
    """把直通 alpha 的 RGBA 贴到不透明 RGB 画布（source-over）。"""
    im = im.convert("RGBA")
    base.paste(im, (int(round(x)), int(round(y))), im.getchannel("A"))


def nine_patch(tex: Image.Image, w: int, h: int, margin: int) -> Image.Image:
    """与引擎 nine_patch.h 同语义：角块 1:1 固定；边块单轴拉伸；中心双轴拉伸。"""
    tex = tex.convert("RGBA")
    tw, th = tex.size
    ml = mt = mr = mb = float(margin)
    if ml + mr > w:
        k = w / (ml + mr)
        ml *= k
        mr *= k
    if mt + mb > h:
        k = h / (mt + mb)
        mt *= k
        mb *= k
    xs_d = [0, int(round(ml)), w - int(round(mr)), w]
    ys_d = [0, int(round(mt)), h - int(round(mb)), h]
    xs_s = [0, margin, tw - margin, tw]
    ys_s = [0, margin, th - margin, th]
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    for r in range(3):
        for c in range(3):
            sx0, sx1 = xs_s[c], xs_s[c + 1]
            sy0, sy1 = ys_s[r], ys_s[r + 1]
            dx0, dx1 = xs_d[c], xs_d[c + 1]
            dy0, dy1 = ys_d[r], ys_d[r + 1]
            if dx1 <= dx0 or dy1 <= dy0 or sx1 <= sx0 or sy1 <= sy0:
                continue
            crop = tex.crop((sx0, sy0, sx1, sy1))
            dw, dh = dx1 - dx0, dy1 - dy0
            if dw != crop.width or dh != crop.height:
                crop = crop.resize((dw, dh), Image.Resampling.BILINEAR)
            out.paste(crop, (dx0, dy0))
    return out


def stretch(tex: Image.Image, w: int, h: int) -> Image.Image:
    """引擎普通 ui.Image（无 margin）：整张纹理线性拉伸。"""
    if tex.size == (w, h):
        return tex.convert("RGBA")
    return tex.convert("RGBA").resize((w, h), Image.Resampling.BILINEAR)


def tint_white(tex: Image.Image, rgb) -> Image.Image:
    """对纯白贴图做 modulate（乘积），用于 bar_fill 上色。"""
    a = np.asarray(tex.convert("RGBA"), dtype=np.float32) / 255.0
    c = np.asarray(rgb, dtype=np.float32)
    a[..., :3] *= c[None, None, :]
    return Image.fromarray(np.rint(np.clip(a, 0, 1) * 255).astype(np.uint8), "RGBA")


def paste_bar(base: Image.Image, assets: dict, x: int, y: int, w: int, h: int, frac: float, rgb):
    bg = stretch(assets["bar_bg"], w, h)
    paste_rgba(base, bg, x, y)
    fw = max(1, int(round(w * frac)))
    fill = tint_white(stretch(assets["bar_fill"], fw, h), rgb)
    paste_rgba(base, fill, x, y)


def validate_nine_patch(path: Path, margin: int) -> dict:
    """逐像素校验：边带沿拉伸轴恒定、中心单色、边带↔中心与圆角↔边带交界无差。"""
    arr = np.asarray(Image.open(path).convert("RGBA"), dtype=np.int32)
    h, w = arr.shape[:2]
    m = margin
    res = {}
    res["top_strip_x"] = int(np.abs(arr[:m, m:w - m] - arr[:m, m:m + 1]).max())
    res["bottom_strip_x"] = int(np.abs(arr[h - m:, m:w - m] - arr[h - m:, m:m + 1]).max())
    res["left_strip_y"] = int(np.abs(arr[m:h - m, :m] - arr[m:m + 1, :m]).max())
    res["right_strip_y"] = int(np.abs(arr[m:h - m, w - m:] - arr[m:m + 1, w - m:]).max())
    res["center_uniform"] = int(np.abs(arr[m:h - m, m:w - m] - arr[m, m]).max())
    res["weld_tl"] = int(np.abs(arr[:m, m - 2:m] - arr[:m, m:m + 1]).max())
    res["weld_tr"] = int(np.abs(arr[:m, w - m:w - m + 2] - arr[:m, w - m:w - m + 1]).max())
    res["weld_bl"] = int(np.abs(arr[h - m:, m - 2:m] - arr[h - m:, m:m + 1]).max())
    res["weld_br"] = int(np.abs(arr[h - m:, w - m:w - m + 2] - arr[h - m:, w - m:w - m + 1]).max())
    res["weld_lt"] = int(np.abs(arr[m - 2:m, :m] - arr[m:m + 1, :m]).max())
    res["weld_lb"] = int(np.abs(arr[h - m:h - m + 2, :m] - arr[h - m:h - m + 1, :m]).max())
    res["weld_rt"] = int(np.abs(arr[m - 2:m, w - m:] - arr[m:m + 1, w - m:]).max())
    res["weld_rb"] = int(np.abs(arr[h - m:h - m + 2, w - m:] - arr[h - m:h - m + 1, w - m:]).max())
    res["max"] = max(res.values())
    return res


# ----------------------------------------------------------------------------
# 主菜单实景模拟（背景取景与 menu-dev 对齐）
# ----------------------------------------------------------------------------

BG_CROP = (700, 350, 2300, 1250)  # park_bg.png 上的取景框；×0.8 → 1280×720


def fallback_night_bg() -> Image.Image:
    """park_bg 缺失时的程序化夜景回退（深青夜色调 + 道路 + 灯位）。"""
    w, h = 1280, 720
    xs = np.arange(w, dtype=np.float32)[None, :]
    ys = np.arange(h, dtype=np.float32)[:, None]
    base = C("#16292b")[None, None, :] * np.ones((h, w, 1), np.float32)
    road = smoothstep(470, 500, ys) * (1.0 - smoothstep(700, 730, ys))
    base = base * (1 - road[..., None] * 0.4) + C("#23393b")[None, None, :] * (road[..., None] * 0.4)
    wh = smoothstep(120, 140, xs) * (1 - smoothstep(760, 790, xs)) * smoothstep(90, 110, ys) * (1 - smoothstep(400, 430, ys))
    base = base * (1 - wh[..., None] * 0.5) + C("#2c4647")[None, None, :] * (wh[..., None] * 0.5)
    for (lx, ly, lr, inten) in ((250, 180, 190, 0.5), (640, 240, 230, 0.45), (1080, 160, 260, 0.5), (900, 540, 220, 0.35)):
        g = np.exp(-(((xs - lx) / lr) ** 2 + ((ys - ly) / lr) ** 2) * 2.2)
        base = base + g[..., None] * C("#f0b04a")[None, None, :] * inten
    rng = np.random.default_rng(SEED + 5)
    base += rng.normal(0.0, 0.008, (h, w, 1)).astype(np.float32)
    return Image.fromarray(np.rint(np.clip(base, 0, 1) * 255).astype(np.uint8), "RGB")


def load_menu_bg():
    """返回 (1280×720 RGB, 说明文字, 是否占位/回退)。"""
    p = MAP_DIR / "park_bg.png"
    try:
        im = Image.open(p).convert("RGB")
        if im.width >= BG_CROP[2] and im.height >= BG_CROP[3]:
            crop = im.crop(BG_CROP).resize((W, H), Image.Resampling.LANCZOS)
            placeholder = p.stat().st_size < 400_000
            note = "park_bg 当前为占位图，地图重绘后重跑 gen_ui.py 自动刷新" if placeholder else "park_bg.png 实时取景"
            return crop, note, placeholder
    except Exception:
        pass
    return fallback_night_bg(), "park_bg.png 缺失：已回退程序化夜景", True


def build_menu_scene(assets: dict):
    bg, bg_note, is_placeholder = load_menu_bg()
    scene = bg.copy()
    d = ImageDraw.Draw(scene)

    # 1) 菜单压暗层
    paste_rgba(scene, Image.open(UI_DIR / "menu_grade.png"), 0, 0)

    # 2) 标题字标 1:1 @ (44, 48)
    paste_rgba(scene, Image.open(UI_DIR / "title_logo.png"), 44, 48)

    # 3) 小标语
    d.rectangle((66, 261, 68, 277), fill=parse_col("#ffc25a"))
    draw_text(d, 80, 257, "夜色已深 · 尸潮将至", 17, "#e9dfc8", anchor="la", tracking=1.4)

    # 4) 琥珀主按钮 470×64（margin 12）—— menu-dev 实际尺寸
    cta = nine_patch(assets["button_amber"], 470, 64, 12)
    paste_rgba(scene, cta, 64, 286)
    draw_text(d, 100, 318, "开始生存", 27, "#1b1309", anchor="lm", bold=1, tracking=1.5)
    draw_text(d, 500, 318, "→", 29, "#1b1309", anchor="rm", bold=1)

    # 5) 四档难度胶囊 110×40（margin 10）
    pills = [("入门", False), ("进阶", False), ("专家", False), ("噩梦", True)]
    for i, (label, on) in enumerate(pills):
        px = 64 + i * 120
        tex = assets["pill_on"] if on else assets["pill"]
        paste_rgba(scene, nine_patch(tex, 110, 40, 10), px, 366)
        if on:
            draw_text(d, px + 55, 386, label, 16, "#ffe4ae", anchor="mm", bold=1, tracking=1.0)
        else:
            draw_text(d, px + 55, 386, label, 16, "#d6d2c4", anchor="mm", tracking=1.0)

    # 6) 最高分 / 音量 面板 470×146（margin 14）
    paste_rgba(scene, nine_patch(assets["panel"], 470, 146, 14), 64, 424)
    draw_text(d, 90, 442, "最高分", 12.5, "#93aba8", anchor="la", tracking=1.4)
    draw_text(d, 90, 460, "1,103,589,420", 24, "#ffc25a", anchor="la", bold=1, tracking=0.4)
    vw = text_w("1,103,589,420", 24, 0.4, 1)
    draw_text(d, 90 + vw + 8, 469, "分", 13, "#cbbfa6", anchor="la")
    draw_text(d, 508, 446, "首波 82 个敌人", 12.5, "#93aba8", anchor="ra")
    draw_text(d, 508, 466, "首轮间隔 26 秒 · 逐波缩短", 12.5, "#93aba8", anchor="ra")
    d.line((90, 500, 508, 500), fill=parse_col("#2a4649"), width=1)
    # 音量条：10px 高，16px 源图整张拉伸 + bar_fill modulate
    draw_text(d, 90, 537, "音乐音量", 15, "#e6decb", anchor="lm")
    paste_bar(scene, assets, 176, 531, 170, 10, 0.78, (0.94, 0.69, 0.29))
    kx = 176 + round(170 * 0.78)
    d.ellipse((kx - 8.5, 528 - 8.5, kx + 8.5, 544 + 8.5), fill=parse_col("#071214"))
    d.ellipse((kx - 6.5, 530 - 6.5, kx + 6.5, 542 + 6.5), fill=parse_col("#ffc25a"))
    d.ellipse((kx - 3.6, 532.6 - 3.6, kx - 0.6, 535.6 - 0.6), fill=parse_col("#fff0c8"))
    draw_text(d, 362, 537, "78%", 15, "#ffc25a", anchor="lm", bold=1)
    paste_rgba(scene, nine_patch(assets["button_ghost"], 74, 36, 12), 434, 518)
    draw_text(d, 471, 536, "静音", 14, "#efe7d4", anchor="mm")

    # 7) 操作手册入口 + 键帽
    paste_rgba(scene, nine_patch(assets["button_ghost"], 190, 44, 12), 64, 590)
    draw_text(d, 92, 612, "操作手册", 16, "#f1e9d6", anchor="lm", bold=1, tracking=1.0)
    draw_text(d, 224, 612, "→", 17, "#ffc25a", anchor="rm")
    paste_rgba(scene, nine_patch(assets["keycap"], 36, 36, 10), 270, 594)
    draw_text(d, 288, 611, "H", 14, "#f2ead8", anchor="mm", bold=1)
    draw_text(d, 320, 612, "武器 · 敌人 · 操作", 13, "#9fb5b2", anchor="lm", tracking=0.8)

    # 8) 底部键位提示
    caps = [("W", 36, 64), ("A", 36, 104), ("S", 36, 144), ("D", 36, 184)]
    for label, cw, cx in caps:
        paste_rgba(scene, nine_patch(assets["keycap"], cw, 36, 10), cx, 666)
        draw_text(d, cx + cw / 2, 683, label, 13, "#f2ead8", anchor="mm", bold=1)
    draw_text(d, 230, 685, "移动", 13, "#b6c6c2", anchor="lm", tracking=0.8)
    paste_rgba(scene, nine_patch(assets["keycap"], 54, 36, 10), 278, 666)
    draw_text(d, 305, 683, "LMB", 11.5, "#f2ead8", anchor="mm", bold=1, tracking=0.8)
    draw_text(d, 342, 685, "开火", 13, "#b6c6c2", anchor="lm", tracking=0.8)
    paste_rgba(scene, nine_patch(assets["keycap"], 46, 36, 10), 396, 666)
    draw_text(d, 419, 683, "Esc", 11.5, "#f2ead8", anchor="mm", bold=1, tracking=0.4)
    draw_text(d, 452, 685, "暂停", 13, "#b6c6c2", anchor="lm", tracking=0.8)

    # 9) 右上角地点铭牌（panel 196×84 + hazard 152×10，压住地图招牌保证干净可读）
    paste_rgba(scene, nine_patch(assets["panel"], 196, 84, 14), 1018, 28)
    d.ellipse((1040, 43, 1046, 49), fill=parse_col("#ffc25a"))
    draw_text(d, 1054, 37, "夜间物流园", 15, "#efe7d4", anchor="la", bold=1, tracking=1.8)
    draw_text(d, 1192, 42, "03", 10, AMBER, anchor="ra", bold=1, tracking=1.4)
    draw_text(d, 1040, 63, "NIGHT DEPOT · NIGHT SHIFT", 9, "#a7bab6", anchor="la", tracking=1.7)
    hazard = stretch(assets["hazard_strip"].convert("RGB"), 152, 10).convert("RGBA")
    paste_rgba(scene, hazard, 1040, 86)
    # 右下角版本
    draw_text(d, 1216, 686, "v1.0 · NIGHT SHIFT", 11, "#a2b5b1", anchor="ra", tracking=2.0)

    return scene, bg_note, is_placeholder


# ----------------------------------------------------------------------------
# 拼图版式
# ----------------------------------------------------------------------------

SHEET_W = 1600
MUTED = "#8ba5a2"
DIM = "#6d8886"
WARM = "#f2ead8"
AMBER = "#ffc25a"
AMBER_HI = "#ffd48a"
TEAL = "#7fc4be"


def sheet_bg(w: int, h: int) -> Image.Image:
    xs = np.arange(w, dtype=np.float32)[None, :]
    ys = np.arange(h, dtype=np.float32)[:, None]
    t = ys / max(1, h - 1)
    bg = C("#0f2023")[None, None, :] * (1 - t[..., None]) + C("#081214")[None, None, :] * t[..., None]
    g1 = np.exp(-(((xs - 160) / 560) ** 2 + ((ys - 60) / 420) ** 2))[..., None] * C("#1d4d4a") * 0.26
    g2 = np.exp(-(((xs - 1500) / 420) ** 2 + ((ys - 380) / 420) ** 2))[..., None] * C("#6b4a20") * 0.14
    g3 = np.exp(-(((xs - 800) / 760) ** 2 + ((ys - 1800) / 900) ** 2))[..., None] * C("#143638") * 0.16
    bg = bg + g1 + g2 + g3
    gx = (np.arange(w) % 32 == 0).astype(np.float32)
    gy = (np.arange(h) % 32 == 0).astype(np.float32)
    bg = bg + (gy[:, None] * gx[None, :])[..., None] * C("#7fb0ad") * 0.10
    return Image.fromarray(np.rint(np.clip(bg, 0, 1) * 255).astype(np.uint8), "RGB")


def sec_header(d, sheet, y: int, num: str, title: str, note: str) -> int:
    """章节标题；返回内容起始 y。"""
    d.rectangle((40, y + 4, 42, y + 20), fill=parse_col(AMBER))
    draw_text(d, 52, y + 4, num, 12, AMBER, anchor="la", bold=1, tracking=1.5)
    draw_text(d, 84, y - 2, title, 21, WARM, anchor="la", bold=1, tracking=0.6)
    tw = text_w(title, 21, 0.6, 1)
    draw_text(d, 84 + tw + 18, y + 5, note, 12.5, MUTED, anchor="la")
    d.line((40, y + 36, 1560, y + 36), fill=parse_col("#203a3d"), width=1)
    d.line((40, y + 36, 130, y + 36), fill=parse_col("#b98132"), width=1)
    return y + 52


def mock_panel_420(sheet, d, assets, x, y):
    paste_rgba(sheet, nine_patch(assets["panel"], 420, 220, 14), x, y)
    draw_text(d, x + 30, y + 26, "行动简报", 12.5, AMBER, anchor="la", bold=1, tracking=2.2)
    draw_text(d, x + 30 + text_w("行动简报", 12.5, 2.2, 1) + 10, y + 26, "/ MISSION BRIEF", 11, DIM, anchor="la", tracking=1.8)
    draw_text(d, x + 30, y + 48, "夜班物流园 · 第 3 波", 20, WARM, anchor="la", bold=1, tracking=0.5)
    draw_text(d, x + 30, y + 84, "守住调度中心，撑到黎明。", 13.5, "#b9c9c4", anchor="la")
    draw_text(d, x + 30, y + 106, "首波 82 个敌人 · 首轮间隔 26 秒，逐波缩短。", 13.5, "#b9c9c4", anchor="la")
    paste_bar(sheet, assets, x + 30, y + 138, 250, 10, 0.62, (0.94, 0.69, 0.29))
    draw_text(d, x + 292, y + 134, "62%", 12, AMBER, anchor="la", bold=1)
    paste_rgba(sheet, nine_patch(assets["slot"], 44, 44, 10), x + 30, y + 160)
    draw_text(d, x + 52, y + 182, "UZI", 10, AMBER, anchor="mm", bold=1, tracking=0.6)
    draw_text(d, x + 88, y + 164, "当前武器", 11, DIM, anchor="la", tracking=1.4)
    draw_text(d, x + 88, y + 181, "乌兹冲锋枪", 14, "#e9e2d0", anchor="la", bold=1)
    paste_rgba(sheet, stretch(assets["hazard_strip"].convert("RGB"), 110, 12).convert("RGBA"), x + 280, y + 176)


def mock_panel_light_320(sheet, d, assets, x, y):
    paste_rgba(sheet, nine_patch(assets["panel_light"], 320, 220, 14), x, y)
    draw_text(d, x + 26, y + 24, "幸存者档案", 12.5, TEAL, anchor="la", bold=1, tracking=2.2)
    draw_text(d, x + 26 + text_w("幸存者档案", 12.5, 2.2, 1) + 10, y + 24, "/ SURVIVOR", 11, DIM, anchor="la", tracking=1.8)
    draw_text(d, x + 26, y + 46, "夜班守卫", 19, WARM, anchor="la", bold=1, tracking=0.5)
    draw_text(d, x + 26, y + 76, "生命", 12.5, "#b9c9c4", anchor="la")
    paste_bar(sheet, assets, x + 76, y + 79, 190, 10, 0.78, (0.94, 0.69, 0.29))
    draw_text(d, x + 276, y + 75, "78", 12, AMBER, anchor="la", bold=1)
    draw_text(d, x + 26, y + 102, "护盾", 12.5, "#b9c9c4", anchor="la")
    paste_bar(sheet, assets, x + 76, y + 105, 190, 10, 0.55, (0.45, 0.86, 0.82))
    draw_text(d, x + 276, y + 101, "55", 12, TEAL, anchor="la", bold=1)
    draw_text(d, x + 26, y + 128, "移速", 12.5, "#b9c9c4", anchor="la")
    paste_bar(sheet, assets, x + 76, y + 131, 190, 10, 0.90, (0.62, 0.89, 0.55))
    draw_text(d, x + 276, y + 127, "90", 12, "#9fdc8d", anchor="la", bold=1)
    d.line((x + 26, y + 158, x + 294, y + 158), fill=parse_col("#2b4a4d"), width=1)
    draw_text(d, x + 26, y + 170, "背包", 11, DIM, anchor="la", tracking=1.4)
    draw_text(d, x + 26, y + 187, "应急护盾 · 急速射击", 13, "#e9e2d0", anchor="la")


def mock_manual_panel(sheet, d, assets, x, y):
    """手册面板实景：panel.png 九宫格 → 1160×668（menu-dev 实际尺寸）。"""
    paste_rgba(sheet, nine_patch(assets["panel"], 1160, 668, 14), x, y)
    lx, rx = x + 44, x + 578
    draw_text(d, lx, y + 38, "操作手册", 28, WARM, anchor="la", bold=1, tracking=1.6)
    draw_text(d, lx + 2, y + 80, "OPERATOR MANUAL", 11.5, AMBER, anchor="la", tracking=3.2)
    paste_rgba(sheet, nine_patch(assets["keycap"], 48, 36, 10), x + 1020, y + 42)
    draw_text(d, x + 1044, y + 59, "Esc", 11.5, WARM, anchor="mm", bold=1)
    draw_text(d, x + 1078, y + 60, "关闭", 13.5, "#b9c9c4", anchor="lm", tracking=1.0)
    d.line((lx, y + 108, x + 1116, y + 108), fill=parse_col("#2a4649"), width=1)
    draw_text(d, lx, y + 128, "WASD / 方向键 移动 · 鼠标左键 攻击 · 靠近掉落的武器即可拾取 · 1–3 切换已拾取的武器 · Esc 暂停", 13.5, "#c3d0ca", anchor="la")
    draw_text(d, lx, y + 152, "按住 Q 打开军械库，滚轮选择已拾取的武器，松开装备。军械库打开时战斗以 0.1 倍速继续。H 隐藏战斗状态。", 13.5, "#8fa8a4", anchor="la")
    col_y = y + 196
    draw_text(d, lx, col_y, "武器", 12.5, AMBER, anchor="la", bold=1, tracking=2.4)
    draw_text(d, lx + text_w("武器", 12.5, 2.4, 1) + 10, col_y, "/ WEAPONS", 10.5, DIM, anchor="la", tracking=2.0)
    draw_text(d, rx, col_y, "敌人", 12.5, "#ff8d7e", anchor="la", bold=1, tracking=2.4)
    draw_text(d, rx + text_w("敌人", 12.5, 2.4, 1) + 10, col_y, "/ THREATS", 10.5, DIM, anchor="la", tracking=2.0)
    d.line((lx, col_y + 24, lx + 496, col_y + 24), fill=parse_col("#244144"), width=1)
    d.line((rx, col_y + 24, x + 1116, col_y + 24), fill=parse_col("#244144"), width=1)

    weapons = [
        ("手枪", "无限弹药 · 精准点射 · 开局自带", (0.94, 0.69, 0.29)),
        ("乌兹冲锋枪", "高射速 · 近距离压制 · 掉落可拾取", (0.94, 0.69, 0.29)),
        ("防暴霰弹枪", "近距离散射 · 击退成群敌人", (0.94, 0.69, 0.29)),
        ("重机枪", "持续扫射 · 留意过热 · 穿透两名敌人", (0.94, 0.69, 0.29)),
        ("火箭筒", "范围爆破 · 可摧毁掩体与薄墙", (0.96, 0.58, 0.32)),
        ("手雷", "长按蓄力 · 松开投掷 · 范围爆炸", (0.62, 0.86, 0.52)),
    ]
    enemies = [
        ("泄漏感染者", "缓慢逼近 · 成群出现 · 荧光黄绿眼", (0.66, 0.80, 0.36)),
        ("裂爪猎手", "高速突进 · 紫红亮眼 · 优先击杀", (0.96, 0.36, 0.72)),
        ("双焰祭司", "远程火球 · 暗红长袍 · 打断施法", (1.00, 0.55, 0.24)),
        ("覆甲搬运工", "重甲厚血 · 橙色护肩 · 击破护甲", (0.94, 0.62, 0.26)),
        ("猩红狂王", "巨型首领 · 震地重击 · 熔橙核心", (0.92, 0.28, 0.24)),
        ("补给箱", "拾取弹药与强化 · 靠近自动吸取", (0.94, 0.69, 0.29)),
    ]
    row_h = 50
    for i, (name, desc, col) in enumerate(weapons):
        iy = col_y + 40 + i * row_h
        paste_rgba(sheet, nine_patch(assets["slot"], 36, 36, 10), lx, iy)
        cxp, cyp = lx + 18, iy + 18
        if i == 5:
            d.ellipse((cxp - 5.5, cyp - 5.5, cxp + 5.5, cyp + 5.5), fill=parse_col("#7fc4be"))
            d.rectangle((cxp - 2, cyp - 9.5, cxp + 2, cyp - 5), fill=parse_col("#ffc25a"))
        else:
            ic = tuple(int(v * 255) for v in col)
            d.rounded_rectangle((cxp - 9, cyp - 3.5, cxp + 9, cyp + 2.5), radius=2, fill=ic)
            d.rectangle((cxp + 2, cyp + 1, cxp + 6, cyp + 7), fill=ic)
        draw_text(d, lx + 50, iy + 1, name, 15.5, WARM, anchor="la", bold=1, tracking=0.6)
        draw_text(d, lx + 50, iy + 22, desc, 12, "#93aaa6", anchor="la")
    for i, (name, desc, col) in enumerate(enemies):
        iy = col_y + 40 + i * row_h
        cxp, cyp = rx + 18, iy + 18
        d.rounded_rectangle((rx, iy, rx + 35, iy + 35), radius=9, fill=parse_col("#122427"), outline=parse_col("#2f5053"), width=1)
        ic = tuple(int(v * 255) for v in col)
        d.ellipse((cxp - 6, cyp - 6, cxp + 6, cyp + 6), fill=ic)
        d.ellipse((cxp - 2.4, cyp - 2.4, cxp + 2.4, cyp + 2.4), fill=parse_col("#f6eedc"))
        draw_text(d, rx + 50, iy + 1, name, 15.5, WARM, anchor="la", bold=1, tracking=0.6)
        draw_text(d, rx + 50, iy + 22, desc, 12, "#93aaa6", anchor="la")

    fy = y + 548
    d.line((lx, fy - 14, x + 1116, fy - 14), fill=parse_col("#244144"), width=1)
    draw_text(d, lx, fy, "靠近可用的战利品，它会飞向你并自动拾取。装备配件可叠加伤害、吸血、加速与无敌时间。", 13, "#b9c9c4", anchor="la")
    draw_text(d, lx, fy + 24, "重机枪可持续扫射，一发能命中沿途两只怪物。空旷处保持移动，别让猎手贴近。", 13, "#8fa8a4", anchor="la")
    paste_rgba(sheet, nine_patch(assets["button_ghost"], 138, 40, 12), x + 978, fy - 2)
    draw_text(d, x + 1047, fy + 18, "返回标题", 14, "#efe7d4", anchor="mm", tracking=1.0)
    paste_rgba(sheet, stretch(assets["hazard_strip"].convert("RGB"), 1072, 14).convert("RGBA"), lx, fy + 64)


def build_sheet(assets: dict) -> Image.Image:
    H_SHEET = 3760
    sheet = sheet_bg(SHEET_W, H_SHEET)
    d = ImageDraw.Draw(sheet)

    # 顶部标题栏
    d.rectangle((0, 0, SHEET_W, 86), fill=parse_col("#0a181a"))
    d.line((0, 86, SHEET_W, 86), fill=parse_col("#2a474a"), width=1)
    d.rectangle((0, 86, 236, 88), fill=parse_col("#d99a3c"))
    d.rectangle((40, 24, 44, 60), fill=parse_col("#ffc25a"))
    draw_text(d, 58, 21, "僵尸危机", 28, AMBER_HI, anchor="la", bold=1, tracking=2.0)
    draw_text(d, 58 + text_w("僵尸危机", 28, 2.0, 1) + 16, 26, "/ UI ART REVIEW", 19, WARM, anchor="la", tracking=2.4)
    draw_text(d, 520, 33, "程序化 UI 套件 · 22 张直通 alpha 贴图 · 九宫格安全校验 · 主菜单实景", 12.5, MUTED, anchor="la", tracking=0.4)
    draw_text(d, 1560, 22, "SEED 20261231  ·  tools/gen_ui.py", 12, "#a9bcb8", anchor="ra", tracking=1.2)
    draw_text(d, 1560, 43, "1280×720 设计分辨率  ·  Pillow + numpy  ·  无外部素材", 11.5, DIM, anchor="ra", tracking=0.6)

    # ---------------- 01 主菜单实景 ----------------
    menu, bg_note, is_placeholder = build_menu_scene(assets)
    y = sec_header(d, sheet, 108, "01", "主菜单实景模拟 · 1280×720",
                   f"真实 park_bg 取景 (700,350)-(2300,1250) ×0.8  +  menu_grade.png  +  title_logo.png  +  九宫格组件  ·  {bg_note}")
    menu_y = y + 6
    d.rounded_rectangle((152, menu_y - 8, 1448, menu_y + 720 + 8), radius=8, fill=parse_col("#071113"))
    sheet.paste(menu, (160, menu_y))
    d.rectangle((159, menu_y - 1, 1441, menu_y + 720), outline=parse_col("#2c4a4d"), width=1)
    for (ax, ay, sx, sy) in ((160, menu_y, 1, 1), (1440, menu_y, -1, 1), (160, menu_y + 720, 1, -1), (1440, menu_y + 720, -1, -1)):
        d.line((ax, ay, ax + 16 * sx, ay), fill=parse_col("#ffc25a"), width=2)
        d.line((ax, ay, ax, ay + 16 * sy), fill=parse_col("#ffc25a"), width=2)
    cap_y = menu_y + 734
    draw_text(d, 160, cap_y, "标注：", 12, AMBER, anchor="la", bold=1)
    draw_text(d, 198, cap_y, "title_logo 760×200 @ (44,48)   ·   CTA 470×64（button_amber · margin 12）   ·   pills 110×40（margin 10）   ·   panel 470×146（margin 14）", 12, MUTED, anchor="la")
    draw_text(d, 160, cap_y + 20, "音量条 170×10：bar_bg / bar_fill 整张拉伸（16×16 源图，bar_fill 纯白 + modulate 琥珀）   ·   keycap 36×36 / 54×36 / 46×36（margin 10）   ·   底色取景按 menu-dev 对齐", 12, MUTED, anchor="la")
    if is_placeholder:
        draw_text(d, 160, cap_y + 40, "※ 当前 park_bg.png 为开发占位图；地图重绘完成后重跑 python tools/gen_ui.py，本拼图会自动使用真图刷新。", 12, "#ff9a7c", anchor="la")

    # ---------------- 02 九宫格拉伸验证 ----------------
    y = sec_header(d, sheet, cap_y + (74 if is_placeholder else 56), "02", "九宫格拉伸验证",
                   "引擎同款展开：角块固定 1:1 · 边块单轴拉伸 · 中心双轴拉伸 · 边带/中心/圆角交界逐像素校验为 0 差异")
    mock_panel_420(sheet, d, assets, 40, y)
    draw_text(d, 42, y + 230, "panel.png → 420×220 · margin 14", 12.5, WARM, anchor="la", tracking=0.4)
    draw_text(d, 42, y + 249, "角块 14px 固定（圆角 10px 不变形）· 中心单色无纹理拉伸 · 无接缝 · 圆角不变形", 11.5, MUTED, anchor="la")
    mock_panel_light_320(sheet, d, assets, 484, y)
    draw_text(d, 486, y + 230, "panel_light.png → 320×220 · margin 14", 12.5, WARM, anchor="la", tracking=0.4)
    draw_text(d, 486, y + 249, "稍亮青黑子面板 · 叠加 bar_bg/bar_fill 三色 modulate 进度条", 11.5, MUTED, anchor="la")

    bx = 828
    draw_text(d, bx, y - 20, "button_amber.png → 380×60", 12, MUTED, anchor="la")
    paste_rgba(sheet, nine_patch(assets["button_amber"], 380, 60, 12), bx, y)
    draw_text(d, bx + 32, y + 30, "开始生存", 24, "#1b1309", anchor="lm", bold=1, tracking=1.4)
    draw_text(d, bx + 348, y + 30, "→", 25, "#1b1309", anchor="rm", bold=1)
    draw_text(d, bx + 402, y - 20, "button_amber_hover.png → 320×60", 12, MUTED, anchor="la")
    paste_rgba(sheet, nine_patch(assets["button_amber_hover"], 320, 60, 12), bx + 402, y)
    draw_text(d, bx + 430, y + 30, "开始生存", 24, "#1b1309", anchor="lm", bold=1, tracking=1.4)
    draw_text(d, bx + 692, y + 30, "→", 25, "#1b1309", anchor="rm", bold=1)
    y2 = y + 86
    draw_text(d, bx, y2 - 20, "button_dark.png / button_dark_hover.png / button_ghost.png / button_ghost_hover.png → 150×44", 12, MUTED, anchor="la")
    for i, (key, label, col) in enumerate((("button_dark", "操作手册", "#f1e9d6"), ("button_dark_hover", "操作手册", "#f5f0e2"),
                                           ("button_ghost", "返回标题", "#e9e1ce"), ("button_ghost_hover", "返回标题", "#f5f0e2"))):
        paste_rgba(sheet, nine_patch(assets[key], 150, 44, 12), bx + i * 174, y2)
        draw_text(d, bx + i * 174 + 75, y2 + 22, label, 15.5, col, anchor="mm", tracking=1.0)
    y3 = y2 + 82
    draw_text(d, bx, y3 - 20, "pill.png / pill_on.png → 110×40（菜单实际 · margin 10） / 64×40（原生）", 12, MUTED, anchor="la")
    for i, (label, on) in enumerate((("入门", False), ("进阶", False), ("专家", True), ("噩梦", False))):
        px = bx + i * 118
        paste_rgba(sheet, nine_patch(assets["pill_on"] if on else assets["pill"], 110, 40, 10), px, y3)
        draw_text(d, px + 55, y3 + 20, label, 15.5, "#ffe4ae" if on else "#d6d2c4", anchor="mm", bold=1 if on else 0, tracking=1.0)
    paste_rgba(sheet, nine_patch(assets["pill"], 64, 40, 10), bx + 486, y3)
    draw_text(d, bx + 518, y3 + 20, "进阶", 13.5, "#d6d2c4", anchor="mm", tracking=0.8)
    paste_rgba(sheet, nine_patch(assets["pill_on"], 64, 40, 10), bx + 558, y3)
    draw_text(d, bx + 590, y3 + 20, "噩梦", 13.5, "#ffe4ae", anchor="mm", bold=1, tracking=0.8)
    y4 = y3 + 72
    draw_text(d, bx, y4 - 20, "keycap.png → 36×36 原生 / 60×36 / 96×36 拉伸   ·   slot.png → 96×96（margin 10）", 12, MUTED, anchor="la")
    paste_rgba(sheet, nine_patch(assets["keycap"], 36, 36, 10), bx, y4)
    draw_text(d, bx + 18, y4 + 17, "E", 13.5, WARM, anchor="mm", bold=1)
    paste_rgba(sheet, nine_patch(assets["keycap"], 60, 36, 10), bx + 46, y4)
    draw_text(d, bx + 76, y4 + 17, "ESC", 12, WARM, anchor="mm", bold=1, tracking=0.8)
    paste_rgba(sheet, nine_patch(assets["keycap"], 96, 36, 10), bx + 116, y4)
    draw_text(d, bx + 164, y4 + 17, "SHIFT", 12, WARM, anchor="mm", bold=1, tracking=0.8)
    paste_rgba(sheet, nine_patch(assets["slot"], 96, 96, 10), bx + 250, y4)
    draw_text(d, bx + 298, y4 + 42, "SLOT", 11, AMBER, anchor="mm", bold=1, tracking=1.8)
    draw_text(d, bx + 298, y4 + 60, "96×96", 10.5, DIM, anchor="mm", tracking=0.8)
    draw_text(d, bx + 368, y4 + 14, "九宫格展开的槽位 / 键帽：圆角 7px 固定，厚边与高光只落在 margin 内；", 12, MUTED, anchor="la")
    draw_text(d, bx + 368, y4 + 36, "中心保持单色，拉伸 96×36 后键帽底部厚边依然是 10px 源像素高。", 12, MUTED, anchor="la")
    draw_text(d, bx + 368, y4 + 58, "slot 96×96：圆角 7px / 边框 1.8px / 投影固定在角块与边带内。", 12, MUTED, anchor="la")

    y5 = y4 + 122
    draw_text(d, 40, y5, "bar_bg.png + bar_fill.png（运行时 modulate 上色）→ 260×12", 12, MUTED, anchor="la")
    bar_specs = [(0.78, (0.94, 0.69, 0.29), "生命 78%", AMBER), (0.55, (0.45, 0.86, 0.82), "护盾 55%", TEAL), (0.35, (1.0, 0.35, 0.29), "首领 35%", "#ff7a68")]
    for i, (frac, rgb, label, lc) in enumerate(bar_specs):
        by = y5 + 24 + i * 30
        paste_bar(sheet, assets, 40, by, 260, 12, frac, rgb)
        draw_text(d, 314, by + 6, label, 12, lc, anchor="lm", bold=1)
    draw_text(d, 40, y5 + 118, "16×16 源图整张线性拉伸到 260×12（同 ui.js hudBar，无 margin）", 11, DIM, anchor="la")
    draw_text(d, 40, y5 + 134, "bar_fill 为纯白 255,255,255 + 约 1px 透明边距，仅 alpha 圆角", 11, DIM, anchor="la")

    cxs = 470
    draw_text(d, cxs, y5, "crosshair.png / crosshair_red.png · 40×40", 12, MUTED, anchor="la")
    for i, (bgc, key) in enumerate((("#16292c", "crosshair"), ("#91a5a2", "crosshair"), ("#c7a05e", "crosshair_red"))):
        tx = cxs + i * 84
        d.rounded_rectangle((tx, y5 + 22, tx + 76, y5 + 98), radius=8, fill=parse_col(bgc), outline=parse_col("#2e4a4c"), width=1)
        ch = Image.open(UI_DIR / (key + ".png")).resize((76, 76), Image.Resampling.LANCZOS)
        paste_rgba(sheet, ch, tx, y5 + 22)
    draw_text(d, cxs, y5 + 112, "暗 / 中 / 亮底可读性：短线 + 中心点 + 细环", 11, DIM, anchor="la")
    draw_text(d, cxs, y5 + 128, "深色细描边保证亮 / 暗底可读；红准星用于瞄准敌人", 11, DIM, anchor="la")

    hx = 760
    draw_text(d, hx, y5, "hazard_strip.png · 512×16 · 1:1 原尺寸 / 平铺 800×16（可横向无缝平铺）", 12, MUTED, anchor="la")
    paste_rgba(sheet, stretch(assets["hazard_strip"].convert("RGB"), 512, 16).convert("RGBA"), hx, y5 + 26)
    draw_text(d, hx + 524, y5 + 28, "← 512×16 原尺寸", 11, DIM, anchor="la")
    tile = np.zeros((16, 800, 3), dtype=np.uint8)
    hs = np.asarray(assets["hazard_strip"].convert("RGB"))
    for tx in range(0, 800, 512):
        seg = hs[:, :min(512, 800 - tx)]
        tile[:, tx:tx + seg.shape[1]] = seg
    paste_rgba(sheet, Image.fromarray(tile, "RGB").convert("RGBA"), hx, y5 + 60)
    draw_text(d, hx, y5 + 86, "↑ 平铺 800×16：512 周期整除，相位连续；黄色 #f0b04a / 深底 #151c1c，带轻微磨损与上下明暗", 11, DIM, anchor="la")
    paste_rgba(sheet, stretch(assets["hazard_strip"].convert("RGB"), 512, 16).convert("RGBA").resize((800, 25), Image.Resampling.BILINEAR), hx, y5 + 108)
    draw_text(d, hx, y5 + 140, "↑ 单张横向拉伸到 800×25（允许的拉伸用法，纹样随之变宽）", 11, DIM, anchor="la")
    y_after2 = y5 + 176

    # ---------------- 03 手册面板 1160×668 ----------------
    y = sec_header(d, sheet, y_after2, "03", "手册面板实景 · panel.png → 1160×668",
                   "menu-dev 实际使用尺寸：margin 14 九宫格展开到 1160×668（约 18× 宽、10× 高）· 圆角仍为 10px，边框 1.8px / 高光 / 投影保持源像素")
    man_x, man_y = 220, y + 8
    mock_manual_panel(sheet, d, assets, man_x, man_y)
    d.rectangle((man_x - 1, man_y - 1, man_x + 1160, man_y + 668), outline=parse_col("#223d40"), width=1)
    draw_text(d, man_x, man_y + 680, "panel.png → 1160×668 · margin 14：四边连续、无接缝；圆角 10px 与 1.8px 冷青边框不变形；顶部微高光与底部投影仅存在于 14px 边带；中心为单一 #0b1518（α 0.94）", 12, MUTED, anchor="la")
    y_after3 = man_y + 712

    # ---------------- 04 全量资源清单 ----------------
    y = sec_header(d, sheet, y_after3, "04", "全部 22 项资源清单",
                   "1:1 / 2× 细节 · 每个文件均标注尺寸与九宫格 margin · 深色底为审阅背景，实际透明度见直通 alpha")

    def cell(row_y, col_x, img, name, sub, cell_fill="#122427"):
        cw, ch = 160, 160
        d.rounded_rectangle((col_x, row_y, col_x + cw - 1, row_y + ch - 1), radius=10,
                            fill=parse_col(cell_fill), outline=parse_col("#213c40"), width=1)
        if img is not None:
            paste_rgba(sheet, img, col_x + (cw - img.width) // 2, row_y + (ch - img.height) // 2)
        draw_text(d, col_x + 2, row_y + ch + 9, name, 12.5, WARM, anchor="la", tracking=0.3)
        draw_text(d, col_x + 2, row_y + ch + 27, sub, 10.5, MUTED, anchor="la")

    def two_x(key):
        im = Image.open(UI_DIR / (key + ".png")).convert("RGBA")
        return im.resize((im.width * 2, im.height * 2), Image.Resampling.LANCZOS)

    row_y = y
    row1 = [
        ("panel", "panel.png", "64×64 · margin 14", "#122427"),
        ("panel_light", "panel_light.png", "64×64 · margin 14", "#122427"),
        ("button_amber", "button_amber.png", "64×64 · margin 12", "#122427"),
        ("button_amber_hover", "button_amber_hover.png", "64×64 · margin 12", "#122427"),
        ("button_dark", "button_dark.png", "64×64 · margin 12", "#122427"),
        ("button_dark_hover", "button_dark_hover.png", "64×64 · margin 12", "#122427"),
        ("button_ghost", "button_ghost.png", "64×64 · margin 12", "#1b3236"),
        ("button_ghost_hover", "button_ghost_hover.png", "64×64 · margin 12", "#1b3236"),
        ("slot", "slot.png", "64×64 · margin 10", "#122427"),
    ]
    for i, (key, name, sub, cf) in enumerate(row1):
        cell(row_y, 40 + i * 170, two_x(key), name, sub, cf)
    y = row_y + 160 + 48

    row_y = y
    row2 = [
        ("pill", 128, 80, "pill.png", "64×40 · margin 10", "#122427"),
        ("pill_on", 128, 80, "pill_on.png", "64×40 · margin 10", "#122427"),
        ("keycap", 72, 72, "keycap.png", "36×36 · margin 10", "#122427"),
        ("bar_bg", 64, 64, "bar_bg.png", "16×16 · 拉伸底槽（×4）", "#1b3236"),
        ("bar_fill", 64, 64, "bar_fill.png", "16×16 · 纯白α圆角（×4）", "#234648"),
        ("white", 32, 32, "white.png", "8×8 · 纯白不透明（×4）", "#22464a"),
        ("crosshair", 120, 120, "crosshair.png", "40×40 · 暖白准星", "#122427"),
        ("crosshair_red", 120, 120, "crosshair_red.png", "40×40 · 警示红准星", "#122427"),
    ]
    for i, (key, dw, dh, name, sub, cf) in enumerate(row2):
        im = Image.open(UI_DIR / (key + ".png")).convert("RGBA").resize((dw, dh), Image.Resampling.LANCZOS)
        cell(row_y, 40 + i * 170, im, name, sub, cf)
    col_x = 40 + 8 * 170
    d.rounded_rectangle((col_x, row_y, col_x + 159, row_y + 159), radius=10, fill=parse_col("#122427"), outline=parse_col("#213c40"), width=1)
    paste_bar(sheet, assets, col_x + 16, row_y + 58, 128, 12, 0.62, (0.94, 0.69, 0.29))
    paste_bar(sheet, assets, col_x + 16, row_y + 84, 128, 12, 0.86, (0.45, 0.86, 0.82))
    draw_text(d, col_x + 16, row_y + 112, "bar_bg + bar_fill", 10.5, MUTED, anchor="la", tracking=0.6)
    draw_text(d, col_x + 2, row_y + 169, "bar_bg + bar_fill", 12.5, WARM, anchor="la", tracking=0.3)
    draw_text(d, col_x + 2, row_y + 187, "16×16 → 128×12 · modulate", 10.5, MUTED, anchor="la")
    y = row_y + 160 + 48

    row_y = y
    sample_bg = load_menu_bg()[0].resize((300, 169), Image.Resampling.LANCZOS)
    thumbs = [
        ("vignette.png", "vignette.png · 1280×720 → 缩略（四周暗角）", "vignette"),
        ("vignette_red.png", "vignette_red.png · 1280×720 → 缩略（受击红晕）", "vignette_red"),
        ("menu_grade.png", "menu_grade.png · 1280×720 → 缩略（左 0.92 → 右 0.15）", "menu_grade"),
    ]
    for i, (name, cap, key) in enumerate(thumbs):
        tx = 40 + i * 320
        draw_text(d, tx, row_y, cap, 11.5, MUTED, anchor="la")
        d.rounded_rectangle((tx, row_y + 22, tx + 299, row_y + 22 + 168), radius=4, fill=parse_col("#101d20"), outline=parse_col("#2a474a"), width=1)
        sheet.paste(sample_bg, (tx, row_y + 22))
        ov = Image.open(UI_DIR / (key + ".png")).convert("RGBA").resize((300, 169), Image.Resampling.LANCZOS)
        paste_rgba(sheet, ov, tx, row_y + 22)
        draw_text(d, tx, row_y + 198, {"vignette": "中心透明 · 边缘黑 α≈0.55", "vignette_red": "中心透明 · 边缘红 α≈0.80", "menu_grade": "x<520 α≈0.92 → 右缘基础 0.15 + 暗角/底部压暗（实测右中 0.21）"}[key], 11, DIM, anchor="la")
    hx2 = 1010
    draw_text(d, hx2, row_y, "hazard_strip.png · 512×16 · 1:1 原尺寸", 11.5, MUTED, anchor="la")
    paste_rgba(sheet, stretch(assets["hazard_strip"].convert("RGB"), 512, 16).convert("RGBA"), hx2, row_y + 26)
    draw_text(d, hx2, row_y + 54, "×2 局部细节（左 256px → 512×32）：斜纹抗锯齿 / 磨损斑点 / 上下明暗", 11.5, MUTED, anchor="la")
    hs2 = assets["hazard_strip"].convert("RGB").crop((0, 0, 256, 16)).resize((512, 32), Image.Resampling.LANCZOS)
    paste_rgba(sheet, hs2.convert("RGBA"), hx2, row_y + 76)
    draw_text(d, hx2, row_y + 120, "不透明 · RGB 无 alpha · 512 = 16 × 32px 周期 · 首尾相位连续", 11, DIM, anchor="la")
    draw_text(d, hx2, row_y + 138, "色：#f0b04a 琥珀黄 / #151c1c 深底（非纯黑）", 11, DIM, anchor="la")
    y = row_y + 22 + 169 + 44

    draw_text(d, 40, y, "title_logo.png · 760×200 · 1:1（深色底实拍）", 11.5, MUTED, anchor="la")
    draw_text(d, 840, y, "title_logo 局部 ×2（下缘描边 / 渐变 / 磨损 / 副标与血迹）", 11.5, MUTED, anchor="la")
    ly = y + 24
    d.rectangle((40, ly, 799, ly + 199), fill=parse_col("#0e1e21"))
    paste_rgba(sheet, Image.open(UI_DIR / "title_logo.png"), 40, ly)
    logo2 = Image.open(UI_DIR / "title_logo.png").convert("RGBA").crop((390, 60, 750, 200)).resize((720, 280), Image.Resampling.LANCZOS)
    d.rectangle((840, ly, 1559, ly + 279), fill=parse_col("#0e1e21"))
    paste_rgba(sheet, logo2, 840, ly)
    mb = assets["_logo_info"]["main_bbox"]
    sb = assets["_logo_info"]["sub_bbox"]
    draw_text(d, 40, ly + 292,
              f"主字填充 x {mb[0]:.1f}..{mb[2]:.1f} / y {mb[1]:.1f}..{mb[3]:.1f} · 副标 y {sb[1]:.1f}..{sb[3]:.1f} · 描边+投影+血滴全部落在画布内（不裁切）· 暖白→暖金→琥珀竖向渐变 + 5px 加粗 + 6.5px 深色描边",
              11.5, MUTED, anchor="la")
    y = ly + 292 + 36

    d.line((40, y, 1560, y), fill=parse_col("#203a3d"), width=1)
    draw_text(d, 40, y + 16, "调色板", 12.5, AMBER, anchor="la", bold=1, tracking=2.0)
    draw_text(d, 40, y + 36, "PALETTE", 10, DIM, anchor="la", tracking=2.2)
    pal = [("#0b1518", "面板底"), ("#142a2e", "青黑面"), ("#2e4a4c", "冷青边"), ("#5e8f8c", "冷青高光"), ("#f0b04a", "琥珀"),
           ("#e0932f", "深琥珀"), ("#ffd48a", "暖高光"), ("#f2ead8", "暖白字"), ("#ffc25a", "琥珀强调"), ("#ff5a4a", "警示红")]
    for i, (hexv, name) in enumerate(pal):
        px = 130 + i * 143
        d.rounded_rectangle((px, y + 16, px + 17, y + 33), radius=4, fill=parse_col(hexv), outline=parse_col("#3a5658"), width=1)
        draw_text(d, px + 24, y + 15, hexv, 11, WARM, anchor="la", tracking=0.4)
        draw_text(d, px + 24, y + 32, name, 10, DIM, anchor="la")
    draw_text(d, 40, y + 66, "生成：python tools/gen_ui.py（自包含 · 固定种子 · 无时间戳 · 可重复输出一致）   ·   直通 alpha（unpremultiplied）   ·   4× 超采样 + LANCZOS   ·   九宫格 weld 规范化后逐像素 max diff = 0", 11, DIM, anchor="la")
    draw_text(d, 1560, y + 66, "shots/art_ui.png", 11, DIM, anchor="ra", tracking=0.8)
    end_y = y + 100
    return sheet.crop((0, 0, SHEET_W, end_y))


def build_preview(assets: dict):
    sheet = build_sheet(assets)
    SHOTS_DIR.mkdir(parents=True, exist_ok=True)
    sheet.save(SHOTS_DIR / "art_ui.png", optimize=True)
    return sheet


def validate_all():
    """九宫格逐像素校验 + 尺寸/形式断言；返回报告。"""
    specs = {
        "panel.png": ("nine", 14), "panel_light.png": ("nine", 14),
        "button_amber.png": ("nine", 12), "button_amber_hover.png": ("nine", 12),
        "button_dark.png": ("nine", 12), "button_dark_hover.png": ("nine", 12),
        "button_ghost.png": ("nine", 12), "button_ghost_hover.png": ("nine", 12),
        "pill.png": ("nine", 10), "pill_on.png": ("nine", 10),
        "slot.png": ("nine", 10), "keycap.png": ("nine", 10),
    }
    report = {}
    for name, (_, m) in specs.items():
        r = validate_nine_patch(UI_DIR / name, m)
        report[name] = r["max"]
        if r["max"] != 0:
            raise AssertionError(f"nine-patch validation failed for {name}: {r}")
    expected = {
        "panel.png": (64, 64), "panel_light.png": (64, 64), "button_amber.png": (64, 64),
        "button_amber_hover.png": (64, 64), "button_dark.png": (64, 64), "button_dark_hover.png": (64, 64),
        "button_ghost.png": (64, 64), "button_ghost_hover.png": (64, 64),
        "pill.png": (64, 40), "pill_on.png": (64, 40), "bar_bg.png": (16, 16), "bar_fill.png": (16, 16),
        "white.png": (8, 8), "slot.png": (64, 64), "keycap.png": (36, 36), "hazard_strip.png": (512, 16),
        "crosshair.png": (40, 40), "crosshair_red.png": (40, 40), "vignette.png": (1280, 720),
        "vignette_red.png": (1280, 720), "menu_grade.png": (1280, 720), "title_logo.png": (760, 200),
    }
    for name, size in expected.items():
        im = Image.open(UI_DIR / name)
        assert im.size == size, f"{name}: {im.size} != {size}"
        assert im.mode == "RGBA", f"{name}: mode {im.mode}"
    # 中心色 / alpha 契约
    def _center(name):
        a = np.asarray(Image.open(UI_DIR / name))
        return a[a.shape[0] // 2, a.shape[1] // 2]

    pc = _center("panel.png")
    assert tuple(int(v) for v in pc) == (11, 21, 24, 240), f"panel center must be #0b1518 @0.94, got {tuple(int(v) for v in pc)}"
    assert abs(int(_center("panel_light.png")[3]) - 242) <= 1, "panel_light alpha"
    for name, a_exp in (("button_ghost.png", 0.62), ("button_ghost_hover.png", 0.82),
                        ("pill.png", 0.93), ("pill_on.png", 0.97), ("slot.png", 0.96)):
        aa = int(_center(name)[3]) / 255.0
        assert abs(aa - a_exp) <= 0.015, f"{name} center alpha {aa:.3f} != {a_exp}"
    report["center_alpha"] = {n: round(int(_center(n)[3]) / 255.0, 3) for n in
                              ("panel.png", "panel_light.png", "button_ghost.png", "button_ghost_hover.png",
                               "pill.png", "pill_on.png", "slot.png", "keycap.png")}
    fa = np.asarray(Image.open(UI_DIR / "bar_fill.png"))
    assert (fa[..., :3] == 255).all(), "bar_fill RGB must be pure white"
    assert fa[..., 3].min() == 0 and fa[..., 3].max() == 255, "bar_fill needs rounded alpha"
    wa = np.asarray(Image.open(UI_DIR / "white.png"))
    assert (wa == 255).all(), "white.png must be opaque pure white"
    ha = np.asarray(Image.open(UI_DIR / "hazard_strip.png"))
    assert ha[..., 3].min() == 255, "hazard_strip must be opaque"
    ma = np.asarray(Image.open(UI_DIR / "menu_grade.png"))
    assert ma[360, 100, 3] >= 225, f"menu_grade left alpha too low: {ma[360, 100, 3]}"
    assert ma[360, 1275, 3] <= 70, f"menu_grade right alpha too high: {ma[360, 1275, 3]}"
    va = np.asarray(Image.open(UI_DIR / "vignette.png"))
    assert va[360, 640, 3] == 0, "vignette center must be transparent"
    assert 130 <= va[0, 640, 3] <= 160, f"vignette edge alpha: {va[0, 640, 3]}"
    ra = np.asarray(Image.open(UI_DIR / "vignette_red.png"))
    assert ra[360, 640, 3] == 0, "vignette_red center must be transparent"
    assert 190 <= ra[0, 640, 3] <= 225, f"vignette_red edge alpha: {ra[0, 640, 3]}"
    la = np.asarray(Image.open(UI_DIR / "title_logo.png"))
    a = la[..., 3]
    ys, xs = np.nonzero(a > 24)
    assert xs.min() >= 24 and xs.max() <= 742 and ys.min() >= 2 and ys.max() <= 198, \
        f"logo bleeds near canvas edge: x {xs.min()}..{xs.max()} y {ys.min()}..{ys.max()}"
    assert a[0, :].max() == 0 and a[-1, :].max() == 0 and a[:, 0].max() == 0 and a[:, -1].max() == 0, "logo touches canvas border"
    report["logo_ink_bbox"] = (int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max()))
    report["menu_grade_alpha"] = dict(left=int(ma[360, 100, 3]), x520=int(ma[360, 520, 3]), mid=int(ma[360, 800, 3]),
                                      right=int(ma[360, 1275, 3]), br_corner=int(ma[715, 1275, 3]), bottom=int(ma[715, 500, 3]))
    report["vignette_edge_alpha"] = int(va[0, 640, 3])
    report["vignette_red_edge_alpha"] = int(ra[0, 640, 3])
    return report


# ----------------------------------------------------------------------------
# 生成全部 22 张 UI 贴图
# ----------------------------------------------------------------------------

def generate_assets() -> dict:
    UI_DIR.mkdir(parents=True, exist_ok=True)
    SHOTS_DIR.mkdir(parents=True, exist_ok=True)
    out = {}
    out["panel"] = build_panel("panel.png", light=False)
    out["panel_light"] = build_panel("panel_light.png", light=True)
    out["button_amber"] = build_button("button_amber.png", "amber")
    out["button_amber_hover"] = build_button("button_amber_hover.png", "amber_hover")
    out["button_dark"] = build_button("button_dark.png", "dark")
    out["button_dark_hover"] = build_button("button_dark_hover.png", "dark_hover")
    out["button_ghost"] = build_button("button_ghost.png", "ghost")
    out["button_ghost_hover"] = build_button("button_ghost_hover.png", "ghost_hover")
    out["pill"] = build_pill("pill.png", on=False)
    out["pill_on"] = build_pill("pill_on.png", on=True)
    build_bars()
    out["bar_bg"] = Image.open(UI_DIR / "bar_bg.png").convert("RGBA")
    out["bar_fill"] = Image.open(UI_DIR / "bar_fill.png").convert("RGBA")
    out["slot"] = build_slot()
    out["keycap"] = build_keycap()
    out["hazard_strip"] = build_hazard()
    out["crosshair"] = build_crosshair("crosshair.png", "#f6eedc")
    out["crosshair_red"] = build_crosshair("crosshair_red.png", "#ff5a4a")
    build_vignettes()
    grade_alpha = build_menu_grade()
    logo_im, logo_info = build_title_logo()
    out["title_logo"] = logo_im
    out["_logo_info"] = logo_info
    out["_grade_alpha"] = grade_alpha
    return out


if __name__ == "__main__":
    if "--assets-only" in sys.argv:
        generate_assets()
        print("assets done")
        sys.exit(0)
    assets = generate_assets()
    report = validate_all()
    for k, v in report.items():
        print(f"  [check] {k}: {v}")
    sheet = build_preview(assets)
    print(f"UI assets: {len(list(UI_DIR.glob('*.png')))} files in assets/ui/")
    print(f"preview: shots/art_ui.png  {sheet.width}x{sheet.height}")
    print(f"logo: {assets['_logo_info']}")
