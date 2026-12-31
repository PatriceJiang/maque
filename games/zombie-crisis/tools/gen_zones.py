#!/usr/bin/env python3
"""《僵尸危机》整图大世界（9600×6400）16 个互不重复功能区生成器。

设计目标：
  1. 保持 9600×6400（4×4 个 2400×1600 渲染分块）大世界尺寸。
  2. 彻底取消“同一货场重复 16 次”：16 个分区各自拥有独一无二的建筑、道路、空地、
     车辆、集装箱、停机坪、装卸台、广场、停车场、冷链站、安检闸口与地面标线。
  3. 减少遮挡、大幅增大空地：
     - 取消 16 块内部围栏与夹缝墙（只在 9600×6400 整图最外圈建一圈外围栏）；
     - 建筑与障碍物高度低矮、分布稀疏（每区仅 4~7 个低遮挡掩体），留出大片开阔广场与十字主干道。
  4. 兼容所有已有自动化测试：
     - 核心区 (1,1) 保留 03 号仓（3 段可破坏薄墙与补给间）、玩家出生点与西/南开阔主干道，
       使 `MAQUE_ZC_TEST=weapons` 与 `verify.ps1` 的 WASD/闪避/火箭破墙回放坐标完全成立。

产出：
  - assets/map/ground_open.png            512×512 可无缝平铺的深夜沥青底图（供非 (1,1) 的 15 个开阔区使用）
  - assets/map/minimap_world.png          480×320 全图小地图（反映 16 个各不相同的分区真实道路、建筑与空地）
  - assets/models/zone_<tx>_<ty>.mesh.json 16 个独立 3D 分区网格（含地面标线/广场/道路 + 低遮挡 3D 道具）
  - scripts/gen/zones.js                  16 个分区的碰撞体、可破坏墙、出生点、补给掉落点与网格路径
"""
from __future__ import annotations

import json
import math
import random
from pathlib import Path
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
MODELS = ROOT / "assets" / "models"
MAP = ROOT / "assets" / "map"
GEN = ROOT / "scripts" / "gen"
WORLD = json.loads((ROOT / "config" / "world.json").read_text(encoding="utf-8"))

TW = 2400
TH = 1600
RX = 4
RY = 4
WW = TW * RX
WH = TH * RY

# 与 gen_3d_assets.py 保持一致的 sRGB -> linear
def srgb_to_linear(c: float) -> float:
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4

def col(hexstr: str, mul: float = 1.0):
    h = hexstr.lstrip("#")
    r, g, b = int(h[0:2], 16) / 255.0, int(h[2:4], 16) / 255.0, int(h[4:6], 16) / 255.0
    return (srgb_to_linear(r) * mul, srgb_to_linear(g) * mul, srgb_to_linear(b) * mul, 1.0)

def mix(a, b, t):
    return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t, 1.0)

PAL = {
    "asphalt": "#1e2e30", "asphalt_d": "#172426", "asphalt_l": "#2a3f42",
    "concrete": "#68736d", "concrete_d": "#46524e", "pad": "#384a4c", "pad_warm": "#4b4b42",
    "wall": "#425b5a", "wall_d": "#2b4040", "wall_cap": "#7f8c83",
    "yellow": "#e8b04a", "yellow_hot": "#ffd36a", "black": "#1a2120",
    "steel": "#48585a", "steel_d": "#2a383a", "steel_l": "#7a8b86",
    "wood": "#8f653a", "wood_d": "#5b4028", "cardboard": "#ad8858",
    "teal_c": "#2c6c72", "rust_c": "#9c4b32", "blue_c": "#315f8f", "olive_c": "#566a44",
    "amber_c": "#c87f2e", "orange": "#e07b32", "red": "#b4372e",
    "white": "#e6e1d3", "lamp": "#ffd27a", "cyan": "#62d6d6", "green": "#4f7c48",
    "glass": "#183740", "dark": "#151c1d", "grass": "#1d2c25",
}
P = lambda k, mul=1.0: col(PAL[k], mul)


