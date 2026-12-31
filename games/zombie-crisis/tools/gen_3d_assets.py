#!/usr/bin/env python3
"""《僵尸危机》3D 资产生成器（引擎实时 3D 模型 + 3D 场景）。

生成：
  assets/models/ground.mesh.json           24x16m 地面（UV 1:1，纹理 ground_tile.png）
  assets/models/tile_props.mesh.json       一个 24x16m 货场的全部静态 3D 道具（建筑/仓库/货柜/货车/货架/围栏/灯柱）
  assets/models/tile_props_v0..3.mesh.json 4 个货场主题/布局变体（仓库/围栏/道路/原碰撞体位置不变，追加变体 prop 与装饰）
  assets/models/tile_overlay_<tx>_<ty>.mesh.json 16 块货场各自唯一的地面编号/分区/污渍/导流 overlay
  scripts/gen/tile_variants.js             变体、overlay、变体额外碰撞体的数据导出（由 tools/gen_tile_variants.py 生成）
  assets/models/wall_break_h/v.mesh.json   可破坏薄墙 3D 模型
  assets/models/wall_rubble_h/v.mesh.json  炸毁后的碎石堆 3D 模型
  assets/models/char_<type>.mesh.json      6 种 Minecraft 风体素角色（脚底原点、面朝 +Z、米制）
  assets/models/pickup_<kind>.mesh.json    11 种 3D 掉落物
  assets/models/rocket_projectile.mesh.json / fireball_projectile.mesh.json
  assets/map/ground_tile.png               2400x1600 纯地面贴图（若无更优美术版时兜底）
所有 .mesh.json 采用 vertex_layout=1（pos3|normal3|color4|uv0 2|uv1 2），顶点色为线性空间。
"""
from __future__ import annotations

import json
import math
import random
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parent.parent
MODELS = ROOT / "assets" / "models"
MAP = ROOT / "assets" / "map"
WORLD = json.loads((ROOT / "config" / "world.json").read_text(encoding="utf-8"))
FONT_PATH = ROOT.parent.parent / "scenes" / "fonts" / "AlibabaPuHuiTi-3-55-Regular.ttf"
LIGHT_DIR = None


def srgb_to_linear(c: float) -> float:
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def col(hexstr: str, mul: float = 1.0):
    h = hexstr.lstrip("#")
    r, g, b = int(h[0:2], 16) / 255.0, int(h[2:4], 16) / 255.0, int(h[4:6], 16) / 255.0
    return (srgb_to_linear(r) * mul, srgb_to_linear(g) * mul, srgb_to_linear(b) * mul, 1.0)


def mix(a, b, t):
    return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t, 1.0)


class Mesh:
    def __init__(self, name: str, layout: int = 1):
        self.name = name
        self.layout = layout
        self.v = []
        self.idx = []
        self.mn = [1e9, 1e9, 1e9]
        self.mx = [-1e9, -1e9, -1e9]

    def _vert(self, p, n, c, uv=(0.0, 0.0)):
        self.v.append([round(p[0], 5), round(p[1], 5), round(p[2], 5), round(n[0], 4), round(n[1], 4), round(n[2], 4),
                       round(c[0], 5), round(c[1], 5), round(c[2], 5), 1.0, uv[0], uv[1], 0.0, 0.0])
        for k in range(3):
            if p[k] < self.mn[k]:
                self.mn[k] = p[k]
            if p[k] > self.mx[k]:
                self.mx[k] = p[k]

    def quad(self, p0, p1, p2, p3, color, normal=None):
        if normal is None:
            ax, ay, az = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
            bx, by, bz = p3[0] - p0[0], p3[1] - p0[1], p3[2] - p0[2]
            nx, ny, nz = ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx
            l = math.sqrt(nx * nx + ny * ny + nz * nz) or 1.0
            normal = (nx / l, ny / l, nz / l)
        b = len(self.v)
        for p in (p0, p1, p2, p3):
            self._vert(p, normal, color)
        self.idx += [b, b + 1, b + 2, b, b + 2, b + 3]

    def box_m(self, x0, x1, y0, y1, z0, z1, color, top=None, side=None, bottom=None):
        """米制轴对齐方块：x/z 为水平，y 向上。CCW 外法线。"""
        topc = color if top is None else top
        sidec = color if side is None else side
        botc = color if bottom is None else bottom
        # +Z
        self.quad((x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1), sidec)
        # -Z
        self.quad((x1, y0, z0), (x0, y0, z0), (x0, y1, z0), (x1, y1, z0), sidec)
        # -X
        self.quad((x0, y0, z0), (x0, y0, z1), (x0, y1, z1), (x0, y1, z0), sidec)
        # +X
        self.quad((x1, y0, z1), (x1, y0, z0), (x1, y1, z0), (x1, y1, z1), sidec)
        # +Y
        self.quad((x0, y1, z1), (x1, y1, z1), (x1, y1, z0), (x0, y1, z0), topc)
        # -Y
        self.quad((x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1), botc)

    def box_px(self, x, y, w, h, y0, height, color, top=None, side=None):
        """旧 2D 像素足迹（x,y,w,h 向左上原点，y 向下）→ 3D 米制方块。"""
        self.box_m(x * 0.01, (x + w) * 0.01, y0, y0 + height, y * 0.01, (y + h) * 0.01, color, top=top, side=side)

    def cbox(self, cx, cy, cz, sx, sy, sz, color, top=None, side=None, bottom=None):
        self.box_m(cx - sx / 2, cx + sx / 2, cy - sy / 2, cy + sy / 2, cz - sz / 2, cz + sz / 2, color, top=top, side=side, bottom=bottom)

    def write(self, path: Path):
        data = {
            "name": self.name,
            "bounds_min": [round(v, 5) for v in self.mn],
            "bounds_max": [round(v, 5) for v in self.mx],
            "vertex_layout": self.layout,
            "vertex_stride": 56 if self.layout == 1 else 48,
            "vertices": self.v,
            "indices": self.idx,
            "materials": [{
                "type": "asset.PbrMaterial", "name": self.name, "metallic": 0.05, "roughness": 0.78,
                "base_color": {"r": 1, "g": 1, "b": 1, "a": 1},
                "emissive": {"x": 0, "y": 0, "z": 0},
            }],
        }
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(data, separators=(",", ":")), encoding="utf-8")
        return data


# ----------------------------------------------------------------------------
# 调色板（sRGB 十六进制；写入网格时转线性）
# ----------------------------------------------------------------------------
C = {
    "concrete": "#77827a", "concrete_d": "#535f5a", "wall": "#445f5d", "wall_d": "#2f4747", "wall_cap": "#8b968c",
    "yellow": "#e8b04a", "yellow_hot": "#ffd36a", "black": "#1c2322", "steel": "#48585a", "steel_d": "#2c3a3c",
    "steel_l": "#7d8d88", "wood": "#93683c", "wood_d": "#5e4229", "cardboard": "#b18c5c", "card_d": "#80623e",
    "teal_c": "#2c6c72", "rust_c": "#9d4c33", "blue_c": "#315f8f", "orange": "#e07b32", "red": "#b4372e",
    "white": "#e8e4d6", "lamp": "#ffd27a", "cyan": "#62d6d6", "green": "#5c8a50", "glass": "#17373f",
    "purple": "#6d3a86", "magenta": "#d0489c", "molten": "#ff8a2e", "gold": "#d6a343", "dark": "#161d1e",
    # 主题化语义键：默认 hex 与相邻共享色完全一致（基线输出字节不变），变体通过 theme 覆盖。
    "office_wall": "#445f5d", "office_door": "#2c6c72", "office_sign": "#2c6c72", "office_tank": "#e07b32",
    "truck_cargo": "#2c6c72", "truck_cab": "#e8e4d6", "truck_roof": "#e8e4d6", "truck_accent": "#e8b04a",
    "truck_rib": "#2f4747", "truck_marker": "#e07b32",
    "trailer_trim": "#e8e4d6", "trailer_accent": "#e07b32",
    "bin_a": "#5c8a50", "bin_b": "#2c6c72",
    "fence_panel": "#2c3a3c", "fence_post": "#48585a", "fence_rail": "#7d8d88", "fence_cap": "#ffd36a",
    "indicator": "#62d6d6", "lamp_pole": "#2c3a3c", "beacon_a": "#62d6d6", "beacon_b": "#ffd36a",
}


