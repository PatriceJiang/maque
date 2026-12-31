#!/usr/bin/env python3
"""Crop the raw J-20 renders and compose the presentation poster.

Inputs : scenes/j20/renders/raw/*.png   (from render_j20.py)
Outputs: scenes/j20/renders/{hero,rear,detail,top,side,front,wireframe_top,wireframe_side,wireframe_hero}.png
         scenes/j20/renders/j20_poster.png

Usage (repo root):
    python scenes/j20/tools/compose_poster.py
"""
from __future__ import annotations

import math
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageEnhance, ImageFont

ROOT = Path(__file__).resolve().parents[3]
RENDERS = ROOT / "scenes" / "j20" / "renders"
RAW = RENDERS / "raw"

FONT_LATIN = r"C:\Windows\Fonts\segoeui.ttf"
FONT_LATIN_B = r"C:\Windows\Fonts\segoeuib.ttf"
FONT_TECH = r"C:\Windows\Fonts\consola.ttf"
FONT_TITLE = r"C:\Windows\Fonts\bahnschrift.ttf"
FONT_CJK = str(ROOT / "scenes" / "fonts" / "AlibabaPuHuiTi-3-55-Regular.ttf")

# palette (display sRGB)
BG0 = (9, 13, 19)
BG1 = (15, 22, 31)
PANEL = (12, 17, 24)
BORDER = (35, 49, 63)
TEXT = (234, 242, 249)
MUTED = (139, 155, 172)
ACCENT = (92, 200, 242)
GOLD = (242, 178, 27)
RED = (207, 46, 38)


def font(path: str, size: int):
    try:
        return ImageFont.truetype(path, size)
    except OSError:
        return ImageFont.load_default()


def title_font(size: int):
    f = font(FONT_TITLE, size)
    try:
        f.set_variation_by_name("Bold")
    except Exception:
        pass
    return f


def content_bbox(img: Image.Image, diff: int = 12, pad: int = 28):
    a = np.asarray(img.convert("RGB")).astype(np.int16)
    bg = a[2, 2]
    mask = np.abs(a - bg).max(axis=2) > diff
    ys, xs = np.where(mask)
    if len(xs) == 0:
        return (0, 0, img.width, img.height)
    x0 = max(0, int(xs.min()) - pad)
    y0 = max(0, int(ys.min()) - pad)
    x1 = min(img.width, int(xs.max()) + 1 + pad)
    y1 = min(img.height, int(ys.max()) + 1 + pad)
    return (x0, y0, x1, y1)


def cover(img: Image.Image, size: tuple[int, int]) -> Image.Image:
    tw, th = size
    s = max(tw / img.width, th / img.height)
    nw, nh = max(1, round(img.width * s)), max(1, round(img.height * s))
    out = img.resize((nw, nh), Image.Resampling.LANCZOS)
    x = (nw - tw) // 2
    y = (nh - th) // 2
    return out.crop((x, y, x + tw, y + th))


