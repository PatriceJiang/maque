"""生成 samples/jumps 的 2D UI/字体美术资源（3D 方块/角色由场景与引擎实时渲染）。

  · 只写 samples/jumps/art：标题 logo、菜单/结算遮罩、磨砂结算卡片、左上角块状数字 0-9；
  · 3D 场景（home.scn / game.scn）里的方块、棋子角色、阴影、光环、背景纯色都由引擎 3D 管线实时渲染，
    这里不再生成 2D 伪 3D 贴图；
  · 全部程序化 + 固定参数 → 重跑逐字节一致，不依赖外部美术库。

用法： python tools/make_jumps_art.py
"""
from __future__ import annotations

import math
import os

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
OUT = os.path.join(ROOT, "samples", "jumps", "art")
FONT = os.path.join(ROOT, "scenes", "fonts", "AlibabaPuHuiTi-3-55-Regular.ttf")
S = 4


def save(img: Image.Image, name: str) -> None:
    os.makedirs(OUT, exist_ok=True)
    path = os.path.join(OUT, name)
    img.save(path, optimize=True)
    print(f"  {name:24s} {img.size[0]}x{img.size[1]}  {os.path.getsize(path)} bytes")


def lerp(a, b, t):
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(len(a)))


def font(size: int) -> ImageFont.FreeTypeFont:
    return ImageFont.truetype(FONT, size)


# --------------------------------------------------------------------------- #
# 标题 / 遮罩 / 结算面板
# --------------------------------------------------------------------------- #
def gradient_text(text: str, size: int, top, mid, bottom, outline, outline_w: int,
                  shadow=(0, 12, 8, (12, 22, 58, 150)), extra_bold: int = 1):
    """RGBA 标题文字（描边 + 投影 + 竖直渐变填充）。"""
    f = font(size)
    probe = ImageDraw.Draw(Image.new("RGBA", (8, 8)))
    bb = probe.textbbox((0, 0), text, font=f, stroke_width=outline_w)
    tw, th = bb[2] - bb[0], bb[3] - bb[1]
    pad = outline_w + 16
    w = tw + pad * 2 + abs(shadow[0])
    h = th + pad * 2 + abs(shadow[1])
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sh = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    sd = ImageDraw.Draw(sh)
    for dx in range(-extra_bold, extra_bold + 1):
        for dy in range(-extra_bold, extra_bold + 1):
            sd.text((pad - bb[0] + shadow[0] + dx, pad - bb[1] + shadow[1] + dy), text, font=f,
                    fill=shadow[3], stroke_width=outline_w, stroke_fill=shadow[3])
    sh = sh.filter(ImageFilter.GaussianBlur(shadow[2]))
    out.alpha_composite(sh)
    od = ImageDraw.Draw(out)
    for dx in range(-extra_bold, extra_bold + 1):
        for dy in range(-extra_bold, extra_bold + 1):
            od.text((pad - bb[0] + dx, pad - bb[1] + dy), text, font=f, fill=outline,
                    stroke_width=outline_w, stroke_fill=outline)
    mask = Image.new("L", (w, h), 0)
    md = ImageDraw.Draw(mask)
    md.text((pad - bb[0], pad - bb[1]), text, font=f, fill=255)
    grad = Image.new("RGB", (w, h))
    gp = grad.load()
    y0, y1 = pad + bb[1], pad + bb[3]
    for y in range(h):
        t = max(0.0, min(1.0, (y - y0) / max(1, y1 - y0)))
        c = lerp(top, mid, t / 0.5) if t < 0.5 else lerp(mid, bottom, (t - 0.5) / 0.5)
        for x in range(w):
            gp[x, y] = c
    out.paste(grad, (0, 0), mask)
    return out


