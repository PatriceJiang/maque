#!/usr/bin/env python3
"""《僵尸危机》货场变体 / 地面 overlay 生成器（由 tools/gen_3d_assets.py 调用）。

生成：
  assets/models/tile_props_v0..3.mesh.json       4 套货场主题配色 + 变体额外 prop + 非碰撞装饰
  assets/models/tile_overlay_<tx>_<ty>.mesh.json 16 块货场各自唯一的地面编号 / 色带 / 卸货区 / 水渍
  scripts/gen/tile_variants.js                   变体、overlay、变体额外碰撞体数据导出

设计约束：
  - 仓库 / 围栏 / 道路 / 既有碰撞体位置保持不变；仅变体新增 prop 写入 TILE_EXTRA_SOLIDS。
  - 新增碰撞体不得进入道路带(y 690..1130)、四个闸口、仓库/办公室等既有 solids、
    刷新点 70px 内、掉落点、或可破坏墙；由 validate() 自检，不通过直接抛错。
  - 所有颜色写入线性空间；与 gen_3d_assets.py 的顶点布局一致（vertex_layout=1）。
"""
from __future__ import annotations

import json
import math
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ROOT_REPO = ROOT.parent.parent
MODELS = ROOT / "assets" / "models"
GEN = ROOT / "scripts" / "gen"
WORLD = json.loads((ROOT / "config" / "world.json").read_text(encoding="utf-8"))

TW = float(WORLD.get("tileWidth") or WORLD["width"])
TH = float(WORLD.get("tileHeight") or WORLD["height"])
RX = int(WORLD.get("repeatX") or 1)
RY = int(WORLD.get("repeatY") or 1)


# ---------------------------------------------------------------------------
# 颜色工具（与 gen_3d_assets.py 同一 sRGB→线性规则）
# ---------------------------------------------------------------------------
def srgb_to_linear(c: float) -> float:
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def col(hexstr: str, mul: float = 1.0):
    h = hexstr.lstrip("#")
    r, g, b = int(h[0:2], 16) / 255.0, int(h[2:4], 16) / 255.0, int(h[4:6], 16) / 255.0
    return (srgb_to_linear(r) * mul, srgb_to_linear(g) * mul, srgb_to_linear(b) * mul, 1.0)


def mix(a, b, t):
    return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t, 1.0)