# ---------------------------------------------------------------------------
# 复用 Mesh 写手（vertex_layout=1，顶点色线性空间）
# ---------------------------------------------------------------------------
class Mesh:
    def __init__(self, name: str):
        self.name = name
        self.v = []
        self.idx = []
        self.mn = [1e9, 1e9, 1e9]
        self.mx = [-1e9, -1e9, -1e9]

    def _vert(self, p, n, c):
        self.v.append([round(p[0], 5), round(p[1], 5), round(p[2], 5), round(n[0], 4), round(n[1], 4), round(n[2], 4),
                       round(c[0], 5), round(c[1], 5), round(c[2], 5), 1.0, 0.0, 0.0, 0.0, 0.0])
        for k in range(3):
            if p[k] < self.mn[k]: self.mn[k] = p[k]
            if p[k] > self.mx[k]: self.mx[k] = p[k]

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

    def box_m(self, x0, x1, y0, y1, z0, z1, color, top=None, side=None):
        topc = color if top is None else top
        sidec = color if side is None else side
        self.quad((x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1), sidec)
        self.quad((x1, y0, z0), (x0, y0, z0), (x0, y1, z0), (x1, y1, z0), sidec)
        self.quad((x0, y0, z0), (x0, y0, z1), (x0, y1, z1), (x0, y1, z0), sidec)
        self.quad((x1, y0, z1), (x1, y0, z0), (x1, y1, z0), (x1, y1, z1), sidec)
        self.quad((x0, y1, z1), (x1, y1, z1), (x1, y1, z0), (x0, y1, z0), topc)
        self.quad((x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1), sidec)

    def box_px(self, x, y, w, h, y0, height, color, top=None, side=None):
        self.box_m(x * 0.01, (x + w) * 0.01, y0, y0 + height, y * 0.01, (y + h) * 0.01, color, top=top, side=side)

    def flat_px(self, x, y, w, h, y0, color):
        """单面贴地色块（仅 +Y 顶面，无侧面，极低三角数且零 Z-fighting）。"""
        x0, x1 = x * 0.01, (x + w) * 0.01
        z0, z1 = y * 0.01, (y + h) * 0.01
        self.quad((x0, y0, z1), (x1, y0, z1), (x1, y0, z0), (x0, y0, z0), color, normal=(0.0, 1.0, 0.0))

    def write(self, path: Path):
        if not self.v:
            self.flat_px(0, 0, 10, 10, 0.002, P("asphalt"))
        data = {
            "name": self.name,
            "bounds_min": [round(v, 5) for v in self.mn],
            "bounds_max": [round(v, 5) for v in self.mx],
            "vertex_layout": 1,
            "vertex_stride": 56,
            "vertices": self.v,
            "indices": self.idx,
            "materials": [{
                "type": "asset.PbrMaterial", "name": self.name, "metallic": 0.05, "roughness": 0.8,
                "base_color": {"r": 1, "g": 1, "b": 1, "a": 1},
                "emissive": {"x": 0, "y": 0, "z": 0},
            }],
        }
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(data, separators=(",", ":")), encoding="utf-8")
        return data


# ---------------------------------------------------------------------------
# 简洁无共面重叠的 3D 道具绘制器（低矮清晰、大空地友好）
# ---------------------------------------------------------------------------
def draw_container(m: Mesh, x, y, w, h, color_key="teal_c", stripe_key="yellow"):
    c = P(color_key)
    m.box_px(x + 4, y + 4, w - 8, h - 8, 0.0, 1.68, c, top=mix(c, P("steel_l"), 0.22))
    # 顶缘框（抬高在箱顶上方，无共面）
    m.box_px(x + 2, y + 2, w - 4, 8, 1.685, 0.08, P("steel_l"))
    m.box_px(x + 2, y + h - 10, w - 4, 8, 1.685, 0.08, P("steel_l"))
    # 顶部识别色带
    m.box_px(x + w * 0.22, y + h * 0.34, w * 0.44, max(10, h * 0.14), 1.685, 0.04, P(stripe_key))
    m.box_px(x + 14, y + 14, 24, 14, 1.685, 0.045, P("white"))

def draw_truck(m: Mesh, x, y, w, h, color_key="teal_c", vertical=True):
    c = P(color_key)
    if vertical:
        ch = h * 0.62
        m.box_px(x + 8, y + 6, w - 16, ch - 6, 0.32, 1.56, c, top=P("steel_l"))
        m.box_px(x + 14, y + ch + 4, w - 28, h - ch - 10, 0.36, 1.44, P("white"), top=P("steel_l"))
        m.box_px(x + 20, y + h - 28, w - 40, 14, 1.15, 0.48, P("glass"))
        m.box_px(x + 16, y + 14, w - 32, 10, 1.89, 0.06, P("yellow"))
    else:
        cw = w * 0.66
        m.box_px(x + 6, y + 8, cw - 6, h - 16, 0.32, 1.56, c, top=P("steel_l"))
        m.box_px(x + cw + 4, y + 14, w - cw - 10, h - 28, 0.36, 1.44, P("white"), top=P("steel_l"))
        m.box_px(x + w - 28, y + 20, 14, h - 40, 1.15, 0.48, P("glass"))
        m.box_px(x + 14, y + 16, 10, h - 32, 1.89, 0.06, P("yellow"))

def draw_building(m: Mesh, x, y, w, h, wall_key="wall", accent_key="yellow", height=2.15):
    m.box_px(x + 4, y + 4, w - 8, h - 8, 0.0, height, P(wall_key), top=P("steel_d"))
    m.box_px(x - 4, y - 4, w + 8, h + 8, height + 0.005, 0.16, P("steel_d"), top=P("steel_l"))
    # 屋顶设备 + 识别条
    m.box_px(x + 26, y + 26, min(90, w * 0.28), min(58, h * 0.28), height + 0.17, 0.42, P("steel"), top=P("steel_l"))
    m.box_px(x + w - min(110, w * 0.34), y + h * 0.35, min(72, w * 0.24), min(40, h * 0.22), height + 0.17, 0.34, P(accent_key))
    # 南侧窗光
    nw = max(2, int(w / 90))
    for i in range(nw):
        wx = x + 28 + i * (w - 56) / max(1, nw)
        m.box_px(wx, y + h - 5, 42, 7, 1.05, 0.56, P("lamp"))