# ----------------------------------------------------------------------------
# 静态货场道具（单块 24x16m）
# ----------------------------------------------------------------------------
def build_tile_props(name: str = "tile_props_03", theme: dict | None = None, variant: int | None = None,
                     out_name: str = "tile_props.mesh.json"):
    """构建单块 24x16m 货场静态道具。

    theme:  可选语义色覆盖（键为 C 里的名字或 #rrggbb 十六进制）；None = 原始配色（基线输出字节不变）。
    variant: 可选变体序号 0..3；设置后由 tools/gen_tile_variants.py 追加该变体专属的碰撞 prop 与非碰撞装饰。
    """
    m = Mesh(name)
    th = theme or {}

    def P(k, mul=1.0):
        v = th.get(k, k)
        return col(v if v.startswith("#") else C[v], mul)

    # ---- 围栏（与碰撞/闸口一致：road y=710..1120, alley x=1048..1184）----
    def fence_run(x, y, w, h, horiz):
        m.box_px(x, y, w, h, 0.0, 1.12, P("fence_panel"), top=P("fence_post"))
        if horiz:
            m.box_px(x, y + 2, w, max(2, h - 4), 1.12, 0.08, P("fence_rail"))
            n = max(2, int(w / 150) + 1)
            for i in range(n):
                px = x + 8 + i * (w - 16) / max(1, n - 1) - 10
                m.box_px(px, y - 3, 22, h + 6, 0.0, 1.52, P("fence_post"), top=P("fence_rail"))
                m.box_px(px - 1, y - 4, 24, h + 8, 1.52, 0.12, P("fence_cap"))
        else:
            m.box_px(x + 2, y, max(2, w - 4), h, 1.12, 0.08, P("fence_rail"))
            n = max(2, int(h / 150) + 1)
            for i in range(n):
                py = y + 8 + i * (h - 16) / max(1, n - 1) - 10
                m.box_px(x - 3, py, w + 6, 22, 0.0, 1.52, P("fence_post"), top=P("fence_rail"))
                m.box_px(x - 4, py - 1, w + 8, 24, 1.52, 0.12, P("fence_cap"))

    F = WORLD["fence"]
    G = WORLD["gates"]
    # left / right fences (road gate in the middle)
    for x, h in ((F["leftX"], F["thick"]), (F["rightX"], F["thick"])):
        fence_run(x, F["topY"], h, G["road"]["y0"] - F["topY"], False)
        fence_run(x, G["road"]["y1"], h, F["bottomY"] - G["road"]["y1"], False)
    # top / bottom fences (alley gate in the middle)
    for y, h in ((F["topY"], F["thick"]), (F["bottomY"], F["thick"])):
        fence_run(F["edgeX0"], y, G["alley"]["x0"] - F["edgeX0"], h, True)
        fence_run(G["alley"]["x1"], y, F["edgeX1"] - G["alley"]["x1"], h, True)

    # ---- 仓库墙体（无屋顶剖面；含墙帽/踢脚/壁柱）----
    wh = WORLD["warehouse"]
    wall_solids = [s for s in WORLD["solids"] if s["kind"] == "warehouse_wall"]
    for s in wall_solids:
        m.box_px(s["x"], s["y"], s["w"], s["h"], 0.0, 0.24, P("wall_d"))
        m.box_px(s["x"], s["y"], s["w"], s["h"], 0.24, 1.38, P("wall"))
        m.box_px(s["x"] - 3, s["y"] - 3, s["w"] + 6, s["h"] + 6, 1.62, 0.14, P("wall_cap"))
    # 墙柱
    for (px, py) in ((1500, 160), (1800, 160), (2100, 160), (2280, 160), (1500, 420), (1500, 610), (1800, 610), (2280, 610), (2180, 610)):
        m.box_px(px - 15, py - 15, 70 if px not in (1500, 2280) else 30, 70 if py not in (160, 610) else 30, 0.0, 1.88, P("concrete_d"), top=P("wall_cap"))
    # 仓库门框（黄黑警示）
    for i in range(4):
        m.box_px(1628, 606, 16, 48, 0.34 + i * 0.34, 0.34, P("yellow") if i % 2 == 0 else P("black"))
        m.box_px(1796, 606, 16, 48, 0.34 + i * 0.34, 0.34, P("yellow") if i % 2 == 0 else P("black"))
    # 门楣 + 指示灯
    m.box_px(1622, 600, 198, 54, 1.72, 0.34, P("steel_d"), top=P("yellow"))
    m.box_px(1710, 646, 26, 10, 1.66, 0.1, P("indicator"), top=P("indicator"))
    # 正面墙外侧黄黑腰线
    for x0 in (1500, 1800, 2160):
        w0 = 140 if x0 == 1500 else 196 if x0 == 1800 else 120
        for i in range(int((w0 - 8) / 28) + 1):
            m.box_px(x0 + 4 + i * 28, 647, 20, 6, 0.95, 0.2, P("yellow") if i % 2 == 0 else P("black"))
    for i in range(8):
        m.box_px(2314, 640, 8, 22, 0.8 + i * 0.28, 0.24, P("yellow") if i % 2 == 0 else P("black"))

    # ---- 仓库内货架 ----
    def rack(s, cols, item_cols):
        x, y, w, h = s["x"], s["y"], s["w"], s["h"]
        m.box_px(x, y, w, h, 0.0, 0.36, P("steel_d"))
        m.box_px(x, y + h - 12, w, 12, 1.42, 0.1, P("steel"))
        m.box_px(x, y, w, h, 1.52, 0.08, P("steel_l"), top=P("steel_l"))
        for c in range(cols + 1):
            px = x + c * (w - 16) / max(1, cols)
            m.box_px(px, y + 2, 12, h - 4, 0.36, 1.16, P("steel"))
        for c in range(cols):
            bx = x + 12 + c * (w - 16) / max(1, cols) + 6
            bw = (w - 16) / max(1, cols) - 18
            for lvl, yb in enumerate((0.38, 0.76, 1.12)):
                colr = P(item_cols[(c + lvl) % len(item_cols)])
                m.box_px(bx + 3, y + 10, max(8, bw - 6), h - 24, yb, 0.26 + (c + lvl) % 2 * 0.06, colr, top=mix(colr, (0.1, 0.09, 0.07, 1), 0.2))
                m.box_px(bx + 10, y + 14, max(5, bw * 0.35), 6, yb + 0.26, 0.04, P("white"))

    for s in WORLD["solids"]:
        if s["kind"] == "rack":
            if s["id"] == "rack_loot":
                rack(s, 3, ["cardboard", "wood", "orange", "teal_c", "cardboard"])
            else:
                rack(s, 4, ["cardboard", "teal_c", "wood", "blue_c", "cardboard", "steel_l"])

    # ---- 仓库内箱堆 ----
    def crate_stack(s, palette, height=0.72, levels=2, seed=1):
        rnd = random.Random(seed)
        x, y, w, h = s["x"], s["y"], s["w"], s["h"]
        n = max(1, levels)
        for lvl in range(n):
            inset = lvl * 6
            cw = w - inset * 2
            ch = h - inset * 2
            colr = P(palette[lvl % len(palette)])
            m.box_px(x + inset, y + inset, cw, ch, 0.0, height * (n - lvl), colr, top=mix(colr, (0.2, 0.16, 0.1, 1), 0.25))
            m.box_px(x + inset + cw * 0.28, y + inset + 2, cw * 0.44, 5, 0.25, 0.06, P("wood_d"))
            m.box_px(x + inset + cw * 0.42, y + inset + 2, 8, 5, 0.25, height * (n - lvl) * 0.8, P("wood_d"))

    for s in WORLD["solids"]:
        if s["kind"] == "crates":
            crate_stack(s, ["wood", "cardboard", "wood_d"], 0.72, 2, s["x"] + s["y"])
        if s["kind"] == "pallets":
            x, y, w, h = s["x"], s["y"], s["w"], s["h"]
            m.box_px(x, y, w, h, 0.0, 0.16, P("wood_d"))
            for k in range(3):
                m.box_px(x + 4 + k * (w - 8) / 3, y + 6, (w - 8) / 3 - 8, h - 12, 0.16, 0.12, P("wood"))
            # cartons / drums
            items = max(2, int(w / 65))
            for i in range(items):
                bx = x + 10 + i * (w - 20) / items + 3
                bw = (w - 20) / items - 8
                colr = P(["cardboard", "teal_c", "wood", "orange"][i % 4])
                hh = 0.55 + (i % 3) * 0.16
                m.box_px(bx, y + 16, bw, h - 32, 0.28, hh, colr, top=mix(colr, (0.2, 0.18, 0.12, 1), 0.22))
                m.box_px(bx + bw * 0.2, y + 20, bw * 0.6, 5, 0.28 + hh * 0.7, 0.06, P("white"))

    # ---- 集装箱 ----
    def container(s, colr, stripe):
        x, y, w, h = s["x"], s["y"], s["w"], s["h"]
        c = P(colr)
        m.box_px(x + 5, y + 5, w - 10, h - 10, 0.12, 1.9, c)
        # 波纹肋（长边）
        ribs = max(6, int(w / 34))
        for i in range(ribs):
            rx = x + 14 + i * (w - 28) / max(1, ribs - 1) - 4
            m.box_px(rx, y + 2, 8, 7, 0.25, 1.65, mix(c, (0.02, 0.03, 0.03, 1), 0.28))
            m.box_px(rx, y + h - 9, 8, 7, 0.25, 1.65, mix(c, (0.02, 0.03, 0.03, 1), 0.28))
        # 顶梁/底梁（错开端门与角件，避免共面 Z-fighting）
        m.box_px(x + 2, y + 3, w - 4, 7, 0.0, 0.14, P("steel_d"))
        m.box_px(x + 2, y + 3, w - 4, 7, 2.025, 0.095, P("steel_l"))
        m.box_px(x + 2, y + h - 10, w - 4, 7, 2.025, 0.095, P("steel_l"))
        # 端门（位于角件之间、略微外凸）+ 锁杆（外凸于端门外侧）
        m.box_px(x + w - 14, y + 18, 10, h - 36, 0.2, 1.78, mix(c, (0.02, 0.02, 0.02, 1), 0.16))
        for k in range(2):
            m.box_px(x + w - 6, y + h * (0.35 + k * 0.28), 6, 6, 0.25, 1.68, P("steel_l"))
        # 标识条（贴在箱顶上方，避免埋进箱体共面）
        m.box_px(x + w * 0.2, y + h * 0.28, w * 0.42, 10, 2.028, 0.04, P("white"))
        m.box_px(x + w * 0.2, y + h * 0.28 + 16, w * 0.3, 6, 2.028, 0.04, P(stripe))
        # 顶部黄色标
        m.box_px(x + 20, y + 14, 22, 14, 2.028, 0.045, P("yellow"))
        # 角件（外包于箱体四角，不与侧肋/端门共面）
        for cx, cy in ((x + 1, y + 1), (x + w - 13, y + 1), (x + 1, y + h - 13), (x + w - 13, y + h - 13)):
            m.box_px(cx, cy, 12, 12, 0.0, 2.13, P("steel_l"))

    cont_cols = {"teal": ("teal_c", "yellow"), "rust": ("rust_c", "white"), "blue": ("blue_c", "orange")}
    cont_override = th.get("containers") or {}
    for s in WORLD["solids"]:
        if s["kind"] == "container":
            cc = cont_override.get(s["id"]) or cont_cols.get(s.get("color", "teal"), ("teal_c", "yellow"))
            container(s, cc[0], cc[1])

    # ---- 箱式货车（北侧）----
    s = next(o for o in WORLD["solids"] if o["id"] == "truck_n")
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    # 货厢（北段）
    m.box_px(x + 8, y + 10, w - 16, h * 0.58, 0.38, 1.86, P("truck_cargo"), top=P("steel_l"))
    for i in range(7):
        m.box_px(x + 16 + i * (w - 38) / 6, y + 4, 6, 5, 0.5, 1.62, P("truck_rib"))
        m.box_px(x + 16 + i * (w - 38) / 6, y + 10 + h * 0.58, 6, 5, 0.5, 1.62, P("truck_rib"))
    m.box_px(x + 6, y + 7, w - 12, 9, 1.72, 0.22, P("truck_roof"))
    m.box_px(x + 6, y + 6, w - 12, 8, 1.95, 0.12, P("truck_accent"))
    # 驾驶室（南段）
    cab_y = y + h * 0.62
    m.box_px(x + 12, cab_y, w - 24, h * 0.38 - 8, 0.42, 1.82, P("truck_cab"), top=P("steel_l"))
    m.box_px(x + 18, cab_y + 8, w - 36, 16, 1.28, 0.68, P("glass"))
    m.box_px(x + 18, cab_y + 8, w - 36, 16, 1.98, 0.1, P("truck_accent"))
    m.box_px(x + 24, cab_y + 24, 26, 8, 0.9, 0.2, P("lamp"))
    m.box_px(x + w - 50, cab_y + 24, 26, 8, 0.9, 0.2, P("lamp"))
    m.box_px(x + 10, cab_y + h * 0.38 - 16, w - 20, 12, 0.34, 0.3, P("steel_d"))
    for wx in (x + 3, x + w - 19):
        for wy in (y + h * 0.2, y + h * 0.65):
            m.box_px(wx, wy, 16, 46, 0.0, 0.8, P("dark"), top=P("steel_d"))
    m.box_px(x + 14, y + 12, 20, 14, 2.24, 0.12, P("truck_marker"))

    # ---- 平板拖车（南侧）----
    s = next(o for o in WORLD["solids"] if o["id"] == "trailer_s")
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    m.box_px(x + 6, y + 12, w - 12, h - 24, 0.42, 1.72, P("steel"), top=P("steel_l"))
    m.box_px(x + 4, y + 9, w - 8, 8, 1.48, 0.22, P("trailer_trim"))
    m.box_px(x + 4, y + 8, w - 8, 8, 2.14, 0.12, P("trailer_accent"))
    for i in range(9):
        m.box_px(x + 20 + i * (w - 40) / 8, y + 7, 7, 6, 0.6, 1.42, P("steel_d"))
    for wx in (x + 40, x + 86, x + w - 118, x + w - 72):
        m.box_px(wx, y + 6, 40, 14, 0.0, 0.72, P("dark"), top=P("steel_d"))
    m.box_px(x + w - 46, y + 10, 28, 6, 0.9, 0.22, P("trailer_accent"))
    m.box_px(x + w - 44, y + 8, 16, 5, 0.94, 0.14, P("lamp"))

    # ---- 调度中心 ----
    s = next(o for o in WORLD["solids"] if o["id"] == "office")
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    m.box_px(x + 6, y + 6, w - 12, h - 12, 0.0, 3.1, P("office_wall"), top=P("steel_d"))
    m.box_px(x - 6, y - 6, w + 12, h + 12, 3.1, 0.22, P("steel_d"), top=P("steel_l"))
    m.box_px(x + 14, y + 14, w - 28, 24, 0.0, 0.35, P("concrete_d"))
    # 正面窗带（南侧）+ 室内暖光
    for i in range(4):
        m.box_px(x + 40 + i * 78, y + h - 6, 56, 8, 1.45, 0.8, P("lamp"))
        m.box_px(x + 40 + i * 78, y + h - 6, 56, 9, 2.25, 0.1, P("steel_d"))
    # 侧窗
    for i in range(2):
        m.box_px(x + w - 6, y + 60 + i * 74, 9, 48, 1.45, 0.8, P("lamp"))
    m.box_px(x + w * 0.38, y + h - 5, 58, 12, 0.3, 1.65, P("office_door"))
    m.box_px(x + w * 0.38 + 10, y + h + 3, 38, 6, 1.0, 0.55, P("glass"))
    # 屋顶设备 + 招牌 + 天线
    m.box_px(x + 40, y + 40, 86, 58, 3.32, 0.65, P("steel"), top=P("steel_l"))
    m.box_px(x + 48, y + 48, 30, 42, 3.97, 0.08, P("steel_d"))
    m.box_px(x + 250, y + 44, 70, 48, 3.32, 0.55, P("office_tank"), top=P("yellow"))
    m.box_px(x + 120, y + h - 40, 170, 16, 2.85, 0.08, P("office_sign"))
    m.box_px(x + 120, y + h - 42, 170, 20, 2.93, 0.06, P("yellow"))
    m.box_px(x + 320, y + 24, 10, 10, 3.32, 1.3, P("steel_l"))
    m.box_px(x + 314, y + 18, 22, 22, 4.62, 0.2, P("red"))

    # ---- 发电机 / 叉车 / 垃圾桶 / 路障 ----
    s = next(o for o in WORLD["solids"] if o["id"] == "generator")
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    m.box_px(x + 4, y + 6, w - 8, h - 12, 0.0, 1.25, P("steel_d"), top=P("steel"))
    for i in range(4):
        m.box_px(x + 10, y + 14 + i * 14, w - 20, 5, 0.42, 0.7, P("steel"))
    m.box_px(x + 12, y + 10, 20, 12, 1.255, 0.14, P("yellow_hot"))
    m.box_px(x + w - 32, y + h - 8, 16, 6, 0.5, 0.35, P("indicator"))

    s = next(o for o in WORLD["solids"] if o["id"] == "forklift")
    x, y, w, h = s["x"], s["y"], s["w"], s["h"]
    m.box_px(x + 10, y + 40, w - 20, h - 58, 0.28, 0.8, P("orange"), top=P("yellow"))
    m.box_px(x + 16, y + 46, 26, 26, 0.34, 0.5, P("dark"))
    m.box_px(x + 18, y + 42, 10, 12, 1.08, 0.55, P("steel_d"))
    m.box_px(x + 30, y + 16, 10, 62, 0.0, 2.25, P("steel_d"))
    m.box_px(x + 42, y + 16, 10, 62, 0.0, 2.25, P("steel"))
    m.box_px(x + 12, y + 6, 58, 12, 0.05, 0.12, P("steel_l"))
    for wx, wy in ((x + 4, y + 46), (x + 4, y + h - 36), (x + w - 26, y + 46), (x + w - 26, y + h - 36)):
        m.box_px(wx, wy, 22, 26, 0.0, 0.48, P("dark"), top=P("steel_d"))
    m.box_px(x + 34, y + 54, 12, 12, 1.65, 0.22, P("yellow_hot"))

    for sid, colr in (("bin_1", "bin_a"), ("bin_2", "bin_b")):
        s = next(o for o in WORLD["solids"] if o["id"] == sid)
        x, y, w, h = s["x"], s["y"], s["w"], s["h"]
        m.box_px(x + 4, y + 8, w - 8, h - 12, 0.08, 1.12, P(colr), top=P("steel_d"))
        m.box_px(x - 2, y + 2, w + 4, h - 8, 1.2, 0.16, P("steel_d"), top=P("steel"))
        m.box_px(x + 28, y + 16, w - 62, 10, 1.365, 0.04, P("steel_l"))
        m.box_px(x + 10, y + 15, 14, 12, 1.365, 0.06, P("yellow"))
        m.box_px(x + w - 30, y + 15, 14, 12, 1.365, 0.06, P("yellow"))

    for sid in ("barrier_1", "barrier_2"):
        s = next(o for o in WORLD["solids"] if o["id"] == sid)
        x, y, w, h = s["x"], s["y"], s["w"], s["h"]
        m.box_px(x + 2, y + h - 14, w - 4, 12, 0.0, 0.34, P("concrete"))
        m.box_px(x + 8, y + 8, w - 16, h - 16, 0.0, 0.86, P("concrete"), top=P("wall_cap"))
        for i in range(4):
            m.box_px(x + 16 + i * (w - 32) / 4, y + 5, (w - 32) / 4 - 6, 4, 0.5, 0.3, P("yellow") if i % 2 == 0 else P("black"))

    # ---- 额外非碰撞小物：路锥 / 托盘 / 箱垛靠边 ----
    for (cx, cy) in ((470, 700), (516, 728), (720, 704), (1560, 746), (1980, 700), (2290, 1090), (890, 1092)):
        m.box_px(cx - 12, cy - 12, 24, 24, 0.0, 0.08, P("black"))
        m.box_px(cx - 9, cy - 9, 18, 18, 0.08, 0.42, P("orange"))
        m.box_px(cx - 7, cy - 7, 14, 14, 0.24, 0.12, P("white"))
    for (cx, cy) in ((640, 240), (1238, 560), (1460, 560), (1570, 440), (1870, 390), (2020, 520), (2250, 620)):
        m.box_px(cx - 16, cy - 16, 32, 32, 0.0, 0.1, P("steel_d"))
        m.box_px(cx - 12, cy - 12, 24, 24, 0.1, 0.5, P("steel"), top=P("steel_l"))
        m.box_px(cx - 8, cy - 8, 16, 16, 0.6, 0.08, P("yellow_hot"))
    # 调度中心门口木箱
    m.box_px(560, 220, 58, 54, 0.0, 0.8, P("wood"), top=P("cardboard"))
    m.box_px(568, 228, 42, 38, 0.8, 0.5, P("cardboard"))
    m.box_px(1000, 560, 60, 54, 0.0, 0.7, P("teal_c"), top=P("steel_l"))
    # 仓库内补给间小箱
    for (cx, cy, cz2) in ((2030, 560, "wood"), (2250, 560, "cardboard"), (1890, 300, "orange")):
        m.box_px(cx, cy, 56, 46, 0.0, 0.62, P(cz2), top=mix(P(cz2), (0.2, 0.16, 0.1, 1), 0.25))
        m.box_px(cx + 8, cy + 8, 40, 6, 0.62, 0.05, P("steel_l"))

    # ---- 灯柱（暖光路灯 + 仓库灯）----
    for i, lamp in enumerate(WORLD["lamps"]):
        lx, ly = lamp["x"], lamp["y"]
        inside = ly < 650 and lx > 1500
        hgt = 2.9 if inside else 4.4
        m.box_px(lx - 5, ly - 5, 10, 10, 0.0, hgt, P("lamp_pole"))
        m.box_px(lx - 11, ly - 11, 22, 22, 0.0, 0.35, P("steel"))
        ix = lx
        if not inside:
            # 灯臂朝道路中心
            dy = -26 if ly < 900 else 26
            m.box_px(lx - 5, min(ly, ly + dy), 10, abs(dy) + 10, hgt - 0.08, 0.1, P("lamp_pole"))
            iy = ly + dy
        else:
            iy = ly
        # 灯罩压在灯体正上方（y 不重叠，彻底消除路灯顶面 Z-fighting）
        m.box_px(ix - 26, iy - 12, 52, 24, hgt - 0.18, 0.12, P("lamp"), top=P("lamp"))
        m.box_px(ix - 30, iy - 16, 60, 32, hgt - 0.06, 0.07, P("steel"))
    # 仓库门信标 / 补给间信标
    for b in WORLD["beacons"]:
        m.box_px(b["x"] - 9, b["y"] - 9, 18, 18, 2.7, 0.2, P("beacon_a") if b["kind"] == "cyan" else P("beacon_b"))
        m.box_px(b["x"] - 13, b["y"] - 13, 26, 26, 2.6, 0.08, P("steel_d"))

    if variant is not None:
        _variant_module().add_variant_geometry(m, variant, P)

    p = MODELS / out_name
    data = m.write(p)
    label = "tile_props" if out_name == "tile_props.mesh.json" else out_name.removesuffix(".mesh.json")
    print(f"{label}: {len(data['vertices'])} verts / {len(data['indices'])//3} tris")
    return data