# ---------------------------------------------------------------------------
# 4 套主题：青蓝夜班 / 赤锈卸货 / 琥珀装卸 / 钢蓝冷链
# ---------------------------------------------------------------------------
VARIANTS = [
    {
        "id": "teal_night",
        "name": "青蓝夜班",
        "accent": "#e8b04a",
        "theme": {},
        "extras": [
            {"id": "cont_v0_a", "kind": "container", "x": 1290, "y": 360, "w": 180, "h": 88, "color": "blue"},
            {"id": "pallets_v0_b", "kind": "pallets", "x": 1470, "y": 1300, "w": 140, "h": 96},
        ],
    },
    {
        "id": "rust_dock",
        "name": "赤锈卸货",
        "accent": "#e08a45",
        "theme": {
            "office_wall": "#5a4a42", "office_door": "#c46a32", "office_sign": "#d98a3c", "office_tank": "#3d6c7a",
            "truck_cargo": "#9a4b32", "truck_cab": "#ded8c8", "truck_roof": "#d8d2c0", "truck_accent": "#e5a042",
            "truck_rib": "#462d24", "truck_marker": "#6ad0d0",
            "trailer_trim": "#d9cfb8", "trailer_accent": "#3f7f86",
            "bin_a": "#7a6038", "bin_b": "#3f7f86",
            "fence_panel": "#3a3430", "fence_post": "#584c44", "fence_rail": "#8a7c6c", "fence_cap": "#ffb458",
            "indicator": "#ffb458", "lamp_pole": "#352c28", "beacon_a": "#ffb458", "beacon_b": "#6ad0d0",
            "teal_c": "#8f4b32", "rust_c": "#3c6f78", "blue_c": "#a57b36",
            "yellow": "#efb450", "yellow_hot": "#ffd36a",
        },
        "extras": [
            {"id": "cont_v1_a", "kind": "container", "x": 1264, "y": 352, "w": 206, "h": 88, "color": "rust"},
            {"id": "van_v1_b", "kind": "van", "x": 1440, "y": 1270, "w": 140, "h": 140},
        ],
    },
    {
        "id": "amber_load",
        "name": "琥珀装卸",
        "accent": "#e8b04a",
        "theme": {
            "office_wall": "#5b4f3c", "office_door": "#d38a2e", "office_sign": "#e0a340", "office_tank": "#3a6272",
            "truck_cargo": "#d68a2e", "truck_cab": "#e9e1cd", "truck_roof": "#e4dcc8", "truck_accent": "#3b7f88",
            "truck_rib": "#5c3d1f", "truck_marker": "#5fd2d2",
            "trailer_trim": "#e5dcc6", "trailer_accent": "#d47a2e",
            "bin_a": "#4e7a4e", "bin_b": "#c07a30",
            "fence_panel": "#3b3630", "fence_post": "#5a5042", "fence_rail": "#8e8670", "fence_cap": "#ffd36a",
            "indicator": "#ffd36a", "lamp_pole": "#3a3226", "beacon_a": "#ffd36a", "beacon_b": "#62d6d6",
            "teal_c": "#b27a34", "rust_c": "#3f7a80", "blue_c": "#8f4b32",
        },
        "extras": [
            {"id": "van_v2_a", "kind": "van", "x": 1300, "y": 200, "w": 160, "h": 220},
            {"id": "cont_v2_b", "kind": "container", "x": 1460, "y": 1260, "w": 160, "h": 84, "color": "teal"},
        ],
    },
    {
        "id": "steel_cold",
        "name": "钢蓝冷链",
        "accent": "#6fb8c8",
        "theme": {
            "office_wall": "#3f5362", "office_door": "#4d8fa6", "office_sign": "#4f9fae", "office_tank": "#e0a23c",
            "truck_cargo": "#3d6f90", "truck_cab": "#e6e9e4", "truck_roof": "#dfe5e0", "truck_accent": "#8fd0d2",
            "truck_rib": "#263c4c", "truck_marker": "#ffd36a",
            "trailer_trim": "#d9e2df", "trailer_accent": "#4f9fae",
            "bin_a": "#3f7a6a", "bin_b": "#3d6f90",
            "fence_panel": "#2a343c", "fence_post": "#43525c", "fence_rail": "#7a8f98", "fence_cap": "#a8e0e6",
            "indicator": "#a8e0e6", "lamp_pole": "#26323a", "beacon_a": "#a8e0e6", "beacon_b": "#ffd36a",
            "teal_c": "#3e7f8a", "rust_c": "#8c6a3e", "blue_c": "#2f4f7c",
        },
        "extras": [
            {"id": "pallets_v3_a", "kind": "pallets", "x": 1290, "y": 420, "w": 150, "h": 100},
            {"id": "crates_v3_b", "kind": "crates", "x": 1490, "y": 1330, "w": 110, "h": 84},
        ],
    },
]


def variant_index(tx: int, ty: int) -> int:
    """4×4 逐行/逐列错开：每行每列都会出现全部 4 个变体。"""
    return (tx + ty * 2) % len(VARIANTS)


def variant_of(tx: int, ty: int):
    return VARIANTS[variant_index(tx, ty)]


# ---------------------------------------------------------------------------
# 变体额外几何（由 gen_3d_assets.build_tile_props 在末尾调用；P 为语义色函数）
# ---------------------------------------------------------------------------
def _draw_container(m, x, y, w, h, colr, stripe, P):
    c = colr
    m.box_px(x + 5, y + 5, w - 10, h - 10, 0.12, 1.86, c)
    ribs = max(6, int(w / 34))
    for i in range(ribs):
        rx = x + 14 + i * (w - 28) / max(1, ribs - 1) - 4
        m.box_px(rx, y + 2, 8, 7, 0.25, 1.6, mix(c, (0.02, 0.03, 0.03, 1), 0.28))
        m.box_px(rx, y + h - 9, 8, 7, 0.25, 1.6, mix(c, (0.02, 0.03, 0.03, 1), 0.28))
    m.box_px(x + 2, y + 3, w - 4, 7, 0.0, 0.14, P("steel_d"))
    m.box_px(x + 2, y + 3, w - 4, 7, 1.985, 0.095, P("steel_l"))
    m.box_px(x + 2, y + h - 10, w - 4, 7, 1.985, 0.095, P("steel_l"))
    m.box_px(x + w - 14, y + 18, 10, h - 36, 0.2, 1.74, mix(c, (0.02, 0.02, 0.02, 1), 0.16))
    for k in range(2):
        m.box_px(x + w - 6, y + h * (0.35 + k * 0.28), 6, 6, 0.25, 1.64, P("steel_l"))
    m.box_px(x + w * 0.2, y + h * 0.28, w * 0.42, 10, 1.988, 0.04, P("white"))
    m.box_px(x + w * 0.2, y + h * 0.28 + 16, w * 0.3, 6, 1.988, 0.04, stripe)
    m.box_px(x + 20, y + 14, 22, 14, 1.988, 0.045, P("yellow"))
    for cx, cy in ((x + 1, y + 1), (x + w - 13, y + 1), (x + 1, y + h - 13), (x + w - 13, y + h - 13)):
        m.box_px(cx, cy, 12, 12, 0.0, 2.09, P("steel_l"))