def draw_tank(m: Mesh, x, y, w, h, color_key="steel"):
    m.box_px(x + 4, y + 4, w - 8, h - 8, 0.0, 0.22, P("concrete_d"))
    m.box_px(x + 12, y + 12, w - 24, h - 24, 0.225, 1.48, P(color_key), top=P("steel_l"))
    m.box_px(x + 18, y + 18, w - 36, h - 36, 1.71, 0.14, P("yellow"))

def draw_pallets(m: Mesh, x, y, w, h):
    m.box_px(x, y, w, h, 0.0, 0.16, P("wood_d"))
    cols = max(2, int(w / 72))
    for i in range(cols):
        bx = x + 8 + i * (w - 16) / cols
        bw = (w - 16) / cols - 6
        ck = ["cardboard", "wood", "teal_c", "orange"][i % 4]
        hh = 0.52 + (i % 2) * 0.24
        m.box_px(bx, y + 10, bw, h - 20, 0.165, hh, P(ck), top=mix(P(ck), P("white"), 0.18))

def draw_barrier(m: Mesh, x, y, w, h):
    m.box_px(x + 4, y + 4, w - 8, h - 8, 0.0, 0.72, P("concrete"), top=P("wall_cap"))
    m.box_px(x + 12, y + 2, w - 24, 5, 0.42, 0.20, P("yellow"))

def draw_lamp(m: Mesh, lx, ly):
    hgt = 4.2
    m.box_px(lx - 5, ly - 5, 10, 10, 0.0, hgt - 0.18, P("steel_d"))
    m.box_px(lx - 24, ly - 11, 48, 22, hgt - 0.18, 0.11, P("lamp"), top=P("lamp"))
    m.box_px(lx - 28, ly - 15, 56, 30, hgt - 0.06, 0.07, P("steel"))

def draw_outer_fence(m: Mesh, tx: int, ty: int):
    """只在 9600×6400 整图最外圈生成围栏，内部 16 区全部打通无隔断。"""
    def run(x, y, w, h):
        m.box_px(x, y, w, h, 0.0, 1.15, P("steel_d"), top=P("steel"))
        m.box_px(x + 2, y + 2, max(2, w - 4), max(2, h - 4), 1.155, 0.12, P("yellow_hot"))
    if tx == 0:
        run(50, 50, 26, TH - 100)
    if tx == RX - 1:
        run(TW - 76, 50, 26, TH - 100)
    if ty == 0:
        run(50, 50, TW - 100, 26)
    if ty == RY - 1:
        run(50, TH - 76, TW - 100, 26)

def draw_road_h(m: Mesh, y0=740, y1=1080):
    m.flat_px(0, y0, TW, y1 - y0, 0.006, P("asphalt_d"))
    m.flat_px(0, y0 + 10, TW, 6, 0.010, P("white", 0.55))
    m.flat_px(0, y1 - 16, TW, 6, 0.010, P("white", 0.55))
    ym = (y0 + y1) * 0.5 - 4
    for x in range(40, TW - 40, 180):
        m.flat_px(x, ym, 96, 8, 0.012, P("yellow", 0.72))

def draw_road_v(m: Mesh, x0=1020, x1=1360):
    m.flat_px(x0, 0, x1 - x0, TH, 0.007, P("asphalt_d"))
    m.flat_px(x0 + 10, 0, 6, TH, 0.011, P("white", 0.55))
    m.flat_px(x1 - 16, 0, 6, TH, 0.011, P("white", 0.55))
    xm = (x0 + x1) * 0.5 - 4
    for y in range(40, TH - 40, 180):
        m.flat_px(xm, y, 8, 96, 0.013, P("yellow", 0.72))

def draw_helipad_h(m: Mesh, cx=1200, cy=440):
    c = P("yellow", 0.85)
    m.flat_px(cx - 110, cy - 110, 34, 220, 0.015, c)
    m.flat_px(cx + 76, cy - 110, 34, 220, 0.015, c)
    m.flat_px(cx - 76, cy - 17, 152, 34, 0.015, c)

def draw_parking_bays(m: Mesh, y0=230, count=6):
    c = P("white", 0.55)
    for i in range(count + 1):
        m.flat_px(260 + i * 290, y0, 8, 220, 0.014, c)

def draw_plaza_cross(m: Mesh, cx=1200, cy=800):
    c = P("yellow", 0.55)
    for k in range(6):
        m.flat_px(cx - 320 + k * 116, cy - 260, 72, 10, 0.014, c)
        m.flat_px(cx - 320 + k * 116, cy + 250, 72, 10, 0.014, c)
