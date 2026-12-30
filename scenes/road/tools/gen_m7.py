"""Generate the small stencilled 'M7' viewmodel decal (ui/m7.png)."""
from pathlib import Path
import random
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "ui"
OUT.mkdir(exist_ok=True)
FONT = r"C:\Windows\Fonts\Rubik-BoldItalic.ttf"
if not Path(FONT).exists():
    FONT = r"C:\Windows\Fonts\arialbi.ttf"

W, H = 220, 110
img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
font = ImageFont.truetype(FONT, 86)
text = "M7"
bb = d.textbbox((0, 0), text, font=font, stroke_width=1)
tw, th = bb[2] - bb[0], bb[3] - bb[1]
x = (W - tw) * 0.5 - bb[0]
y = (H - th) * 0.5 - bb[1]
d.text((x, y), text, font=font, fill=(244, 236, 205, 240), stroke_width=1, stroke_fill=(65, 63, 50, 190))

# stencil-like bridges and worn flakes
for yy in (34, 43, 70, 77):
    d.rectangle((0, yy, W, yy + 2), fill=(0, 0, 0, 0))
rng = random.Random(7)
arr = np.array(img)
for _ in range(26):
    px, py = rng.randrange(20, W - 20), rng.randrange(20, H - 20)
    arr[py:py + rng.randrange(1, 3), px:px + rng.randrange(1, 4), 3] = 80
img = Image.fromarray(arr, "RGBA").filter(ImageFilter.GaussianBlur(0.45))
img.save(OUT / "m7.png")
print("wrote", OUT / "m7.png", img.size)