def _draw_van(m, x, y, w, h, cargo, cab, trim, accent, P):
    """小型厢式货车/皮卡（车头朝南/道路方向）。"""
    cargo_h = h * 0.60
    cab_y = y + cargo_h + 4
    # 货厢
    m.box_px(x + 6, y + 6, w - 12, cargo_h - 6, 0.34, 1.62, cargo, top=P("steel_l"))
    for i in range(5):
        rx = x + 12 + i * (w - 24) / 4
        m.box_px(rx, y + 4, 5, 7, 0.42, 1.42, mix(cargo, (0.02, 0.03, 0.03, 1), 0.3))
        m.box_px(rx, y + cargo_h - 4, 5, 7, 0.42, 1.42, mix(cargo, (0.02, 0.03, 0.03, 1), 0.3))
    m.box_px(x + 6, y + 6, w - 12, 10, 1.96, 0.12, trim)
    m.box_px(x + 6, y + 6, w - 12, 8, 2.08, 0.08, accent)
    m.box_px(x + w * 0.22, y + cargo_h * 0.42, w * 0.44, 12, 1.28, 0.06, trim)
    # 驾驶室
    cab_h = h - cargo_h - 8
    m.box_px(x + 8, cab_y, w - 16, cab_h, 0.38, 1.58, cab, top=P("steel_l"))
    m.box_px(x + 14, cab_y + 6, w - 28, 16, 1.22, 0.54, P("glass"))
    m.box_px(x + 14, cab_y + 6, w - 28, 10, 1.78, 0.1, accent)
    m.box_px(x + 16, cab_y + cab_h - 12, 22, 8, 0.86, 0.2, P("lamp"))
    m.box_px(x + w - 38, cab_y + cab_h - 12, 22, 8, 0.86, 0.2, P("lamp"))
    m.box_px(x + 6, cab_y + cab_h - 10, w - 12, 10, 0.32, 0.26, P("steel_d"))
    m.box_px(x + w * 0.36, y + 12, w * 0.28, 10, 2.12, 0.1, accent)
    for wx in (x + 4, x + w - 20):
        for wy in (y + cargo_h * 0.38, cab_y + cab_h * 0.42):
            m.box_px(wx, wy, 16, 40, 0.0, 0.72, P("dark"), top=P("steel_d"))


def _draw_crates(m, x, y, w, h, P):
    for lvl, inset in enumerate((0, 9)):
        c = P("wood") if lvl == 0 else P("cardboard")
        m.box_px(x + inset, y + inset, w - inset * 2, h - inset * 2, 0.0 if lvl == 0 else 0.74, 0.74 if lvl == 0 else 0.58, c,
                 top=mix(c, (0.2, 0.16, 0.1, 1), 0.25))
        m.box_px(x + inset + 8, y + inset + 3, w - inset * 2 - 16, 5, 0.22 + lvl * 0.74, 0.06, P("wood_d"))
        m.box_px(x + inset + w * 0.42, y + inset + 3, 8, 5, 0.22 + lvl * 0.74, 0.55, P("wood_d"))
    m.box_px(x + w * 0.22, y + h * 0.32, w * 0.2, 6, 1.33, 0.05, P("steel_l"))
    m.box_px(x + w * 0.6, y + h * 0.32, w * 0.2, 6, 1.33, 0.05, P("steel_l"))