def draw_pad(m: Mesh, x, y, w, h, color_key="pad", border_key="yellow"):
    m.flat_px(x, y, w, h, 0.008, P(color_key))
    m.flat_px(x, y, w, 6, 0.012, P(border_key, 0.65))
    m.flat_px(x, y + h - 6, w, 6, 0.012, P(border_key, 0.65))
    m.flat_px(x, y + 6, 6, h - 12, 0.012, P(border_key, 0.65))
    m.flat_px(x + w - 6, y + 6, 6, h - 12, 0.012, P(border_key, 0.65))


# ---------------------------------------------------------------------------
# 16 个独一无二的分区定义（全部为低遮挡、大空地设计）
# ---------------------------------------------------------------------------
def build_zone_specs():
    """返回 16 个分区：{tx, ty, id, name, groundTex, solids, breakables, pickups, spawns, decor}。"""
    zones = []

    def mk_spawns(pts):
        return [{"id": f"sp_{i}", "x": x, "y": y} for i, (x, y) in enumerate(pts)]

    # 通用外圈安全刷怪点模板（会按每个分区避开障碍微调）
    default_spawns = [
        (220, 820), (220, 1020), (2180, 820), (2180, 1020),
        (760, 220), (1180, 200), (760, 1420), (1380, 1420), (1980, 1400),
    ]

    # --- (1,1) 核心起点区：03 号仓 + 极简开阔大道（兼容全部现有回放与武器自检） ---
    # 保留 03 号仓外墙 + 3 段可破坏薄墙 + 补给间掉落；移除密集货架/杂物/拖车，扩大西侧与南侧空地。
    wh_solids = [s for s in WORLD["solids"] if s["kind"] == "warehouse_wall"]
    core_solids = list(wh_solids) + [
        {"id": "core_office", "kind": "building", "x": 160, "y": 190, "w": 300, "h": 210, "color": "wall", "accent": "cyan"},
        {"id": "core_cont_sw", "kind": "container", "x": 170, "y": 1240, "w": 270, "h": 110, "color": "teal_c", "stripe": "yellow"},
        {"id": "core_truck_n", "kind": "truck", "x": 860, "y": 190, "w": 170, "h": 250, "color": "teal_c", "vertical": True},
        {"id": "core_pallets_se", "kind": "pallets", "x": 1820, "y": 1280, "w": 180, "h": 100},
    ]
    zones.append({
        "tx": 1, "ty": 1, "id": "wh03_hub", "name": "03号仓 · 核心调度场",
        "groundTex": "assets/map/ground_tile.png",
        "roads": [],  # ground_tile.png 已自带精细道路与 03 号仓地坪
        "pads": [],
        "solids": core_solids,
        "breakables": list(WORLD["breakables"]),
        "pickups": list(WORLD["lootRoom"]["pickups"]) + list(WORLD["entryCache"]["pickups"]),
        "spawns": list(WORLD["spawnPoints"]),
        "lamps": [(310, 660), (940, 660), (1420, 660), (2080, 1170), (330, 1165)],
    })

    # 其余 15 个互不重复的功能区（均使用干净沥青底图 + 独立地面标线/广场/稀疏低矮道具）
    others = [
        # Row 0 (北侧：门岗、油库、直升机坪、冷链站)
        (0, 0, "nw_gate", "西北安检广场", ["h", "v"],
         [(180, 180, 680, 440, "pad", "yellow"), (1520, 1160, 660, 300, "pad_warm", "cyan")],
         [
             {"id": "nw_guard", "kind": "building", "x": 240, "y": 230, "w": 240, "h": 160, "color": "wall", "accent": "orange"},
             {"id": "nw_bar1", "kind": "barrier", "x": 860, "y": 730, "w": 120, "h": 40},
             {"id": "nw_bar2", "kind": "barrier", "x": 1440, "y": 1050, "w": 120, "h": 40},
             {"id": "nw_cont", "kind": "container", "x": 1760, "y": 260, "w": 280, "h": 110, "color": "blue_c", "stripe": "white"},
         ],
         [{"kind": "ammo", "x": 580, "y": 360}, {"kind": "speed", "x": 1720, "y": 1260}]),

        (1, 0, "n_fuel", "北侧应急储油区", ["v"],
         [(220, 200, 640, 460, "pad_warm", "orange"), (1520, 240, 640, 460, "pad", "yellow")],
         [
             {"id": "nf_t1", "kind": "tank", "x": 300, "y": 260, "w": 160, "h": 160, "color": "steel"},
             {"id": "nf_t2", "kind": "tank", "x": 540, "y": 260, "w": 160, "h": 160, "color": "steel"},
             {"id": "nf_t3", "kind": "tank", "x": 1660, "y": 320, "w": 180, "h": 180, "color": "rust_c"},
             {"id": "nf_pal", "kind": "pallets", "x": 1740, "y": 1180, "w": 190, "h": 100},
         ],
         [{"kind": "ammo", "x": 490, "y": 540}, {"kind": "damage", "x": 1920, "y": 420}]),

        (2, 0, "n_heli", "北区应急停机坪", ["h"],
         [(760, 200, 880, 480, "pad", "yellow"), (840, 260, 720, 360, "asphalt_l", "white")],
         [
             {"id": "nh_tower", "kind": "building", "x": 220, "y": 220, "w": 220, "h": 180, "color": "wall", "accent": "cyan"},
             {"id": "nh_truck", "kind": "truck", "x": 1840, "y": 1180, "w": 260, "h": 120, "color": "amber_c", "vertical": False},
             {"id": "nh_bar", "kind": "barrier", "x": 620, "y": 1220, "w": 150, "h": 42},
         ],
         [{"kind": "medkit", "x": 1200, "y": 440}, {"kind": "shield", "x": 1120, "y": 440}]),

        (3, 0, "ne_cold", "东北冷链装卸站", ["h"],
         [(1460, 180, 740, 460, "pad", "cyan"), (260, 1140, 620, 300, "pad", "cyan")],
         [
             {"id": "nec_b", "kind": "building", "x": 1680, "y": 220, "w": 360, "h": 220, "color": "blue_c", "accent": "cyan"},
             {"id": "nec_c1", "kind": "container", "x": 340, "y": 1220, "w": 290, "h": 110, "color": "blue_c", "stripe": "cyan"},
             {"id": "nec_t1", "kind": "truck", "x": 1140, "y": 240, "w": 150, "h": 240, "color": "white", "vertical": True},
         ],
         [{"kind": "ammo", "x": 1540, "y": 460}, {"kind": "rapid", "x": 740, "y": 1280}]),

        # Row 1 (中北：西货柜场、[1,1 核心区]、中央大广场、东配电所)
        (0, 1, "w_yard", "西区集装箱堆场", ["h"],
         [(220, 180, 1920, 460, "pad", "yellow")],
         [
             {"id": "wy_c1", "kind": "container", "x": 320, "y": 240, "w": 300, "h": 110, "color": "rust_c", "stripe": "white"},
             {"id": "wy_c2", "kind": "container", "x": 1060, "y": 240, "w": 300, "h": 110, "color": "teal_c", "stripe": "yellow"},
             {"id": "wy_c3", "kind": "container", "x": 1680, "y": 380, "w": 300, "h": 110, "color": "olive_c", "stripe": "orange"},
             {"id": "wy_pal", "kind": "pallets", "x": 680, "y": 1240, "w": 200, "h": 100},
         ],
         [{"kind": "ammo", "x": 860, "y": 440}, {"kind": "lifesteal", "x": 1500, "y": 1240}]),

        (2, 1, "c_plaza", "中央物流大广场", ["h", "v"],
         [(460, 220, 1480, 1160, "pad", "yellow")],
         [
             # 极度开阔的中心战场，仅四角少量低矮掩体
             {"id": "cp_b1", "kind": "barrier", "x": 680, "y": 460, "w": 150, "h": 42},
             {"id": "cp_b2", "kind": "barrier", "x": 1560, "y": 460, "w": 150, "h": 42},
             {"id": "cp_b3", "kind": "barrier", "x": 680, "y": 1140, "w": 150, "h": 42},
             {"id": "cp_b4", "kind": "barrier", "x": 1560, "y": 1140, "w": 150, "h": 42},
         ],
         [{"kind": "damage", "x": 1190, "y": 540}, {"kind": "medkit", "x": 1190, "y": 1180}]),

        (3, 1, "e_power", "东区配电与维修站", ["h"],
         [(1460, 220, 680, 420, "pad_warm", "orange"), (280, 1180, 680, 260, "pad", "yellow")],
         [
             {"id": "ep_b", "kind": "building", "x": 1720, "y": 260, "w": 320, "h": 210, "color": "wall", "accent": "orange"},
             {"id": "ep_t1", "kind": "tank", "x": 1520, "y": 290, "w": 130, "h": 130, "color": "amber_c"},
             {"id": "ep_tr", "kind": "truck", "x": 420, "y": 1240, "w": 270, "h": 120, "color": "rust_c", "vertical": False},
         ],
         [{"kind": "ammo", "x": 1580, "y": 520}, {"kind": "shield", "x": 1060, "y": 1260}]),

        # Row 2 (中南：西停车场、南装卸平台、十字立交空地、东快递分拣坪)
        (0, 2, "w_park", "西区夜班大车停车场", ["h"],
         [(220, 200, 1900, 420, "pad", "white"), (220, 1140, 1900, 300, "pad", "white")],
         [
             {"id": "wp_t1", "kind": "truck", "x": 360, "y": 240, "w": 160, "h": 260, "color": "blue_c", "vertical": True},
             {"id": "wp_t2", "kind": "truck", "x": 1160, "y": 240, "w": 160, "h": 260, "color": "amber_c", "vertical": True},
             {"id": "wp_t3", "kind": "truck", "x": 1620, "y": 1180, "w": 280, "h": 120, "color": "teal_c", "vertical": False},
         ],
         [{"kind": "ammo", "x": 780, "y": 360}, {"kind": "speed", "x": 860, "y": 1280}]),

        (1, 2, "s_dock", "03仓南侧开阔装卸坪", ["v"],
         [(220, 220, 680, 480, "pad_warm", "yellow"), (1520, 220, 680, 480, "pad_warm", "yellow")],
         [
             {"id": "sd_c1", "kind": "container", "x": 320, "y": 300, "w": 280, "h": 110, "color": "amber_c", "stripe": "white"},
             {"id": "sd_pal", "kind": "pallets", "x": 1720, "y": 320, "w": 210, "h": 110},
             {"id": "sd_bar", "kind": "barrier", "x": 620, "y": 1160, "w": 160, "h": 42},
             {"id": "sd_c2", "kind": "container", "x": 1680, "y": 1180, "w": 280, "h": 110, "color": "olive_c", "stripe": "yellow"},
         ],
         [{"kind": "medkit", "x": 1180, "y": 460}, {"kind": "ammo", "x": 1180, "y": 1140}]),

        (2, 2, "cs_cross", "东南十字主干道空地", ["h", "v"],
         [(260, 220, 560, 380, "pad", "cyan"), (1560, 1140, 560, 300, "pad", "orange")],
         [
             {"id": "csc_b1", "kind": "building", "x": 320, "y": 260, "w": 260, "h": 180, "color": "wall", "accent": "yellow"},
             {"id": "csc_t1", "kind": "truck", "x": 1680, "y": 1220, "w": 260, "h": 115, "color": "blue_c", "vertical": False},
             {"id": "csc_pal", "kind": "pallets", "x": 1720, "y": 280, "w": 180, "h": 100},
         ],
         [{"kind": "rapid", "x": 740, "y": 360}, {"kind": "ammo", "x": 1520, "y": 460}]),

        (3, 2, "e_sort", "东区露天分拣大坪", ["h"],
         [(280, 200, 1820, 440, "pad", "yellow")],
         [
             {"id": "es_p1", "kind": "pallets", "x": 420, "y": 280, "w": 200, "h": 110},
             {"id": "es_p2", "kind": "pallets", "x": 1120, "y": 360, "w": 200, "h": 110},
             {"id": "es_c1", "kind": "container", "x": 1720, "y": 260, "w": 280, "h": 110, "color": "rust_c", "stripe": "yellow"},
             {"id": "es_b1", "kind": "barrier", "x": 1020, "y": 1220, "w": 160, "h": 42},
         ],
         [{"kind": "ammo", "x": 820, "y": 340}, {"kind": "lifesteal", "x": 1620, "y": 1240}]),

        # Row 3 (南侧：西南废料空地、南大门广场、南侧散货坪、东南检疫站)
        (0, 3, "sw_scrap", "西南空旷堆料场", ["h"],
         [(260, 240, 740, 360, "pad_warm", "orange"), (1260, 1140, 820, 280, "pad", "yellow")],
         [
             {"id": "sw_c1", "kind": "container", "x": 340, "y": 300, "w": 280, "h": 110, "color": "rust_c", "stripe": "white"},
             {"id": "sw_p1", "kind": "pallets", "x": 1460, "y": 1200, "w": 210, "h": 105},
             {"id": "sw_t1", "kind": "tank", "x": 1820, "y": 260, "w": 150, "h": 150, "color": "steel"},
         ],
         [{"kind": "ammo", "x": 760, "y": 420}, {"kind": "damage", "x": 1760, "y": 1240}]),

        (1, 3, "s_gate", "南侧主出口大广场", ["h", "v"],
         [(420, 1140, 1560, 300, "pad", "yellow")],
         [
             {"id": "sg_b1", "kind": "building", "x": 360, "y": 240, "w": 240, "h": 170, "color": "wall", "accent": "cyan"},
             {"id": "sg_bar1", "kind": "barrier", "x": 820, "y": 1220, "w": 150, "h": 42},
             {"id": "sg_bar2", "kind": "barrier", "x": 1440, "y": 1220, "w": 150, "h": 42},
         ],
         [{"kind": "medkit", "x": 1190, "y": 1240}, {"kind": "ammo", "x": 1190, "y": 540}]),

        (2, 3, "s_bulk", "南区散货与拖车坪", ["h"],
         [(260, 220, 1820, 420, "pad_warm", "yellow")],
         [
             {"id": "sb_tr1", "kind": "truck", "x": 420, "y": 280, "w": 290, "h": 120, "color": "olive_c", "vertical": False},
             {"id": "sb_tr2", "kind": "truck", "x": 1520, "y": 320, "w": 290, "h": 120, "color": "amber_c", "vertical": False},
             {"id": "sb_c1", "kind": "container", "x": 960, "y": 1200, "w": 280, "h": 110, "color": "teal_c", "stripe": "white"},
         ],
         [{"kind": "rapid", "x": 1080, "y": 360}, {"kind": "ammo", "x": 1480, "y": 1240}]),

        (3, 3, "se_quar", "东南应急隔离站", ["h"],
         [(1320, 220, 820, 440, "pad", "orange"), (260, 1140, 740, 280, "pad", "cyan")],
         [
             {"id": "seq_b", "kind": "building", "x": 1580, "y": 260, "w": 360, "h": 210, "color": "wall", "accent": "orange"},
             {"id": "seq_c1", "kind": "container", "x": 380, "y": 1200, "w": 290, "h": 110, "color": "blue_c", "stripe": "yellow"},
             {"id": "seq_t1", "kind": "tank", "x": 1380, "y": 300, "w": 130, "h": 130, "color": "rust_c"},
         ],
         [{"kind": "shield", "x": 1460, "y": 520}, {"kind": "medkit", "x": 820, "y": 1240}]),
    ]

    for (tx, ty, zid, zname, roads, pads, solids, pickups) in others:
        zones.append({
            "tx": tx, "ty": ty, "id": zid, "name": zname,
            "groundTex": "assets/map/ground_open.png",
            "roads": roads,
            "pads": pads,
            "solids": solids,
            "breakables": [],
            "pickups": pickups,
            "spawns": mk_spawns(default_spawns),
            "lamps": [(360, 690), (1200, 690), (2020, 690), (760, 1120), (1680, 1120)],
        })

    zones.sort(key=lambda z: (z["ty"], z["tx"]))
    return zones