# ----------------------------------------------------------------------------
# 地面 mesh
# ----------------------------------------------------------------------------
def build_ground_mesh():
    m = Mesh("ground_03", layout=1)
    # x 0..24m, z 0..16m; UV: u=x/24, v=z/16 (图像上=北=z 小)
    x0, x1, z0, z1 = 0.0, 24.0, 0.0, 16.0
    n = (0.0, 1.0, 0.0)
    white = (1.0, 1.0, 1.0, 1.0)
    pts = [(x0, 0, z0, 0, 0), (x0, 0, z1, 0, 1), (x1, 0, z1, 1, 1), (x1, 0, z0, 1, 0)]
    b = 0
    for (x, y, z, u, v) in pts:
        m.v.append([x, 0.0, z, 0.0, 1.0, 0.0, 1.0, 1.0, 1.0, 1.0, u, v, 0.0, 0.0])
    m.idx += [0, 1, 2, 0, 2, 3]
    m.mn = [0, 0, 0]
    m.mx = [24, 0, 16]
    return m.write(MODELS / "ground.mesh.json")


# ----------------------------------------------------------------------------
# 可破坏墙 + 碎石
# ----------------------------------------------------------------------------
def build_breakables():
    # 横墙：长 1.64m(X) x 高 2.6m(Y) x 厚 0.36m(Z)；原点在中心底部
    for orient, length, axis in (("h", 1.64, "x"), ("v", 2.05, "z")):
        m = Mesh(f"wall_break_{orient}")
        w = length
        d = 0.36
        h = 1.8
        cbase = col(C["concrete"])
        cdark = col(C["concrete_d"])
        cyel = col(C["yellow"])
        cblk = col(C["black"])

        def bx(ax, ay, az, sx, sy, sz, colr, top=None):
            m.cbox(ax, ay, az, sx, sy, sz, colr, top=top)

        if orient == "h":
            m.box_m(-w / 2, w / 2, 0, h, -d / 2, d / 2, cbase)
            m.box_m(-w / 2 - 0.02, w / 2 + 0.02, h, h + 0.08, -d / 2 - 0.02, d / 2 + 0.02, col(C["wall_cap"]))
            # 黄黑警示带（底部 + 中部，外凸 0.004 避免与墙面共面）
            for k in range(8):
                colr = cyel if k % 2 == 0 else cblk
                m.box_m(-w / 2 + k * w / 8, -w / 2 + (k + 1) * w / 8, 0.0, 0.45, d / 2 + 0.004, d / 2 + 0.025, colr)
            for k in range(8):
                colr = cyel if k % 2 == 0 else cblk
                m.box_m(-w / 2 + k * w / 8, -w / 2 + (k + 1) * w / 8, 0.95, 1.12, d / 2 + 0.004, d / 2 + 0.020, colr)
            # 裂纹 / 缺口（逐条错开 Z 深度，避免裂纹交叉共面）
            for ci, (cx, cy, sx, sy) in enumerate(((-0.45, 0.9, 0.1, 0.8), (-0.2, 0.75, 0.8, 0.09), (0.2, 1.3, 0.09, 0.8), (0.38, 1.52, 0.55, 0.08), (0.55, 1.05, 0.08, 0.6))):
                z0 = d / 2 + 0.022 + ci * 0.002
                m.box_m(cx - sx / 2, cx + sx / 2, cy - sy / 2, cy + sy / 2, z0, z0 + 0.012, cdark)
            # 补丁喷漆
            m.box_m(-0.28, 0.28, 0.58, 1.08, d / 2 + 0.044, d / 2 + 0.056, cyel)
            # 顶部铁筋破口
            m.box_m(-0.5, -0.42, h - 0.3, h + 0.2, -0.03, 0.03, col(C["steel_l"]))
            m.box_m(0.34, 0.4, h - 0.25, h + 0.16, -0.03, 0.03, col(C["steel_l"]))
        else:
            m.box_m(-d / 2, d / 2, 0, h, -w / 2, w / 2, cbase)
            m.box_m(-d / 2 - 0.02, d / 2 + 0.02, h, h + 0.08, -w / 2 - 0.02, w / 2 + 0.02, col(C["wall_cap"]))
            for k in range(10):
                colr = cyel if k % 2 == 0 else cblk
                m.box_m(d / 2 + 0.004, d / 2 + 0.025, 0.0, 0.45, -w / 2 + k * w / 10, -w / 2 + (k + 1) * w / 10, colr)
            for k in range(10):
                colr = cyel if k % 2 == 0 else cblk
                m.box_m(d / 2 + 0.004, d / 2 + 0.020, 0.95, 1.12, -w / 2 + k * w / 10, -w / 2 + (k + 1) * w / 10, colr)
            for ci, (cz, cy, sz, sy) in enumerate(((-0.5, 0.8, 0.09, 0.7), (-0.1, 1.45, 0.6, 0.08), (0.25, 0.65, 0.09, 0.85), (0.35, 1.15, 0.55, 0.07))):
                x0 = d / 2 + 0.022 + ci * 0.002
                m.box_m(x0, x0 + 0.012, cy - sy / 2, cy + sy / 2, cz - sz / 2, cz + sz / 2, cdark)
            m.box_m(-0.03, 0.03, h - 0.25, h + 0.18, -0.6, -0.52, col(C["steel_l"]))
            m.box_m(-0.03, 0.03, h - 0.2, h + 0.14, 0.5, 0.58, col(C["steel_l"]))
        m.write(MODELS / f"wall_break_{orient}.mesh.json")

        # 碎石堆
        r = Mesh(f"wall_rubble_{orient}")
        rnd = random.Random(17 if orient == "h" else 29)
        n = 13 if orient == "h" else 15
        for i in range(n):
            if orient == "h":
                px = rnd.uniform(-w * 0.62, w * 0.62)
                pz = rnd.uniform(-0.42, 0.42)
            else:
                px = rnd.uniform(-0.4, 0.4)
                pz = rnd.uniform(-w * 0.62, w * 0.62)
            sx = rnd.uniform(0.12, 0.38)
            sy = rnd.uniform(0.1, 0.32)
            sz = rnd.uniform(0.14, 0.42)
            colr = [col(C["concrete"]), col(C["concrete_d"]), col(C["yellow"]) if i % 5 == 0 else col(C["wall_cap"])][i % 3]
            r.cbox(px, sy / 2 + rnd.uniform(0, 0.12), pz, sx, sy, sz, colr)
        for k in range(3):
            if orient == "h":
                r.box_m(-w * 0.4 + k * 0.5, -w * 0.4 + k * 0.5 + 0.5, 0.12 + k * 0.05, 0.16 + k * 0.05, 0.1 + k * 0.1, 0.14 + k * 0.1, col(C["steel_l"]))
            else:
                r.box_m(0.1 + k * 0.08, 0.14 + k * 0.08, 0.12 + k * 0.05, 0.16 + k * 0.05, -w * 0.4 + k * 0.5, -w * 0.4 + k * 0.5 + 0.5, col(C["steel_l"]))
        r.write(MODELS / f"wall_rubble_{orient}.mesh.json")
    print("breakable walls + rubble generated")