def make_title() -> Image.Image:
    w, h = 420, 190
    t1 = gradient_text("跳一跳", 112, (255, 255, 245), (255, 234, 150), (255, 166, 70),
                       outline=(25, 42, 92, 255), outline_w=7, shadow=(0, 12, 10, (12, 22, 58, 165)),
                       extra_bold=2)
    scale = min(1.0, 356 / max(1, t1.width))
    if scale < 1.0:
        t1 = t1.resize((int(t1.width * scale), int(t1.height * scale)), Image.LANCZOS)
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    img.alpha_composite(t1, ((w - t1.width) // 2, 14))
    d = ImageDraw.Draw(img, "RGBA")
    eng_font = font(20)
    text = "J U M P   J U M P"
    bb = d.textbbox((0, 0), text, font=eng_font)
    ex = (w - (bb[2] - bb[0])) // 2
    for dx, dy, col in ((-1, 2, (15, 28, 64, 210)), (0, 0, (255, 246, 218, 255))):
        d.text((ex + dx - bb[0], 136 + dy - bb[1]), text, font=eng_font, fill=col,
               stroke_width=1, stroke_fill=(15, 28, 64, 200))

    def star(cx, cy, r, col):
        pts = []
        for i in range(8):
            ang = -math.pi / 2 + i * math.pi / 4
            rr = r if i % 2 == 0 else r * 0.32
            pts.append((cx + math.cos(ang) * rr, cy + math.sin(ang) * rr))
        d.polygon(pts, fill=col)

    star(46, 66, 11, (255, 244, 190, 235))
    star(378, 84, 8, (255, 244, 190, 210))
    star(348, 42, 4.5, (255, 255, 255, 180))
    star(76, 118, 4, (255, 255, 255, 160))
    return img


def make_overlay() -> Image.Image:
    w, h = 480, 800
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    px = img.load()
    for y in range(h):
        t = y / (h - 1)
        a = (0.70 + (0.42 - 0.70) * (t / 0.5)) if t < 0.5 else (0.42 + (0.62 - 0.42) * ((t - 0.5) / 0.5))
        for x in range(w):
            px[x, y] = (14, 25, 62, int(round(a * 255)))
    return img



def make_menu_overlay() -> Image.Image:
    """菜单用的浅色柔光蒙版：让 3D 场景保持明亮，同时给标题/说明文字留出可读的浅底。"""
    w, h = 480, 800
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    px = img.load()
    for y in range(h):
        t = y / (h - 1)
        if t < 0.45:
            a = 0.54 + (0.24 - 0.54) * (t / 0.45)
        elif t < 0.68:
            a = 0.24 + (0.34 - 0.24) * ((t - 0.45) / 0.23)
        else:
            a = 0.34 + (0.52 - 0.34) * ((t - 0.68) / 0.32)
        for x in range(w):
            px[x, y] = (244, 250, 251, int(round(a * 255)))
    return img

def make_panel() -> Image.Image:
    w, h = 390, 448
    sh = Image.new("RGBA", (w + 40, h + 40), (0, 0, 0, 0))
    sd = ImageDraw.Draw(sh)
    sd.rounded_rectangle([22, 30, w + 18, h + 30], radius=40, fill=(7, 16, 46, 125))
    sh = sh.filter(ImageFilter.GaussianBlur(12))
    img = Image.new("RGBA", (w + 40, h + 40), (0, 0, 0, 0))
    img.alpha_composite(sh)
    body = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    bm = Image.new("L", (w, h), 0)
    ImageDraw.Draw(bm).rounded_rectangle([0, 0, w - 1, h - 1], radius=34, fill=255)
    grad = Image.new("RGB", (w, h))
    gp = grad.load()
    for y in range(h):
        c = lerp((255, 255, 255), (235, 243, 255), y / (h - 1))
        for x in range(w):
            gp[x, y] = c
    body.paste(grad, (0, 0), bm)
    bd = ImageDraw.Draw(body, "RGBA")
    bd.rounded_rectangle([0, 0, w - 1, h - 1], radius=34, outline=(255, 255, 255, 235), width=3)
    bd.rounded_rectangle([5, 5, w - 6, h - 6], radius=30, outline=(186, 204, 235, 75), width=1)
    bd.rounded_rectangle([w / 2 - 34, 26, w / 2 + 34, 31], radius=3, fill=(255, 194, 96, 220))
    for dx in (-14, 0, 14):
        bd.ellipse([w / 2 + dx - 2.5, 41, w / 2 + dx + 2.5, 46], fill=(255, 210, 132, 200))
    img.alpha_composite(body, (20, 20))
    return img


# --------------------------------------------------------------------------- #
# 左上角块状数字（0-9）—— 对照原版方块风格的深灰分数
# --------------------------------------------------------------------------- #
DIGIT_W, DIGIT_H = 46, 64
DIGIT_COLOR = (92, 101, 104, 255)
# 7 段数码：A top / B upper-right / C lower-right / D bottom / E lower-left / F upper-left / G middle
DIGIT_SEGMENTS = {
    0: "ABCDEF",
    1: "BC",
    2: "ABGED",
    3: "ABGCD",
    4: "FGBC",
    5: "AFGCD",
    6: "AFGECD",
    7: "ABC",
    8: "ABCDEFG",
    9: "ABCDFG",
}


def make_digit(n: int) -> Image.Image:
    w, h = DIGIT_W, DIGIT_H
    img = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    X0, X1 = 5 * S, 41 * S
    Y0, Y1 = 3 * S, 61 * S
    cx, cy = (X0 + X1) / 2, (Y0 + Y1) / 2
    t = 8 * S
    gap = 2.0 * S

    if n == 1:
        d.rounded_rectangle([cx - t * 0.56, Y0, cx + t * 0.56, Y1], radius=t * 0.28, fill=DIGIT_COLOR)
        return img.resize((w, h), Image.LANCZOS)

    def hseg(y):
        x0, x1 = X0, X1
        d.rounded_rectangle([x0, y - t / 2, x1, y + t / 2], radius=t * 0.30, fill=DIGIT_COLOR)

    def vseg(x, y0, y1):
        d.rounded_rectangle([x - t / 2, y0, x + t / 2, y1], radius=t * 0.30, fill=DIGIT_COLOR)

    y_top, y_mid, y_bot = Y0 + t / 2, cy, Y1 - t / 2
    x_l, x_r = X0 + t / 2, X1 - t / 2
    v_top0, v_top1 = Y0 + t / 2 + gap, y_mid - t / 2 - gap
    v_bot0, v_bot1 = y_mid + t / 2 + gap, Y1 - t / 2 - gap
    segs = DIGIT_SEGMENTS[n]
    if "A" in segs: hseg(y_top)
    if "G" in segs: hseg(y_mid)
    if "D" in segs: hseg(y_bot)
    if "F" in segs: vseg(x_l, v_top0, v_top1)
    if "B" in segs: vseg(x_r, v_top0, v_top1)
    if "E" in segs: vseg(x_l, v_bot0, v_bot1)
    if "C" in segs: vseg(x_r, v_bot0, v_bot1)
    return img.resize((w, h), Image.LANCZOS)


def main() -> int:
    os.makedirs(OUT, exist_ok=True)
    print(f"生成 jumps 2D UI 素材 → {OUT}")
    save(make_title(), "title.png")
    save(make_overlay(), "overlay.png")
    save(make_menu_overlay(), "menu_overlay.png")
    save(make_panel(), "panel.png")
    for n in range(10):
        save(make_digit(n), f"digit_{n}.png")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