# ---------------------------------------------------------------------------
# 生成干净无缝深夜沥青底图（ground_open.png）与真实 16 分区小地图（minimap_world.png）
# ---------------------------------------------------------------------------
def build_open_ground_tex():
    W, H = 512, 512
    im = Image.new("RGB", (W, H), (56, 72, 72))
    px = im.load()
    rnd = random.Random(20261231)
    for y in range(H):
        for x in range(W):
            n = rnd.randint(-8, 8)
            seam = -9 if (x % 128 == 0 or y % 128 == 0) else 0
            r = max(24, min(110, 56 + n + seam))
            g = max(30, min(124, 72 + n + seam))
            b = max(32, min(124, 72 + n + seam))
            px[x, y] = (r, g, b)
    MAP.mkdir(parents=True, exist_ok=True)
    im.save(MAP / "ground_open.png")
    print("ground_open.png generated (512x512)")


def build_minimap(zones):
    MW, MH = 480, 320
    sx, sy = MW / WW, MH / WH
    im = Image.new("RGB", (MW, MH), (24, 38, 40))
    dr = ImageDraw.Draw(im)
    # 浅网格区分 16 分区
    for tx in range(1, RX):
        x = int(tx * TW * sx)
        dr.line([(x, 0), (x, MH)], fill=(34, 52, 54), width=1)
    for ty in range(1, RY):
        y = int(ty * TH * sy)
        dr.line([(0, y), (MW, y)], fill=(34, 52, 54), width=1)
    for z in zones:
        ox, oy = z["tx"] * TW, z["ty"] * TH
        if z["tx"] == 1 and z["ty"] == 1:
            dr.rectangle([(ox * sx, (oy + 710) * sy), ((ox + TW) * sx, (oy + 1120) * sy)], fill=(36, 56, 58))
        for r in z["roads"]:
            if r == "h":
                dr.rectangle([(ox * sx, (oy + 740) * sy), ((ox + TW) * sx, (oy + 1080) * sy)], fill=(34, 52, 54))
            elif r == "v":
                dr.rectangle([((ox + 1020) * sx, oy * sy), ((ox + 1360) * sx, (oy + TH) * sy)], fill=(34, 52, 54))
        for (px, py, pw, ph, ck, _) in z["pads"]:
            c = (52, 70, 72) if ck == "pad" else (64, 64, 54)
            dr.rectangle([((ox + px) * sx, (oy + py) * sy), ((ox + px + pw) * sx, (oy + py + ph) * sy)], fill=c)
        for s in z["solids"]:
            c = (120, 146, 138) if s["kind"] in ("warehouse_wall", "building") else (96, 128, 132)
            if s["kind"] == "container": c = (146, 108, 78)
            elif s["kind"] == "tank": c = (156, 124, 72)
            dr.rectangle([((ox + s["x"]) * sx, (oy + s["y"]) * sy),
                          ((ox + s["x"] + s["w"]) * sx, (oy + s["y"] + s["h"]) * sy)], fill=c)
        for b in z["breakables"]:
            dr.rectangle([((ox + b["x"]) * sx, (oy + b["y"]) * sy),
                          ((ox + b["x"] + b["w"]) * sx, (oy + b["y"] + b["h"]) * sy)], fill=(232, 176, 74))
    dr.rectangle([(0, 0), (MW - 1, MH - 1)], outline=(90, 132, 128), width=2)
    im.save(MAP / "minimap_world.png")
    print("minimap_world.png updated (480x320, 16 unique zones)")