# ----------------------------------------------------------------------------
# Minecraft 风体素角色（脚底 y=0，面朝 +Z，米制）
# ----------------------------------------------------------------------------
def build_characters():
    def c(k):
        return col(C[k])

    class RiggedChar:
        """一次构建同时写入整体 mesh（兼容旧路径）与 5 个分体枢纽 mesh（躯干/双腿/双臂）。"""
        def __init__(self, cid: str, hip_y: float = 0.72, sh_y: float = 1.24, leg_x: float = 0.14, arm_x: float = 0.40):
            self.cid = cid
            self.full = Mesh(f"char_{cid}")
            self.parts = {
                "body": Mesh(f"char_{cid}_body"),
                "leg_l": Mesh(f"char_{cid}_leg_l"),
                "leg_r": Mesh(f"char_{cid}_leg_r"),
                "arm_l": Mesh(f"char_{cid}_arm_l"),
                "arm_r": Mesh(f"char_{cid}_arm_r"),
            }
            self.pivots = {
                "body": (0.0, 0.0, 0.0),
                "leg_l": (-leg_x, hip_y, 0.0),
                "leg_r": (leg_x, hip_y, 0.0),
                "arm_l": (-arm_x, sh_y, 0.0),
                "arm_r": (arm_x, sh_y, 0.0),
            }

        def cbox(self, part: str, cx, cy, cz, sx, sy, sz, color, top=None, side=None, bottom=None):
            self.full.cbox(cx, cy, cz, sx, sy, sz, color, top=top, side=side, bottom=bottom)
            px, py, pz = self.pivots[part]
            self.parts[part].cbox(cx - px, cy - py, cz - pz, sx, sy, sz, color, top=top, side=side, bottom=bottom)

        def write_all(self):
            self.full.write(MODELS / f"char_{self.cid}.mesh.json")
            for pk, pm in self.parts.items():
                pm.write(MODELS / f"char_{self.cid}_{pk}.mesh.json")
            # 为大批量普通小怪预烘焙 6 帧完整步态循环单 Mesh（单实体 + GPU Instancing 合批兼得真实迈腿摆臂）
            if self.cid in ("walker", "hunter", "priest"):
                arm_base = 0.22 if self.cid in ("walker", "hunter") else 0.16
                for fi in range(6):
                    ph = fi * (2.0 * math.pi / 6.0)
                    leg_sw = math.sin(ph) * 0.68
                    arm_sw = math.sin(ph) * 0.50
                    pitches = {
                        "body": 0.0,
                        "leg_l": leg_sw,
                        "leg_r": -leg_sw,
                        "arm_l": -arm_sw - arm_base,
                        "arm_r": arm_sw - arm_base,
                    }
                    fm = Mesh(f"char_{self.cid}_walk{fi}")
                    for pk, pm in self.parts.items():
                        px, py, pz = self.pivots[pk]
                        ang = pitches[pk]
                        ca, sa = math.cos(ang), math.sin(ang)
                        base_v = len(fm.v)
                        for v in pm.v:
                            x, y, z = v[0], v[1], v[2]
                            nx, ny, nz = v[3], v[4], v[5]
                            # 绕局部 X 轴旋转（右手系：y' = y*cos - z*sin, z' = y*sin + z*cos）
                            ry = y * ca - z * sa
                            rz = y * sa + z * ca
                            rny = ny * ca - nz * sa
                            rnz = ny * sa + nz * ca
                            fm._vert((x + px, ry + py, rz + pz), (nx, rny, rnz), (v[6], v[7], v[8], 1.0), (v[10], v[11]))
                        for idx in pm.idx:
                            fm.idx.append(base_v + idx)
                    fm.write(MODELS / f"char_{self.cid}_walk{fi}.mesh.json")

    def base_parts(rc: RiggedChar, skin, pants, top, shoe, hair, arm_top=None):
        arm_top = arm_top if arm_top is not None else top
        for sx, pk in ((-1, "leg_l"), (1, "leg_r")):
            rc.cbox(pk, sx * 0.14, 0.45, 0.0, 0.24, 0.46, 0.26, pants)
            rc.cbox(pk, sx * 0.14, 0.11, 0.02, 0.25, 0.22, 0.29, shoe)
            rc.cbox(pk, sx * 0.14, 0.72, 0.0, 0.25, 0.08, 0.27, mix(pants, (0.08, 0.08, 0.08, 1), 0.45))
        rc.cbox("body", 0.0, 1.0, 0.0, 0.54, 0.62, 0.28, top)
        for sx, pk in ((-1, "arm_l"), (1, "arm_r")):
            rc.cbox(pk, sx * 0.40, 1.0, 0.0, 0.22, 0.62, 0.24, arm_top)
            rc.cbox(pk, sx * 0.40, 0.72, 0.0, 0.23, 0.18, 0.25, skin)
        rc.cbox("body", 0.0, 1.35, 0.0, 0.26, 0.08, 0.24, skin)
        rc.cbox("body", 0.0, 1.56, 0.0, 0.46, 0.46, 0.46, skin)
        rc.cbox("body", 0.0, 1.815, -0.01, 0.49, 0.1, 0.49, hair)
        rc.cbox("body", 0.0, 1.66, -0.265, 0.47, 0.34, 0.06, hair)
        for sx in (-1, 1):
            rc.cbox("body", sx * 0.24, 1.66, -0.015, 0.05, 0.3, 0.40, hair)
        for sx in (-1, 1):
            rc.cbox("body", sx * 0.115, 1.59, 0.234, 0.085, 0.085, 0.02, c("dark"))
        return rc

    # ---------------- 幸存者（独立可切换 3D 武器实体挂载于右手） ----------------
    rc = RiggedChar("survivor", hip_y=0.72, sh_y=1.24, leg_x=0.14, arm_x=0.40)
    skin = col("#d9a378")
    top = col("#2f5c58")
    stripe = col("#f0b04a")
    pants = col("#252e39")
    shoe = col("#141b1f")
    hair = col("#2f3b36")
    base_parts(rc, skin, pants, top, shoe, hair)
    # 夹克反光条 / 拉链 / 口袋
    rc.cbox("body", 0.0, 1.14, 0.155, 0.56, 0.08, 0.02, stripe)
    rc.cbox("body", 0.0, 1.02, 0.146, 0.05, 0.55, 0.02, col("#d9d2b8"))
    rc.cbox("body", -0.17, 0.85, 0.145, 0.13, 0.1, 0.025, col("#253f3d"))
    rc.cbox("body", 0.17, 0.85, 0.145, 0.13, 0.1, 0.025, col("#253f3d"))
    # 肩部反光条（跟随左右臂枢纽摆动）
    rc.cbox("arm_l", -0.42, 1.29, 0.0, 0.25, 0.07, 0.26, stripe)
    rc.cbox("arm_r", 0.42, 1.29, 0.0, 0.25, 0.07, 0.26, stripe)
    # 针织帽
    rc.cbox("body", 0.0, 1.84, 0.0, 0.5, 0.14, 0.5, col("#1e3433"), top=col("#2e5551"))
    rc.cbox("body", 0.0, 1.77, 0.24, 0.52, 0.1, 0.05, col("#7d8f6a"))
    # 背包 + 肩带
    rc.cbox("body", 0.0, 1.02, -0.24, 0.4, 0.46, 0.18, col("#6e5233"), top=col("#8a6a44"))
    rc.cbox("body", 0.0, 1.12, -0.34, 0.3, 0.22, 0.06, col("#876842"))
    rc.cbox("body", 0.0, 0.92, -0.34, 0.24, 0.12, 0.05, col("#3c2c1d"))
    for sx in (-1, 1):
        rc.cbox("body", sx * 0.19, 1.12, -0.12, 0.06, 0.36, 0.06, col("#3d2f22"))
    # 手电/肩灯
    rc.cbox("arm_l", -0.46, 1.3, 0.12, 0.08, 0.08, 0.1, col("#ffd27a"))
    rc.write_all()
    SURV_H = 1.91

    # ---------------- 泄漏感染者 ----------------
    rc = RiggedChar("walker", hip_y=0.72, sh_y=1.24, leg_x=0.14, arm_x=0.40)
    skin = col("#93ad74")
    top = col("#5f7b55")
    pants = col("#3c4833")
    shoe = col("#22291d")
    hair = col("#3c4b31")
    base_parts(rc, skin, pants, top, shoe, hair)
    rc.cbox("body", 0.0, 1.05, 0.0, 0.58, 0.46, 0.3, col("#c4cf4c"))
    rc.cbox("body", 0.0, 1.05, 0.162, 0.52, 0.06, 0.02, col("#e9e6d2"))
    rc.cbox("body", -0.29, 1.05, 0.156, 0.06, 0.44, 0.02, col("#e9e6d2"))
    rc.cbox("body", 0.29, 1.05, 0.156, 0.06, 0.44, 0.02, col("#e9e6d2"))
    rc.cbox("body", 0.0, 1.05, -0.16, 0.56, 0.46, 0.02, col("#a8b23e"))
    rc.cbox("body", 0.04, 1.86, 0.02, 0.54, 0.14, 0.54, col("#d9b24a"), top=col("#f0cf6a"))
    rc.cbox("body", 0.04, 1.8, 0.27, 0.58, 0.06, 0.14, col("#c49f3a"))
    rc.cbox("body", 0.04, 1.94, 0.02, 0.12, 0.05, 0.46, col("#f0cf6a"))
    for sx in (-1, 1):
        rc.cbox("body", sx * 0.115, 1.59, 0.238, 0.1, 0.07, 0.025, col("#e8ff6a"))
    rc.cbox("body", 0.0, 1.43, 0.235, 0.2, 0.055, 0.02, col("#2a2a1c"))
    for k in range(3):
        rc.cbox("body", -0.07 + k * 0.07, 1.43, 0.245, 0.025, 0.07, 0.02, col("#2a2a1c"))
    rc.cbox("body", -0.17, 0.86, 0.15, 0.12, 0.12, 0.025, col("#4b6344"))
    rc.cbox("body", 0.19, 0.95, 0.15, 0.09, 0.16, 0.025, col("#7d3b2a"))
    rc.cbox("arm_l", -0.4, 1.02, 0.32, 0.206, 0.24, 0.48, top)
    rc.cbox("arm_l", -0.4, 1.02, 0.58, 0.19, 0.2, 0.18, skin)
    rc.cbox("arm_r", 0.4, 0.98, 0.30, 0.206, 0.24, 0.48, top)
    rc.cbox("arm_r", 0.4, 0.98, 0.58, 0.19, 0.2, 0.18, skin)
    rc.write_all()
    WALK_H = 1.93

    # ---------------- 裂爪猎手 ----------------
    rc = RiggedChar("hunter", hip_y=0.72, sh_y=1.24, leg_x=0.14, arm_x=0.40)
    skin = col("#a56b93")
    top = col("#7a2d6d")
    pants = col("#3a1a3a")
    shoe = col("#1d1021")
    hair = col("#2b1430")
    base_parts(rc, skin, pants, top, shoe, hair, arm_top=col("#8e357f"))
    rc.cbox("body", 0.0, 1.78, -0.05, 0.55, 0.22, 0.54, col("#4a1b4d"))
    rc.cbox("body", 0.0, 1.62, -0.295, 0.46, 0.3, 0.08, col("#3a1540"))
    for sx in (-1, 1):
        rc.cbox("body", sx * 0.11, 1.59, 0.24, 0.1, 0.06, 0.025, col("#ff7fce"))
    rc.cbox("body", 0.0, 1.44, 0.24, 0.18, 0.04, 0.02, col("#2a0f2b"))
    for sx in (-1, 1):
        rc.cbox("body", sx * 0.075, 1.42, 0.25, 0.035, 0.07, 0.02, col("#f6e4ee"))
    for sx, pk in ((-1, "arm_l"), (1, "arm_r")):
        rc.cbox(pk, sx * 0.45, 1.3, 0.0, 0.16, 0.16, 0.26, col("#c1419d"))
        rc.cbox(pk, sx * 0.54, 1.42, 0.0, 0.1, 0.26, 0.1, col("#ff6ec1"))
    for k in range(3):
        rc.cbox("body", 0.0, 1.13 - k * 0.11, 0.15, 0.36, 0.035, 0.02, col("#4b1d4b"))
    for sx, pk in ((-1, "arm_l"), (1, "arm_r")):
        rc.cbox(pk, sx * 0.42, 1.08, 0.28, 0.22, 0.22, 0.48, col("#8e357f"))
        rc.cbox(pk, sx * 0.42, 1.08, 0.56, 0.2, 0.2, 0.16, skin)
        for k in (-1, 0, 1):
            rc.cbox(pk, sx * 0.42 + k * 0.07, 1.06 - abs(k) * 0.02, 0.82 + abs(k) * 0.02, 0.045, 0.075, 0.48, col("#ff8fd4"))
            rc.cbox(pk, sx * 0.42 + k * 0.07, 1.05 - abs(k) * 0.02, 1.06 + abs(k) * 0.02, 0.03, 0.05, 0.12, col("#ffe1f2"))
        rc.cbox(pk, sx * 0.42, 0.86, 0.46, 0.23, 0.06, 0.5, col("#3a1540"))
    for k in range(3):
        rc.cbox("body", 0.0, 1.0 - k * 0.08, -0.32 - k * 0.2, 0.14 - k * 0.03, 0.14 - k * 0.02, 0.24, col("#5b2261"))
    rc.cbox("body", 0.0, 0.74, -0.96, 0.14, 0.1, 0.18, col("#ff6ec1"))
    rc.write_all()
    HUNT_H = 1.93

    # ---------------- 双焰祭司 ----------------
    rc = RiggedChar("priest", hip_y=0.72, sh_y=1.24, leg_x=0.14, arm_x=0.40)
    skin = col("#a15c4a")
    robe = col("#742723")
    top = col("#7c2a26")
    pants = col("#3c1618")
    shoe = col("#1e0d0f")
    hair = col("#321215")
    base_parts(rc, skin, pants, top, shoe, hair, arm_top=col("#8a322c"))
    rc.cbox("body", 0.0, 0.68, 0.0, 0.62, 0.64, 0.36, robe, top=col("#8e342d"))
    rc.cbox("body", 0.0, 0.36, 0.0, 0.68, 0.08, 0.42, col("#d6a343"))
    rc.cbox("body", 0.0, 0.86, 0.0, 0.58, 0.08, 0.33, col("#d6a343"))
    rc.cbox("body", 0.0, 1.12, 0.168, 0.1, 0.48, 0.02, col("#d6a343"))
    rc.cbox("body", 0.0, 1.73, -0.035, 0.57, 0.32, 0.56, col("#5a1d1c"), top=col("#8a322c"))
    rc.cbox("body", 0.0, 1.6, -0.29, 0.5, 0.44, 0.1, col("#4a1717"))
    for sx in (-1, 1):
        rc.cbox("body", sx * 0.275, 1.64, -0.02, 0.09, 0.44, 0.46, col("#6d2522"))
    rc.cbox("body", 0.0, 1.90, 0.02, 0.4, 0.06, 0.44, col("#d6a343"))
    rc.cbox("body", 0.0, 1.56, 0.22, 0.32, 0.28, 0.04, col("#1e0c0d"))
    for sx in (-1, 1):
        rc.cbox("body", sx * 0.1, 1.59, 0.245, 0.075, 0.055, 0.02, col("#ffd36a"))
    for sx, pk in ((-1, "arm_l"), (1, "arm_r")):
        rc.cbox(pk, sx * 0.42, 1.22, 0.18, 0.22, 0.46, 0.24, col("#8a322c"))
        rc.cbox(pk, sx * 0.42, 1.5, 0.34, 0.2, 0.2, 0.22, skin)
        rc.cbox(pk, sx * 0.42, 1.66, 0.64, 0.22, 0.22, 0.22, col("#ff8a2e"), top=col("#ffd36a"))
        rc.cbox(pk, sx * 0.42, 1.86, 0.64, 0.14, 0.24, 0.14, col("#ffb347"), top=col("#fff0a8"))
        rc.cbox(pk, sx * 0.42 + sx * 0.07, 2.02, 0.64, 0.1, 0.16, 0.1, col("#ffd36a"))
        rc.cbox(pk, sx * 0.42, 1.35, 0.3, 0.24, 0.06, 0.26, col("#d6a343"))
    for (ex, ey, ez, s) in ((-0.62, 1.95, 0.45, 0.08), (0.66, 1.78, 0.5, 0.07), (0.52, 2.2, 0.4, 0.06), (-0.5, 2.16, 0.55, 0.05)):
        rc.cbox("body", ex, ey, ez, s, s, s, col("#ffd36a"))
    rc.write_all()
    PRIEST_H = 2.16

    # ---------------- 覆甲搬运工 ----------------
    rc = RiggedChar("brute", hip_y=0.84, sh_y=1.54, leg_x=0.20, arm_x=0.58)
    skin = col("#8a9c6c")
    armor = col("#5f6a45")
    dark = col("#333b2b")
    orange = col("#e6843a")
    wood = col("#8a623a")
    pants = col("#3a4230")
    shoe = col("#1f2419")
    for sx, pk in ((-1, "leg_l"), (1, "leg_r")):
        rc.cbox(pk, sx * 0.2, 0.56, 0.0, 0.34, 0.56, 0.36, pants)
        rc.cbox(pk, sx * 0.2, 0.15, 0.02, 0.36, 0.3, 0.42, shoe, top=col("#454a3a"))
        rc.cbox(pk, sx * 0.2, 0.62, 0.2, 0.28, 0.18, 0.05, orange)
        rc.cbox(pk, sx * 0.2, 0.44, 0.2, 0.26, 0.06, 0.04, dark)
    rc.cbox("body", 0.0, 1.28, 0.0, 0.86, 0.86, 0.48, armor)
    rc.cbox("body", 0.0, 1.28, 0.25, 0.72, 0.62, 0.06, dark)
    rc.cbox("body", 0.0, 1.36, 0.27, 0.56, 0.16, 0.04, orange)
    rc.cbox("body", 0.0, 1.1, 0.28, 0.3, 0.22, 0.04, col("#657247"))
    rc.cbox("body", 0.0, 1.3, -0.31, 0.72, 0.72, 0.18, wood, top=col("#a67a4a"))
    for k in range(2):
        rc.cbox("body", -0.18 + k * 0.36, 1.3, -0.415, 0.06, 0.64, 0.04, col("#5e4229"))
    rc.cbox("body", 0.0, 1.3, -0.44, 0.62, 0.08, 0.05, col("#5e4229"))
    rc.cbox("body", 0.0, 1.53, 0.272, 0.68, 0.14, 0.05, col("#6d7a4d"))
    for sx, pk in ((-1, "arm_l"), (1, "arm_r")):
        rc.cbox(pk, sx * 0.58, 1.62, 0.0, 0.36, 0.28, 0.5, orange, top=col("#f0a050"))
        rc.cbox(pk, sx * 0.58, 1.47, 0.0, 0.38, 0.1, 0.52, dark)
        rc.cbox(pk, sx * 0.62, 1.78, 0.0, 0.16, 0.12, 0.2, col("#ffd36a"))
        rc.cbox(pk, sx * 0.6, 1.1, 0.06, 0.3, 0.62, 0.32, armor)
        rc.cbox(pk, sx * 0.6, 0.85, 0.17, 0.28, 0.18, 0.38, skin)
        rc.cbox(pk, sx * 0.6, 1.32, 0.08, 0.32, 0.1, 0.34, orange)
        rc.cbox(pk, sx * 0.6, 0.65, 0.25, 0.3, 0.22, 0.28, dark)
    rc.cbox("body", 0.0, 1.98, 0.02, 0.5, 0.44, 0.48, skin)
    rc.cbox("body", 0.0, 2.18, 0.0, 0.58, 0.16, 0.54, armor, top=col("#7b8658"))
    rc.cbox("body", 0.0, 2.06, 0.26, 0.46, 0.12, 0.08, dark)
    for sx in (-1, 1):
        rc.cbox("body", sx * 0.11, 2.06, 0.3, 0.1, 0.06, 0.03, col("#ffd36a"))
    rc.cbox("body", 0.0, 1.96, 0.265, 0.26, 0.08, 0.04, col("#4e5a3a"))
    rc.cbox("body", 0.0, 2.28, 0.1, 0.08, 0.14, 0.08, orange)
    rc.write_all()
    BRUTE_H = 2.34

    # ---------------- 猩红狂王 ----------------
    rc = RiggedChar("king", hip_y=1.24, sh_y=2.40, leg_x=0.36, arm_x=0.88)
    body = col("#8f2424")
    dark = col("#3f1114")
    armor = col("#5a2023")
    gold = col("#d6a343")
    hot = col("#ff8a2e")
    hotl = col("#ffd36a")
    steel = col("#6d6e68")
    blade = col("#bdb9a8")
    skin = col("#b65c4e")
    for sx, pk in ((-1, "leg_l"), (1, "leg_r")):
        rc.cbox(pk, sx * 0.36, 0.62, 0.0, 0.52, 1.24, 0.56, dark)
        rc.cbox(pk, sx * 0.36, 0.22, 0.06, 0.58, 0.46, 0.66, col("#261012"), top=col("#42201f"))
        rc.cbox(pk, sx * 0.36, 0.9, 0.33, 0.42, 0.34, 0.12, armor)
        rc.cbox(pk, sx * 0.36, 0.64, 0.34, 0.36, 0.1, 0.08, gold)
        rc.cbox(pk, sx * 0.36, 1.18, 0.33, 0.46, 0.12, 0.1, gold)
    rc.cbox("body", 0.0, 2.02, 0.0, 1.22, 1.34, 0.68, body)
    rc.cbox("body", 0.0, 2.02, 0.37, 1.0, 0.98, 0.06, armor)
    rc.cbox("body", 0.0, 2.12, 0.41, 0.72, 0.5, 0.05, dark)
    rc.cbox("body", 0.0, 2.08, 0.45, 0.34, 0.34, 0.1, hot, top=hotl)
    rc.cbox("body", 0.0, 2.08, 0.5, 0.18, 0.18, 0.05, hotl)
    rc.cbox("body", 0.0, 2.34, 0.42, 0.5, 0.07, 0.04, gold)
    rc.cbox("body", 0.0, 1.82, 0.42, 0.5, 0.07, 0.04, gold)
    for k in range(3):
        rc.cbox("body", 0.0, 1.56 - k * 0.18, 0.365, 0.9 - k * 0.1, 0.12, 0.06, armor if k % 2 == 0 else dark)
    rc.cbox("body", 0.0, 1.38, 0.0, 1.16, 0.16, 0.66, gold, top=gold)
    rc.cbox("body", 0.0, 1.38, 0.38, 0.28, 0.2, 0.06, dark)
    for sx, pk in ((-1, "arm_l"), (1, "arm_r")):
        rc.cbox(pk, sx * 0.84, 2.5, 0.0, 0.56, 0.5, 0.72, armor, top=col("#6d2a2a"))
        rc.cbox(pk, sx * 0.86, 2.76, 0.0, 0.36, 0.18, 0.46, gold)
        for k in range(3):
            rc.cbox(pk, sx * (0.74 + k * 0.16), 2.92 + (k % 2) * 0.12, -0.18 + k * 0.18, 0.14, 0.34, 0.14, col("#e8dcc0"))
        rc.cbox(pk, sx * 0.84, 2.26, 0.36, 0.34, 0.24, 0.12, hot)
        rc.cbox(pk, sx * 0.84, 2.26, 0.43, 0.16, 0.12, 0.04, hotl)
        rc.cbox(pk, sx * 0.9, 1.9, 0.06, 0.38, 0.78, 0.42, body)
        rc.cbox(pk, sx * 0.9, 1.46, 0.1, 0.42, 0.2, 0.44, armor)
        rc.cbox(pk, sx * 0.9, 1.78, 0.16, 0.42, 0.1, 0.46, gold)
    rc.cbox("body", 0.0, 3.02, 0.04, 0.66, 0.62, 0.62, skin)
    rc.cbox("body", 0.0, 2.98, 0.36, 0.42, 0.2, 0.06, dark)
    for sx in (-1, 1):
        rc.cbox("body", sx * 0.17, 3.11, 0.39, 0.13, 0.09, 0.04, hotl)
        rc.cbox("body", sx * 0.17, 3.04, 0.38, 0.17, 0.04, 0.03, hot)
    for k in range(4):
        rc.cbox("body", -0.13 + k * 0.085, 2.98, 0.39, 0.035, 0.1, 0.02, col("#e8dcc0"))
    rc.cbox("body", 0.0, 3.38, 0.02, 0.74, 0.16, 0.7, gold, top=col("#f0c060"))
    for k in range(5):
        hh = 0.24 + (k % 2) * 0.12
        rc.cbox("body", -0.3 + k * 0.15, 3.46 + hh / 2, 0.02, 0.1, hh, 0.14, gold, top=hotl)
    rc.cbox("body", 0.0, 3.48, 0.3, 0.16, 0.16, 0.08, hot, top=hotl)
    rc.cbox("body", 0.0, 2.2, -0.42, 1.3, 1.8, 0.12, col("#4a1417"), top=col("#6a1e20"))
    rc.cbox("body", 0.0, 1.36, -0.44, 1.36, 0.16, 0.14, gold)
    for k in range(4):
        rc.cbox("body", -0.45 + k * 0.3, 2.14, -0.50, 0.08, 1.4, 0.04, col("#330d10"))
    rc.cbox("arm_r", 0.98, 1.55, 0.42, 0.42, 0.42, 0.5, body)
    rc.cbox("arm_r", 0.98, 1.55, 0.7, 0.46, 0.46, 0.16, col("#2a1416"))
    rc.cbox("arm_r", 0.98, 1.68, 0.78, 0.48, 0.14, 0.1, gold)
    rc.cbox("arm_r", 0.98, 1.58, 1.1, 0.58, 0.1, 0.56, steel)
    rc.cbox("arm_r", 0.98, 1.62, 1.5, 0.62, 0.14, 0.4, blade, top=col("#e8e4d4"))
    rc.cbox("arm_r", 0.98, 1.6, 1.82, 0.5, 0.12, 0.3, blade)
    rc.cbox("arm_r", 0.98, 1.69, 1.6, 0.64, 0.05, 0.8, hot)
    rc.cbox("arm_r", 0.98, 1.54, 1.66, 0.64, 0.04, 0.76, col("#ffb347"))
    rc.cbox("arm_l", -0.98, 1.52, 0.45, 0.46, 0.46, 0.5, body)
    rc.cbox("arm_l", -0.98, 1.52, 0.72, 0.5, 0.42, 0.2, dark)
    for k in range(3):
        rc.cbox("arm_l", -1.12 + k * 0.14, 1.5, 0.85, 0.08, 0.2, 0.1, hot)
    rc.write_all()
    KING_H = 3.72
    print("characters generated (full + 5-part limbs): survivor/walker/hunter/priest/brute/king")
    return {"survivor": SURV_H, "walker": WALK_H, "hunter": HUNT_H, "priest": PRIEST_H, "brute": BRUTE_H, "king": KING_H}