def _draw_pallets(m, x, y, w, h, P):
    m.box_px(x, y, w, h, 0.0, 0.16, P("wood_d"))
    for k in range(3):
        m.box_px(x + 4 + k * (w - 8) / 3, y + 6, (w - 8) / 3 - 8, h - 12, 0.16, 0.12, P("wood"))
    items = max(2, int(w / 62))
    for i in range(items):
        bx = x + 10 + i * (w - 20) / items + 3
        bw = (w - 20) / items - 8
        c = P(["cardboard", "teal_c", "wood", "orange"][i % 4])
        hh = 0.55 + (i % 3) * 0.16
        m.box_px(bx, y + 16, bw, h - 32, 0.28, hh, c, top=mix(c, (0.2, 0.18, 0.12, 1), 0.22))
        m.box_px(bx + bw * 0.2, y + 20, bw * 0.6, 5, 0.28 + hh * 0.7, 0.06, P("white"))


def _cone(m, cx, cy, P):
    m.box_px(cx - 12, cy - 12, 24, 24, 0.0, 0.07, P("black"))
    m.box_px(cx - 9, cy - 9, 18, 18, 0.07, 0.4, P("orange"))
    m.box_px(cx - 7, cy - 7, 14, 14, 0.22, 0.11, P("white"))


def _patch(m, cx, cy, w, h, color):
    """地面水渍/油渍：叠几块薄扁平块，边界不规则感。"""
    m.box_px(cx - w * 0.5, cy - h * 0.5, w, h, 0.004, 0.008, color)
    m.box_px(cx - w * 0.32, cy - h * 0.72, w * 0.62, h * 0.5, 0.005, 0.008, color)
    m.box_px(cx - w * 0.66, cy - h * 0.1, w * 0.42, h * 0.72, 0.006, 0.008, color)


VARIANT_DECOR = [
    {"cones": [(350, 690), (392, 690), (434, 690)], "puddles": [(760, 600, 90, 34), (1310, 620, 74, 28)], "clutter": [("crate", 1472, 296), ("crate", 1472, 356)]},
    {"cones": [(1160, 682), (1200, 682), (1240, 682)], "puddles": [(560, 602, 84, 30), (980, 610, 72, 26)], "clutter": [("pallet", 742, 604), ("cone", 706, 602)]},
    {"cones": [(1540, 1166), (1582, 1166), (1624, 1166)], "puddles": [(770, 360, 88, 34), (1320, 566, 76, 28)], "clutter": [("pallet", 1056, 566), ("crate", 746, 470)]},
    {"cones": [(800, 696), (842, 696), (884, 696)], "puddles": [(360, 560, 86, 32), (1010, 602, 72, 28)], "clutter": [("crate", 1474, 392), ("crate", 1474, 452)]},
]


def add_variant_geometry(m, variant: int, P):
    """在基础货场 mesh 末尾追加该变体的碰撞 prop 与非碰撞装饰。"""
    v = VARIANTS[variant]
    cont_map = {"teal": ("teal_c", "yellow"), "rust": ("rust_c", "white"), "blue": ("blue_c", "orange")}
    for s in v["extras"]:
        kind = s["kind"]
        if kind == "container":
            cc = cont_map.get(s.get("color", "teal"), ("teal_c", "yellow"))
            _draw_container(m, s["x"], s["y"], s["w"], s["h"], P(cc[0]), P(cc[1]), P)
        elif kind == "van":
            theme = v["theme"]
            cargo = P(theme.get("truck_cargo", "truck_cargo"))
            cab = P(theme.get("truck_cab", "truck_cab"))
            trim = P(theme.get("truck_roof", "truck_roof"))
            accent = P(theme.get("truck_accent", "truck_accent"))
            _draw_van(m, s["x"], s["y"], s["w"], s["h"], cargo, cab, trim, accent, P)
        elif kind == "crates":
            _draw_crates(m, s["x"], s["y"], s["w"], s["h"], P)
        elif kind == "pallets":
            _draw_pallets(m, s["x"], s["y"], s["w"], s["h"], P)
    dec = VARIANT_DECOR[variant]
    for (cx, cy) in dec["cones"]:
        _cone(m, cx, cy, P)
    for (cx, cy, w, h) in dec["puddles"]:
        _patch(m, cx, cy, w, h, mix(col("#081316"), col("#35555c"), 0.42))
    for item in dec["clutter"]:
        kind, cx, cy = item[0], item[1], item[2]
        if kind == "crate":
            _draw_crates(m, cx, cy, 30, 44, P)
        elif kind == "pallet":
            _draw_pallets(m, cx, cy, 40, 40, P)
        elif kind == "cone":
            _cone(m, cx, cy, P)