# ---------------------------------------------------------------------------
# 构建 16 个独立 3D 分区网格并导出 scripts/gen/zones.js
# ---------------------------------------------------------------------------
def build_zone_mesh(z):
    m = Mesh(f"zone_{z['tx']}_{z['ty']}")
    # 地面道路与广场色块
    for r in z["roads"]:
        if r == "h": draw_road_h(m)
        elif r == "v": draw_road_v(m)
    for (px, py, pw, ph, ck, bk) in z["pads"]:
        draw_pad(m, px, py, pw, ph, ck, bk)
    if z["id"] == "n_heli":
        draw_helipad_h(m)
    elif z["id"] == "w_park":
        draw_parking_bays(m, 230, 6)
    elif z["id"] == "c_plaza":
        draw_plaza_cross(m)

    # 仅在整图最外圈画围栏
    draw_outer_fence(m, z["tx"], z["ty"])

    # 3D 实体道具（全部与 solids 碰撞对齐）
    for s in z["solids"]:
        k = s["kind"]
        if k == "warehouse_wall":
            m.box_px(s["x"], s["y"], s["w"], s["h"], 0.0, 0.24, P("wall_d"))
            m.box_px(s["x"], s["y"], s["w"], s["h"], 0.24, 1.38, P("wall"))
            m.box_px(s["x"] - 3, s["y"] - 3, s["w"] + 6, s["h"] + 6, 1.62, 0.14, P("wall_cap"))
        elif k == "building":
            draw_building(m, s["x"], s["y"], s["w"], s["h"], s.get("color", "wall"), s.get("accent", "yellow"))
        elif k == "container":
            draw_container(m, s["x"], s["y"], s["w"], s["h"], s.get("color", "teal_c"), s.get("stripe", "yellow"))
        elif k == "truck":
            draw_truck(m, s["x"], s["y"], s["w"], s["h"], s.get("color", "teal_c"), s.get("vertical", True))
        elif k == "tank":
            draw_tank(m, s["x"], s["y"], s["w"], s["h"], s.get("color", "steel"))
        elif k == "pallets":
            draw_pallets(m, s["x"], s["y"], s["w"], s["h"])
        elif k == "barrier":
            draw_barrier(m, s["x"], s["y"], s["w"], s["h"])

    # 03 号仓大门黄黑门楣标识
    if z["tx"] == 1 and z["ty"] == 1:
        m.box_px(1622, 600, 198, 54, 1.72, 0.28, P("steel_d"), top=P("yellow"))
        m.box_px(1710, 646, 26, 10, 1.66, 0.10, P("cyan"), top=P("cyan"))

    # 稀疏路灯
    for (lx, ly) in z["lamps"]:
        draw_lamp(m, lx, ly)

    out_path = MODELS / f"zone_{z['tx']}_{z['ty']}.mesh.json"
    data = m.write(out_path)
    return len(data["indices"]) // 3