# ----------------------------------------------------------------------------
# 主角手持 3D 武器（5 把，原点位于右手握把，枪口严格指向 +Z）
# ----------------------------------------------------------------------------
def build_held_weapons():
    def make(wid: str, fn):
        m = Mesh(f"weapon_{wid}")
        fn(m)
        m.write(MODELS / f"weapon_{wid}.mesh.json")

    def w_pistol(m):
        m.cbox(0, 0.04, 0.14, 0.09, 0.10, 0.40, col("#3b4142"), top=col("#606b6d"))
        m.cbox(0, -0.06, 0.02, 0.075, 0.16, 0.10, col("#262b2c"))
        m.cbox(0, 0.055, 0.37, 0.055, 0.055, 0.12, col("#1f2425"))
        m.cbox(0, 0.10, 0.38, 0.025, 0.025, 0.06, col("#f0b04a"))

    def w_uzi(m):
        m.cbox(0, 0.04, 0.16, 0.12, 0.14, 0.46, col("#3d4f59"), top=col("#668391"))
        m.cbox(0, 0.13, 0.16, 0.07, 0.06, 0.34, col("#7ba6be"))
        m.cbox(0, -0.08, 0.04, 0.08, 0.18, 0.10, col("#283237"))
        m.cbox(0, -0.10, 0.24, 0.07, 0.24, 0.08, col("#1f272b"))
        m.cbox(0, 0.04, 0.48, 0.06, 0.06, 0.20, col("#2b353a"))
        m.cbox(0, 0.04, 0.18, 0.13, 0.04, 0.14, col("#86c7e6"))

    def w_shotgun(m):
        m.cbox(0, 0.02, -0.16, 0.12, 0.15, 0.34, col("#6f4528"), top=col("#9a6a40"))
        m.cbox(0, 0.05, 0.18, 0.13, 0.13, 0.42, col("#3c403e"), top=col("#666c68"))
        m.cbox(0, 0.09, 0.56, 0.08, 0.08, 0.60, col("#8b8f88"), top=col("#c2c4b8"))
        m.cbox(0, 0.00, 0.48, 0.14, 0.10, 0.30, col("#d2a04a"))
        m.cbox(0, 0.14, 0.80, 0.04, 0.04, 0.08, col("#f0b04a"))

    def w_mg(m):
        m.cbox(0, 0.05, 0.18, 0.20, 0.18, 0.64, col("#3a423e"), top=col("#687264"))
        m.cbox(0, 0.16, 0.20, 0.13, 0.06, 0.50, col("#d8b25a"))
        for sx in (-1, 1):
            m.cbox(sx * 0.05, 0.06, 0.72, 0.06, 0.06, 0.54, col("#7e837a"))
        m.cbox(-0.18, -0.02, 0.14, 0.14, 0.18, 0.26, col("#4c5a3c"))
        m.cbox(0, -0.06, 0.02, 0.12, 0.18, 0.14, col("#282e2e"))
        m.cbox(0, 0.06, 0.94, 0.14, 0.10, 0.08, col("#242828"))

    def w_rocket(m):
        m.cbox(0, 0.08, 0.16, 0.20, 0.20, 1.06, col("#4c5f3f"), top=col("#7f9560"))
        m.cbox(0, 0.08, 0.74, 0.24, 0.24, 0.12, col("#2b3325"))
        m.cbox(0, 0.08, 0.88, 0.12, 0.12, 0.20, col("#e07b32"), top=col("#ffb347"))
        m.cbox(0, 0.08, 0.98, 0.06, 0.06, 0.08, col("#ffd36a"))
        m.cbox(0, 0.08, -0.40, 0.26, 0.24, 0.14, col("#303a2a"))
        m.cbox(0, -0.08, 0.12, 0.10, 0.18, 0.16, col("#2b3325"))
        m.cbox(0, 0.22, 0.22, 0.08, 0.10, 0.22, col("#2b3325"))

    def w_grenade(m):
        # 手雷：军绿棱形体素雷体 + 黄铜引信 + 拉环
        m.cbox(0, 0.02, 0.10, 0.18, 0.22, 0.18, col("#4d6b3c"), top=col("#6a8d52"))
        m.cbox(0, 0.02, 0.10, 0.21, 0.06, 0.21, col("#e8b04a"))
        m.cbox(0, 0.16, 0.10, 0.08, 0.08, 0.08, col("#9a9e96"))
        m.cbox(0.08, 0.16, 0.10, 0.06, 0.10, 0.04, col("#ffd36a"))

    def w_mine(m):
        # 地雷：扁圆盘体素压板 + 红色闪烁感应核
        m.cbox(0, 0.00, 0.16, 0.34, 0.10, 0.34, col("#3a423c"), top=col("#556058"))
        m.cbox(0, 0.07, 0.16, 0.18, 0.05, 0.18, col("#e8b04a"))
        m.cbox(0, 0.11, 0.16, 0.08, 0.04, 0.08, col("#ff3b30"), top=col("#ff7b6b"))

    make("pistol", w_pistol)
    make("uzi", w_uzi)
    make("shotgun", w_shotgun)
    make("mg", w_mg)
    make("rocket", w_rocket)
    make("grenade", w_grenade)
    make("mine", w_mine)
    print("held weapon models generated: pistol/uzi/shotgun/mg/rocket/grenade/mine")