# ---------------------------------------------------------------------------
# 每块唯一地面 overlay：大号 01..16 编号 + 色带 + 卸货区 + 水渍/油渍
# ---------------------------------------------------------------------------
SEG7 = {
    "0": "abcdef", "1": "bc", "2": "abged", "3": "abgcd", "4": "fgbc",
    "5": "afgcd", "6": "afgecd", "7": "abc", "8": "abcdefg", "9": "abfgcd",
}


def _seg_digit(m, ch, x, y, w, h, t, color):
    for s in SEG7[ch]:
        if s == "a": m.box_px(x + t, y, w - 2 * t, t, 0.011, 0.012, color)
        elif s == "b": m.box_px(x + w - t, y + t, t, h * 0.5 - t, 0.011, 0.012, color)
        elif s == "c": m.box_px(x + w - t, y + h * 0.5, t, h * 0.5 - t, 0.011, 0.012, color)
        elif s == "d": m.box_px(x + t, y + h - t, w - 2 * t, t, 0.011, 0.012, color)
        elif s == "e": m.box_px(x, y + h * 0.5, t, h * 0.5 - t, 0.011, 0.012, color)
        elif s == "f": m.box_px(x, y + t, t, h * 0.5 - t, 0.011, 0.012, color)
        elif s == "g": m.box_px(x + t, y + h * 0.5 - t * 0.5, w - 2 * t, t, 0.011, 0.012, color)


PUDDLE_SPOTS = [
    (620, 1184), (1260, 1182), (1900, 1184), (760, 1218), (1180, 1222),
    (2224, 1182), (1060, 624), (1450, 612), (128, 646), (2276, 642),
    (560, 1218), (2020, 1380), (300, 1200), (1670, 1382),
]