def build_all():
    zones = build_zone_specs()
    build_open_ground_tex()
    build_minimap(zones)
    js_zones = []
    tot_tris = 0
    tot_solids = 0
    for z in zones:
        tris = build_zone_mesh(z)
        tot_tris += tris
        tot_solids += len(z["solids"])
        js_zones.append({
            "tx": z["tx"], "ty": z["ty"], "id": z["id"], "name": z["name"],
            "groundTex": z["groundTex"],
            "mesh": f"assets/models/zone_{z['tx']}_{z['ty']}.mesh.json",
            "solids": [{"id": s["id"], "kind": s["kind"], "x": s["x"], "y": s["y"], "w": s["w"], "h": s["h"]} for s in z["solids"]],
            "breakables": z["breakables"],
            "pickups": z["pickups"],
            "spawns": z["spawns"],
        })
    lines = [
        "/* AUTO-GENERATED by tools/gen_zones.py — do not edit by hand. */",
        "/* 9600x6400 整图大世界：16 个互不重复、低遮挡、大空地功能区（无内部围栏隔断）。 */",
        "export const ZONES = " + json.dumps(js_zones, ensure_ascii=False, separators=(",", ":")) + ";",
        "export const ZONE_BY_KEY = Object.fromEntries(ZONES.map((z) => [z.tx + ',' + z.ty, z]));",
        "export function getZone(tx, ty) { return ZONE_BY_KEY[tx + ',' + ty] || null; }",
        "",
    ]
    GEN.mkdir(parents=True, exist_ok=True)
    (GEN / "zones.js").write_text("\n".join(lines), encoding="utf-8")
    print(f"zones generated: {len(zones)} unique zones, {tot_solids} total solids (avg {tot_solids/len(zones):.1f}/zone), avg {tot_tris//len(zones)} tris/zone")


if __name__ == "__main__":
    build_all()