# ----------------------------------------------------------------------------
# 掉落物 3D 模型（原点在底面中心）
# ----------------------------------------------------------------------------
def build_pickups():
    def make(name, fn):
        m = Mesh("pickup_" + name)
        fn(m)
        m.write(MODELS / f"pickup_{name}.mesh.json")

    def gun_uzi(m):
        m.cbox(0, 0.22, 0.05, 0.12, 0.14, 0.5, col("#3d4f59"), top=col("#668391"))
        m.cbox(0, 0.32, 0.05, 0.07, 0.09, 0.36, col("#7ba6be"))
        m.cbox(0, 0.11, -0.13, 0.09, 0.22, 0.1, col("#283237"))
        m.cbox(0, 0.12, 0.16, 0.09, 0.22, 0.08, col("#1f272b"))
        m.cbox(0, 0.2, 0.46, 0.06, 0.07, 0.22, col("#2b353a"))
        m.cbox(0, 0.18, 0.1, 0.05, 0.12, 0.12, col("#86c7e6"))
        m.cbox(0, 0.045, 0.06, 0.48, 0.05, 0.56, col("#20343a"))

    def gun_shotgun(m):
        m.cbox(0, 0.25, 0.06, 0.16, 0.16, 0.86, col("#6f4528"), top=col("#9a6a40"))
        m.cbox(0, 0.32, 0.38, 0.1, 0.1, 0.94, col("#8b8f88"), top=col("#c2c4b8"))
        m.cbox(0, 0.2, 0.42, 0.18, 0.14, 0.36, col("#d2a04a"))
        m.cbox(0, 0.17, -0.38, 0.14, 0.2, 0.34, col("#5c3a22"))
        m.cbox(0, 0.36, 0.84, 0.06, 0.06, 0.12, col("#d2a04a"))
        m.cbox(0, 0.045, 0.06, 0.54, 0.05, 0.72, col("#20343a"))

    def gun_mg(m):
        m.cbox(0, 0.3, 0.05, 0.22, 0.2, 0.82, col("#3a423e"), top=col("#707a6c"))
        m.cbox(0, 0.38, 0.12, 0.14, 0.12, 0.7, col("#d8b25a"))
        for k in range(2):
            m.cbox(-0.06 + k * 0.12, 0.34, 0.62, 0.07, 0.07, 0.62, col("#7e837a"))
        m.cbox(0, 0.2, -0.12, 0.2, 0.26, 0.3, col("#2d3434"))
        m.cbox(-0.24, 0.22, 0.04, 0.14, 0.2, 0.3, col("#4c5a3c"))
        m.cbox(0, 0.18, 0.1, 0.12, 0.12, 0.46, col("#d2a04a"))
        m.cbox(0, 0.045, 0.06, 0.56, 0.05, 0.82, col("#20343a"))

    def gun_rocket(m):
        m.cbox(0, 0.3, 0.02, 0.2, 0.2, 1.08, col("#4c5f3f"), top=col("#7f9560"))
        m.cbox(0, 0.3, 0.62, 0.26, 0.26, 0.14, col("#2b3325"))
        m.cbox(0, 0.3, 0.78, 0.12, 0.12, 0.26, col("#e07b32"))
        m.cbox(0, 0.3, 0.93, 0.07, 0.07, 0.12, col("#ffd36a"))
        m.cbox(0, 0.3, -0.48, 0.3, 0.24, 0.16, col("#303a2a"))
        m.cbox(0, 0.46, 0.1, 0.14, 0.12, 0.28, col("#2b3325"))
        m.cbox(0, 0.13, 0.1, 0.12, 0.18, 0.26, col("#2b3325"))
        m.cbox(0, 0.045, 0.06, 0.58, 0.05, 0.9, col("#20343a"))

    def ammo(m):
        m.cbox(0, 0.2, 0, 0.62, 0.36, 0.42, col("#5f6b46"), top=col("#8b9a62"))
        m.cbox(0, 0.39, 0, 0.65, 0.06, 0.45, col("#3d472d"))
        m.cbox(0, 0.2, 0.215, 0.46, 0.18, 0.03, col("#e8b04a"))
        m.cbox(-0.16, 0.2, 0.235, 0.08, 0.2, 0.02, col("#232a1e"))
        m.cbox(0.0, 0.2, 0.235, 0.08, 0.2, 0.02, col("#232a1e"))
        m.cbox(0.16, 0.2, 0.235, 0.08, 0.2, 0.02, col("#232a1e"))
        m.cbox(0, 0.42, 0, 0.22, 0.06, 0.14, col("#d8d2b8"))

    def medkit(m):
        m.cbox(0, 0.2, 0, 0.58, 0.38, 0.46, col("#e8e4d6"), top=col("#f6f2e6"))
        m.cbox(0, 0.4, 0, 0.34, 0.06, 0.16, col("#4d5354"))
        m.cbox(0, 0.2, 0.235, 0.28, 0.09, 0.025, col("#cf3a30"))
        m.cbox(0, 0.2, 0.238, 0.09, 0.28, 0.025, col("#cf3a30"))
        m.cbox(0, 0.2, 0.25, 0.08, 0.08, 0.02, col("#f6f2e6"))

    def damage(m):
        m.cbox(0, 0.24, 0, 0.32, 0.42, 0.32, col("#d2452e"), top=col("#ff8a4e"))
        m.cbox(-0.2, 0.26, 0.04, 0.16, 0.32, 0.2, col("#ff6a36"), top=col("#ffb347"))
        m.cbox(0.2, 0.2, -0.04, 0.16, 0.26, 0.2, col("#ff8a3c"), top=col("#ffd36a"))
        m.cbox(0, 0.5, 0, 0.14, 0.16, 0.14, col("#ffd36a"))

    def rapid(m):
        m.cbox(0, 0.22, 0, 0.34, 0.36, 0.34, col("#2b7f95"), top=col("#5bd3e8"))
        m.cbox(-0.16, 0.26, 0.03, 0.14, 0.3, 0.2, col("#45c8e6"), top=col("#b5f2ff"))
        m.cbox(0.17, 0.2, -0.02, 0.14, 0.24, 0.2, col("#3bb3d8"), top=col("#9be9ff"))
        m.cbox(0, 0.48, 0, 0.08, 0.22, 0.12, col("#e8fbff"), top=col("#ffffff"))

    def speed(m):
        m.cbox(0, 0.22, 0, 0.3, 0.38, 0.34, col("#2e8b68"), top=col("#68e6ae"))
        m.cbox(0, 0.18, 0.2, 0.24, 0.18, 0.16, col("#68e6ae"))
        m.cbox(0, 0.42, -0.04, 0.1, 0.16, 0.32, col("#b8ffd8"))
        m.cbox(-0.2, 0.26, 0, 0.12, 0.26, 0.24, col("#3cb884"))

    def lifesteal(m):
        m.cbox(-0.12, 0.26, 0, 0.22, 0.32, 0.24, col("#b3243c"), top=col("#ff5a70"))
        m.cbox(0.12, 0.26, 0, 0.22, 0.32, 0.24, col("#c92b44"), top=col("#ff6a80"))
        m.cbox(0, 0.12, 0.02, 0.34, 0.24, 0.3, col("#a51d33"), top=col("#e0445c"))
        m.cbox(0, 0.46, 0, 0.16, 0.16, 0.16, col("#ffd36a"))

    def shield(m):
        m.cbox(0, 0.28, 0, 0.5, 0.48, 0.14, col("#2e5ea6"), top=col("#5b95e8"))
        m.cbox(0, 0.56, 0, 0.56, 0.12, 0.18, col("#d6c27a"), top=col("#ffe6a0"))
        m.cbox(0, 0.3, 0.08, 0.2, 0.24, 0.04, col("#7fb8ff"))
        m.cbox(0, 0.3, 0.095, 0.08, 0.38, 0.04, col("#f6f2e6"))
        m.cbox(0, 0.1, 0, 0.32, 0.14, 0.16, col("#22457c"))

    def grenade_pickup(m):
        m.cbox(0, 0.26, 0, 0.32, 0.38, 0.32, col("#4d6b3c"), top=col("#6a8d52"))
        m.cbox(0, 0.26, 0, 0.36, 0.08, 0.36, col("#e8b04a"))
        m.cbox(0, 0.50, 0, 0.14, 0.12, 0.14, col("#9a9e96"))
        m.cbox(0.14, 0.50, 0, 0.10, 0.16, 0.06, col("#ffd36a"))
        m.cbox(0, 0.045, 0, 0.52, 0.05, 0.52, col("#20343a"))

    def mine_pickup(m):
        m.cbox(0, 0.14, 0, 0.56, 0.16, 0.56, col("#3a423c"), top=col("#556058"))
        m.cbox(0, 0.25, 0, 0.30, 0.07, 0.30, col("#e8b04a"))
        m.cbox(0, 0.31, 0, 0.14, 0.06, 0.14, col("#ff3b30"), top=col("#ff7b6b"))
        m.cbox(0, 0.045, 0, 0.62, 0.05, 0.62, col("#20343a"))

    def boost_pickup(m):
        # 加速包：亮青绿能量核心 + 双翼箭羽
        m.cbox(0, 0.26, 0, 0.34, 0.42, 0.34, col("#1c9e78"), top=col("#5fffe0"))
        m.cbox(-0.24, 0.30, 0, 0.16, 0.22, 0.12, col("#62f5c8"), top=col("#d4fff2"))
        m.cbox(0.24, 0.30, 0, 0.16, 0.22, 0.12, col("#62f5c8"), top=col("#d4fff2"))
        m.cbox(0, 0.52, 0, 0.18, 0.14, 0.18, col("#ffd36a"), top=col("#fff3b0"))

    make("uzi", gun_uzi)
    make("shotgun", gun_shotgun)
    make("mg", gun_mg)
    make("rocket", gun_rocket)
    make("grenade", grenade_pickup)
    make("mine", mine_pickup)
    make("ammo", ammo)
    make("medkit", medkit)
    make("damage", damage)
    make("rapid", rapid)
    make("speed", speed)
    make("boost", boost_pickup)
    make("lifesteal", lifesteal)
    make("shield", shield)
    print("pickup models generated")