def build_overlay(tx: int, ty: int, Mesh, accent_hex: str):
    """每块货场唯一的贴地 overlay（tile-local 坐标，0..2400 × 0..1600 px）。"""
    idx = ty * RX + tx
    m = Mesh("tile_overlay_%d_%d" % (tx, ty))
    paint = lambda mul=1.0: mix(col(accent_hex, mul), col("#152326"), 0.38)
    paint_soft = lambda mul=1.0: mix(col(accent_hex, mul), col("#152326"), 0.56)
    white_paint = mix(col("#e8e4d6", 0.95), col("#18272a"), 0.34)
    dark_paint = mix(col("#0e1c1e"), col("#22363a"), 0.35)
    water = mix(col("#0a171a"), col("#3b5c64"), 0.34)
    water_hi = mix(col("#28464d"), col("#6d9298"), 0.35)

    # 1) 大号货场编号：01..16（西段路面，双位 7 段数字）
    num = "%02d" % (idx + 1)
    d_w, d_h, d_t, d_gap = 92, 142, 22, 28
    x0 = 148 + (idx % 3) * 6
    y0 = 836 + (idx % 2) * 6
    for k, ch in enumerate(num):
        _seg_digit(m, ch, x0 + k * (d_w + d_gap), y0, d_w, d_h, d_t, paint(0.95))
    # 编号下方的细色带
    m.box_px(x0, y0 + d_h + 12, d_w * 2 + d_gap, 8, 0.011, 0.012, paint_soft(0.95))

    # 2) 南侧路缘色带（条数随 tile 变化，顶条 y 略高于主色带避免侧面共面）
    stripes = 3 + (idx % 4)
    sx = 64
    for i in range(stripes):
        c = paint(0.9) if i % 2 == 0 else dark_paint
        m.box_px(sx + i * 56, 1142, 50, 22, 0.011, 0.012, c)
    m.box_px(sx, 1142, stripes * 56 - 6, 4, 0.024, 0.006, paint_soft(1.0))

    # 3) 东南卸货区（四边框线首尾不重叠，避免角点共面）
    bx, by, bw, bh = 2040, 1214 + (idx % 2) * 8, 232, 72
    for (rx, ry, rw, rh) in ((bx, by, bw, 7), (bx, by + bh - 7, bw, 7), (bx, by + 7, 7, bh - 14), (bx + bw - 7, by + 7, 7, bh - 14)):
        m.box_px(rx, ry, rw, rh, 0.011, 0.012, paint(0.9))
    hatches = 4 + (idx % 3)
    for i in range(hatches):
        hx = bx + 22 + i * 34
        m.box_px(hx, by + 18, 16, bh - 36, 0.012, 0.011, paint_soft(0.85) if i % 2 == 0 else paint(0.8))
    m.box_px(bx + 28, by + 26, 42, 6, 0.014, 0.008, white_paint)

    # 4) 巷口导向条（每块方向/条数随编号变化）
    gate_x = 1048
    gas = 2 + ((idx >> 1) % 3)
    for i in range(gas):
        m.box_px(gate_x + 12 + i * 44, 664, 30, 9, 0.013, 0.012, paint(0.92))
    if idx % 2 == 0:
        for i in range(gas):
            m.box_px(gate_x + 12 + i * 44, 676, 30, 9, 0.013, 0.012, paint_soft(0.85))

    # 5) 水渍/油渍：每块 2 处，位置与形状随 tile 错开
    for k in range(2):
        px, py = PUDDLE_SPOTS[(idx * 3 + k * 5) % len(PUDDLE_SPOTS)]
        px += ((idx + k) % 3 - 1) * 18
        py += ((idx * 2 + k) % 3 - 1) * 6
        w = 58 + ((idx + k * 3) % 4) * 14
        h = 22 + ((idx + k) % 3) * 8
        _patch(m, px, py, w, h, water)
        m.box_px(px - w * 0.28, py - 3, w * 0.32, 5, 0.014, 0.006, water_hi)

    # 6) 四角路缘色块（每块编号不同色相组合）
    for k, (cx, cy) in enumerate(((84, 688), (2316 - 30, 688), (84, 1122), (2316 - 30, 1122))):
        c = paint(0.9) if (idx + k) % 2 == 0 else dark_paint
        m.box_px(cx, cy, 26, 10, 0.011, 0.014, c)

    p = MODELS / ("tile_overlay_%d_%d.mesh.json" % (tx, ty))
    data = m.write(p)
    return data


# ---------------------------------------------------------------------------
# 自动校验：额外碰撞体净空 / 道路 / 闸口 / 出生点 / 掉落点
# ---------------------------------------------------------------------------
def _rect_gap(ax, ay, aw, ah, bx, by, bw, bh):
    dx = max(bx - (ax + aw), ax - (bx + bw), 0)
    dy = max(by - (ay + ah), ay - (by + bh), 0)
    return math.hypot(dx, dy)


def _pt_rect_dist(px, py, x, y, w, h):
    nx = min(max(px, x), x + w)
    ny = min(max(py, y), y + h)
    return math.hypot(px - nx, py - ny)


def validate():
    base = [(s["x"], s["y"], s["w"], s["h"], s["id"]) for s in WORLD["solids"]]
    base += [(b["x"], b["y"], b["w"], b["h"], b["id"]) for b in WORLD["breakables"]]
    spawns = [(p["id"], p["x"], p["y"]) for p in WORLD["spawnPoints"]]
    loot = [(p["kind"], p["x"], p["y"]) for p in WORLD["lootRoom"]["pickups"] + WORLD["entryCache"]["pickups"]]
    gates = [(1048, 80, 136, 26), (1048, 1514, 136, 26), (80, 710, 26, 410), (2316, 710, 26, 410)]
    wh = WORLD["warehouse"]
    issues = []
    for v_i, v in enumerate(VARIANTS):
        for s in v["extras"]:
            x, y, w, h = s["x"], s["y"], s["w"], s["h"]
            tag = "v%d:%s" % (v_i, s["id"])
            if x < 90 or y < 115 or x + w > 2310 or y + h > 1505:
                issues.append("%s out of yard bounds" % tag)
            if y + h > 690 and y < 1130:
                issues.append("%s intrudes road band y=690..1130" % tag)
            if x + w > 1000 and x < 1232 and (y < 170 or y + h > 1440):
                issues.append("%s blocks alley gate corridor" % tag)
            if _rect_gap(x, y, w, h, wh["x0"], wh["y0"], wh["x1"] - wh["x0"], wh["y1"] - wh["y0"]) < 20:
                issues.append("%s too close to warehouse" % tag)
            for (sx, sy, sw, sh, sid) in base:
                gap = _rect_gap(x, y, w, h, sx, sy, sw, sh)
                if gap < 18:
                    issues.append("%s gap %.1f < 18 to base %s" % (tag, gap, sid))
            for (pid, px, py) in spawns:
                d = _pt_rect_dist(px, py, x, y, w, h)
                if d < 70:
                    issues.append("%s only %.1f px from spawn %s" % (tag, d, pid))
            for (kind, px, py) in loot:
                if _pt_rect_dist(px, py, x, y, w, h) < 26:
                    issues.append("%s too close to pickup %s" % (tag, kind))
            for (gx, gy, gw, gh) in gates:
                if _rect_gap(x, y, w, h, gx, gy, gw, gh) < 30:
                    issues.append("%s too close to gate" % tag)
    return issues


