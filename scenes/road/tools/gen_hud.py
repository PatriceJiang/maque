#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
gen_hud.py -- procedural recreation of the road-scene HUD overlay.

Generates transparent 1898x908 overlays (matching scenes/road/reference.png):

    scenes/road/ui/hud_0.png   no HUD (fully transparent)
    scenes/road/ui/hud_1.png   Rocket selected   (target state)
    scenes/road/ui/hud_2.png   Cutter selected
    scenes/road/ui/hud_3.png   Torch selected
    scenes/road/ui/hud_4.png   All weapons selected
    scenes/road/ui/_hud_contact.png   2x2 contact sheet over a procedural grey backdrop

Everything is drawn procedurally with Pillow + numpy: rounded panels, diagonal
gradient cards, vector/pixel icons, text from local fonts, a conic-gradient
colour-wheel button, and a hand-built pixel-art anime avatar.  No pixel is
copied from the reference screenshot; only measured geometry / metric values
were used as design specs.

Deterministic and rerunnable:
    python scenes/road/tools/gen_hud.py [--out <dir>]

Only hard requirement: Pillow + numpy and the Windows fonts Rubik-Bold /
Rubik-Regular (falls back to Segoe UI / Arial if Rubik is missing).
"""

from __future__ import annotations

import argparse
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

# --------------------------------------------------------------------------- #
# Canvas / global constants
# --------------------------------------------------------------------------- #
W, H = 1898, 908
SS = 4  # supersampling factor for all vector / shape rendering

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_OUT = os.path.normpath(os.path.join(HERE, "..", "ui"))

FONT_DIRS = [
    r"C:\Windows\Fonts",
    os.path.join(os.environ.get("LOCALAPPDATA", ""), r"Microsoft\Windows\Fonts"),
    "/usr/share/fonts/truetype",
    "/Library/Fonts",
]


def _find_font(names):
    for d in FONT_DIRS:
        for n in names:
            p = os.path.join(d, n)
            if os.path.isfile(p):
                return p
    return None


# Rubik-Bold matches the target's bold geometric sans (letter shapes + widths)
# better than any other locally installed face.  Fallbacks keep the script
# runnable on machines without Rubik.
FONT_BOLD = _find_font(["Rubik-Bold.ttf", "segoeuib.ttf", "arialbd.ttf", "DejaVuSans-Bold.ttf"])
FONT_REG = _find_font(["Rubik-Regular.ttf", "segoeui.ttf", "arial.ttf", "DejaVuSans.ttf"])
FONT_SEMI = _find_font(["Rubik-Regular.ttf", "seguisb.ttf", "segoeuib.ttf", "arialbd.ttf", "DejaVuSans-Bold.ttf"])

# --------------------------------------------------------------------------- #
# Palette (sampled / tuned against the reference)
# --------------------------------------------------------------------------- #
CREAM = (255, 250, 240)          # primary white text
CREAM_DIM = (228, 223, 213)      # "54,195 pts" second line
ICON_CREAM = (255, 247, 231)     # weapon silhouette icons + key glyphs
ORANGE = (255, 98, 61)           # accent bar + infinity icon
TEAL = (130, 255, 218)           # reticle + "V 19 m"
INK = (38, 40, 42)               # reticle outline
PANEL_FILL = (14, 18, 22)        # top panels
PANEL_BORDER = (70, 73, 77)
BAG_FILL = (11, 15, 31)          # right rail / tooltip navy
BAG_BORDER = (38, 45, 76)
TOOL_GRAY = (148, 150, 157)
GOLD = (217, 189, 146)
HEART_WHITE = (236, 236, 237)
TEXT_GRAY = (166, 168, 176)
SEL_BORDER = (255, 154, 122)
SEL_GRAD_A = (233, 68, 33)
SEL_GRAD_B = (186, 46, 18)
DARK_GRAD_A = (39, 41, 41)
DARK_GRAD_B = (17, 19, 20)
DARK_BORDER = (96, 98, 98)
KEYBOX_SEL = (225, 150, 134)
KEYBOX_DARK = (136, 137, 137)

# Hotbar layout (measured from the target).  Selected card is raised 5 px.
CARD_X0 = [623, 787, 951, 1115]
CARD_W = 158
CARD_H = 97
CARD_Y_SEL = 768
CARD_Y_DARK = 773
CARD_GAP = 6

# (key hint, label text, label ink rel box, key glyph ink rel box)
CARDS = [
    dict(key="1", label="Rocket", label_box=(49, 63, 60, 13), key_box=(13, 10, 4, 8)),
    dict(key="2", label="Cutter", label_box=(51, 63, 56, 13), key_box=(13, 10, 5, 8)),
    dict(key="3", label="Torch", label_box=(54, 63, 50, 13), key_box=(13, 10, 6, 8)),
    dict(key="Q", label="All weapons", label_box=(25, 63, 109, 17), key_box=(12, 10, 7, 8)),
]


# --------------------------------------------------------------------------- #
# Small utilities
# --------------------------------------------------------------------------- #
def clamp(v, a=0.0, b=1.0):
    return a if v < a else b if v > b else v


def mix(c0, c1, t):
    t = clamp(t)
    return tuple(c0[i] + (c1[i] - c0[i]) * t for i in range(len(c0)))


def pa(color, alpha=1.0):
    """(r,g,b[,a]) -> (r,g,b,a).  alpha is 0..1."""
    if len(color) == 4:
        return tuple(int(round(v)) for v in color)
    return (int(round(color[0])), int(round(color[1])), int(round(color[2])), int(round(clamp(alpha) * 255)))


def composite_rgba(dst, src, pos):
    """alpha_composite that tolerates out-of-bounds destinations."""
    x, y = int(round(pos[0])), int(round(pos[1]))
    sx0 = max(0, -x)
    sy0 = max(0, -y)
    sx1 = min(src.width, dst.width - x)
    sy1 = min(src.height, dst.height - y)
    if sx1 <= sx0 or sy1 <= sy0:
        return
    dst.alpha_composite(src.crop((sx0, sy0, sx1, sy1)), (x + sx0, y + sy0))


def down_premul(img, ss, w, h, resample=Image.LANCZOS):
    """Downsample RGBA by integer factor with premultiplied alpha (no dark fringes)."""
    arr = np.asarray(img.convert("RGBA"), dtype=np.float32) / 255.0
    a = arr[..., 3:4]
    pm = np.concatenate([arr[..., :3] * a, a], axis=-1)
    chans = []
    for i in range(4):
        ch = Image.fromarray(np.clip(pm[..., i] * 255.0 + 0.5, 0, 255).astype(np.uint8), "L")
        chans.append(np.asarray(ch.resize((w, h), resample), dtype=np.float32) / 255.0)
    out = np.stack(chans, axis=-1)
    alpha = out[..., 3:4]
    rgb = np.where(alpha > 1e-4, out[..., :3] / np.maximum(alpha, 1e-4), 0.0)
    res = np.concatenate([np.clip(rgb, 0.0, 1.0), np.clip(alpha, 0.0, 1.0)], axis=-1)
    return Image.fromarray(np.clip(res * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGBA")


# --------------------------------------------------------------------------- #
# Supersampled tile helper
# --------------------------------------------------------------------------- #
class Tile:
    """A supersampled RGBA layer covering design-space box (x0,y0)-(x1,y1)."""

    def __init__(self, x0, y0, x1, y1, ss=SS):
        self.x0, self.y0, self.x1, self.y1, self.ss = x0, y0, x1, y1, ss
        self.w = x1 - x0
        self.h = y1 - y0
        self.img = Image.new("RGBA", (self.w * ss, self.h * ss), (0, 0, 0, 0))
        self.draw = ImageDraw.Draw(self.img)

    # design -> tile pixel coords
    def px(self, x):
        return (x - self.x0) * self.ss

    def py(self, y):
        return (y - self.y0) * self.ss

    def box(self, x0, y0, x1, y1):
        return [self.px(x0), self.py(y0), self.px(x1) - 1, self.py(y1) - 1]

    def rr(self, x0, y0, x1, y1, radius, fill=None, outline=None, width=1.0):
        """Rounded rectangle in design coordinates (geometric bounds)."""
        self.draw.rounded_rectangle(
            self.box(x0, y0, x1, y1),
            radius=radius * self.ss,
            fill=fill,
            outline=outline,
            width=max(1, int(round(width * self.ss))) if outline is not None else 0,
        )

    def rect(self, x0, y0, x1, y1, fill):
        self.draw.rectangle(self.box(x0, y0, x1, y1), fill=fill)

    def ellipse(self, cx, cy, rx, ry, fill=None, outline=None, width=1.0):
        self.draw.ellipse(
            [self.px(cx - rx), self.py(cy - ry), self.px(cx + rx), self.py(cy + ry)],
            fill=fill,
            outline=outline,
            width=max(1, int(round(width * self.ss))) if outline is not None else 0,
        )

    def poly(self, pts, fill):
        self.draw.polygon([(self.px(x), self.py(y)) for x, y in pts], fill=fill)

    def line(self, pts, fill, width, joint="curve"):
        self.draw.line(
            [(self.px(x), self.py(y)) for x, y in pts],
            fill=fill,
            width=max(1, int(round(width * self.ss))),
            joint=joint,
        )

    def arc(self, cx, cy, r, start_deg, end_deg, color, width):
        self.draw.arc(
            [self.px(cx - r), self.py(cy - r), self.px(cx + r), self.py(cy + r)],
            start=start_deg,
            end=end_deg,
            fill=color,
            width=max(1, int(round(width * self.ss))),
        )

    def alpha_mask(self, mask, color, alpha=1.0):
        """Composite a flat colour through an "L" mask (same tile pixel size)."""
        m = np.asarray(mask, dtype=np.float32) / 255.0 * alpha
        arr = np.zeros((self.img.height, self.img.width, 4), dtype=np.float32)
        arr[..., 0], arr[..., 1], arr[..., 2] = color[0], color[1], color[2]
        arr[..., 3] = np.clip(m * 255.0 + 0.5, 0, 255)
        self.img.alpha_composite(Image.fromarray(arr.astype(np.uint8), "RGBA"))

    def finish(self, base):
        small = down_premul(self.img, self.ss, self.w, self.h)
        base.alpha_composite(small, (self.x0, self.y0))


def fill_gradient(tile, box, c0, c1, gx, gy, radius=0.0, alpha=1.0, border=None, border_w=1.0):
    """Rounded rect filled with a linear gradient.

    Gradient parameter t = ((x-x0)*gx + (y-y0)*gy) / ((w)*gx + (h)*gy),
    i.e. (gx, gy) is the gradient direction weight per design pixel.
    """
    ss = tile.ss
    x0, y0, x1, y1 = box
    Wt, Ht = tile.img.size
    mask = Image.new("L", (Wt, Ht), 0)
    md = ImageDraw.Draw(mask)
    bx0, by0 = (x0 - tile.x0) * ss, (y0 - tile.y0) * ss
    bx1, by1 = (x1 - tile.x0) * ss, (y1 - tile.y0) * ss
    md.rounded_rectangle([bx0, by0, bx1 - 1, by1 - 1], radius=max(0.0, radius * ss), fill=255)
    xs = (np.arange(Wt, dtype=np.float32) + 0.5) / ss + tile.x0
    ys = (np.arange(Ht, dtype=np.float32) + 0.5) / ss + tile.y0
    X, Y = np.meshgrid(xs, ys)
    denom = (x1 - x0) * gx + (y1 - y0) * gy
    t = np.clip(((X - x0) * gx + (Y - y0) * gy) / denom, 0.0, 1.0)
    arr = np.zeros((Ht, Wt, 4), dtype=np.float32)
    for c in range(3):
        arr[..., c] = c0[c] + (c1[c] - c0[c]) * t
    arr[..., 3] = 255.0 * alpha * (np.asarray(mask, dtype=np.float32) / 255.0)
    tile.img.alpha_composite(Image.fromarray(np.clip(arr + 0.5, 0, 255).astype(np.uint8), "RGBA"))
    if border is not None:
        d = ImageDraw.Draw(tile.img)
        d.rounded_rectangle(
            [bx0, by0, bx1 - 1, by1 - 1],
            radius=max(0.0, radius * ss),
            outline=pa(border),
            width=max(1, int(round(border_w * ss))),
        )


# --------------------------------------------------------------------------- #
# Text rendering into a tile (ink-box fitted)
# --------------------------------------------------------------------------- #
def ink_image(text, font_path, size, color, ss, fit_w=None, fit_h=None, tracking=0.0):
    """Render text at supersampled size and crop to its ink bbox.

    fit_w / fit_h (design px) horizontally/vertically stretch the ink so the
    rendered word lands on the measured target box (keeps layout + weights
    identical to the reference).
    """
    font_px = max(6, int(round(size * ss)))
    font = ImageFont.truetype(font_path, font_px)
    cw = int(font.getlength(text)) + int(24 * ss) + 24
    ch = int(font_px * 2.4) + 24
    tmp = Image.new("RGBA", (max(cw, 8), max(ch, 8)), (0, 0, 0, 0))
    d = ImageDraw.Draw(tmp)
    fill = pa(color)
    if tracking:
        x = 8 * ss
        for chs in text:
            d.text((x, 6 * ss), chs, font=font, fill=fill)
            x += font.getlength(chs) + tracking * ss
    else:
        d.text((8 * ss, 6 * ss), text, font=font, fill=fill)
    arr = np.asarray(tmp)
    alpha = arr[..., 3]
    ys, xs = np.where(alpha > 5)
    if len(xs) == 0:
        return Image.new("RGBA", (1, 1), (0, 0, 0, 0))
    ink = tmp.crop((int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1))
    tw = int(round((fit_w if fit_w is not None else ink.width / ss) * ss))
    th = int(round((fit_h if fit_h is not None else ink.height / ss) * ss))
    tw, th = max(1, tw), max(1, th)
    if (tw, th) != ink.size:
        ink = ink.resize((tw, th), Image.LANCZOS)
    return ink


def put_text(tile, ink_x, ink_y, text, font_path, size, color, fit_w=None, fit_h=None, tracking=0.0):
    """Composite a text ink box with its top-left corner at design (ink_x, ink_y)."""
    ink = ink_image(text, font_path, size, color, tile.ss, fit_w, fit_h, tracking)
    px = int(round((ink_x - tile.x0) * tile.ss))
    py = int(round((ink_y - tile.y0) * tile.ss))
    composite_rgba(tile.img, ink, (px, py))


# --------------------------------------------------------------------------- #
# Tiny pixel-bitmap helper (used for the pixel-art toolbar icons)
# --------------------------------------------------------------------------- #
def draw_bitmap_runs(tile, runs, palette):
    """runs: iterable of (x0, y0, x1, y1, colour_key); x1/y1 exclusive, design px."""
    d = tile.draw
    for x0, y0, x1, y1, key in runs:
        d.rectangle(tile.box(x0, y0, x1, y1), fill=pa(palette[key]))


def bitmap_to_runs(rows, origin, palette_keys, row0):
    """Convert an ASCII pixel-art bitmap into run-length rectangles.

    rows: list of strings ('X' = pixel, anything else = empty); origin=(x,y) of
    the first character; palette_keys maps each character to a palette key.
    """
    runs = []
    ox, oy = origin
    for j, row in enumerate(rows):
        y = oy + j
        i = 0
        while i < len(row):
            ch = row[i]
            if ch in palette_keys:
                k = i
                while k < len(row) and row[k] == ch:
                    k += 1
                runs.append((ox + i, y, ox + k, y + 1, palette_keys[ch]))
                i = k
            else:
                i += 1
    return runs


# --------------------------------------------------------------------------- #
# 1. Top-left "Free Time" panel
# --------------------------------------------------------------------------- #
PANEL_TL = (33.0, 37.0, 213.0, 100.0, 4.5)   # x0,y0,x1,y1,r


def render_topleft(base):
    t = Tile(25, 29, 222, 108)
    ss = t.ss
    x0, y0, x1, y1, r = PANEL_TL
    Wt, Ht = t.img.size

    # --- panel body: translucent charcoal + orange accent bar clipped to the rounded shape
    mask_img = Image.new("L", (Wt, Ht), 0)
    ImageDraw.Draw(mask_img).rounded_rectangle(
        [t.px(x0), t.py(y0), t.px(x1) - 1, t.py(y1) - 1], radius=r * ss, fill=255)
    mask = np.asarray(mask_img, dtype=np.float32) / 255.0
    xs = (np.arange(Wt, dtype=np.float32) + 0.5) / ss + t.x0
    X = np.broadcast_to(xs[None, :], (Ht, Wt))
    arr = np.zeros((Ht, Wt, 4), dtype=np.float32)
    # body fill, alpha 0.94
    for c in range(3):
        arr[..., c] = PANEL_FILL[c]
    arr[..., 3] = 255.0 * 0.94
    # accent bar: x in [33, 36.2)
    bar = np.clip((X - 33.0) / 0.08, 0, 1) * np.clip((36.2 - X) / 0.08, 0, 1)
    for c in range(3):
        arr[..., c] = arr[..., c] * (1 - bar) + ORANGE[c] * bar
    arr[..., 3] = (arr[..., 3] * (1 - bar) + 255.0 * bar)
    arr[..., 3] *= mask
    t.img.alpha_composite(Image.fromarray(np.clip(arr + 0.5, 0, 255).astype(np.uint8), "RGBA"))

    # --- 1px dark border, only where the accent bar does not cover it
    border_layer = Image.new("RGBA", (Wt, Ht), (0, 0, 0, 0))
    bd = ImageDraw.Draw(border_layer)
    bd.rounded_rectangle([t.px(x0), t.py(y0), t.px(x1) - 1, t.py(y1) - 1], radius=r * ss,
                         outline=pa(PANEL_BORDER), width=ss)
    # erase border over accent bar (design x < 36.2)
    bd.rectangle([t.px(x0 - 1), t.py(y0 - 1), t.px(36.2), t.py(y1 + 1)], fill=(0, 0, 0, 0))
    # keep accent bar's own left edge crisp: re-add orange into the border area
    bar_layer = Image.new("RGBA", (Wt, Ht), (0, 0, 0, 0))
    bar_d = ImageDraw.Draw(bar_layer)
    bar_d.rectangle([t.px(x0 - 1), t.py(y0 - 1), t.px(36.2), t.py(y1 + 1)], fill=pa(ORANGE))
    # clip bar layer with panel mask
    ba = np.asarray(bar_layer, dtype=np.uint8).copy()
    ba[..., 3] = (ba[..., 3].astype(np.float32) * mask).astype(np.uint8)
    t.img.alpha_composite(border_layer)
    t.img.alpha_composite(Image.fromarray(ba, "RGBA"))

    # --- infinity icon: two merged lobed rings (classic "infinity" glyph):
    #     outer envelope from measured half-width table, with teardrop holes.
    inf = Image.new("RGBA", (Wt, Ht), (0, 0, 0, 0))
    idraw = ImageDraw.Draw(inf)
    cy_inf, Lc, Rc, Hlc, Hrc = 69.45, 61.45, 78.35, 62.25, 77.35
    # signed dy -> half-width; the glyph is slightly top-heavy (narrower crown,
    # fuller lower lobes), matching the target's infinity mark.
    h_outer = [(-8.6, 0.0), (-8.2, 0.9), (-7.9, 1.5), (-6.9, 3.7), (-5.9, 5.3),
               (-4.9, 6.9), (-3.9, 7.7), (-2.0, 8.5), (0.0, 8.68), (2.0, 8.6),
               (3.0, 8.45), (4.0, 7.8), (5.0, 6.9), (6.0, 6.3), (7.0, 5.4),
               (8.0, 4.0), (8.6, 2.2), (8.9, 0.0)]
    h_hole = [(0.0, 3.55), (0.6, 3.2), (1.4, 2.55), (2.2, 1.4), (2.6, 0.3), (2.8, 0.0)]

    def _interp(tab, x):
        if x <= tab[0][0]:
            return tab[0][1]
        if x >= tab[-1][0]:
            return tab[-1][1]
        for i in range(len(tab) - 1):
            if tab[i][0] <= x <= tab[i + 1][0]:
                u = (x - tab[i][0]) / (tab[i + 1][0] - tab[i][0])
                return tab[i][1] + (tab[i + 1][1] - tab[i][1]) * u
        return 0.0

    sub = 4  # sub-scanlines per design pixel
    for yy in range(60, 79):
        for k in range(sub):
            yc = yy + (k + 0.5) / sub
            d_signed = yc - cy_inf
            dy = abs(d_signed)
            h = _interp(h_outer, d_signed)
            if h <= 0.02:
                continue
            spans = []
            if dy <= 4.05:
                spans.append((Lc - h, Rc + h))
            else:
                spans.append((Lc - h, Lc + h))
                spans.append((Rc - h, Rc + h))
            hh = _interp(h_hole, dy) if dy < 2.6 else 0.0
            if hh > 0.02:
                holes = [(Hlc - hh, Hlc + hh), (Hrc - hh, Hrc + hh)]
                new_spans = []
                for (a0, a1) in spans:
                    pieces = [(a0, a1)]
                    for (h0, h1) in holes:
                        nxt = []
                        for (p0, p1) in pieces:
                            if h1 <= p0 or h0 >= p1:
                                nxt.append((p0, p1))
                            else:
                                if h0 > p0:
                                    nxt.append((p0, h0))
                                if h1 < p1:
                                    nxt.append((h1, p1))
                        pieces = nxt
                    new_spans += pieces
                spans = new_spans
            for (a0, a1) in spans:
                if a1 - a0 > 0.02:
                    rx0 = t.px(a0)
                    rx1 = max(rx0 + 1, t.px(a1) - 1)
                    idraw.rectangle([rx0, t.py(yy + k / sub), rx1, t.py(yy + (k + 1) / sub) - 1],
                                    fill=pa(ORANGE))
    t.img.alpha_composite(inf)

    # --- vertical divider
    div = Image.new("RGBA", (Wt, Ht), (0, 0, 0, 0))
    ImageDraw.Draw(div).rectangle([t.px(102.7), t.py(48.6), t.px(103.8), t.py(87.4)], fill=(226, 228, 226, 92))
    t.img.alpha_composite(div)

    # --- texts
    put_text(t, 119.0, 51.0, "Free Time", FONT_BOLD, 16.2, CREAM, fit_w=77.0, fit_h=13.0)
    put_text(t, 119.0, 73.0, "54,195 pts", FONT_BOLD, 14.4, CREAM_DIM, fit_w=73.0, fit_h=14.0)

    t.finish(base)


# --------------------------------------------------------------------------- #
# 2. Top-right "Menu / Esc" panel
# --------------------------------------------------------------------------- #
PANEL_TR = (1718.0, 37.0, 1863.0, 81.0, 4.5)


def render_topright(base):
    t = Tile(1710, 29, 1872, 90)
    ss = t.ss
    x0, y0, x1, y1, r = PANEL_TR
    fill_gradient(t, (x0, y0, x1, y1), PANEL_FILL, PANEL_FILL, 1.0, 0.0,
                  radius=r, alpha=0.94, border=PANEL_BORDER, border_w=1.0)

    # hamburger: 3 cream bars, slightly differing thickness as in the target
    for by0, by1 in ((52.75, 54.45), (58.30, 60.20), (63.90, 66.00)):
        t.rr(1735.6, by0, 1751.1, by1, 0.85, fill=pa(CREAM))

    put_text(t, 1764.0, 52.0, "Menu", FONT_BOLD, 15.6, CREAM, fit_w=43.0, fit_h=12.0)

    # Esc keycap (outline only)
    t.rr(1820.0, 50.0, 1848.0, 69.0, 3.6, outline=pa((128, 130, 132)), width=1.15)
    put_text(t, 1824.2, 54.0, "Esc", FONT_BOLD, 11.4, CREAM, fit_w=18.6, fit_h=8.0)

    t.finish(base)


# --------------------------------------------------------------------------- #
# 3. Hotbar
# --------------------------------------------------------------------------- #
def _weapon_runs(which, origin_x, origin_y):
    """Vector-ish pixel runs for the four weapon icons, authored in reference
    coordinates (Rocket card origin at 623,768 == Cutter (787,773) etc.)."""
    runs = []

    def R(x0, y0, x1, y1):
        runs.append((origin_x + x0, origin_y + y0, origin_x + x1, origin_y + y1))

    def poly(pts):
        # axis-aligned / slanted shapes get rasterised as thin scanline runs
        ys = [p[1] for p in pts]
        y_min, y_max = int(math.floor(min(ys))), int(math.ceil(max(ys)))
        for yy in range(y_min, y_max):
            yc = yy + 0.5
            xs = []
            n = len(pts)
            for i in range(n):
                xa, ya = pts[i]
                xb, yb = pts[(i + 1) % n]
                if (ya <= yc < yb) or (yb <= yc < ya):
                    xs.append(xa + (yc - ya) * (xb - xa) / (yb - ya))
            if len(xs) >= 2:
                xs.sort()
                for k in range(0, len(xs) - 1, 2):
                    xa, xb = xs[k], xs[k + 1]
                    if xb - xa > 0.05:
                        R(xa, yy, xb, yy + 1)

    if which == "rocket":
        # local coordinates relative to the (selected) reference card origin 623,768
        # scope
        R(81.0, 26.0, 95.0, 29.6)
        # tiny sight ring: outer cream disc, hole cut later in the layer
        t_r = 2.15
        cx, cy = 84.7, 29.9
        R(cx - t_r, cy - t_r, cx + t_r, cy + t_r)
        # top knob / antenna
        R(63.0, 29.0, 65.9, 33.2)
        # upper body
        R(67.0, 31.2, 104.0, 33.2)
        R(62.2, 33.2, 104.0, 41.5)
        # main barrel
        R(60.2, 33.9, 108.0, 41.6)
        # bottom step (left/mid only)
        R(60.2, 41.0, 96.0, 42.2)
        # grip (slanted, leaning left toward the bottom)
        poly([(86.9, 41.6), (93.6, 41.6), (93.6, 47.6), (92.6, 49.9), (86.0, 49.9), (86.9, 47.4)])
        # fore grip
        poly([(68.8, 41.6), (74.6, 41.6), (74.1, 44.8), (68.1, 44.8), (68.8, 43.4)])
        # rear stock block + neck
        R(47.0, 32.2, 54.2, 42.2)
        R(53.2, 34.0, 58.2, 41.2)
        R(55.0, 33.4, 60.4, 41.8)
        # right end block (notched on its left side)
        R(118.3, 31.0, 124.0, 42.6)
        R(110.0, 33.0, 124.0, 41.0)
        # re-draw the sight ring cream over the scope edge
        R(cx - t_r, cy - t_r, cx + t_r, cy + t_r)
    elif which == "cutter":
        # reference card origin for cutter is (787,773)
        # stock block
        R(49.0, 30.2, 57.2, 41.4)
        # top floating bar
        R(66.0, 26.0, 85.0, 29.2)
        # top bridge (continuous top line)
        R(49.0, 31.8, 95.5, 33.2)
        # upper body block
        R(66.8, 30.0, 93.8, 33.4)
        # main body
        R(60.0, 33.0, 97.5, 42.4)
        # nose / blade housing
        poly([(96.0, 33.2), (114.0, 34.2), (122.6, 36.0), (122.6, 39.2), (115.0, 40.8),
              (96.0, 42.0)])
        # rear bottom lip + body bottom
        R(57.0, 41.2, 95.0, 42.6)
        # grip (slants left toward the bottom)
        poly([(70.6, 41.8), (95.0, 41.8), (93.4, 44.9), (79.8, 45.3), (78.8, 48.0), (77.4, 51.8),
              (68.8, 51.8), (70.0, 47.8), (70.6, 45.0)])
        # ---- cut-outs (holes) are handled by the caller via _weapon_holes
    elif which == "torch":
        # reference card origin for torch is (951,773)
        # top emitter block
        R(61.0, 25.0, 76.0, 29.2)
        # floating small bar
        R(86.0, 28.8, 100.6, 32.0)
        # upper housing (sloped sides)
        poly([(61.2, 30.6), (79.4, 30.6), (83.6, 34.3), (83.6, 35.5), (56.2, 35.5),
              (57.8, 33.8), (59.2, 32.2), (60.2, 31.2)])
        # barrel
        R(83.4, 35.3, 106.0, 40.5)
        # muzzle block
        R(104.9, 33.2, 112.0, 42.6)
        # left emitter stub
        R(49.0, 35.5, 59.0, 42.3)
        # bottom bridge / lower housing
        R(49.0, 40.0, 87.4, 41.5)
        R(50.0, 41.4, 86.2, 42.6)
        R(56.8, 42.5, 85.2, 44.0)
        R(67.6, 43.9, 84.4, 45.3)
        # grip
        poly([(68.2, 45.2), (75.4, 45.2), (74.8, 48.6), (73.9, 52.7), (67.0, 52.7),
              (67.4, 48.8)])
        # flame (two tongues, outer)
        poly([(114.4, 42.2), (114.2, 40.4), (114.5, 38.8), (115.3, 37.3), (116.5, 36.0),
              (117.6, 34.6), (118.0, 33.2), (118.4, 31.8), (119.1, 30.4), (119.8, 29.0),
              (120.6, 30.6), (121.6, 31.8), (122.4, 33.4), (123.1, 35.0), (123.4, 36.8),
              (123.3, 38.4), (122.8, 39.8), (122.0, 41.0), (121.3, 42.0), (120.7, 42.8),
              (119.8, 42.8), (119.6, 42.0), (119.2, 40.6), (118.7, 39.4), (118.2, 39.0),
              (118.0, 40.2), (117.6, 41.5), (117.2, 42.5), (116.2, 42.7), (115.2, 42.7)])
        # flame inner dark notch (will be cut later)
    elif which == "all":
        # 2x2 rounded-square outlines; reference card origin (1115,773)
        for (ox, oy) in ((72.0, 24.0), (88.0, 24.0), (72.0, 40.0), (88.0, 40.0)):
            _rounded_frame(runs, origin_x + ox, origin_y + oy, 13.0, 13.0, 2.25, 2.35)
    return runs


def _rounded_frame(out, x0, y0, w, h, stroke, radius):
    """Append runs approximating a rounded-rect outline (pixel blocks)."""
    # top & bottom bars (inset by radius-0.3), left & right bars
    out.append((x0 + radius - 0.4, y0, x0 + w - radius + 0.4, y0 + stroke))
    out.append((x0 + radius - 0.4, y0 + h - stroke, x0 + w - radius + 0.4, y0 + h))
    out.append((x0, y0 + radius - 0.4, x0 + stroke, y0 + h - radius + 0.4))
    out.append((x0 + w - stroke, y0 + radius - 0.4, x0 + w, y0 + h - radius + 0.4))
    # corner pixels (staircase like the pixel-art original)
    s = stroke
    corners = [
        (x0 + s, y0 + s, 1.0), (x0 + w - s - 1.0, y0 + s, 1.0),
        (x0 + s, y0 + h - s - 1.0, 1.0), (x0 + w - s - 1.0, y0 + h - s - 1.0, 1.0),
    ]
    for cx, cy, _u in corners:
        out.append((cx, cy, cx + 1.0, cy + 1.0))


def _weapon_holes(which, origin_x, origin_y):
    """Returns ('circle'|'rect', params) cut-outs for the weapon icons."""
    holes = []
    if which == "rocket":
        # sight ring hole
        holes.append(("circle", (origin_x + 84.7, origin_y + 29.9, 1.05)))
        # gap between the scope bar and the body (a small notch at the scope base)
        holes.append(("rect", (origin_x + 83.4, origin_y + 28.9, origin_x + 86.0, origin_y + 30.6, 0.3)))
    elif which == "cutter":
        # 4 vertical slots in the body
        for xa, xb in ((57.4, 59.5), (66.2, 68.6), (73.0, 75.5), (79.9, 81.9)):
            holes.append(("rect", (origin_x + xa, origin_y + 33.4, origin_x + xb, origin_y + 39.0, 0.6)))
        # long slot in the blade housing
        holes.append(("rect", (origin_x + 98.2, origin_y + 36.8, origin_x + 111.8, origin_y + 39.2, 1.0)))
    elif which == "torch":
        # long horizontal slot in the housing
        holes.append(("rect", (origin_x + 59.2, origin_y + 36.0, origin_x + 76.2, origin_y + 40.1, 0.8)))
        # flame inner cut / notch (small dark wedge separating the tongues)
        holes.append(("poly", [(origin_x + 118.9, origin_y + 38.0), (origin_x + 119.9, origin_y + 39.7),
                               (origin_x + 120.0, origin_y + 41.3), (origin_x + 119.4, origin_y + 40.4)]))
    return holes


def draw_weapon_icon(tile, which, ox, oy, color):
    """Draw one weapon silhouette centred on the card with origin (ox, oy)."""
    # draw at final design scale *inside* a supersampled helper layer so the
    # scanline rasterisation is crisp, then let the tile downsample it.
    layer = Image.new("RGBA", tile.img.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    for (x0, y0, x1, y1) in _weapon_runs(which, ox, oy):
        d.rectangle(tile.box(x0, y0, x1, y1), fill=pa(color))
    for kind, params in _weapon_holes(which, ox, oy):
        if kind == "circle":
            cx, cy, r = params
            d.ellipse([tile.px(cx - r), tile.py(cy - r), tile.px(cx + r), tile.py(cy + r)], fill=(0, 0, 0, 0))
        elif kind == "rect":
            x0, y0, x1, y1, r = params
            d.rounded_rectangle(tile.box(x0, y0, x1, y1), radius=r * tile.ss, fill=(0, 0, 0, 0))
        elif kind == "poly":
            d.polygon([(tile.px(px), tile.py(py)) for px, py in params], fill=(0, 0, 0, 0))
    tile.img.alpha_composite(layer)


def render_hotbar(base, selected):
    """selected: 0..3 (Rocket / Cutter / Torch / All weapons)."""
    t = Tile(612, 758, 1284, 880)
    ss = t.ss
    for i in range(4):
        cx0 = CARD_X0[i]
        cy0 = CARD_Y_SEL if i == selected else CARD_Y_DARK
        cx1, cy1 = cx0 + CARD_W, cy0 + CARD_H
        if i == selected:
            fill_gradient(t, (cx0, cy0, cx1, cy1), SEL_GRAD_A, SEL_GRAD_B, 0.245, 0.11,
                          radius=4.0, alpha=1.0, border=SEL_BORDER, border_w=1.0)
        else:
            fill_gradient(t, (cx0, cy0, cx1, cy1), DARK_GRAD_A, DARK_GRAD_B, 0.059, 0.114,
                          radius=4.0, alpha=1.0, border=DARK_BORDER, border_w=1.0)

        # key hint box (outline only)
        sel = (i == selected)
        kb = KEYBOX_SEL if sel else KEYBOX_DARK
        t.rr(cx0 + 6.0, cy0 + 6.0, cx0 + 25.0, cy0 + 25.0, 2.6, outline=pa(kb), width=1.0)

        # weapon silhouette
        draw_weapon_icon(t, ["rocket", "cutter", "torch", "all"][i], cx0, cy0, ICON_CREAM)

        # key glyph
        card = CARDS[i]
        kx, ky, kw, kh = card["key_box"]
        put_text(t, cx0 + kx, cy0 + ky + 0.25, card["key"], FONT_BOLD, 11.6, ICON_CREAM,
                 fit_w=max(1.0, kw - 0.4), fit_h=max(1.0, kh - 0.55))

        # label
        lx, ly, lw, lh = card["label_box"]
        put_text(t, cx0 + lx, cy0 + ly, card["label"], FONT_BOLD, 17.5, CREAM, fit_w=lw, fit_h=lh)

    t.finish(base)


# --------------------------------------------------------------------------- #
# 4. Centre tag ("V 19 m") + reticle
# --------------------------------------------------------------------------- #
def render_center(base):
    t = Tile(905, 402, 992, 474)
    ss = t.ss

    # --- tag: translucent dark navy rounded plate (no outline in the target)
    x0, y0, x1, y1, r = 916.0, 409.4, 980.8, 430.1, 4.6
    Wt, Ht = t.img.size
    mask = Image.new("L", (Wt, Ht), 0)
    ImageDraw.Draw(mask).rounded_rectangle([t.px(x0), t.py(y0), t.px(x1) - 1, t.py(y1) - 1], radius=r * ss, fill=255)
    m = np.asarray(mask, dtype=np.float32) / 255.0
    arr = np.zeros((Ht, Wt, 4), dtype=np.float32)
    arr[..., 0], arr[..., 1], arr[..., 2] = 5.0, 15.0, 24.0
    arr[..., 3] = 255.0 * 0.80 * m
    t.img.alpha_composite(Image.fromarray(np.clip(arr + 0.5, 0, 255).astype(np.uint8), "RGBA"))

    # --- tag text: three runs placed at measured x positions (wide gap after "V")
    put_text(t, 922.0, 415.0, "V", FONT_BOLD, 13.6, TEAL, fit_w=8.4, fit_h=9.0)
    put_text(t, 945.0, 415.0, "19", FONT_BOLD, 13.6, TEAL, fit_w=14.4, fit_h=9.0)
    put_text(t, 966.6, 417.0, "m", FONT_BOLD, 13.6, TEAL, fit_w=7.6, fit_h=7.0)

    # --- teal arcs: two ~85-degree parentheses centred on the crosshair
    cx, cy, r_arc = 947.6, 452.6, 16.15
    arc_w = 2.45
    for a0, a1 in ((137.5, 222.5), (-42.5, 42.5)):
        t.arc(cx, cy, r_arc, a0, a1, pa(TEAL), arc_w)
        # round caps
        for ang in (a0, a1):
            ex = cx + r_arc * math.cos(math.radians(ang))
            ey = cy + r_arc * math.sin(math.radians(ang))
            t.ellipse(ex, ey, arc_w / 2 - 0.05, arc_w / 2 - 0.05, fill=pa(TEAL))

    # --- crosshair: dark outline + cream inner bars + centre dot
    ink = pa(INK)
    white = pa(ICON_CREAM)
    # outer dark shapes
    t.rr(945.9, 441.8, 950.2, 449.0, 1.8, fill=ink)        # top
    t.rr(945.9, 456.2, 950.2, 463.4, 1.8, fill=ink)        # bottom
    t.rr(936.9, 450.8, 944.1, 455.0, 1.7, fill=ink)        # left
    t.rr(950.9, 450.8, 958.1, 455.0, 1.7, fill=ink)        # right
    t.ellipse(947.65, 452.85, 3.15, 3.15, fill=ink)        # centre ring
    # inner cream shapes
    t.rr(947.0, 442.85, 949.1, 447.95, 0.95, fill=white)   # top
    t.rr(947.0, 457.25, 949.1, 462.35, 0.95, fill=white)   # bottom
    t.rr(937.95, 451.85, 943.05, 453.95, 0.95, fill=white)  # left
    t.rr(951.95, 451.85, 957.05, 453.95, 0.95, fill=white)  # right
    t.ellipse(947.65, 452.9, 2.05, 2.05, fill=white)       # centre dot

    t.finish(base)


# --------------------------------------------------------------------------- #
# 5. Right-edge vertical toolbar
# --------------------------------------------------------------------------- #
BAR_RECT = (1856.0, 273.0, 1898.0, 473.0, 3.0)


def render_rightbar(base):
    t = Tile(1850, 266, 1898, 480)
    ss = t.ss
    x0, y0, x1, y1, r = BAR_RECT
    # navy pill; the right side is flush with the screen edge and has no visible
    # outline (only the rounded corner arcs touch the edge)
    fill_gradient(t, (x0, y0, x1, y1), BAG_FILL, BAG_FILL, 1.0, 0.0,
                  radius=r, alpha=1.0, border=BAG_BORDER, border_w=1.0)
    # hide the straight right border (matches target: only corner arcs show it)
    t.rect(1897.05, 276.2, 1898.02, 469.8, pa(BAG_FILL))

    pal = {"g": TOOL_GRAY, "y": GOLD, "w": HEART_WHITE}
    runs = []
    # --- icon 1: two offset half-discs + gold sparkle (x0=1869, y0=282)
    i1 = [
        "..............y....",  # 282
        "..............y....",
        ".............yyy...",
        "............yyyyy..",
        "....gg....yyyyyyyyy",  # 286
        "..gggg......yyyyy..",
        ".ggggg.......yyy...",
        ".ggggg........y....",
        "gggggg........y....",
        "gggggg.............",
        "gggggg...gg........",
        "gggggg...gggg......",
        ".ggggg...ggggg.....",
        ".ggggg...ggggg.....",
        "..gggg...gggggg....",
        "....gg...gggggg....",
        ".........gggggg....",
        ".........gggggg....",
        ".........ggggg.....",
        ".........ggggg.....",
        "........gggg.......",
        "........gg.........",
    ]
    # fix the shared row: sparkle bar and left half-disc overlap on row 286
    i1_runs = []
    for j, row in enumerate(i1):
        y = 282 + j
        i = 0
        while i < len(row):
            ch = row[i]
            if ch in pal:
                k = i
                while k < len(row) and row[k] == ch:
                    k += 1
                i1_runs.append((1869 + i, y, 1869 + k, y + 1, ch))
                i = k
            else:
                i += 1
    runs += i1_runs
    # --- icon 2: star (x0=1869, y0=324)
    i2 = [
        "........XX........",
        "........XX........",
        ".......XXXX.......",
        ".......XXXX.......",
        "......XXXXXX......",
        "XXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXX",
        ".XXXXXXXXXXXXXXXX.",
        "..XXXXXXXXXXXXXX..",
        "...XXXXXXXXXXXX...",
        "....XXXXXXXXXX....",
        "....XXXXXXXXXX....",
        "...XXXXXXXXXXXX...",
        "...XXXXX..XXXXX...",
        "..XXXXX....XXXXX..",
        "..XXXX......XXXX..",
        ".XXX..........XXX.",
        ".XX............XX.",
    ]
    runs += bitmap_to_runs(i2, (1869, 324), {"X": "g"}, 324)
    # --- icon 3: person + plus (x0=1870, y0=365)
    i3 = [
        ".....XXXX.......",
        ".....XXXX.......",
        "....XXXXXX......",
        "....XXXXXX......",
        ".....XXXX.......",
        ".....XXXX.......",
        "................",
        "................",
        "..XXXXXXX.......",
        "..XXXXXXX.......",
        "XXXXXXXXX...XX..",
        "XXXXXXXXX...XX..",
        "XXXXXXXXX.XXXXXX",
        "XXXXXXXXX.XXXXXX",
        "XXXXXXXXX...XX..",
        "XXXXXXXXX...XX..",
        "XXXXXXXXX.......",
    ]
    runs += bitmap_to_runs(i3, (1870, 365), {"X": "g"}, 365)
    # --- icon 4: skip / next (x0=1870, y0=404)
    i4 = [
        "XXXX.........XXX",
        "XXXX.........XXX",
        "XXXXXX.......XXX",
        "XXXXXX.......XXX",
        "XXXXXXXX.....XXX",
        "XXXXXXXX.....XXX",
        "XXXXXXXXXX...XXX",
        "XXXXXXXXXX...XXX",
        "XXXXXXXXXXXX.XXX",
        "XXXXXXXXXXXX.XXX",
        "XXXXXXXXXX...XXX",
        "XXXXXXXXXX...XXX",
        "XXXXXXXX.....XXX",
        "XXXXXXXX.....XXX",
        "XXXXXX.......XXX",
        "XXXXXX.......XXX",
        "XXXX.........XXX",
        "XXXX.........XXX",
    ]
    runs += bitmap_to_runs(i4, (1870, 404), {"X": "g"}, 404)
    # --- icon 5: heart (x0=1869, y0=439)
    i5 = [
        "...XXXXX..XXXXX...",
        "...XXXXX..XXXXX...",
        "...XXXXX..XXXXX...",
        "XXX.....XX....XXX",
        "XXX.....XX....XXX",
        "XXX..........XXX",
        "XXX..........XXX",
        "XXX..........XXX",
        "...XX......XX...",
        "...XX......XX...",
        "...XX......XX...",
        "....XXX..XXX....",
        "....XXX..XXX....",
        "......XXXX......",
        "......XXXX......",
        "......XXXX......",
    ]
    runs += bitmap_to_runs(i5, (1869, 439), {"X": "w"}, 439)
    draw_bitmap_runs(t, runs, pal)

    # "7.3k" under the heart
    put_text(t, 1866.0, 457.6, "7.3k", FONT_BOLD, 12.2, HEART_WHITE, fit_w=24.0, fit_h=9.0)

    t.finish(base)


# --------------------------------------------------------------------------- #
# 6. Colour wheel button
# --------------------------------------------------------------------------- #
WHEEL_C = (1795.5, 500.2)
WHEEL_R = 20.0
LOGO_C = (1795.5, 500.55)
RING_C = (1796.0, 500.5)
RING_R = 24.0
RING_W = 3.6
RING_START = 269.0      # yellow arc starts at 12 o'clock ...
RING_END = 592.0        # ... and sweeps clockwise to 232 deg (gap: upper-left, ~37 deg)

# "C" logo gradient: radial colour ramps at 5 normalised radii (inner -> outer)
# for every sampled angle (deg, clockwise from +x, y down).  Derived from the
# target's colour-wheel monogram: crimson inner edge -> orange top -> pink/magenta
# left -> violet/blue lower-left -> cyan bottom.
C_TS = (0.12, 0.22, 0.32, 0.42, 0.52, 0.62, 0.72, 0.82, 0.9)
C_RADIAL = [
    (-180, [(132, 44, 165), (144, 12, 156), (177, 12, 154), (209, 14, 149), (234, 21, 142), (249, 32, 134), (254, 45, 127), (254, 60, 124), (252, 96, 142)]),
    (-170, [(145, 39, 162), (165, 12, 151), (202, 14, 146), (233, 20, 137), (250, 32, 127), (254, 49, 120), (254, 67, 120), (254, 90, 119), (252, 134, 144)]),
    (-160, [(160, 47, 162), (178, 11, 145), (213, 15, 138), (239, 22, 129), (251, 36, 119), (254, 53, 114), (254, 74, 113), (253, 99, 109), (252, 122, 108)]),
    (-150, [(172, 42, 157), (192, 11, 138), (224, 17, 130), (244, 24, 120), (252, 39, 111), (254, 56, 107), (254, 82, 98), (254, 112, 84), (253, 135, 74)]),
    (-140, [(177, 24, 143), (205, 13, 130), (231, 19, 121), (246, 28, 110), (252, 40, 101), (254, 56, 91), (254, 78, 76), (254, 100, 62), (254, 145, 58)]),
    (-130, [(189, 14, 131), (210, 13, 121), (230, 17, 111), (243, 24, 101), (250, 32, 91), (253, 42, 78), (254, 88, 56), (253, 158, 50), (254, 182, 60)]),
    (-120, [(199, 94, 168), (195, 19, 123), (214, 13, 108), (228, 16, 96), (238, 18, 82), (245, 24, 66), (250, 82, 54), (253, 152, 60), (254, 192, 68)]),
    (-110, [(190, 31, 126), (196, 12, 107), (207, 12, 96), (215, 11, 85), (220, 8, 74), (238, 66, 64), (250, 150, 64), (253, 180, 64), (254, 196, 74)]),
    (-100, [(201, 116, 173), (177, 23, 117), (180, 9, 99), (187, 8, 89), (213, 62, 75), (247, 145, 65), (253, 163, 64), (254, 175, 64), (254, 190, 78)]),
    (-90, [(158, 40, 126), (155, 24, 105), (168, 31, 89), (222, 102, 71), (252, 144, 61), (252, 148, 62), (252, 151, 62), (252, 162, 66), (253, 176, 82)]),
    (-80, [(170, 20, 100), (200, 45, 84), (250, 120, 66), (253, 132, 64), (253, 136, 63), (252, 143, 66), (252, 150, 72), (253, 160, 78), (253, 175, 90)]),
    (-70, [(240, 128, 103), (247, 113, 80), (253, 112, 73), (253, 113, 70), (253, 115, 69), (253, 117, 68), (254, 119, 69), (253, 137, 89), (251, 163, 123)]),
    (-60, [(253, 124, 111), (254, 98, 79), (253, 95, 78), (253, 95, 78), (254, 96, 77), (254, 97, 78), (254, 98, 78), (253, 106, 80), (253, 113, 97)]),
    (-50, [(251, 116, 123), (253, 88, 93), (254, 77, 87), (254, 77, 86), (254, 77, 86), (254, 76, 85), (253, 78, 86), (253, 86, 94), (251, 106, 112)]),
    (-40, [(250, 139, 161), (251, 93, 125), (252, 66, 103), (252, 61, 101), (252, 63, 100), (251, 66, 105), (250, 70, 110), (251, 76, 116), (251, 102, 136)]),
    (-30, [(251, 190, 214), (249, 167, 199), (248, 134, 184), (248, 104, 170), (248, 88, 158), (248, 76, 149), (249, 68, 142), (249, 79, 148), (250, 107, 164)]),
    (-20, [(249, 194, 225), (249, 195, 225), (249, 196, 226), (250, 199, 228), (250, 202, 229), (251, 207, 232), (251, 212, 234), (252, 218, 237), (252, 223, 239)]),
    (-25, [(247, 132, 188), (247, 119, 181), (247, 106, 173), (247, 94, 168), (247, 93, 162), (247, 84, 167), (247, 97, 174), (248, 113, 182), (248, 126, 188)]),
    (25, [(167, 241, 249), (153, 240, 249), (139, 238, 249), (125, 236, 248), (120, 236, 248), (126, 237, 249), (132, 238, 249), (139, 239, 249), (145, 240, 249)]),
    (30, [(67, 234, 248), (55, 234, 249), (48, 234, 249), (43, 235, 250), (38, 236, 250), (47, 236, 251), (65, 237, 251), (83, 239, 252), (98, 241, 252)]),
    (40, [(59, 234, 249), (32, 234, 251), (13, 236, 252), (9, 238, 253), (12, 241, 253), (15, 244, 252), (18, 246, 252), (24, 248, 252), (64, 249, 252)]),
    (50, [(53, 228, 248), (17, 229, 250), (6, 232, 252), (6, 236, 252), (6, 241, 253), (8, 245, 254), (18, 248, 253), (73, 250, 252), (125, 251, 251)]),
    (60, [(12, 211, 239), (6, 217, 243), (6, 223, 246), (7, 228, 249), (8, 233, 252), (26, 238, 253), (69, 243, 251), (127, 247, 251), (176, 250, 251)]),
    (70, [(36, 193, 224), (19, 194, 226), (6, 196, 228), (5, 201, 233), (4, 207, 237), (5, 212, 241), (7, 217, 245), (20, 223, 248), (64, 231, 249)]),
    (80, [(10, 164, 203), (5, 169, 206), (4, 174, 211), (4, 180, 216), (4, 187, 222), (4, 196, 229), (55, 210, 235), (138, 227, 241), (191, 238, 245)]),
    (90, [(31, 144, 185), (4, 137, 182), (4, 143, 187), (4, 149, 192), (4, 156, 196), (4, 163, 203), (6, 171, 210), (103, 203, 225), (179, 227, 238)]),
    (100, [(126, 171, 197), (38, 120, 164), (4, 105, 156), (3, 112, 163), (3, 118, 168), (3, 124, 172), (3, 131, 178), (9, 140, 184), (25, 150, 190)]),
    (110, [(42, 99, 152), (8, 80, 139), (4, 84, 141), (3, 89, 144), (2, 94, 147), (2, 98, 150), (3, 103, 155), (45, 132, 173), (147, 192, 212)]),
    (120, [(15, 58, 135), (9, 60, 134), (8, 62, 135), (7, 65, 136), (7, 68, 136), (7, 70, 136), (7, 74, 138), (59, 112, 162), (164, 187, 210)]),
    (130, [(37, 46, 140), (26, 42, 138), (27, 44, 139), (28, 45, 140), (30, 46, 141), (29, 46, 141), (30, 47, 141), (31, 50, 143), (75, 92, 165)]),
    (140, [(76, 64, 156), (49, 31, 143), (55, 32, 146), (61, 32, 148), (65, 32, 150), (73, 31, 152), (79, 30, 154), (85, 30, 158), (109, 58, 172)]),
    (150, [(100, 67, 165), (72, 25, 148), (85, 24, 153), (96, 22, 156), (109, 21, 160), (123, 20, 164), (136, 18, 166), (150, 17, 168), (165, 28, 174)]),
    (160, [(112, 62, 168), (96, 18, 154), (116, 16, 158), (136, 14, 161), (157, 13, 164), (179, 14, 164), (201, 14, 162), (219, 17, 158), (231, 33, 162)]),
    (170, [(118, 45, 165), (122, 14, 157), (150, 11, 159), (180, 12, 157), (208, 15, 154), (232, 20, 149), (246, 28, 142), (252, 39, 136), (251, 97, 162)]),
    (180, [(132, 44, 165), (144, 12, 156), (177, 12, 154), (209, 14, 149), (234, 21, 142), (249, 32, 134), (254, 45, 127), (254, 60, 124), (252, 96, 142)]),
]
C_ANG_ARR = np.array([r[0] for r in C_RADIAL], dtype=np.float32)
C_COL_ARR = np.array([r[1] for r in C_RADIAL], dtype=np.float32)

# "C" logo radial bounds (angle, inner radius, outer radius), measured on the
# target with the light AA fringe trimmed.  The ends taper to a point at +-24.5 deg.
C_BOUNDS = [
    (-180, 3.10, 12.85), (-170, 3.15, 13.10), (-160, 3.30, 12.65),
    (-150, 3.60, 12.60), (-140, 4.05, 12.95), (-130, 4.80, 12.65),
    (-120, 4.50, 13.50), (-110, 5.95, 13.50), (-100, 6.00, 13.90),
    (-90, 7.90, 13.65), (-80, 8.05, 13.90), (-70, 9.50, 14.55),
    (-60, 10.15, 14.65), (-55, 9.65, 15.45), (-50, 10.30, 15.30),
    (-45, 10.00, 15.45), (-40, 10.55, 14.25), (-35, 10.25, 13.30),
    (-30, 10.50, 12.60), (-25, 11.05, 12.15), (-23.0, 11.15, 12.05),
    (23.0, 11.15, 12.05), (25, 11.05, 12.15), (30, 11.65, 12.60), (35, 11.10, 13.30),
    (40, 11.35, 14.25), (45, 11.45, 15.45), (50, 10.85, 15.45),
    (60, 10.75, 15.10), (70, 9.90, 13.90), (80, 9.45, 14.30),
    (90, 8.35, 14.05), (100, 6.40, 13.30), (110, 5.95, 13.90),
    (120, 6.10, 13.85), (130, 4.80, 13.20), (140, 4.05, 12.95),
    (150, 3.60, 12.60), (160, 3.30, 12.65), (170, 3.15, 13.10),
    (180, 3.10, 12.85),
]


def _lerp_table(tab, x):
    """Piecewise-linear lookup on a sorted table; returns tuple tail or scalar."""
    def val(entry):
        if len(entry) == 2 and isinstance(entry[1], (tuple, list)):
            return entry[1]
        return entry[1:]
    if x <= tab[0][0]:
        return val(tab[0])
    if x >= tab[-1][0]:
        return val(tab[-1])
    for i in range(len(tab) - 1):
        if tab[i][0] <= x <= tab[i + 1][0]:
            u = (x - tab[i][0]) / (tab[i + 1][0] - tab[i][0])
            a, b = val(tab[i]), val(tab[i + 1])
            if isinstance(a, tuple):
                return tuple(a[k] + (b[k] - a[k]) * u for k in range(len(a)))
            return a + (b - a) * u
    return val(tab[-1])


def _c_bounds(ang):
    return _lerp_table(C_BOUNDS, ang)


def render_wheel(base):
    t = Tile(1764, 468, 1832, 528)
    ss = t.ss
    Wt, Ht = t.img.size
    xs = (np.arange(Wt, dtype=np.float32) + 0.5) / ss + t.x0
    ys = (np.arange(Ht, dtype=np.float32) + 0.5) / ss + t.y0
    X, Y = np.meshgrid(xs, ys)

    # --- soft grey halo ring behind the white button (edge anti-alias look)
    # --- yellow progress arc (drawn first, behind the disc)
    dx, dy = X - RING_C[0], Y - RING_C[1]
    rr = np.sqrt(dx * dx + dy * dy)
    ang = np.degrees(np.arctan2(dy, dx))
    ang_ccw = (ang - RING_START) % 360.0 + RING_START  # [START, START+360)
    span = RING_END - RING_START
    r_mid = (rr - RING_R) / (RING_W / 2.0)
    # AA in radius
    aa_r = np.clip((1.0 - np.abs(r_mid)) * (RING_W / 2.0) * ss * 0.9 + 0.5, 0.0, 1.0)
    # AA / caps in angle: round caps at both ends
    rad_span = math.radians(span)
    theta = np.radians(ang_ccw - RING_START)
    # distance (in design px) to the arc's round end caps
    def cap_cov(sign):
        ex = RING_C[0] + RING_R * math.cos(math.radians(RING_START + (span if sign > 0 else 0)))
        ey = RING_C[1] + RING_R * math.sin(math.radians(RING_START + (span if sign > 0 else 0)))
        dd = np.sqrt((X - ex) ** 2 + (Y - ey) ** 2)
        return np.clip((RING_W / 2.0 - dd) * ss * 0.9 + 0.5, 0.0, 1.0)
    inside_ang = ((theta >= 0) & (theta <= rad_span)).astype(np.float32)
    caps = np.maximum(cap_cov(-1), cap_cov(+1))
    cov = np.maximum(inside_ang, caps) * aa_r
    a = np.zeros((Ht, Wt, 4), dtype=np.float32)
    a[..., 0], a[..., 1], a[..., 2] = 234.0, 179.0, 8.0
    a[..., 3] = 255.0 * cov
    t.img.alpha_composite(Image.fromarray(np.clip(a + 0.5, 0, 255).astype(np.uint8), "RGBA"))

    # --- white disc (with a thin soft grey anti-alias rim)
    dxw, dyw = X - WHEEL_C[0], Y - WHEEL_C[1]
    rw = np.sqrt(dxw * dxw + dyw * dyw)
    rim = np.clip((WHEEL_R + 0.55 - rw) * ss * 0.9 + 0.5, 0.0, 1.0)
    d = np.zeros((Ht, Wt, 4), dtype=np.float32)
    # rim colour (soft grey-blue)
    rim_col = np.array([210.0, 216.0, 220.0], dtype=np.float32)
    white = np.array([255.0, 255.0, 255.0], dtype=np.float32)
    wmix = np.clip((WHEEL_R - 0.55 - rw) * ss * 0.9 + 0.5, 0.0, 1.0)
    for c in range(3):
        d[..., c] = rim_col[c] * (1 - wmix) + white[c] * wmix
    d[..., 3] = 255.0 * rim
    t.img.alpha_composite(Image.fromarray(np.clip(d + 0.5, 0, 255).astype(np.uint8), "RGBA"))

    # --- "C" logo (conic gradient + radial shading, measured swirl bounds)
    dxc, dyc = X - LOGO_C[0], Y - LOGO_C[1]
    rc = np.sqrt(dxc * dxc + dyc * dyc)
    angc = np.degrees(np.arctan2(dyc, dxc))
    # build LUT over 0.25 deg
    lut_ang = np.arange(-180.0, 180.001, 0.25)
    lut_in = np.array([_c_bounds(float(a_))[0] for a_ in lut_ang], dtype=np.float32)
    lut_out = np.array([_c_bounds(float(a_))[1] for a_ in lut_ang], dtype=np.float32)
    idx = np.clip(np.round((angc + 180.0) / 0.25).astype(np.int32), 0, len(lut_ang) - 1)
    inner = lut_in[idx]
    outer = lut_out[idx]
    aa_in = np.clip((rc - inner) * ss * 0.9 + 0.5, 0.0, 1.0)
    aa_out = np.clip((outer - rc) * ss * 0.9 + 0.5, 0.0, 1.0)
    in_gap = (np.abs(angc) <= 23.0).astype(np.float32)
    covc = aa_in * aa_out * (1.0 - in_gap)
    # colours: bilinear lookup in (angle, normalised radius) palette
    tt = np.clip((rc - inner) / np.maximum(outer - inner, 1e-3), 0.0, 1.0)
    ang_cl = np.where(angc < 0, np.minimum(angc, -25.0), np.maximum(angc, 25.0))
    ang_cl = np.clip(ang_cl, -180.0, 180.0)
    ai = np.interp(ang_cl, C_ANG_ARR, np.arange(len(C_ANG_ARR), dtype=np.float32))
    a0 = np.floor(ai).astype(np.int32)
    a1 = np.minimum(a0 + 1, len(C_ANG_ARR) - 1)
    af = (ai - a0)[..., None]
    ti = tt * (len(C_TS) - 1)
    t0 = np.floor(ti).astype(np.int32)
    t1 = np.minimum(t0 + 1, len(C_TS) - 1)
    tf = (ti - t0)[..., None]
    c00 = C_COL_ARR[a0, t0]
    c01 = C_COL_ARR[a0, t1]
    c10 = C_COL_ARR[a1, t0]
    c11 = C_COL_ARR[a1, t1]
    tcol = (c00 * (1 - tf) + c01 * tf) * (1 - af) + (c10 * (1 - tf) + c11 * tf) * af
    cc = np.zeros((Ht, Wt, 4), dtype=np.float32)
    cc[..., :3] = np.clip(tcol, 0, 255)
    cc[..., 3] = 255.0 * covc
    t.img.alpha_composite(Image.fromarray(np.clip(cc + 0.5, 0, 255).astype(np.uint8), "RGBA"))

    t.finish(base)


# --------------------------------------------------------------------------- #
# 7. Anime avatar (procedural pixel-art portrait, 42x70) + tooltip
# --------------------------------------------------------------------------- #
def render_avatar():
    """42x70 procedural pixel-art portrait: white-braided anime girl with violet eyes."""
    S = 6
    DW, DH = 42, 70
    img = Image.new("RGBA", (DW * S, DH * S), (43, 29, 99, 255))
    d = ImageDraw.Draw(img)

    # ---------------- palette ----------------
    W0 = (254, 253, 253)
    W1 = (246, 243, 251)
    W2 = (232, 224, 250)
    L1 = (218, 206, 243)
    L2 = (200, 184, 233)
    L3 = (178, 154, 217)
    L4 = (152, 122, 197)
    L5 = (112, 84, 168)
    NAVY = (46, 28, 100)
    NAVY_L = (88, 60, 164)
    BG = (43, 29, 99)
    SK = (229, 145, 100)
    SK_L = (240, 160, 113)
    SK_LL = (247, 181, 133)
    SK_M = (211, 124, 88)
    SK_S = (183, 96, 76)
    SK_D = (150, 74, 66)
    BLUSH = (236, 124, 110)
    LIP = (198, 94, 98)
    LIP_L = (236, 148, 136)
    LIP_H = (248, 188, 170)
    MOUTH = (108, 46, 58)
    LASH = (44, 22, 40)
    LASH2 = (74, 38, 56)
    BROW = (90, 46, 46)
    BROW_L = (126, 70, 62)
    IRIS_D = (50, 24, 110)
    IRIS_M = (124, 64, 226)
    IRIS_L = (172, 112, 255)
    IRIS_H = (212, 172, 255)
    PUPIL = (24, 10, 52)
    SCLERA = (253, 251, 246)
    TOP = (84, 56, 190)
    TOP_L = (110, 82, 220)
    TOP_D = (56, 36, 132)
    TOP_DD = (42, 27, 104)

    def c4(col, a=255):
        return (int(col[0]), int(col[1]), int(col[2]), int(a))

    def ell(cx, cy, rx, ry, col, outline=None, width=0.0):
        d.ellipse([(cx - rx) * S, (cy - ry) * S, (cx + rx) * S, (cy + ry) * S],
                  fill=c4(col) if col else None,
                  outline=c4(outline) if outline else None,
                  width=max(1, int(round(width * S))) if outline else 0)

    def sel(cx, cy, rx, ry, col, alpha=255):
        lay = Image.new("RGBA", img.size, (0, 0, 0, 0))
        ImageDraw.Draw(lay).ellipse([(cx - rx) * S, (cy - ry) * S, (cx + rx) * S, (cy + ry) * S],
                                    fill=c4(col, alpha))
        img.alpha_composite(lay)

    def poly(pts, col):
        d.polygon([(x * S, y * S) for x, y in pts], fill=c4(col))

    def polya(pts, col, alpha):
        lay = Image.new("RGBA", img.size, (0, 0, 0, 0))
        ImageDraw.Draw(lay).polygon([(x * S, y * S) for x, y in pts], fill=c4(col, alpha))
        img.alpha_composite(lay)

    def line(pts, col, w, joint="curve"):
        d.line([(x * S, y * S) for x, y in pts], fill=c4(col), width=max(1, int(round(w * S))), joint=joint)

    def linea(pts, col, w, alpha):
        lay = Image.new("RGBA", img.size, (0, 0, 0, 0))
        ImageDraw.Draw(lay).line([(x * S, y * S) for x, y in pts], fill=c4(col, alpha),
                                 width=max(1, int(round(w * S))), joint="curve")
        img.alpha_composite(lay)

    def rot_ell(cx, cy, rx, ry, ang, col, alpha=255):
        pts = []
        for k in range(28):
            th = 2 * math.pi * k / 28
            ex, ey = rx * math.cos(th), ry * math.sin(th)
            pts.append((cx + ex * math.cos(ang) - ey * math.sin(ang), cy + ex * math.sin(ang) + ey * math.cos(ang)))
        if alpha >= 255:
            poly(pts, col)
        else:
            polya(pts, col, alpha)

    # =====================================================================
    # 1. Back hair silhouette
    # =====================================================================
    back = [(5.6, 9.0), (7.0, 5.4), (9.6, 3.2), (13.2, 1.9), (18.0, 1.3), (24.0, 1.2), (29.2, 1.8),
            (33.2, 3.2), (36.8, 5.4), (39.4, 8.4), (41.4, 12.2), (42.4, 16.6), (42.6, 22.0), (42.6, 66.0),
            (39.4, 67.8), (36.2, 66.4), (34.0, 63.0), (34.0, 59.6), (30.0, 62.0), (25.0, 62.0), (8.0, 62.0),
            (4.0, 62.6), (1.6, 62.0), (0.4, 59.2), (0.1, 52.0), (0.1, 42.0), (0.4, 33.0), (1.2, 24.0),
            (2.4, 16.0), (3.8, 11.2)]
    poly(back, L1)

    # back-hair shadows (waves): left / right / lower
    poly([(0.2, 22.0), (2.2, 16.4), (3.8, 13.6), (5.0, 16.0), (4.6, 20.0), (3.4, 25.0), (1.8, 31.0), (0.4, 34.0)], L2)
    poly([(0.1, 36.0), (1.8, 35.0), (3.0, 38.0), (2.6, 43.0), (3.2, 48.0), (2.8, 53.0), (2.0, 58.0), (0.8, 61.0), (0.2, 56.0), (0.4, 48.0), (0.1, 42.0)], L3)
    poly([(0.6, 57.0), (2.2, 54.0), (3.6, 57.0), (3.6, 61.0), (1.4, 62.4), (0.4, 60.0)], L4)
    poly([(34.6, 7.6), (38.8, 10.6), (40.8, 15.6), (42.2, 21.0), (42.6, 30.0), (42.4, 42.0), (40.0, 40.0), (38.0, 34.0), (36.6, 26.0), (35.2, 17.0), (34.2, 11.0)], L2)
    poly([(35.4, 14.0), (38.4, 12.0), (40.6, 15.0), (41.8, 21.0), (41.6, 26.0), (39.6, 25.0), (38.4, 20.0), (36.8, 16.6)], L3)
    poly([(35.6, 44.4), (38.2, 42.6), (41.0, 44.4), (42.4, 49.0), (42.6, 58.0), (42.0, 65.0), (39.6, 67.0), (37.4, 63.0), (36.2, 56.0), (35.0, 50.0)], L3)
    poly([(37.0, 50.0), (39.6, 47.6), (41.6, 51.0), (41.8, 58.0), (41.0, 63.0), (39.2, 65.0), (37.8, 60.0), (37.0, 55.0)], L4)
    poly([(39.4, 32.0), (41.8, 31.0), (42.4, 36.0), (42.4, 42.0), (40.6, 41.0)], L3)

    # =====================================================================
    # 2. Neck, shoulders, purple top
    # =====================================================================
    poly([(15.4, 50.6), (29.2, 49.6), (28.8, 56.6), (27.8, 62.0), (26.2, 65.6), (17.0, 65.6), (15.4, 59.6), (14.8, 53.6)], SK_M)
    poly([(19.2, 55.6), (25.4, 55.2), (25.8, 61.0), (24.8, 65.4), (19.6, 65.4), (18.8, 60.6)], SK)
    poly([(16.0, 51.2), (27.4, 51.8), (26.4, 55.2), (21.2, 57.8), (16.2, 56.2)], SK_S)
    poly([(25.6, 53.0), (28.8, 50.4), (28.2, 57.0), (27.0, 62.0), (25.0, 61.0), (25.2, 56.4)], (200, 112, 82))
    poly([(15.2, 56.4), (17.6, 58.0), (17.4, 62.4), (16.2, 63.8), (15.0, 60.0)], SK_S)
    line([(20.6, 58.6), (21.0, 62.6), (20.6, 65.2)], (198, 112, 84), 0.55)

    # left shoulder (bare skin) then purple top below
    poly([(6.2, 58.8), (9.8, 57.4), (13.4, 57.8), (15.4, 60.4), (14.8, 63.4), (11.4, 64.2), (7.2, 63.4), (4.8, 61.6)], SK_M)
    poly([(7.6, 59.2), (10.6, 58.0), (13.2, 58.6), (13.8, 60.6), (11.0, 61.0), (8.2, 60.8)], SK_L)
    poly([(2.4, 64.2), (6.0, 62.8), (11.0, 63.8), (14.8, 64.4), (14.0, 67.6), (12.2, 70.0), (0.0, 70.0), (0.4, 67.4), (1.4, 65.4)], TOP)
    poly([(4.6, 65.6), (8.4, 63.8), (12.4, 64.2), (14.2, 65.4), (13.0, 68.2), (9.0, 69.8), (4.0, 68.4)], TOP_D)
    poly([(0.8, 66.6), (3.4, 65.2), (5.2, 67.4), (4.2, 70.0), (0.4, 70.0)], TOP_DD)
    poly([(9.6, 64.4), (12.6, 64.4), (13.4, 66.4), (12.0, 68.6), (10.0, 67.8)], TOP_L)

    # right shoulder (bare skin) and purple top
    poly([(26.2, 56.8), (29.6, 56.2), (32.6, 57.4), (34.2, 59.6), (32.8, 61.8), (29.4, 62.6), (26.4, 62.4), (25.6, 60.0)], SK_M)
    poly([(27.2, 57.4), (29.8, 56.8), (32.0, 57.8), (32.6, 59.4), (29.8, 60.2), (27.2, 59.8)], SK_L)
    poly([(31.4, 60.2), (35.4, 58.6), (39.4, 60.0), (42.8, 62.6), (42.8, 70.0), (25.4, 70.0), (25.6, 65.8), (27.4, 62.0), (29.2, 60.6)], TOP)
    poly([(29.2, 63.0), (33.0, 61.8), (36.8, 63.2), (36.6, 67.2), (32.2, 69.6), (27.6, 68.4), (27.8, 65.0)], TOP_D)
    poly([(37.4, 62.4), (40.4, 63.6), (42.4, 66.0), (42.4, 69.8), (39.2, 69.4), (37.4, 66.0)], TOP_L)
    poly([(32.0, 60.4), (34.4, 59.6), (36.6, 60.6), (35.4, 62.4), (32.6, 62.4)], TOP_L)
    # dark collar / shadow under the chin
    poly([(15.0, 62.0), (26.8, 61.0), (27.0, 64.8), (22.4, 67.2), (16.0, 65.8)], TOP_DD)
    poly([(20.0, 63.0), (25.0, 62.6), (24.6, 66.0), (20.6, 66.8), (19.6, 64.8)], (64, 44, 148))

    # =====================================================================
    # 3. Ear (behind the face edge)
    # =====================================================================
    poly([(34.6, 28.8), (37.4, 28.0), (40.0, 30.2), (41.4, 34.0), (41.0, 38.6), (39.4, 42.2), (37.4, 43.8),
          (35.4, 42.8), (34.4, 38.6), (34.0, 34.0)], SK_M)
    poly([(36.4, 30.6), (38.6, 30.8), (40.2, 34.0), (40.0, 38.2), (38.6, 41.4), (36.8, 41.8), (35.8, 38.6), (35.8, 34.4)], SK)
    poly([(37.0, 32.2), (38.8, 32.8), (39.4, 35.8), (38.8, 39.4), (37.6, 40.6), (36.8, 38.0), (36.6, 34.8)], SK_S)
    line([(36.6, 32.2), (37.4, 35.4), (36.8, 39.0)], (128, 64, 58), 0.8)
    line([(38.9, 31.0), (40.2, 34.4), (39.8, 38.6), (38.2, 41.8)], (140, 70, 60), 0.75)
    line([(38.0, 31.2), (39.8, 32.2), (40.6, 35.0)], (247, 176, 128), 0.55)

    # =====================================================================
    # 4. Face
    # =====================================================================
    face = [(5.0, 24.0), (5.6, 21.4), (8.0, 20.2), (9.4, 20.8), (10.6, 23.2), (12.8, 24.6), (15.4, 23.0),
            (16.8, 21.2), (21.0, 20.8), (25.0, 21.2), (28.0, 22.0), (30.2, 24.4), (32.0, 25.4), (33.4, 29.0),
            (34.0, 33.6), (33.6, 38.6), (32.2, 43.2), (29.8, 47.6), (26.8, 51.6), (23.4, 54.4), (20.0, 55.4),
            (16.6, 54.2), (12.8, 50.8), (9.6, 46.2), (7.0, 41.2), (5.2, 37.0), (4.2, 33.0), (4.2, 28.4)]
    poly(face, SK)
    # forehead shadow under the fringe
    poly([(5.4, 22.0), (7.6, 20.4), (9.4, 21.0), (10.8, 23.4), (12.8, 24.6), (15.6, 23.2), (17.2, 21.4),
          (23.0, 21.0), (28.2, 22.4), (30.4, 25.0), (28.0, 24.8), (23.0, 23.6), (18.6, 23.8), (15.4, 25.6),
          (12.8, 26.8), (9.8, 24.8), (8.0, 22.8), (6.4, 23.6)], SK_M)
    # right cheek / jaw shading
    poly([(33.8, 30.0), (34.0, 35.0), (33.4, 39.4), (32.0, 43.6), (29.8, 47.8), (26.8, 51.8), (23.6, 54.4),
          (25.6, 50.6), (28.6, 46.0), (30.8, 40.8), (31.8, 35.6)], SK_M)
    # left cheek / jaw edge shading
    poly([(4.6, 33.0), (5.2, 37.0), (7.0, 41.2), (9.6, 46.2), (12.8, 50.8), (14.8, 52.8), (11.8, 49.0),
          (8.6, 44.2), (6.2, 39.2), (5.0, 34.6)], SK_M)
    # chin / lower lip shadow
    ell(20.4, 53.5, 4.2, 1.9, SK_M)
    ell(20.6, 54.6, 2.6, 0.9, (202, 114, 82))
    # soft face highlights
    sel(16.8, 25.4, 6.0, 2.0, SK_L, 140)
    sel(12.0, 42.8, 2.4, 1.8, SK_L, 130)
    sel(23.6, 39.8, 3.2, 2.0, SK_L, 120)
    sel(18.6, 51.2, 2.0, 1.1, SK_L, 100)
    # left temple highlight strip
    poly([(4.4, 29.0), (5.0, 33.4), (6.0, 37.4), (7.2, 40.6), (5.9, 39.0), (4.6, 35.0), (3.9, 30.4)], SK)

    # nose
    line([(12.0, 40.8), (11.4, 43.0), (10.8, 44.8)], (206, 116, 86), 0.9)
    ell(10.9, 43.2, 0.7, 0.8, SK_LL)
    ell(10.0, 45.6, 1.5, 0.8, SK_S)
    poly([(8.9, 45.3), (9.8, 46.2), (11.3, 46.4), (12.3, 45.9), (11.2, 46.75), (9.7, 46.6)], (158, 78, 66))
    ell(11.2, 42.5, 0.5, 0.5, (250, 216, 184))
    ell(10.5, 44.6, 0.45, 0.4, (248, 206, 170))

    # =====================================================================
    # 5. Blush + freckle highlights
    # =====================================================================
    sel(24.4, 42.6, 4.3, 2.5, BLUSH, 175)
    sel(5.9, 43.0, 2.7, 2.4, BLUSH, 160)
    dots = [(20.6, 42.2, 0.45), (22.6, 41.2, 0.5), (24.6, 42.3, 0.55), (26.4, 41.4, 0.45),
            (27.6, 43.0, 0.45), (25.6, 44.0, 0.45), (23.4, 44.2, 0.4), (21.4, 43.8, 0.4),
            (18.6, 43.0, 0.35), (28.6, 41.8, 0.35),
            (4.8, 42.6, 0.45), (6.4, 41.9, 0.5), (7.6, 43.3, 0.45), (6.1, 44.3, 0.4),
            (4.2, 44.2, 0.35), (9.6, 43.6, 0.35)]
    for (x, y, r) in dots:
        ell(x, y, r, r, (251, 226, 208))

    # =====================================================================
    # 6. Eyebrows (slimmer, arched)
    # =====================================================================
    line([(12.6, 28.2), (14.8, 26.9), (17.8, 26.2), (21.0, 26.5), (23.8, 27.6)], BROW, 1.25)
    line([(12.9, 28.62), (15.0, 27.4), (17.8, 26.8), (20.8, 27.1), (23.2, 28.0)], BROW_L, 0.4)
    line([(1.2, 30.5), (3.4, 28.7), (6.4, 28.2), (9.2, 29.2)], BROW, 1.2)
    line([(1.8, 30.8), (3.8, 29.2), (6.4, 28.8), (8.8, 29.6)], BROW_L, 0.38)

    # =====================================================================
    # 7. Right eye (viewer's right)
    # =====================================================================
    poly([(12.4, 33.4), (14.2, 31.2), (17.4, 29.9), (21.2, 29.5), (24.8, 30.2), (27.6, 32.0), (28.8, 34.4),
          (27.4, 33.6), (24.6, 31.9), (21.0, 31.0), (17.4, 31.2), (14.6, 32.4), (13.2, 34.2)], (224, 132, 118))
    sel(20.2, 30.6, 6.2, 1.3, (238, 150, 130), 150)
    # sclera (almond, upper lid hides the top of the iris)
    poly([(13.4, 35.8), (14.4, 34.0), (16.8, 32.7), (20.0, 32.2), (23.2, 32.7), (25.8, 34.0), (27.2, 35.7),
          (27.0, 37.4), (25.4, 38.8), (22.4, 39.6), (18.8, 39.6), (15.8, 38.8), (14.2, 37.7)], SCLERA)
    sel(24.4, 37.5, 1.4, 1.5, (232, 214, 234), 150)
    sel(15.2, 37.4, 1.0, 1.3, (232, 214, 234), 130)
    # iris
    ell(19.7, 35.35, 3.3, 3.5, IRIS_M)
    poly([(16.4, 34.6), (16.8, 33.2), (18.4, 32.5), (21.0, 32.4), (22.6, 33.2), (23.0, 34.6), (22.2, 33.9),
          (20.8, 33.3), (18.8, 33.4), (17.4, 34.0)], IRIS_D)
    ell(19.7, 37.1, 2.35, 1.6, IRIS_L)
    ell(19.7, 38.0, 1.55, 0.7, IRIS_H)
    ell(19.7, 35.2, 1.4, 1.75, PUPIL)
    d.ellipse([(19.7 - 3.3) * S, (35.35 - 3.5) * S, (19.7 + 3.3) * S, (35.35 + 3.5) * S],
              outline=c4((58, 28, 122)), width=max(1, int(0.42 * S)))
    ell(18.5, 33.7, 1.0, 0.9, W0)
    ell(20.8, 36.9, 0.48, 0.42, (246, 238, 255))
    ell(17.6, 35.2, 0.4, 0.4, (232, 210, 255))
    # upper lash (thick, with wing; reaches down over the iris top)
    poly([(12.2, 33.9), (13.4, 31.6), (16.4, 30.0), (20.2, 29.5), (24.2, 30.2), (27.4, 32.1), (29.2, 34.8),
          (28.4, 35.3), (26.8, 34.1), (24.2, 32.7), (20.4, 32.25), (17.0, 32.5), (14.6, 33.6), (13.5, 35.4), (12.8, 35.1)], LASH)
    poly([(26.6, 32.0), (28.8, 33.0), (30.0, 35.2), (29.4, 36.0), (28.2, 34.4), (26.8, 33.4)], LASH)
    line([(13.8, 33.4), (14.8, 32.2)], LASH, 0.9)
    # lower lash hint
    line([(14.6, 38.3), (16.6, 39.4), (19.4, 40.0), (22.6, 39.9), (25.2, 39.2)], (128, 69, 74), 0.7)
    # eyelid crease
    line([(13.8, 30.4), (16.4, 29.0), (20.0, 28.4), (23.6, 28.9), (26.2, 30.1)], (186, 104, 88), 0.65)
    ell(13.6, 35.6, 0.65, 1.0, (216, 128, 110))

    # =====================================================================
    # 8. Left eye (viewer's left)
    # =====================================================================
    poly([(0.8, 36.0), (2.0, 34.2), (4.6, 32.8), (7.4, 32.6), (10.0, 33.7), (11.6, 35.6), (11.8, 37.3),
          (10.4, 38.8), (7.8, 39.6), (4.8, 39.5), (2.6, 38.6), (1.2, 37.2)], SCLERA)
    sel(9.0, 37.6, 1.2, 1.4, (232, 214, 234), 150)
    ell(5.8, 36.6, 2.75, 3.0, IRIS_M)
    poly([(3.1, 35.8), (3.4, 34.4), (4.9, 33.5), (7.3, 33.4), (8.8, 34.4), (9.1, 35.8), (8.2, 34.9), (6.8, 34.4),
          (4.9, 34.5), (3.8, 35.1)], IRIS_D)
    ell(5.8, 38.2, 2.0, 1.4, IRIS_L)
    ell(5.8, 38.9, 1.35, 0.6, IRIS_H)
    ell(5.8, 36.5, 1.2, 1.55, PUPIL)
    d.ellipse([(5.8 - 2.8) * S, (36.6 - 3.1) * S, (5.8 + 2.8) * S, (36.6 + 3.1) * S],
              outline=c4((58, 28, 122)), width=max(1, int(0.4 * S)))
    ell(4.8, 34.9, 0.85, 0.75, W0)
    ell(6.8, 38.0, 0.42, 0.38, (246, 238, 255))
    # upper lash
    poly([(0.4, 36.0), (1.6, 33.6), (4.2, 32.0), (7.4, 31.8), (10.2, 33.1), (12.0, 35.4), (12.4, 37.0),
          (11.6, 36.8), (10.4, 35.2), (8.2, 33.85), (5.4, 33.6), (3.0, 34.8), (1.6, 36.8)], LASH)
    poly([(0.4, 35.8), (0.0, 34.2), (0.8, 32.8), (1.4, 33.6), (1.4, 35.2)], LASH)
    line([(2.8, 38.7), (4.8, 39.7), (7.6, 40.1), (10.0, 39.5), (11.4, 38.5)], (128, 69, 74), 0.65)
    line([(2.2, 32.1), (5.4, 30.9), (8.8, 31.3), (10.8, 32.5)], (186, 104, 88), 0.6)

    # =====================================================================
    # 9. Mouth (soft closed smile, fuller pink lips)
    # =====================================================================
    poly([(8.2, 49.0), (9.8, 48.4), (11.6, 48.8), (13.2, 48.4), (14.8, 48.8), (16.4, 48.3), (17.5, 48.9),
          (15.6, 50.0), (13.0, 50.5), (10.2, 50.0)], LIP)
    line([(8.2, 49.0), (10.2, 49.85), (13.0, 50.25), (15.6, 49.9), (17.5, 48.85)], MOUTH, 0.8)
    poly([(10.0, 50.0), (13.0, 50.5), (15.7, 50.0), (17.0, 49.1), (16.3, 51.0), (14.6, 51.9), (12.5, 51.9),
          (10.8, 51.0)], LIP_L)
    ell(13.0, 51.25, 1.8, 0.38, LIP_H)
    ell(14.0, 52.7, 2.8, 0.65, (203, 116, 86))
    ell(8.1, 48.9, 0.4, 0.4, (150, 72, 68))
    ell(17.6, 48.8, 0.4, 0.4, (150, 72, 68))

    # =====================================================================
    # 10. Hair: crown, braids, fringe, side waves
    # =====================================================================
    # --- crown base (bright top mass)
    poly([(6.6, 7.4), (9.4, 3.8), (13.2, 2.2), (18.0, 1.5), (24.0, 1.4), (29.2, 2.0), (33.2, 3.4), (36.8, 5.6),
          (38.8, 8.4), (38.4, 12.6), (35.6, 12.0), (31.0, 10.6), (25.0, 10.2), (19.0, 10.8), (13.6, 11.8),
          (9.4, 13.2), (6.8, 14.4), (4.6, 13.0), (4.8, 9.8)], W1)
    poly([(6.0, 9.6), (10.0, 7.0), (15.0, 5.8), (21.0, 5.2), (27.0, 5.6), (32.0, 7.2), (36.0, 9.8), (38.0, 12.4),
          (35.0, 11.4), (29.0, 9.8), (22.0, 9.2), (15.0, 10.0), (9.0, 11.8), (5.6, 13.6)], W0)

    # --- braided crown: overlapping plaits with white crests and lavender valleys
    braid = [(7.4, 8.6, 4.4, 2.7, -0.55), (11.0, 5.6, 4.2, 2.5, -0.38), (15.0, 3.7, 4.0, 2.3, -0.2),
             (19.0, 2.9, 3.9, 2.1, -0.05), (23.0, 2.7, 3.9, 2.1, 0.1), (27.0, 3.2, 3.9, 2.2, 0.28),
             (30.8, 4.5, 3.9, 2.25, 0.48), (34.2, 6.6, 3.7, 2.3, 0.72), (36.8, 9.3, 3.4, 2.3, 0.95),
             (38.6, 12.6, 3.0, 2.2, 1.15), (39.8, 16.2, 2.5, 2.1, 1.3)]
    for (cx, cy, rx, ry, ang) in braid:
        rot_ell(cx + 0.55, cy + 0.9, rx * 1.0, ry * 0.98, ang, L3)       # valley shadow under each plait
        rot_ell(cx, cy, rx, ry, ang, W0)                                  # crest
        rot_ell(cx - 0.2, cy - 0.15, rx * 0.66, ry * 0.40, ang, W1)       # soft shade
    # plait separators / valley lines
    seps = [((9.4, 7.6), (10.6, 10.2)), ((13.2, 4.8), (14.2, 7.8)), ((17.2, 3.2), (18.0, 6.2)),
            ((21.2, 2.4), (21.8, 5.4)), ((25.2, 2.6), (25.6, 5.6)), ((29.2, 3.6), (29.4, 6.6)),
            ((33.0, 5.4), (32.6, 8.2)), ((36.2, 8.0), (35.0, 10.4)), ((38.4, 11.4), (36.6, 13.0)),
            ((39.8, 15.2), (37.8, 15.8))]
    for (p0, p1) in seps:
        line([p0, ((p0[0] + p1[0]) / 2 + 0.3, (p0[1] + p1[1]) / 2), p1], L3, 0.9)
    # shadow band below the braid / above the fringe (separates crown from hairline)
    polya([(5.0, 11.6), (9.0, 10.2), (14.0, 9.0), (20.0, 8.6), (26.0, 9.0), (32.0, 10.4), (37.0, 12.8),
           (40.0, 15.8), (39.8, 18.6), (37.4, 16.0), (32.0, 13.2), (26.0, 11.8), (19.0, 11.6), (13.0, 12.6),
           (8.4, 14.4), (5.4, 16.0)], L3, 120)
    # crest highlight sparkles on the braid
    for (x, y, r) in ((9.6, 7.2, 0.5), (13.4, 4.6, 0.45), (17.4, 3.0, 0.45), (21.4, 2.0, 0.4),
                      (25.4, 2.3, 0.45), (29.4, 3.2, 0.45), (33.0, 5.2, 0.5), (36.0, 8.0, 0.45),
                      (38.4, 11.6, 0.4), (39.8, 15.2, 0.35)):
        ell(x, y, r, r, W0)

    # --- left fringe (sweeps from crown down over the left temple)
    poly([(5.2, 9.4), (8.2, 7.6), (11.0, 8.2), (13.2, 10.6), (14.6, 14.2), (13.8, 17.8), (11.6, 20.2),
          (8.8, 21.2), (5.8, 22.4), (4.5, 25.2), (4.0, 29.0), (3.6, 32.2), (2.2, 34.0), (0.6, 32.6),
          (0.2, 28.0), (0.6, 22.0), (1.6, 16.6), (2.8, 12.6), (4.0, 10.4)], W1)
    poly([(8.0, 9.2), (10.6, 9.8), (12.2, 13.0), (12.2, 16.8), (10.4, 19.8), (8.4, 20.6), (8.8, 17.0), (8.4, 13.2)], W0)
    poly([(6.4, 22.8), (8.2, 21.4), (8.2, 24.0), (6.8, 27.4), (5.6, 30.6), (4.2, 33.0), (2.6, 34.0), (1.6, 32.4),
          (2.2, 28.6), (3.6, 25.0)], L2)
    poly([(3.0, 14.0), (3.8, 12.4), (4.4, 15.0), (3.6, 19.0), (2.0, 22.6), (1.0, 21.0), (1.6, 17.0)], L2)
    line([(5.2, 10.4), (4.0, 14.6), (3.2, 20.4), (3.2, 26.4), (4.4, 30.8)], L3, 0.85)
    line([(9.4, 9.4), (11.2, 12.2), (11.6, 15.8), (10.2, 18.8)], L2, 0.8)
    line([(6.8, 12.4), (5.8, 16.2), (5.4, 20.6), (6.0, 24.4)], W0, 0.9)
    line([(8.0, 22.0), (8.4, 24.6), (7.4, 28.0), (6.2, 31.4), (4.6, 33.8)], L3, 0.85)

    # --- centre fringe lock (hangs over the left-centre forehead)
    poly([(10.8, 9.6), (13.6, 8.2), (16.2, 9.2), (17.2, 12.2), (17.0, 16.0), (16.2, 20.0), (15.2, 23.6),
          (14.0, 26.0), (12.4, 25.4), (10.8, 22.8), (10.0, 19.0), (9.8, 14.8), (10.0, 11.6)], W1)
    poly([(11.8, 10.4), (13.8, 9.4), (15.2, 10.8), (15.8, 14.2), (15.6, 18.4), (14.8, 22.0), (13.8, 24.6),
          (12.6, 23.8), (11.6, 20.6), (11.0, 16.0), (10.8, 12.4)], W0)
    poly([(11.0, 20.8), (12.2, 24.2), (13.8, 26.0), (14.2, 26.8), (13.0, 26.6), (11.2, 24.8), (10.0, 22.6)], L2)
    line([(10.6, 10.6), (10.0, 14.0), (10.2, 18.2), (11.4, 22.2), (13.2, 25.4)], L3, 0.9)
    line([(15.8, 9.8), (16.2, 13.0), (16.0, 17.4), (15.2, 21.8), (14.2, 25.0)], L2, 0.8)
    line([(12.8, 11.0), (12.6, 15.0), (13.0, 19.4), (13.6, 22.4)], W0, 0.75)

    # --- right fringe (big sweeping lock across the right forehead)
    poly([(16.8, 8.8), (20.2, 7.6), (24.8, 7.8), (29.0, 9.4), (32.2, 12.6), (34.0, 16.8), (34.6, 21.4),
          (33.6, 25.6), (31.8, 28.6), (29.8, 29.4), (27.8, 28.0), (26.2, 25.2), (24.0, 21.8), (21.0, 18.8),
          (17.6, 16.0), (14.8, 15.0), (14.0, 12.6), (14.8, 10.2)], W1)
    poly([(18.4, 10.0), (22.0, 9.0), (26.0, 9.4), (29.6, 11.4), (31.8, 14.4), (32.8, 18.2), (32.6, 22.4),
          (31.2, 26.0), (29.8, 27.6), (29.2, 24.6), (28.6, 20.8), (26.6, 16.6), (23.0, 13.6), (19.0, 12.0)], W0)
    poly([(15.6, 15.4), (19.0, 17.0), (22.6, 19.5), (25.6, 23.2), (27.8, 27.4), (29.8, 29.0), (31.0, 28.2),
          (30.8, 25.6), (29.8, 22.6), (27.6, 18.8), (24.4, 15.6), (20.6, 13.8), (16.8, 13.6)], L2)
    line([(17.8, 9.2), (22.0, 8.2), (26.4, 8.8), (30.0, 10.8), (32.4, 14.0), (33.4, 18.0)], W0, 1.05)
    line([(19.6, 11.2), (23.6, 12.2), (27.6, 14.8), (30.2, 18.4), (31.4, 22.6), (31.4, 26.2)], L2, 0.8)
    line([(26.0, 15.4), (28.6, 18.6), (30.2, 22.6), (30.6, 26.0)], L3, 0.85)
    line([(24.6, 22.6), (26.8, 25.6), (29.0, 28.0), (30.6, 28.4)], L3, 0.85)
    line([(15.2, 14.6), (18.6, 15.8), (21.8, 17.8)], L3, 0.85)

    # --- right temple / upper side hair (in front of & behind the ear)
    poly([(32.8, 13.4), (35.8, 11.6), (38.8, 13.0), (40.6, 16.6), (41.6, 21.6), (41.4, 26.6), (40.2, 28.0),
          (38.6, 26.2), (36.0, 24.6), (33.6, 21.6), (32.4, 17.6)], W1)
    poly([(36.4, 14.0), (39.0, 15.6), (40.6, 19.6), (41.0, 24.0), (40.0, 27.0), (38.4, 25.0), (37.4, 21.0), (36.0, 17.0)], L1)
    poly([(33.4, 17.0), (35.4, 18.0), (36.8, 21.6), (36.0, 25.0), (34.0, 25.4), (32.8, 22.0)], W0)
    line([(36.0, 13.2), (38.6, 14.8), (40.2, 18.6), (40.8, 22.8)], L3, 0.8)
    line([(34.0, 14.8), (36.6, 13.6), (38.6, 13.6)], L2, 0.8)
    poly([(39.4, 26.6), (41.6, 27.6), (42.4, 32.0), (42.4, 40.0), (40.6, 42.6), (39.2, 42.0), (39.8, 38.0), (40.2, 33.0), (39.4, 29.4)], W2)
    line([(40.6, 28.4), (41.4, 33.0), (41.2, 39.4)], L2, 0.8)

    # --- left side long white lock (S-wave)
    poly([(2.6, 22.0), (4.6, 22.8), (5.2, 26.4), (4.4, 30.4), (5.0, 34.4), (4.2, 38.4), (4.6, 42.4),
          (3.8, 46.0), (3.0, 49.4), (3.6, 52.4), (2.4, 55.4), (0.8, 56.6), (0.1, 54.4), (0.3, 50.0),
          (0.1, 45.0), (0.6, 40.0), (0.1, 35.0), (0.5, 29.0), (1.2, 24.4)], W1)
    poly([(3.0, 23.2), (4.4, 24.0), (4.7, 27.0), (4.0, 30.8), (4.4, 34.6), (3.8, 38.4), (4.0, 42.4),
          (3.3, 45.8), (2.5, 49.4), (3.0, 52.2), (2.0, 55.0), (1.2, 55.2), (1.0, 52.0), (1.4, 48.0),
          (1.2, 43.0), (1.2, 37.0), (1.4, 31.0), (1.6, 26.6)], W0)
    poly([(0.2, 44.0), (1.4, 43.0), (1.8, 46.0), (1.0, 49.0), (0.4, 51.0)], L2)
    line([(3.8, 24.0), (4.2, 28.0), (3.6, 32.4), (4.2, 36.6), (3.6, 40.8), (3.2, 44.6)], L3, 0.85)
    line([(1.8, 33.0), (2.0, 37.4), (1.6, 42.0)], L2, 0.75)
    line([(2.6, 49.8), (2.2, 52.4), (1.4, 54.4)], L2, 0.75)

    # --- dark indigo braided lock / hair tie on the left (in front of white hair)
    poly([(0.2, 43.8), (1.9, 44.2), (2.9, 46.6), (2.2, 49.6), (3.0, 52.6), (2.2, 56.0), (0.9, 58.8),
          (0.2, 56.6), (0.2, 51.0), (0.2, 46.0)], NAVY)
    rot_ell(1.3, 45.8, 1.7, 2.0, 0.3, NAVY)
    rot_ell(1.0, 48.7, 1.8, 2.0, -0.25, NAVY)
    rot_ell(1.4, 51.6, 1.8, 2.0, 0.3, NAVY)
    rot_ell(1.0, 54.5, 1.7, 1.9, -0.25, NAVY)
    rot_ell(1.2, 57.3, 1.5, 1.7, 0.2, NAVY)
    line([(0.7, 44.6), (1.6, 46.4), (1.2, 48.4)], NAVY_L, 0.65)
    line([(2.2, 49.8), (2.4, 51.8), (1.8, 53.8)], NAVY_L, 0.6)
    line([(2.0, 54.6), (2.2, 56.6), (1.4, 58.4)], NAVY_L, 0.55)
    ell(0.6, 59.4, 0.85, 1.0, L4)

    # --- right long wavy lock in front of the shoulder (prominent S-wave)
    poly([(31.4, 42.6), (33.8, 43.4), (35.8, 46.2), (35.0, 49.8), (36.4, 52.8), (35.6, 56.8), (37.0, 60.4),
          (35.8, 64.2), (33.6, 68.0), (31.0, 68.4), (30.4, 66.4), (32.0, 63.6), (31.0, 60.2), (32.2, 56.6),
          (31.0, 52.8), (31.6, 49.4), (30.6, 46.2), (30.4, 44.0)], W1)
    poly([(32.8, 44.4), (34.6, 46.6), (34.0, 50.6), (35.2, 53.6), (34.4, 57.2), (35.6, 60.8), (34.6, 64.4),
          (32.8, 67.4), (32.4, 64.2), (31.8, 60.8), (33.0, 57.0), (32.0, 53.0), (32.4, 49.2), (31.8, 46.0)], W0)
    poly([(33.2, 58.8), (34.6, 60.6), (35.2, 63.6), (34.0, 66.8), (32.2, 68.2), (32.2, 65.6), (32.4, 62.6)], L2)
    line([(31.6, 43.6), (33.2, 46.6), (32.8, 50.2), (33.8, 53.4), (32.8, 57.2), (34.0, 60.8), (33.0, 64.6), (31.8, 67.4)], L3, 0.9)
    line([(34.0, 45.2), (35.2, 47.4), (34.8, 50.8)], L2, 0.7)
    line([(32.6, 48.0), (33.0, 52.6), (34.0, 56.4), (33.4, 60.0)], W0, 0.8)

    # far-left lower white lock (continues to the bottom edge)
    poly([(0.2, 56.4), (1.4, 56.6), (2.6, 58.6), (2.4, 61.6), (1.6, 64.0), (0.6, 65.6), (0.0, 64.0)], W1)
    line([(1.0, 58.0), (1.0, 61.0), (0.6, 63.4)], L2, 0.75)
    # far-right lower hair
    poly([(36.4, 56.0), (39.4, 54.6), (42.0, 56.2), (42.6, 61.0), (42.6, 68.0), (38.2, 68.4), (36.2, 65.4),
          (35.4, 60.0)], W2)
    line([(37.4, 57.6), (39.0, 60.0), (38.8, 64.0), (37.0, 66.8)], L2, 0.85)
    line([(40.4, 57.2), (41.4, 60.4), (41.4, 65.0)], W0, 0.9)

    # small sparkles on hair
    for (x, y, r) in ((11.2, 5.2, 0.45), (15.4, 3.4, 0.4), (23.4, 2.2, 0.4), (29.6, 3.4, 0.45),
                      (9.6, 16.4, 0.45), (21.4, 18.6, 0.4), (6.4, 24.8, 0.4), (34.8, 19.4, 0.45),
                      (38.6, 21.0, 0.4), (2.4, 36.6, 0.4), (32.6, 50.8, 0.35), (13.2, 11.4, 0.35)):
        ell(x, y, r, r, W0)

    # ---------------- downsample to 42x70 with rounded left corners ----------------
    # The sprite is cut by the right screen edge, so only the two left corners are rounded.
    m = Image.new("L", (DW * 4, DH * 4), 0)
    md = ImageDraw.Draw(m)
    md.rounded_rectangle([0, 0, DW * 4 - 1, DH * 4 - 1], radius=2.4 * 4, fill=255)
    md.rectangle([DW * 4 - 12, 0, DW * 4 - 1, DH * 4 - 1], fill=255)
    m = m.resize((DW, DH), Image.LANCZOS)
    arr = np.asarray(img.resize((DW, DH), Image.LANCZOS)).astype(np.float32)
    mf = np.asarray(m, dtype=np.float32) / 255.0
    arr[..., 3] = arr[..., 3] * mf
    return Image.fromarray(np.clip(arr + 0.5, 0, 255).astype(np.uint8), "RGBA")


def render_avatar_tooltip(base):
    # avatar sprite (opaque 42x70) composited first
    av = render_avatar()
    composite_rgba(base, av, (1856, 495))

    t = Tile(1848, 560, 1898, 604)
    ss = t.ss
    # navy tooltip plate (square corners, flush right)
    t.rect(1856.0, 565.0, 1898.0, 597.0, pa(BAG_FILL))
    # keycap outline
    t.rr(1864.0, 568.0, 1892.0, 582.0, 2.6, outline=pa((65, 68, 80)), width=1.0)
    put_text(t, 1869.2, 570.0, "tab", FONT_REG, 13.4, (235, 235, 237), fit_w=17.2, fit_h=9.0)

    # "to modify": second line, clipped by the screen edge (ink starts at x=1859)
    # size tuned so the visible "to mod" fill matches; the "i" stem is cut at the edge.
    fsize = 12.9
    # render normally, then force the prefix "to mod" ink width to 37.5 px
    pref = ink_image("to mod", FONT_REG, fsize, TEXT_GRAY, ss)
    pref_w = pref.width / ss
    sx = 37.5 / pref_w if pref_w > 0 else 1.0
    full = ink_image("to modify", FONT_REG, fsize, TEXT_GRAY, ss)
    full = full.resize((max(1, int(round(full.width * sx))), full.height), Image.LANCZOS)
    composite_rgba(t.img, full, (int(round((1859.0 - t.x0) * ss)), int(round((584.4 - t.y0) * ss))))
    t.finish(base)


# --------------------------------------------------------------------------- #
# 8. HUD assembly
# --------------------------------------------------------------------------- #
def render_hud(selected):
    """selected: 0..3, or None for the empty HUD."""
    base = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    if selected is None:
        return base
    render_topleft(base)
    render_topright(base)
    render_hotbar(base, selected)
    render_center(base)
    render_rightbar(base)
    render_wheel(base)
    render_avatar_tooltip(base)
    # strip sub-visible resampling halos so the overlay stays fully transparent
    # outside the painted UI elements
    arr = np.asarray(base).copy()
    faint = arr[..., 3] < 4
    arr[faint] = 0
    base = Image.fromarray(arr, "RGBA")
    return base


# --------------------------------------------------------------------------- #
# 9. Contact sheet (self-check preview over a procedural mid-grey backdrop)
# --------------------------------------------------------------------------- #
def make_backdrop():
    """Deterministic neutral grey 'studio' backdrop (no reference pixels)."""
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    t = np.clip(yy / (H - 1), 0, 1)
    top = np.array([116.0, 123.0, 132.0])
    bot = np.array([74.0, 80.0, 88.0])
    base = top[None, None, :] + (bot - top)[None, None, :] * t[..., None]
    # soft radial light in the upper middle
    cx, cy = W * 0.5, H * 0.38
    d = np.sqrt((xx - cx) ** 2 + ((yy - cy) * 1.35) ** 2) / (W * 0.62)
    glow = np.clip(1.0 - d, 0, 1) ** 2 * 26.0
    base = base + glow[..., None]
    # subtle horizon band
    band = np.exp(-((yy - H * 0.66) / 70.0) ** 2) * 10.0
    base = base + band[..., None] * np.array([1.0, 0.98, 0.94])[None, None, :]
    rng = np.random.RandomState(7)
    noise = rng.normal(0.0, 2.0, (H, W, 1)).astype(np.float32)
    base = np.clip(base + noise, 0, 255).astype(np.uint8)
    return Image.fromarray(base, "RGB").convert("RGBA")


def make_contact(huds, out_path):
    """2x2 contact sheet: hud_1..hud_4 over the grey backdrop, with labels."""
    pad = 18
    gap = 14
    label_h = 30
    tw, th = W // 2, H // 2
    cols, rows = 2, 2
    sheet_w = pad * 2 + cols * tw + (cols - 1) * gap
    sheet_h = pad * 2 + rows * (th + label_h) + (rows - 1) * gap + 34
    sheet = Image.new("RGB", (sheet_w, sheet_h), (24, 26, 30))
    sd = ImageDraw.Draw(sheet)
    try:
        f_title = ImageFont.truetype(FONT_BOLD, 20)
        f_label = ImageFont.truetype(FONT_BOLD, 15)
    except Exception:
        f_title = f_label = ImageFont.load_default()
    sd.text((pad, 9), "Road HUD overlay - procedural reconstruction (1898x908 each, composited over grey)",
            font=f_title, fill=(224, 226, 230))
    backdrop = make_backdrop()
    labels = ["hud_1  Rocket selected (target state)", "hud_2  Cutter selected",
              "hud_3  Torch selected", "hud_4  All weapons selected"]
    for i, hud in enumerate(huds):
        r, c = divmod(i, cols)
        x = pad + c * (tw + gap)
        y = 34 + pad + r * (th + label_h + gap)
        comp = backdrop.copy()
        comp.alpha_composite(hud)
        comp = comp.convert("RGB").resize((tw, th), Image.LANCZOS)
        sheet.paste(comp, (x, y))
        sd.rectangle([x - 1, y - 1, x + tw, y + th], outline=(58, 62, 70), width=1)
        sd.text((x + 2, y + th + 6), labels[i], font=f_label, fill=(205, 208, 214))
    sheet.save(out_path)
    return sheet


# --------------------------------------------------------------------------- #
# main
# --------------------------------------------------------------------------- #
def main(argv=None):
    ap = argparse.ArgumentParser(description="Generate the road-scene HUD overlay PNGs.")
    ap.add_argument("--out", default=DEFAULT_OUT, help="output directory (default: scenes/road/ui)")
    args = ap.parse_args(argv)
    out_dir = os.path.abspath(args.out)
    os.makedirs(out_dir, exist_ok=True)

    if not FONT_BOLD or not FONT_REG:
        print("ERROR: no usable fonts found (looked for Rubik / Segoe UI / Arial / DejaVu).", file=sys.stderr)
        return 2
    print("fonts:", os.path.basename(FONT_BOLD), "/", os.path.basename(FONT_REG))

    huds = []
    for sel in range(4):
        hud = render_hud(sel)
        name = f"hud_{sel + 1}.png"
        hud.save(os.path.join(out_dir, name))
        print(f"wrote {name}  {hud.size[0]}x{hud.size[1]}  mode={hud.mode}")
        huds.append(hud)

    empty = render_hud(None)
    empty.save(os.path.join(out_dir, "hud_0.png"))
    print("wrote hud_0.png (fully transparent)")

    contact_path = os.path.join(out_dir, "_hud_contact.png")
    make_contact(huds, contact_path)
    print("wrote", os.path.basename(contact_path))
    return 0


if __name__ == "__main__":
    sys.exit(main())