def build_projectiles():
    m = Mesh("rocket_projectile")
    m.cbox(0, 0.0, 0.02, 0.16, 0.16, 0.56, col("#c9c5b2"), top=col("#e8e4d4"))
    m.cbox(0, 0.0, 0.38, 0.12, 0.12, 0.18, col("#e07b32"), top=col("#ffb347"))
    m.cbox(0, 0, 0.49, 0.06, 0.06, 0.08, col("#ffd36a"))
    for k in range(4):
        a = k * math.pi / 2
        m.cbox(math.cos(a) * 0.14, math.sin(a) * 0.14, -0.28, 0.08, 0.08, 0.2, col("#3c4646"))
    m.cbox(0, 0, -0.32, 0.12, 0.12, 0.12, col("#ff8a2e"))
    m.write(MODELS / "rocket_projectile.mesh.json")
    m = Mesh("fireball_projectile")
    m.cbox(0, 0, 0, 0.3, 0.3, 0.3, col("#ff7a2e"), top=col("#ffd36a"))
    m.cbox(0.12, 0.1, 0.08, 0.18, 0.18, 0.18, col("#ffb347"), top=col("#fff0a8"))
    m.cbox(-0.12, -0.08, 0.06, 0.16, 0.16, 0.16, col("#ff9a3c"))
    m.cbox(0.0, 0.2, -0.04, 0.12, 0.12, 0.12, col("#ffe08a"))
    m.write(MODELS / "fireball_projectile.mesh.json")

    # 手雷抛射体 3D 模型
    g = Mesh("grenade_projectile")
    g.cbox(0, 0.0, 0, 0.22, 0.28, 0.22, col("#4d6b3c"), top=col("#6a8d52"))
    g.cbox(0, 0.0, 0, 0.26, 0.07, 0.26, col("#e8b04a"))
    g.cbox(0, 0.18, 0, 0.10, 0.08, 0.10, col("#ffd36a"))
    g.write(MODELS / "grenade_projectile.mesh.json")

    # 地面布设地雷 3D 模型（脚底 y=0）
    mn = Mesh("mine_placed")
    mn.cbox(0, 0.06, 0, 0.44, 0.12, 0.44, col("#343c38"), top=col("#525e56"))
    mn.cbox(0, 0.14, 0, 0.24, 0.05, 0.24, col("#e8b04a"))
    mn.cbox(0, 0.18, 0, 0.12, 0.04, 0.12, col("#ff3b30"), top=col("#ff857a"))
    mn.write(MODELS / "mine_placed.mesh.json")
    print("projectile models generated")