def contain(img: Image.Image, size: tuple[int, int], bg=PANEL) -> Image.Image:
    tw, th = size
    s = min(tw / img.width, th / img.height)
    nw, nh = max(1, round(img.width * s)), max(1, round(img.height * s))
    out = Image.new("RGB", (tw, th), bg)
    im = img.resize((nw, nh), Image.Resampling.LANCZOS)
    out.paste(im, ((tw - nw) // 2, (th - nh) // 2))
    return out


def prepare_images():
    """Crop/rotate the raw renders into the deliverable image set."""
    raw = {p.stem: Image.open(p).convert("RGB") for p in sorted(RAW.glob("*.png"))}

    # beauty 3/4 shots: trim dead sky above, keep 16:9
    for name, box in (("hero", (0, 70, 1600, 970)),
                      ("rear", (0, 70, 1600, 970)),
                      ("detail", (0, 70, 1600, 970))):
        raw[name].crop(box).save(RENDERS / f"{name}.png")

    # top views: rotate nose-up -> nose-right so they read like the 3-view sheet
    for name, out in (("top", "top"), ("wire_top", "wireframe_top")):
        im = raw[name].rotate(-90, expand=True)
        im = im.crop(content_bbox(im, diff=10, pad=34))
        im.save(RENDERS / f"{out}.png")

    # true orthographic side views: tight crop around the aircraft
    for name, out in (("side", "side"), ("front", "front"), ("wire_side", "wireframe_side")):
        im = raw[name].crop(content_bbox(raw[name], diff=10, pad=36))
        if name in ("side", "front"):
            # the port side is lit mainly by the cool fill; lift it for technical reading
            im = ImageEnhance.Brightness(im).enhance(1.28)
        im.save(RENDERS / f"{out}.png")

    raw["wire_hero"].crop((0, 70, 1600, 970)).save(RENDERS / "wireframe_hero.png")


def draw_star(draw: ImageDraw.ImageDraw, cx: float, cy: float, r: float, fill, outline, width: int = 3):
    pts = []
    for i in range(10):
        ang = math.radians(-90 + 36 * i)
        rr = r if i % 2 == 0 else r * 0.40
        pts.append((cx + rr * math.cos(ang), cy + rr * math.sin(ang)))
    draw.polygon(pts, fill=fill)
    draw.line(pts + [pts[0]], fill=outline, width=width, joint="curve")


def paste_panel(canvas: Image.Image, img: Image.Image, box: tuple[int, int, int, int],
                caption: str, mode: str = "cover"):
    x, y, w, h = box
    x2, y2 = x + w, y + h
    panel = Image.new("RGB", (w, h), PANEL)
    if mode == "cover":
        panel.paste(cover(img, (w, h)), (0, 0))
    else:
        panel.paste(contain(img, (w, h)), (0, 0))
    canvas.paste(panel, (x, y))

    # caption strip
    ov = Image.new("RGBA", (w, 40), (5, 9, 14, 188))
    canvas.paste(Image.alpha_composite(canvas.crop((x, y2 - 40, x2, y2)).convert("RGBA"), ov).convert("RGB"),
                 (x, y2 - 40))
    d = ImageDraw.Draw(canvas)
    d.rectangle([x, y, x2 - 1, y2 - 1], outline=BORDER, width=2)
    f = font(FONT_TECH, 17)
    num = caption.split("  ", 1)[0]
    rest = caption.split("  ", 1)[1] if "  " in caption else ""
    d.text((x + 14, y2 - 28), num, font=f, fill=ACCENT)
    nw = d.textlength(num, font=f)
    d.text((x + 14 + nw + 12, y2 - 28), rest, font=f, fill=(210, 221, 232))


def main() -> None:
    prepare_images()

    W, H = 2400, 1700
    # ---- background: vertical gradient + faint technical grid ----
    yy = np.linspace(0.0, 1.0, H)[:, None, None]
    c0 = np.array(BG0, dtype=np.float32)[None, None, :]
    c1 = np.array(BG1, dtype=np.float32)[None, None, :]
    grad = c0 * (1 - yy) + c1 * yy
    arr = np.repeat(grad, W, axis=1)
    # radial lift behind the aircraft / title
    yy_i, xx_i = np.mgrid[0:H, 0:W]
    cx, cy = 980.0, 600.0
    r = np.sqrt(((xx_i - cx) / 1000.0) ** 2 + ((yy_i - cy) / 620.0) ** 2)
    glow = np.clip(1.0 - r, 0.0, 1.0) ** 2
    arr += glow[..., None] * np.array([7.0, 11.0, 16.0], dtype=np.float32)
    canvas = Image.fromarray(np.clip(arr, 0, 255).astype("uint8"), "RGB")
    d = ImageDraw.Draw(canvas)

    for gx in range(0, W, 80):
        d.line([(gx, 0), (gx, H)], fill=(18, 26, 36), width=1)
    for gy in range(0, H, 80):
        d.line([(0, gy), (W, gy)], fill=(18, 26, 36), width=1)

    # corner ticks
    for cx0, cy0, sx, sy in ((40, 32, 1, 1), (W - 40, 32, -1, 1), (40, H - 32, 1, -1), (W - 40, H - 32, -1, -1)):
        d.line([(cx0, cy0), (cx0 + 22 * sx, cy0)], fill=ACCENT, width=2)
        d.line([(cx0, cy0), (cx0, cy0 + 22 * sy)], fill=ACCENT, width=2)

    # ---- header ----
    d.text((60, 28), "MAQUE RUNTIME MODEL   /   MQM v1", font=font(FONT_TECH, 21), fill=ACCENT)
    d.text((54, 66), "J-20", font=title_font(128), fill=TEXT)
    jw = d.textlength("J-20", font=title_font(128))
    sx = 54 + jw + 44
    draw_star(d, sx + 18, 112, 25, RED, GOLD, width=3)
    d.text((sx + 62, 76), "威龙", font=font(FONT_CJK, 52), fill=GOLD)
    d.text((sx + 62, 146), "MIGHTY DRAGON", font=title_font(34), fill=TEXT)
    d.text((sx + 62, 187), "CHENGDU J-20  ·  PLAAF 2011  ·  STEALTH FIGHTER",
           font=font(FONT_TECH, 19), fill=MUTED)

    # right-hand fact table
    rows = [
        ("LENGTH", "20.4 m"),
        ("SPAN", "13.0 m"),
        ("HEIGHT", "4.26 m"),
        ("GEOMETRY", "21,146 v  ·  24,874 t"),
        ("RUNTIME", "48 mesh buckets  ·  25 materials"),
    ]
    y = 44
    for label, value in rows:
        d.text((2015, y + 5), label, font=font(FONT_TECH, 17), fill=MUTED, anchor="ra")
        d.text((2036, y), value, font=title_font(24), fill=TEXT)
        y += 34

    # divider
    d.line([(60, 224), (W - 60, 224)], fill=BORDER, width=2)
    d.line([(60, 224), (250, 224)], fill=ACCENT, width=3)
    d.line([(250, 224), (300, 224)], fill=RED, width=3)

    # ---- panels ----
    hero = Image.open(RENDERS / "hero.png")
    rear = Image.open(RENDERS / "rear.png")
    top = Image.open(RENDERS / "top.png")
    side = Image.open(RENDERS / "side.png")
    wtop = Image.open(RENDERS / "wireframe_top.png")
    wside = Image.open(RENDERS / "wireframe_side.png")

    paste_panel(canvas, hero, (60, 250, 1460, 821),
                "01  FRONT QUARTER  ·  SHADED PBR  ·  GEAR DOWN")
    paste_panel(canvas, top, (1540, 250, 800, 495),
                "02  PLANFORM  ·  ORTHOGRAPHIC", mode="contain")
    paste_panel(canvas, side, (1540, 765, 800, 280),
                "03  PROFILE  ·  ORTHOGRAPHIC", mode="contain")
    paste_panel(canvas, rear, (60, 1092, 640, 386),
                "04  REAR QUARTER  ·  CANTED FINS / TWIN NOZZLES")
    paste_panel(canvas, wtop, (720, 1092, 650, 386),
                "05  PLANFORM  ·  WIREFRAME", mode="contain")
    paste_panel(canvas, wside, (1390, 1092, 950, 386),
                "06  PROFILE  ·  WIREFRAME", mode="contain")

    # ---- footer ----
    d.line([(60, 1512), (W - 60, 1512)], fill=BORDER, width=2)
    d.text((60, 1532), "DECLARATIVE AIRFRAME  —  MQM v1", font=title_font(27), fill=TEXT)
    d.text((60, 1576),
           "Y-up  ·  metres  ·  sRGB PBR  ·  one self-contained .mqm source  ·  landing gear down on y = 0",
           font=font(FONT_LATIN, 21), fill=MUTED)
    d.text((60, 1612),
           "Main wing 13.0 m span  ·  clipped delta  ·  canards  ·  DSI intakes  ·  2 × serrated nozzles  ·  4 × PLAAF stars",
           font=font(FONT_LATIN, 21), fill=MUTED)

    d.text((W - 60, 1532), "SCENES / J20", font=title_font(27), fill=TEXT, anchor="ra")
    d.text((W - 60, 1576), "maque_player  ·  1600 × 1000 raw captures  ·  ACES  ·  MSAA 4×",
           font=font(FONT_LATIN, 21), fill=MUTED, anchor="ra")
    d.text((W - 60, 1612), "wireframe: MAQUE_ENGINE_OPTIONS=mode=wireframe",
           font=font(FONT_TECH, 19), fill=ACCENT, anchor="ra")

    d.text((W // 2, 1664), "CAD 0  ·  MQM 100%  —  procedural runtime model built directly in the engine's model DSL",
           font=font(FONT_TECH, 17), fill=(92, 108, 126), anchor="ma")

    out = RENDERS / "j20_poster.png"
    canvas.save(out, optimize=True)
    print(f"wrote {out} ({W}x{H})")
    for name in ("hero", "rear", "detail", "top", "side", "front",
                 "wireframe_top", "wireframe_side", "wireframe_hero", "j20_poster"):
        p = RENDERS / f"{name}.png"
        if p.exists():
            im = Image.open(p)
            print(f"  {p.relative_to(ROOT)}  {im.width}x{im.height}")


if __name__ == "__main__":
    main()