# ---------------------------------------------------------------------------
# 导出 scripts/gen/tile_variants.js 并构建全部资源
# ---------------------------------------------------------------------------
def _js_arr(items):
    return json.dumps(items, ensure_ascii=False, separators=(",", ":"))


def write_js():
    VAR_JS = []
    for v in VARIANTS:
        VAR_JS.append({
            "id": v["id"], "name": v["name"], "accent": v["accent"],
            "mesh": "assets/models/tile_props_v%d.mesh.json" % VARIANTS.index(v),
            "extras": v["extras"],
        })
    OVERLAYS = {}
    EXTRAS = {}
    for ty in range(RY):
        for tx in range(RX):
            key = "%d,%d" % (tx, ty)
            OVERLAYS[key] = "assets/models/tile_overlay_%d_%d.mesh.json" % (tx, ty)
            EXTRAS[key] = variant_of(tx, ty)["extras"]
    lines = [
        "/* AUTO-GENERATED by tools/gen_tile_variants.py — do not edit by hand. */",
        "/* 4 套货场主题/布局变体 + 16 块唯一地面 overlay + 变体额外碰撞体（tile-local px，1m=100px）。 */",
        "export const TILE_VARIANTS = " + _js_arr(VAR_JS) + ";",
        "export const TILE_OVERLAYS = " + _js_arr(OVERLAYS) + ";",
        "export const TILE_EXTRA_SOLIDS = " + _js_arr(EXTRAS) + ";",
        "export function variantIndex(tx, ty) { const n = TILE_VARIANTS.length; return ((tx + ty * 2) % n + n) % n; }",
        "export function tileOverlay(tx, ty) { return TILE_OVERLAYS[tx + ',' + ty] || null; }",
        "export function tileExtras(tx, ty) { return TILE_EXTRA_SOLIDS[tx + ',' + ty] || []; }",
        "",
    ]
    GEN.mkdir(parents=True, exist_ok=True)
    (GEN / "tile_variants.js").write_text("\n".join(lines), encoding="utf-8")


def build_all():
    import gen_3d_assets as base
    issues = validate()
    if issues:
        for line in issues:
            print("VARIANT VALIDATION FAIL:", line)
        raise SystemExit("tile variant validation failed (%d issues)" % len(issues))
    print("tile variants: collision clearance OK (%d variants, %d extras/tile)" % (
        len(VARIANTS), sum(len(v["extras"]) for v in VARIANTS) // len(VARIANTS)))
    for i, v in enumerate(VARIANTS):
        base.build_tile_props(name="tile_props_v%d" % i, theme=v["theme"], variant=i,
                              out_name="tile_props_v%d.mesh.json" % i)
    tri_total = 0
    for ty in range(RY):
        for tx in range(RX):
            data = build_overlay(tx, ty, base.Mesh, variant_of(tx, ty)["accent"])
            tris = len(data["indices"]) // 3
            tri_total += tris
            if tris > 900:
                print("WARN overlay tris:", tx, ty, tris)
    print("tile overlays: %d meshes, avg %d tris" % (RX * RY, tri_total // max(1, RX * RY)))
    write_js()
    print("tile variants JS -> scripts/gen/tile_variants.js")


if __name__ == "__main__":
    build_all()