# ----------------------------------------------------------------------------
# 兜底 3D 地面贴图（2400x1600 RGB；若美术 ground_tile 已更新则以其为准）
# ----------------------------------------------------------------------------
def make_ground_tile():
    target = MAP / "ground_tile.png"
    if target.exists():
        print("ground_tile.png already provided by art pass; keeping it")
        return
    # 若美术已生成且晚于本脚本标记/比兜底更大，不覆盖？本脚本始终生成兜底；美术可后续覆盖。
    W, H = 2400, 1600
    rnd = random.Random(303)
    arr = np.zeros((H, W, 3), dtype=np.float32)
    base = np.array([30, 50, 53], dtype=np.float32)
    arr[:, :] = base
    # 低频斑驳
    ys, xs = np.mgrid[0:H, 0:W]
    n1 = (np.sin(xs * 0.006 + ys * 0.003) + np.sin(xs * 0.013 - ys * 0.017) * 0.5 + np.sin(xs * 0.031 + ys * 0.023) * 0.25)
    arr += n1[:, :, None] * np.array([4.0, 6.0, 6.0], dtype=np.float32)
    # 细颗粒
    noise = np.random.default_rng(303).normal(0, 5.5, (H, W, 1)).astype(np.float32)
    arr += noise
    im = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGB").convert("RGBA")
    d = ImageDraw.Draw(im, "RGBA")

    def rect(x0, y0, x1, y1, fill):
        d.rectangle((x0, y0, x1, y1), fill=fill)

    # 草地边界（避开道路带与上下巷口）
    grass = (21, 38, 33, 255)
    rect(0, 0, 72, 1600, grass)
    rect(2328, 0, 2400, 1600, grass)
    rect(72, 0, 2328, 80, grass)
    rect(72, 1520, 2328, 1600, grass)
    # 巷口沥青通道（上下边缘）
    ax0, ax1 = WORLD["gates"]["alley"]["x0"], WORLD["gates"]["alley"]["x1"]
    rect(ax0, 0, ax1, 180, (35, 57, 59, 255))
    rect(ax0, 1430, ax1, 1600, (35, 57, 59, 255))
    for yy in (12, 1560):
        for x in range(ax0 + 8, ax1 - 8, 34):
            d.rectangle((x, yy, x + 18, yy + 5), fill=(226, 174, 78, 220))
    # 道路带
    ry0, ry1, rcy = WORLD["road"]["y0"], WORLD["road"]["y1"], WORLD["road"]["centerY"]
    rect(0, ry0, 2400, ry1, (39, 63, 65, 255))
    # 道路渐变/磨损
    for _ in range(260):
        x = rnd.randint(0, 2400)
        y = rnd.randint(ry0 + 10, ry1 - 10)
        w = rnd.randint(20, 160)
        h = rnd.randint(2, 14)
        d.ellipse((x, y, x + w, y + h), fill=(rnd.randint(28, 46), rnd.randint(48, 68), rnd.randint(50, 70), rnd.randint(20, 55)))
    # 路缘 / 人行道
    curb_t = WORLD["road"]["curbTop"]
    curb_b = WORLD["road"]["curbBottom"]
    rect(72, curb_t, 2328, ry0, (63, 81, 78, 255))
    rect(72, ry1, 2328, curb_b, (63, 81, 78, 255))
    for x in range(72, 2328, 96):
        d.line((x, curb_t, x, ry0), fill=(43, 58, 57, 160), width=2)
        d.line((x, ry1, x, curb_b), fill=(43, 58, 57, 160), width=2)
    d.line((72, curb_t + 2, 2328, curb_t + 2), fill=(112, 130, 120, 180), width=3)
    d.line((72, curb_b - 3, 2328, curb_b - 3), fill=(112, 130, 120, 180), width=3)
    # 道路标线
    # 边线
    for x in range(0, 2400, 120):
        d.rectangle((x + 4, 704, x + 72, 710), fill=(208, 212, 196, 168))
        d.rectangle((x + 4, 1116, x + 72, 1122), fill=(208, 212, 196, 168))
    # 中央黄虚线
    for x in range(0, 2400, 142):
        d.rounded_rectangle((x + 14, rcy - 7, x + 98, rcy + 7), 5, fill=(226, 174, 78, 235))
        d.rectangle((x + 22, rcy - 9, x + 82, rcy - 7), fill=(255, 208, 118, 170))
    # 车道白虚线
    for yline in (788, 1010):
        for x in range(0, 2400, 128):
            d.rectangle((x + 20, yline, x + 88, yline + 5), fill=(190, 201, 190, 105))
    # 斑马线
    for x in range(1186, 1318, 18):
        d.rectangle((x, ry0 + 26, x + 10, ry1 - 26), fill=(208, 212, 196, 150))
    # 车道箭头
    def arrow(x, y, direction=1):
        L = 76
        c = (206, 210, 196, 170)
        xa, xb = sorted((x, x + direction * L))
        d.rectangle((xa, y - 8, xb, y + 8), fill=c)
        d.polygon([(x + direction * L, y - 24), (x + direction * (L + 34), y), (x + direction * L, y + 24)], fill=c)

    arrow(640, 748, 1)
    arrow(860, 1064, -1)
    arrow(1580, 1062, 1)
    arrow(1900, 752, 1)
    arrow(1960, 1060, 1)
    # 裂缝
    for _ in range(26):
        x = rnd.randint(90, 2280)
        y = rnd.randint(730, 1100)
        pts = [(x, y)]
        for k in range(rnd.randint(3, 6)):
            pts.append((pts[-1][0] + rnd.randint(-46, 46), pts[-1][1] + rnd.randint(-24, 24)))
        d.line(pts, fill=(14, 24, 27, rnd.randint(120, 200)), width=rnd.randint(2, 4))
    # 积水
    for _ in range(16):
        x = rnd.randint(120, 2260)
        y = rnd.choice([rnd.randint(730, 860), rnd.randint(930, 1100), rnd.randint(1170, 1480)])
        w = rnd.randint(70, 190)
        h = rnd.randint(16, 42)
        d.ellipse((x - w // 2, y - h // 2, x + w // 2, y + h // 2), fill=(17, 33, 38, 185))
        d.arc((x - w // 2 + 8, y - h // 2 + 4, x + w // 2 - 8, y + h // 2 - 4), 195, 330, fill=(112, 152, 150, 130), width=3)
        d.arc((x - w // 4, y - h // 5, x + w // 4, y + h // 5), 190, 320, fill=(180, 210, 200, 80), width=2)
    # 井盖 / 油渍
    for (x, y) in ((1000, 940), (1730, 770), (560, 760), (2150, 990)):
        d.ellipse((x - 24, y - 14, x + 24, y + 14), fill=(24, 30, 31, 255), outline=(120, 130, 122, 200), width=3)
        for k in range(-12, 14, 6):
            d.line((x - 16, y + k, x + 16, y + k), fill=(70, 78, 74, 200), width=2)
    for _ in range(14):
        x = rnd.randint(120, 2280)
        y = rnd.randint(730, 1480)
        d.ellipse((x, y, x + rnd.randint(30, 90), y + rnd.randint(14, 34)), fill=(16, 24, 26, rnd.randint(80, 150)))

    # 仓库地面（剖面）与补给间
    wh = WORLD["warehouse"]
    rect(1500, 160, 2320, 650, (72, 84, 78, 255))
    rect(1540, 200, 2280, 610, (86, 98, 90, 255))
    lr = wh["lootRoom"]
    rect(lr["x0"], lr["y0"], lr["x1"], lr["y1"], (101, 110, 94, 255))
    # 地坪分格
    for gx in range(1560, 2290, 90):
        d.line((gx, 200, gx, 610), fill=(66, 78, 72, 140), width=2)
    for gy in range(220, 620, 74):
        d.line((1540, gy, 2280, gy), fill=(66, 78, 72, 140), width=2)
    # 黄色通道线 / 门区警示
    d.rectangle((1640, 540, 1800, 550), fill=(226, 174, 78, 200))
    d.rectangle((1640, 570, 1800, 576), fill=(226, 174, 78, 160))
    for x in range(1600, 1840, 28):
        d.polygon([(x, 610), (x + 14, 610), (x + 28, 650), (x + 14, 650)], fill=(226, 174, 78, 220) if (x // 28) % 2 == 0 else (26, 32, 30, 220))
    # 补给间边界线
    for x in range(lr["x0"] + 12, lr["x1"] - 10, 36):
        d.rectangle((x, 330, x + 18, 336), fill=(226, 174, 78, 140))
        d.rectangle((x, 588, x + 18, 594), fill=(226, 174, 78, 140))
    # 地面喷字
    try:
        def font(sz):
            return ImageFont.truetype(str(FONT_PATH), sz)
        d.text((1582, 420), "03", font=font(150), fill=(72, 92, 86, 210))
        d.text((1590, 360), "MAIN FLOOR", font=font(26), fill=(150, 160, 140, 170))
        d.text((2040, 478), "补货间", font=font(42), fill=(206, 176, 106, 190))
        d.text((2050, 532), "SUPPLY", font=font(28), fill=(190, 168, 112, 160))
        d.text((1300, 826), "慢", font=font(86), fill=(205, 209, 192, 160))
        d.text((196, 274), "调度中心", font=font(30), fill=(150, 160, 142, 150))
    except Exception:
        pass
    # 调度中心 / 货柜场 / 堆场底座
    rect(170, 200, 550, 480, (53, 72, 72, 255))
    for (x0, y0, x1, y1) in ((110, 1190, 760, 1500), (960, 1310, 1320, 1460), (1640, 1220, 1960, 1500), (110, 180, 1260, 620)):
        rect(x0, y0, x1, y1, (43, 64, 65, 170))
    for (x, y) in ((90, 1180), (760, 1180), (90, 1500), (760, 1500), (1640, 1210), (1960, 1210), (1640, 1490), (1960, 1490)):
        d.rectangle((x, y, x + 16, y + 4), fill=(226, 174, 78, 150))
    # 顶部/底部巷口引导箭头
    for yy in (120, 1490):
        d.polygon([(1116, yy - 26), (1142, yy + 14), (1124, yy + 14), (1124, yy + 38), (1108, yy + 38), (1108, yy + 14), (1090, yy + 14)], fill=(214, 190, 120, 160))
    # 暖色路灯光池
    glow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    for lamp in WORLD["lamps"]:
        r = lamp["r"] * 2.2
        for k in range(7, 0, -1):
            rr = int(r * k / 7)
            a = int(10 + 8 * (7 - k))
            gd.ellipse((lamp["x"] - rr, lamp["y"] - rr * 0.72, lamp["x"] + rr, lamp["y"] + rr * 0.72), fill=(255, 186, 96, a))
    for b in WORLD["beacons"]:
        r = b["r"] * 1.7
        colr = (90, 220, 230) if b["kind"] == "cyan" else (255, 190, 100)
        for k in range(5, 0, -1):
            rr = int(r * k / 5)
            gd.ellipse((b["x"] - rr, b["y"] - rr * 0.7, b["x"] + rr, b["y"] + rr * 0.7), fill=colr + (int(10 + 5 * (5 - k)),))
    glow = glow.filter(ImageFilter.GaussianBlur(16))
    im = Image.alpha_composite(im, glow)
    # 暗角
    vig = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    vd = ImageDraw.Draw(vig)
    for k in range(16):
        a = int(4 + k * 2.2)
        vd.rectangle((k * 12, k * 8, W - k * 12, H - k * 8), outline=(4, 9, 10, a), width=14)
    im = Image.alpha_composite(im, vig)
    out = im.convert("RGB")
    out.save(target)
    print("ground_tile fallback ->", target, out.size)


def _variant_module():
    """延迟加载变体生成模块（避免与 gen_tile_variants 形成模块级循环导入）。"""
    import sys
    here = str(Path(__file__).resolve().parent)
    if here not in sys.path:
        sys.path.insert(0, here)
    import gen_tile_variants
    return gen_tile_variants


def main():
    MODELS.mkdir(parents=True, exist_ok=True)
    build_ground_mesh()
    build_tile_props()
    build_breakables()
    build_characters()
    build_held_weapons()
    build_pickups()
    build_projectiles()
    make_ground_tile()
    _variant_module().build_all()
    print("3D assets done")


if __name__ == "__main__":
    main()
