#!/usr/bin/env python3
"""《僵尸危机》角色资源生成器 —— Minecraft 风 3D 体素角色 + 胸像 + 阵容插画。

确定性、自包含（Pillow + numpy），从 games/zombie-crisis 下运行：

    python tools/gen_characters.py
    python tools/gen_characters.py --check        # 仅做尺寸/锚点/清单自检

产出：
  assets/characters/{survivor,walker,hunter,priest,brute}_0..7.png  200x240 RGBA，脚底锚点 (100, 222)
  assets/characters/king_0..7.png                                   320x384 RGBA，脚底锚点 (160, 354)
  assets/characters/portrait_survivor.png                           128x128 RGBA 幸存者胸像徽章（深色底 + 琥珀轮廓）
  assets/characters/menu_lineup.png                                 1840x700 RGBA 六角色阵容插画（透明底，菜单/图鉴用）
  assets/models/characters_spec.json                                6 角色方块部件清单（name/size/pos/color, 米制, 脚底 y=0, 面朝 +Z）
  shots/art_characters.png                                          深/浅底 8 方向总览 + 实机尺寸检查

说明（v2 · Minecraft 体素风）：
  * 角色由方形大头（8×8×8 像素块 = 0.6m）、长方体躯干/手臂/双腿 + 粗像素装备组成，
    每个面采样 16×16 级程序化像素贴图（ASCII 像素画/噪声/条纹/火焰/余烬），方眼方嘴、纯硬边立方体。
  * 自写轻量 3D 渲染器：正交相机俯角 40°，Z-buffer 光栅化；面法线主光 + 冷色补光 + 暖色轮廓光 + 金属高光；
    3× 超采样、墨线外描边、面接缝/遮挡内描边、HDR 自发光 + 两级泛光、脚底柔和接触阴影。
  * 8 方向由同一套 3D 体素模型绕 Y 轴旋转 45° 渲染：0=E 右、1=SE、2=S、3=SW、4=W、5=NW、6=N、7=NE。
  * 脚底锚点按 y≈0 的脚部顶点对齐；同一角色 8 方向共用同一比例。
  * 实机战斗角色由引擎实时 3D mesh 搭建；本套 8 方向精灵/胸像/阵容插画用于菜单、图鉴与宣传，
    assets/models/characters_spec.json 导出同一套体素模型的部件布局供实时 mesh 对齐造型与配色。
"""
from __future__ import annotations

import argparse
import json
import math
import sys
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / "assets"
SHOTS = ROOT / "shots"
OUT_CHARS = ASSETS / "characters"

# --------------------------------------------------------------------------- #
# 颜色 / 数学工具
# --------------------------------------------------------------------------- #

def _srgb_to_lin(c: np.ndarray) -> np.ndarray:
    c = np.asarray(c, dtype=np.float32)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def _lin_to_srgb(c: np.ndarray) -> np.ndarray:
    c = np.clip(np.asarray(c, dtype=np.float32), 0.0, 1.0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1.0 / 2.4) - 0.055)


def col(h):
    """'#rrggbb' 或 (r,g,b) [0..1 sRGB] → linear rgb 数组。"""
    if isinstance(h, str):
        h = h.lstrip("#")
        v = np.array([int(h[i:i + 2], 16) for i in (0, 2, 4)], dtype=np.float32) / 255.0
    else:
        v = np.array(h, dtype=np.float32)
    return _srgb_to_lin(v)


def mix_hex(a: str, b: str, t: float) -> str:
    a = a.lstrip("#"); b = b.lstrip("#")
    av = [int(a[i:i + 2], 16) for i in (0, 2, 4)]
    bv = [int(b[i:i + 2], 16) for i in (0, 2, 4)]
    return "#" + "".join(f"{int(round(av[i] + (bv[i] - av[i]) * t)):02x}" for i in range(3))


def lighten(h: str, t: float) -> str:
    return mix_hex(h, "#ffffff", t)


def darken(h: str, t: float) -> str:
    return mix_hex(h, "#000000", t)


def rot_x(a: float) -> np.ndarray:
    c, s = math.cos(a), math.sin(a)
    return np.array([[1, 0, 0], [0, c, -s], [0, s, c]], dtype=np.float64)


def rot_y(a: float) -> np.ndarray:
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]], dtype=np.float64)


def rot_z(a: float) -> np.ndarray:
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]], dtype=np.float64)


def euler(rx=0.0, ry=0.0, rz=0.0) -> np.ndarray:
    """角度制：R = Ry · Rx · Rz。"""
    return rot_y(math.radians(ry)) @ rot_x(math.radians(rx)) @ rot_z(math.radians(rz))


def vec(x, y, z) -> np.ndarray:
    return np.array([x, y, z], dtype=np.float64)


# --------------------------------------------------------------------------- #
# 模型（3D 图元）
# --------------------------------------------------------------------------- #

# 材质： (高光强度, 高光指数)
MATS = {
    "cloth": (0.06, 6.0),
    "leather": (0.24, 12.0),
    "skin": (0.12, 10.0),
    "metal": (0.72, 26.0),
    "steel": (1.10, 44.0),
    "gold": (0.95, 30.0),
    "bone": (0.30, 16.0),
    "rubber": (0.08, 8.0),
    "glow": (0.0, 4.0),
}


@dataclass
class Face:
    verts: np.ndarray   # (n,3) model space
    color: np.ndarray   # (3,) linear
    mat: str
    emit: float
    seam: float
    uvs: np.ndarray | None = None       # (n,2) 纹理坐标（0..1）
    tex: np.ndarray | None = None       # (th,tw,3) 线性颜色
    tex_emit: np.ndarray | None = None  # (th,tw) 自发光强度 0..1


# --------------------------------------------------------------------------- #
# Minecraft 风格像素贴图工具
# --------------------------------------------------------------------------- #

PIX = 0.075   # 1 个“我的世界像素”对应的世界单位


def _seed_rng(seed: int):
    return np.random.default_rng((int(seed) * 2654435761 + 12345) & 0x7FFFFFFF)


def pix(rows, pal):
    """ASCII 字符画 → (tex, emit)。rows 自上而下；pal: {char: '#hex' | ('#hex', emit)}。"""
    H = len(rows)
    W = max(len(r) for r in rows)
    tex = np.zeros((H, W, 3), dtype=np.float32)
    em = np.zeros((H, W), dtype=np.float32)
    for y, row in enumerate(rows):
        row = row.ljust(W)
        for x, ch in enumerate(row):
            v = pal.get(ch)
            if v is None:
                v = pal.get(" ", pal.get(".", "#000000"))
            if isinstance(v, (tuple, list)):
                tex[y, x] = col(v[0])
                em[y, x] = float(v[1])
            else:
                tex[y, x] = col(v)
                em[y, x] = 0.0
    return tex, em


STYLE_AMP = {
    "cloth": 0.065, "skin": 0.040, "metal": 0.090, "steel": 0.10, "leather": 0.075,
    "rubber": 0.045, "bone": 0.060, "gold": 0.085, "hair": 0.070, "cargo": 0.070,
    "wood": 0.085, "fire": 0.05,
}


def gen_tex(base, tw, th, style="cloth", seed=0, bands=None, emit=0.0):
    """程序化生成 16×16 级像素贴图（th 行 × tw 列）。bands: [(r0,r1,color,b_emit,color2)]。"""
    tw, th = int(tw), int(th)
    rng = _seed_rng(seed)
    b = col(base)
    amp = STYLE_AMP.get(style, 0.06)
    n = rng.uniform(-1.0, 1.0, (th, tw)).astype(np.float32)
    tex = np.empty((th, tw, 3), dtype=np.float32)
    tex[:] = b[None, None, :]
    tex *= (1.0 + amp * n)[..., None]
    # 顶亮底暗的轻微体积感（保持像素块面）
    grad = np.linspace(1.035, 0.965, th, dtype=np.float32)[:, None, None]
    tex *= grad
    em = np.full((th, tw), float(emit), dtype=np.float32)
    # 材质像素点缀
    if style in ("cloth", "leather", "hair", "cargo"):
        k = max(1, int(tw * th * 0.07))
        for _ in range(k):
            x, y = int(rng.integers(0, tw)), int(rng.integers(0, th))
            tex[y, x] *= float(rng.uniform(0.74, 0.88))
        for _ in range(max(1, int(tw * th * 0.035))):
            x, y = int(rng.integers(0, tw)), int(rng.integers(0, th))
            tex[y, x] *= float(rng.uniform(1.10, 1.22))
    elif style in ("metal", "steel", "gold"):
        for _ in range(max(1, int(tw * th * 0.06))):
            x, y = int(rng.integers(0, tw)), int(rng.integers(0, th))
            tex[y, x] *= float(rng.uniform(1.25, 1.55))
        for _ in range(max(1, int(tw * th * 0.05))):
            x, y = int(rng.integers(0, tw)), int(rng.integers(0, th))
            tex[y, x] *= float(rng.uniform(0.62, 0.78))
    elif style == "skin":
        for _ in range(max(1, int(tw * th * 0.05))):
            x, y = int(rng.integers(0, tw)), int(rng.integers(0, th))
            tex[y, x] *= float(rng.uniform(0.84, 0.93))
    elif style == "bone":
        for _ in range(max(1, int(tw * th * 0.08))):
            x, y = int(rng.integers(0, tw)), int(rng.integers(0, th))
            tex[y, x] *= float(rng.uniform(0.74, 0.86))
    elif style == "rubber":
        pass
    if bands:
        for band in bands:
            r0, r1, c1, bo = band[0], band[1], band[2], (band[3] if len(band) > 3 else 0.0)
            c2 = band[4] if len(band) > 4 else None
            r0, r1 = max(0, int(r0)), min(th, int(r1))
            l1 = col(c1)
            l2 = col(c2) if c2 is not None else None
            for y in range(r0, r1):
                for x in range(tw):
                    if l2 is not None:
                        cc = l1 if ((x + y) % 4 < 2) else l2
                    else:
                        cc = l1
                    tex[y, x] = cc * float(1.0 + amp * 0.5 * rng.uniform(-1, 1))
                    em[y, x] = float(bo)
    return tex, em


FIRE_PAL = ("#8c1b10", "#b32414", "#d43618", "#ea4a1c", "#ff6420", "#ff8228", "#ffb03c", "#ffd264")


def fire_tex(tw, th, seed=0, pal=FIRE_PAL, hot_bottom=True):
    """像素火焰贴图：下热上冷、随机焰舌像素。"""
    tw, th = int(tw), int(th)
    rng = _seed_rng(seed)
    tex = np.zeros((th, tw, 3), dtype=np.float32)
    em = np.ones((th, tw), dtype=np.float32)
    cols = [col(c) for c in pal]
    for y in range(th):
        for x in range(tw):
            t = 1.0 - (y / max(1, th - 1)) if hot_bottom else (y / max(1, th - 1))
            edge = 1.0 - abs(x - (tw - 1) * 0.5) / max(1.0, tw * 0.62)
            v = 0.18 + 0.80 * t * (0.55 + 0.45 * edge) + rng.uniform(-0.28, 0.22)
            idx = int(np.clip(v * len(cols), 0, len(cols) - 1))
            tex[y, x] = cols[idx]
    return tex, em


def shift_rows(rows, dy, tw, fill="."):
    """为简单贴图增加竖直偏移（用于对齐）。"""
    out = [fill * tw for _ in range(dy)] + rows
    return out[:len(rows)]


def _lin_to_hex(lin: np.ndarray) -> str:
    s = _lin_to_srgb(np.asarray(lin, dtype=np.float32))
    v = np.clip(np.round(s * 255.0), 0, 255).astype(int)
    return "#%02x%02x%02x" % (int(v[0]), int(v[1]), int(v[2]))


def _any_to_hex(color) -> str:
    if isinstance(color, str):
        h = color.lower()
        return h if h.startswith("#") else "#" + h
    return _lin_to_hex(col(color))


_BOX_FACES = [
    [(1, -1, -1), (1, 1, -1), (1, 1, 1), (1, -1, 1)],
    [(-1, -1, -1), (-1, -1, 1), (-1, 1, 1), (-1, 1, -1)],
    [(-1, 1, -1), (-1, 1, 1), (1, 1, 1), (1, 1, -1)],
    [(-1, -1, -1), (1, -1, -1), (1, -1, 1), (-1, -1, 1)],
    [(-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)],
    [(-1, -1, -1), (-1, 1, -1), (1, 1, -1), (1, -1, -1)],
]


class Model:
    """以 +y 向上、+z 为角色正面、+x 为面对镜头时的画面右侧建模。"""

    def __init__(self):
        self.faces: list[Face] = []
        self.parts: list[dict] = []
        self._stack = [(np.eye(3), np.zeros(3))]

    # -- transform stack -------------------------------------------------- #
    def push(self, pos=(0, 0, 0), rot=(0, 0, 0)):
        Rp, tp = self._stack[-1]
        Rl = euler(*rot)
        self._stack.append((Rp @ Rl, Rp @ np.asarray(pos, float) + tp))

    def pop(self):
        self._stack.pop()

    def _frame(self):
        return self._stack[-1]

    # -- primitives ------------------------------------------------------- #
    def _add(self, verts, ref, color, mat, emit, seam, uvs=None, tex=None, tex_emit=None):
        v = np.asarray(verts, dtype=np.float64)
        if len(v) < 3:
            return
        n = np.cross(v[1] - v[0], v[2] - v[0])
        if np.linalg.norm(n) < 1e-10:
            return
        fc = v.mean(axis=0)
        if np.dot(n, fc - np.asarray(ref, float)) < 0:
            v = v[::-1].copy()
            if uvs is not None:
                uvs = np.asarray(uvs, float)[::-1].copy()
        self.faces.append(Face(v, col(color), mat, float(emit), float(seam),
                               None if uvs is None else np.asarray(uvs, float),
                               tex, tex_emit))

    def obox(self, center, Rlocal, size, color, mat="cloth", emit=0.0, seam=1.0, rot=None):
        R, t = self._frame()
        c = np.asarray(center, float)
        s = np.asarray(size, float)
        Rb = R @ (Rlocal if rot is None else Rlocal @ euler(*rot))
        cw = R @ c + t
        h = s * 0.5
        for quad in _BOX_FACES:
            pts = [cw + Rb @ np.array([ix * h[0], iy * h[1], iz * h[2]]) for ix, iy, iz in quad]
            self._add(pts, cw, color, mat, emit, seam)

    def box(self, center, size, color, mat="cloth", emit=0.0, seam=1.0, rot=None):
        prev = len(self.faces)
        self.obox(center, np.eye(3), size, color, mat, emit, seam, rot=rot)
        self._record_part(prev, _any_to_hex(color), mat, rot, float(emit))

    def _record_part(self, prev_face_count: int, color_hex: str, material: str, rot=None, emissive: float = 0.0):
        """记录刚加入的立方体部件（模型空间包围盒；y=0 为脚底，+Z 为正面）。"""
        fs = self.faces[prev_face_count:]
        if not fs:
            return
        vs = np.concatenate([f.verts for f in fs], axis=0)
        mn, mx = vs.min(axis=0), vs.max(axis=0)
        self.parts.append({
            "pos": [round(float(v), 4) for v in ((mn + mx) * 0.5)],
            "size": [round(float(v), 4) for v in (mx - mn)],
            "color": color_hex,
            "material": material,
            "emissive": round(float(emissive), 3),
            "rot": [round(float(v), 2) for v in rot] if rot is not None else None,
        })

    def vbox(self, center, size, color="#ffffff", style="cloth", faces=None, tex=None,
             seed=0, emit=0.0, rot=None, seam=1.0, mat=None, px=PIX, bands=None):
        """Minecraft 体素方块：每个面按 16×16 级像素贴图采样。

        faces: {'+z','-z','+x','-x','+y','-y'} → (tex, emit_map)，缺省用程序化贴图。
        注意：aces 纹理坐标 v 自上而下、u 自左而右（从该面外侧观察）。
        """
        prev = len(self.faces)
        R, t = self._frame()
        c = np.asarray(center, float)
        s = np.asarray(size, float)
        h = s * 0.5
        Rb = R @ (np.eye(3) if rot is None else euler(*rot))
        cw = R @ c + t
        if mat is None:
            mat = {"cloth": "cloth", "skin": "skin", "metal": "metal", "steel": "steel",
                   "leather": "leather", "rubber": "rubber", "gold": "gold", "bone": "bone",
                   "fire": "glow", "glow": "glow", "cargo": "metal", "hazard": "cloth",
                   "hair": "cloth", "wood": "leather"}.get(style, "cloth")
        faces = faces or {}
        tw0 = max(1, min(40, int(round(s[0] / px))))
        th1 = max(1, min(40, int(round(s[1] / px))))
        tw2 = max(1, min(40, int(round(s[2] / px))))
        spec = {
            "+z": ([(-h[0], -h[1], h[2]), (-h[0], h[1], h[2]), (h[0], h[1], h[2]), (h[0], -h[1], h[2])],
                   (-h[0], h[1], h[2]), (s[0], 0, 0), (0, -s[1], 0), tw0, th1),
            "-z": ([(h[0], -h[1], -h[2]), (h[0], h[1], -h[2]), (-h[0], h[1], -h[2]), (-h[0], -h[1], -h[2])],
                   (h[0], h[1], -h[2]), (-s[0], 0, 0), (0, -s[1], 0), tw0, th1),
            "+x": ([(h[0], -h[1], h[2]), (h[0], h[1], h[2]), (h[0], h[1], -h[2]), (h[0], -h[1], -h[2])],
                   (h[0], h[1], h[2]), (0, 0, -s[2]), (0, -s[1], 0), tw2, th1),
            "-x": ([(-h[0], -h[1], -h[2]), (-h[0], h[1], -h[2]), (-h[0], h[1], h[2]), (-h[0], -h[1], h[2])],
                   (-h[0], h[1], -h[2]), (0, 0, s[2]), (0, -s[1], 0), tw2, th1),
            "+y": ([(-h[0], h[1], h[2]), (-h[0], h[1], -h[2]), (h[0], h[1], -h[2]), (h[0], h[1], h[2])],
                   (-h[0], h[1], -h[2]), (s[0], 0, 0), (0, 0, s[2]), tw0, tw2),
            "-y": ([(-h[0], -h[1], -h[2]), (-h[0], -h[1], h[2]), (h[0], -h[1], h[2]), (h[0], -h[1], -h[2])],
                   (-h[0], -h[1], h[2]), (s[0], 0, 0), (0, 0, -s[2]), tw0, tw2),
        }
        for fi, key in enumerate(("+z", "-z", "+x", "-x", "+y", "-y")):
            corners, o, ua, va, tw, th = spec[key]
            if key in faces:
                tx, te = faces[key]
            elif tex is not None:
                tx, te = tex
            else:
                tx, te = gen_tex(color, tw, th, style, seed=seed * 13 + fi * 7 + 1, bands=bands, emit=emit)
            tx = np.asarray(tx, dtype=np.float32)
            te = np.asarray(te, dtype=np.float32)
            pts, uvs = [], []
            for p in corners:
                pp = np.asarray(p, float)
                pts.append(cw + Rb @ pp)
                pu = pp - np.asarray(o, float)
                uu = float(np.dot(pu, ua) / max(float(np.dot(ua, ua)), 1e-9))
                vv = float(np.dot(pu, va) / max(float(np.dot(va, va)), 1e-9))
                uvs.append((uu, vv))
            self._add(pts, cw, "#ffffff", mat, 1.0, seam, uvs=uvs, tex=tx, tex_emit=te)
        fs = self.faces[prev:]
        if fs:
            cols = np.concatenate([f.tex.reshape(-1, 3) for f in fs if f.tex is not None], axis=0)
            ems = np.concatenate([f.tex_emit.reshape(-1) for f in fs if f.tex_emit is not None], axis=0)
            if len(cols):
                q = np.round(_lin_to_srgb(cols) * 7.0).astype(np.int32)
                keys = q[:, 0] * 64 + q[:, 1] * 8 + q[:, 2]
                vals, counts = np.unique(keys, return_counts=True)
                dom = vals[int(np.argmax(counts))]
                avg_lin = cols[keys == dom].mean(axis=0)     # 主色（众数色簇均值），避免大面积拼色变灰
            else:
                avg_lin = col(color)
            avg_em = float(ems.mean()) if len(ems) else float(emit)
            self._record_part(prev, _lin_to_hex(avg_lin), style, rot, max(avg_em, float(emit)))

    def seg(self, a, b, parts, seam=1.0):
        """沿 a→b 的方形截面肢体；parts: [(t0,t1,w,d,color,mat[,emit])]。"""
        a = np.asarray(a, float)
        b = np.asarray(b, float)
        d = b - a
        L = float(np.linalg.norm(d))
        if L < 1e-6:
            return
        y = d / L
        x = np.array([1.0, 0.0, 0.0]) - y * y[0]
        if np.linalg.norm(x) < 1e-3:
            x = np.array([0.0, 0.0, 1.0]) - y * y[2]
        x /= np.linalg.norm(x)
        z = np.cross(x, y)
        x = np.cross(y, z)
        R = np.stack([x, y, z], axis=1)
        for part in parts:
            t0, t1, w, dp, color, mat = part[:6]
            emit = part[6] if len(part) > 6 else 0.0
            sm = part[7] if len(part) > 7 else seam
            length = (t1 - t0) * L
            c = a + y * ((t0 + t1) * 0.5 * L)
            self.obox(c, R, (w, max(length, 1e-3) + 0.006, dp), color, mat, emit=emit, seam=sm)

    def limb(self, a, b, w, d, color, mat="cloth", emit=0.0, seam=1.0):
        self.seg(a, b, [(0.0, 1.0, w, d, color, mat, emit)], seam=seam)

    def spike(self, base, tip, w, d, color, mat="bone", emit=0.0, seam=1.0, twist=0.0):
        Rc, tc = self._frame()
        a = Rc @ np.asarray(base, float) + tc
        b = Rc @ np.asarray(tip, float) + tc
        dvec = b - a
        L = float(np.linalg.norm(dvec))
        if L < 1e-6:
            return
        y = dvec / L
        x = np.array([1.0, 0.0, 0.0]) - y * y[0]
        if np.linalg.norm(x) < 1e-3:
            x = np.array([0.0, 0.0, 1.0]) - y * y[2]
        x /= np.linalg.norm(x)
        z = np.cross(x, y)
        x = np.cross(y, z)
        if twist:
            c, s = math.cos(math.radians(twist)), math.sin(math.radians(twist))
            x, z = x * c + z * s, -x * s + z * c
        u, v = x * (w * 0.5), z * (d * 0.5)
        corners = [a + u + v, a - u + v, a - u - v, a + u - v]
        ref = (a * 0.65 + b * 0.35)
        for i in range(4):
            self._add([corners[i], corners[(i + 1) % 4], b], ref, color, mat, emit, seam)
        self._add(corners, ref, color, mat, emit, seam)

    def octa(self, center, rx, ry, rz, color, mat="glow", emit=1.0, seam=0.0, color2=None):
        Rc, tc = self._frame()
        c = Rc @ np.asarray(center, float) + tc
        ex, ey, ez = Rc @ vec(rx, 0, 0), Rc @ vec(0, ry, 0), Rc @ vec(0, 0, rz)
        px, nx = c + ex, c - ex
        py, ny = c + ey, c - ey
        pz, nz = c + ez, c - ez
        tris = [
            (px, py, pz), (py, nx, pz), (nx, ny, pz), (ny, px, pz),
            (py, px, nz), (nx, py, nz), (ny, nx, nz), (px, ny, nz),
        ]
        for i, tri in enumerate(tris):
            cc = color
            if color2 is not None and i >= 4:
                cc = color2
            self._add(tri, c, cc, mat, emit, seam)


# --------------------------------------------------------------------------- #
# 渲染器
# --------------------------------------------------------------------------- #

KEY_L = np.array([-0.55, 0.82, 0.55]); KEY_L /= np.linalg.norm(KEY_L)
KEY_C = np.array([1.06, 0.97, 0.86]); KEY_I = 1.04
FILL_L = np.array([0.80, 0.32, 0.50]); FILL_L /= np.linalg.norm(FILL_L)
FILL_C = np.array([0.50, 0.68, 0.88]); FILL_I = 0.50
RIM_L = np.array([0.30, 0.45, -0.85]); RIM_L /= np.linalg.norm(RIM_L)
RIM_C = np.array([1.00, 0.60, 0.36]); RIM_I = 0.42
INK = np.array([7, 12, 15], dtype=np.float32) / 255.0
SHADOW_RGB = np.array([5, 9, 11], dtype=np.float32) / 255.0


def gauss_blur(arr: np.ndarray, sigma: float) -> np.ndarray:
    """FFT 高斯模糊（arr: HxWxC float32），零填充。"""
    if sigma <= 0:
        return arr.copy()
    pad = int(math.ceil(sigma * 3)) + 1
    a = np.pad(arr, ((pad, pad), (pad, pad), (0, 0)), mode="constant")
    h, w = a.shape[:2]
    fy = np.fft.fftfreq(h)[:, None]
    fx = np.fft.rfftfreq(w)[None, :]
    g = np.exp(-2.0 * (math.pi ** 2) * (sigma ** 2) * (fx * fx + fy * fy)).astype(np.float32)
    out = np.empty_like(a)
    for ch in range(a.shape[2]):
        out[..., ch] = np.fft.irfft2(np.fft.rfft2(a[..., ch]) * g, s=(h, w)).astype(np.float32)
    return out[pad:pad + arr.shape[0], pad:pad + arr.shape[1]]


def max_filter(a: np.ndarray, k: int) -> np.ndarray:
    p = np.pad(a, k, mode="constant")
    out = np.zeros_like(a)
    h, w = a.shape
    for dy in range(2 * k + 1):
        for dx in range(2 * k + 1):
            out = np.maximum(out, p[dy:dy + h, dx:dx + w])
    return out


def _rot_premult(ch: np.ndarray, size) -> np.ndarray:
    im = Image.fromarray(ch.astype(np.float32), mode="F").resize(size, Image.Resampling.LANCZOS)
    return np.asarray(im, dtype=np.float32)


def render_sprite(
    faces: list[Face],
    yaw_deg: float,
    canvas: tuple[int, int],
    anchor: tuple[float, float],
    scale: float,
    *,
    ss: int = 3,
    elev: float = 40.0,
    shadow_rx: float = 42.0,
    shadow: bool = True,
    align: str = "bottom",
    origin: tuple[float, float] | None = None,
    bloom_gain: float = 1.0,
    inner_strength: float = 1.0,
    outline_k: float = 1.35,
    shadow_peak: float = 0.60,
    ao_ref: float = 2.4,
    emit_gain: float = 1.45,
) -> Image.Image:
    """渲染一帧为 RGBA（canvas 最终像素尺寸；anchor 为脚底锚点）。"""
    W, H = canvas
    RW, RH = W * ss, H * ss
    cosE, sinE = math.cos(math.radians(elev)), math.sin(math.radians(elev))
    to_cam = np.array([0.0, sinE, cosE])
    R = rot_y(math.radians(yaw_deg))

    allv = np.concatenate([f.verts for f in faces], axis=0)
    Wv = allv @ R.T
    rel_y = -Wv[:, 1] * cosE + Wv[:, 2] * sinE
    s = scale * ss
    if align == "bottom":
        ox = anchor[0] * ss
        foot = allv[:, 1] <= 0.03
        if not foot.any():
            foot = np.ones(len(allv), dtype=bool)
        oy = anchor[1] * ss - s * float(rel_y[foot].max())
    else:
        ox, oy = (origin[0] * ss, origin[1] * ss) if origin is not None else (anchor[0] * ss, anchor[1] * ss)

    zbuf = np.full((RH, RW), -1e9, dtype=np.float32)
    rbuf = np.zeros((RH, RW, 3), dtype=np.float32)
    ebuf = np.zeros((RH, RW, 3), dtype=np.float32)
    idbuf = np.full((RH, RW), -1, dtype=np.int32)

    cam_h = KEY_L + to_cam
    cam_h /= np.linalg.norm(cam_h)

    for fi, f in enumerate(faces):
        vw = f.verts @ R.T
        n = np.cross(vw[1] - vw[0], vw[2] - vw[0])
        nl = np.linalg.norm(n)
        if nl < 1e-10:
            continue
        n /= nl
        if float(np.dot(n, to_cam)) <= 0.0:     # 背面剔除
            continue
        sx = ox + s * vw[:, 0]
        sy = oy + s * (-vw[:, 1] * cosE + vw[:, 2] * sinE)
        dp = vw[:, 1] * sinE + vw[:, 2] * cosE

        x0f, y0f = float(sx.min()), float(sy.min())
        x1f, y1f = float(sx.max()), float(sy.max())
        x0 = max(0, int(math.floor(x0f)))
        x1 = min(RW - 1, int(math.ceil(x1f)))
        y0 = max(0, int(math.floor(y0f)))
        y1 = min(RH - 1, int(math.ceil(y1f)))
        if x1 < x0 or y1 < y0:
            continue

        pts = np.stack([sx, sy], axis=1).astype(np.float64)
        nv = len(pts)
        area = 0.0
        for i in range(nv):
            xa, ya = pts[i]
            xb, yb = pts[(i + 1) % nv]
            area += xa * yb - xb * ya
        if abs(area) < 1e-4:
            continue
        sgn = 1.0 if area > 0 else -1.0

        # 光照（面级常数 + 可选逐像素贴图）
        base = f.color
        spec_s, shin = MATS.get(f.mat, MATS["cloth"])
        textured = f.tex is not None
        diff = np.ones(3, dtype=np.float32)
        spec = np.zeros(3, dtype=np.float32)
        if f.emit <= 0 or textured:
            amb = np.array([0.86, 0.98, 1.08], dtype=np.float32) * (0.25 + 0.21 * (0.5 + 0.5 * n[1]))
            nd1 = max(float(np.dot(n, KEY_L)), 0.0)
            nd2 = max(float(np.dot(n, FILL_L)), 0.0)
            nd3 = max(float(np.dot(n, RIM_L)), 0.0)
            diff = (amb + KEY_C * (KEY_I * nd1) + FILL_C * (FILL_I * nd2) + RIM_C * (RIM_I * nd3)).astype(np.float32)
            ndh = max(float(np.dot(n, cam_h)), 0.0)
            sp = spec_s * (ndh ** shin) * (0.35 + 0.65 * nd1)
            tint = 0.55 * np.array([1.0, 0.97, 0.92], dtype=np.float32) + 0.45 * base
            spec = (tint * sp).astype(np.float32)

        xs = np.arange(x0, x1 + 1, dtype=np.float32) + 0.5
        ys = np.arange(y0, y1 + 1, dtype=np.float32) + 0.5
        X, Y = np.meshgrid(xs, ys)
        inside = np.ones(X.shape, dtype=bool)
        for i in range(nv):
            xa, ya = pts[i]
            xb, yb = pts[(i + 1) % nv]
            e = sgn * ((xb - xa) * (Y - ya) - (yb - ya) * (X - xa))
            inside &= e >= -0.04
        if not inside.any():
            continue

        A = np.stack([pts[:, 0], pts[:, 1], np.ones(nv)], axis=1)
        col_list = [dp, vw[:, 1]]
        if textured:
            col_list += [f.uvs[:, 0], f.uvs[:, 1]]
        rhs = np.stack(col_list, axis=1)
        try:
            coef = np.linalg.solve(A[:3], rhs[:3]) if nv == 3 else np.linalg.lstsq(A, rhs, rcond=None)[0]
        except np.linalg.LinAlgError:
            coef = np.linalg.lstsq(A, rhs, rcond=None)[0]
        dpx = (coef[0, 0] * X + coef[1, 0] * Y + coef[2, 0]).astype(np.float32)
        sub_z = zbuf[y0:y1 + 1, x0:x1 + 1]
        upd = inside & (dpx > sub_z)
        if not upd.any():
            continue

        wy = (coef[0, 1] * X + coef[1, 1] * Y + coef[2, 1]).astype(np.float32)
        if textured:
            upx = coef[0, 2] * X + coef[1, 2] * Y + coef[2, 2]
            vpx = coef[0, 3] * X + coef[1, 3] * Y + coef[2, 3]
            th, tw = f.tex.shape[:2]
            ti = np.clip((upx * tw).astype(np.int32), 0, tw - 1)
            tj = np.clip((vpx * th).astype(np.int32), 0, th - 1)
            base_px = f.tex[tj, ti]
            em_px = (f.tex_emit[tj, ti] * f.emit)[..., None]
            ao = (0.866 + 0.134 * np.clip(wy / ao_ref, 0.0, 1.0)).astype(np.float32)
            emw = np.clip(em_px[..., 0] * 2.2, 0.0, 1.0)
            cpx = (base_px * (diff[None, None, :] * ao[..., None])
                   + spec[None, None, :] * (1.0 - emw)[..., None]
                   + base_px * (em_px * emit_gain * 0.95)).astype(np.float32)
            ecol = (base_px * em_px * 1.08).astype(np.float32)
        elif f.emit > 0:
            lin = base * (0.24 + f.emit * emit_gain)
            cpx = np.broadcast_to(lin, X.shape + (3,)).copy()
            ecol = np.broadcast_to(base * f.emit * 1.05, X.shape + (3,)).copy()
        else:
            ao = (0.89 + 0.11 * np.clip(wy / ao_ref, 0.0, 1.0)).astype(np.float32)
            cpx = (base[None, None, :] * diff[None, None, :] * ao[..., None]
                   + spec[None, None, :]).astype(np.float32)
            ecol = np.zeros(X.shape + (3,), dtype=np.float32)

        sub_z[upd] = dpx[upd]
        sub_r = rbuf[y0:y1 + 1, x0:x1 + 1]
        sub_r[upd] = cpx[upd]
        sub_e = ebuf[y0:y1 + 1, x0:x1 + 1]
        sub_e[upd] = ecol[upd]
        sub_i = idbuf[y0:y1 + 1, x0:x1 + 1]
        sub_i[upd] = fi

    filled = idbuf >= 0
    sil = filled.astype(np.float32)
    seam_arr = np.array([f.seam for f in faces], dtype=np.float32)

    # ---- 泛光（线性空间） ----
    if ebuf.max() > 0:
        bl = 0.82 * gauss_blur(ebuf, 1.7 * ss) + 0.62 * gauss_blur(ebuf, 5.4 * ss)
        bl *= bloom_gain
    else:
        bl = np.zeros_like(ebuf)
    P = rbuf * sil[..., None] + bl
    Amax = np.clip(P.max(axis=2), 0.0, 1.0)
    A = np.where(filled, 1.0, Amax).astype(np.float32)
    straight = P / np.maximum(A, 1e-6)[..., None]
    srgb = _lin_to_srgb(straight).astype(np.float32)

    # ---- 面接缝 / 遮挡内描边 ----
    edge = np.zeros((RH, RW), dtype=np.float32)
    if inner_strength > 0 and filled.any():
        seam_map = np.zeros((RH, RW), dtype=np.float32)
        seam_map[filled] = seam_arr[np.clip(idbuf[filled], 0, len(seam_arr) - 1)]
        for axis in (0, 1):
            if axis == 1:
                sl = (slice(None), slice(None, -1)); sr = (slice(None), slice(1, None))
            else:
                sl = (slice(None, -1), slice(None)); sr = (slice(1, None), slice(None))
            f0, f1 = filled[sl], filled[sr]
            m = f0 & f1
            if not m.any():
                continue
            i0, i1 = idbuf[sl], idbuf[sr]
            d0, d1 = zbuf[sl], zbuf[sr]
            s0, s1 = seam_map[sl], seam_map[sr]
            dd = d0 - d1
            id_diff = (i0 != i1) & m
            jump = m & (np.abs(dd) > 0.085)
            soft = np.minimum(s0, s1)
            e_id = np.where(id_diff, np.where(soft > 0, 0.46, 0.16), 0.0)
            e_jump = np.where(jump, np.where(soft > 0, 0.80, 0.22), 0.0)
            e = np.maximum(e_id, e_jump).astype(np.float32)
            front0 = dd >= 0
            e0 = np.where(front0, e, 0.0)
            e1 = np.where(front0, 0.0, e)
            cur = edge[sl]
            cur[:] = np.maximum(cur, e0)
            cur = edge[sr]
            cur[:] = np.maximum(cur, e1)
        edge = max_filter(edge, 1)
        edge = np.clip(edge * inner_strength, 0.0, 0.9)
        srgb = srgb * (1.0 - 0.66 * edge[..., None]) + INK[None, None, :] * 0.66 * edge[..., None]

    # ---- 轮廓墨线 ----
    ring_a = np.zeros((RH, RW), dtype=np.float32)
    if outline_k > 0:
        k = max(1, int(round(outline_k * ss)))
        m8 = Image.fromarray((filled * 255).astype(np.uint8), mode="L")
        dil = np.asarray(m8.filter(ImageFilter.MaxFilter(2 * k + 1)), dtype=np.uint8) > 0
        ring = dil & ~filled
        ring_a = ring.astype(np.float32) * 0.96

    # ---- 接触阴影 ----
    sh_a = np.zeros((RH, RW), dtype=np.float32)
    if shadow:
        yy, xx = np.mgrid[0:RH, 0:RW].astype(np.float32)
        cx, cy = anchor[0] * ss, anchor[1] * ss - 2.0 * ss
        rx = shadow_rx * ss
        ry = max(6.0, shadow_rx * 0.29) * ss
        dx, dy = (xx - cx) / rx, (yy - cy) / ry
        r = np.sqrt(dx * dx + dy * dy)
        fall = np.clip(1.0 - r, 0.0, 1.0)
        fall = fall * fall * (3.0 - 2.0 * fall)
        core = np.clip(1.0 - r * 1.45, 0.0, 1.0) ** 1.6
        sh_a = np.clip(fall * shadow_peak + core * 0.20, 0.0, 0.80).astype(np.float32)

    # ---- 合成（预乘 alpha，sRGB 空间） ----
    sh_p = SHADOW_RGB[None, None, :] * sh_a[..., None]
    out_p = SHADOW_RGB[None, None, :] * sh_a[..., None]
    out_a = sh_a.copy()
    # outline over shadow
    inv = (1.0 - ring_a)
    out_p = INK[None, None, :] * ring_a[..., None] + out_p * inv[..., None]
    out_a = ring_a + out_a * inv
    # character over
    inv2 = (1.0 - A)
    char_p = srgb * A[..., None]
    out_p = char_p + out_p * inv2[..., None]
    out_a = A + out_a * inv2

    # ---- 缩小到最终尺寸 ----
    if ss != 1:
        rch = [_rot_premult(out_p[..., c], (W, H)) for c in range(3)]
        ach = _rot_premult(out_a, (W, H))
    else:
        rch = [out_p[..., c] for c in range(3)]
        ach = out_a
    a = np.clip(ach, 0.0, 1.0)
    rgb = np.stack([np.clip(c, 0.0, a) for c in rch], axis=-1) / np.maximum(a[..., None], 1e-6)
    rgb = np.clip(rgb, 0.0, 1.0)
    rgba = np.zeros((H, W, 4), dtype=np.uint8)
    rgba[..., :3] = np.round(rgb * 255.0).astype(np.uint8)
    rgba[..., 3] = np.round(a * 255.0).astype(np.uint8)
    rgba[rgba[..., 3] == 0, :3] = 0
    return Image.fromarray(rgba, mode="RGBA")


def render_bounds(faces: list[Face], scale: float = 1.0, elev: float = 40.0):
    """返回 8 方向在比例 1 下的投影信息（以脚底 y≈0 的顶点为锚），用于自动缩放与对齐检查。"""
    cosE, sinE = math.cos(math.radians(elev)), math.sin(math.radians(elev))
    allv = np.concatenate([f.verts for f in faces], axis=0)
    foot = allv[:, 1] <= 0.03
    if not foot.any():
        foot = np.ones(len(allv), dtype=bool)
    max_h = max_l = max_r = 0.0
    per = []
    for i in range(8):
        yaw = (2 - i) * 45.0
        Wv = allv @ rot_y(math.radians(yaw)).T
        sy = -Wv[:, 1] * cosE + Wv[:, 2] * sinE
        sx = Wv[:, 0]
        anchor_rel = float(sy[foot].max())
        above = anchor_rel - float(sy.min())
        below = float(sy.max()) - anchor_rel
        h = above + below
        max_h = max(max_h, h)
        max_l = max(max_l, float(-sx.min()))
        max_r = max(max_r, float(sx.max()))
        per.append((above, below, float(sx.min()), float(sx.max())))
    return max_h, max_l, max_r, per


# --------------------------------------------------------------------------- #
# Minecraft 体素角色（v2）：方形大头 + 长方体四肢 + 16×16 级像素贴图
# --------------------------------------------------------------------------- #

def build_survivor() -> Model:
    """夜班幸存者：橄榄/深青夹克 + 琥珀反光条 + 背包 + 头灯 + 手枪。"""
    m = Model()
    TEAL, TEAL_L, TEAL_D = "#236269", "#328188", "#17474d"
    OLIVE, OLIVE_L, OLIVE_D = "#66773f", "#889853", "#4a582f"
    AMBER, AMBER_L = "#f1a83e", "#ffd27a"
    PANTS, PANTS_L = "#2d3e3c", "#3e5451"
    BOOT, BOOT_L, SOLE = "#3d2e23", "#5e4833", "#1e1713"
    SKIN, SKIN_D = "#e8b183", "#c48f63"
    HAIR, HAIR_L = "#3a2f24", "#503f2d"
    BEANIE, BEANIE_L = "#3a4733", "#4d5d3c"
    PACK, PACK_L, PACK_D = "#826e42", "#a38d57", "#57472b"
    STEEL, STEEL_L, STEEL_D = "#aab5b1", "#dde3df", "#4c5653"
    LEATHER, HEM, KNEE = "#2e2b21", "#1a2422", "#59683a"

    # ---------------- 头部（8×8 像素脸） ----------------
    hp = {"K": BEANIE, "k": BEANIE_L, "H": HAIR, "h": HAIR_L, "S": SKIN, "s": SKIN_D,
          "W": "#f6efde", "E": "#221b16", "B": "#33291f", "N": SKIN_D, "G": "#836c4c",
          "M": "#4c3025", "R": "#d99e70"}
    face_f = pix([
        "KKKKKKKK",
        "KkKKkKKK",
        "HHHHHHHH",
        "SSSSSSSS",
        "SBBSSBBS",
        "SWESSEWS",
        "SSSNNSSS",
        "GGGMMGGG",
    ], hp)
    face_s = pix([
        "KKKKKKKK",
        "KkKKkKKK",
        "HHHHHHHH",
        "HHhHHHHH",
        "HHSSSHHH",
        "HHSSSHHH",
        "HHHSSHHH",
        "SSSSSSSS",
    ], hp)
    face_b = pix([
        "KKKKKKKK",
        "KkKKkKKK",
        "HHHHHHHH",
        "HHhHHHHh",
        "HHHHHHHH",
        "HHhHHHHH",
        "HHHHHhHH",
        "sSSSSSSs",
    ], hp)
    beanie_top = pix([
        "KKkKKkKK", "KkKKkKKk", "KKkKKkKK", "KkKKkKKk",
        "KKkKKkKK", "KkKKkKKk", "KKkKKkKK", "kkkkkkkk",
    ], hp)
    face_bot = gen_tex(SKIN_D, 8, 8, "skin", seed=5)
    m.vbox((0, 2.10, 0), (0.60, 0.60, 0.60), style="skin", seed=11, faces={
        "+z": face_f, "-z": face_b, "+x": face_s, "-x": face_s, "+y": beanie_top, "-y": face_bot})
    # 毛线帽翻边（粗像素针织）
    cuff_side = pix(["KkKKkKKk", "kKKkKKkK"], hp)
    m.vbox((0, 2.365, 0), (0.655, 0.10, 0.655), style="cloth", seed=12, faces={
        "+z": cuff_side, "-z": cuff_side, "+x": cuff_side, "-x": cuff_side,
        "+y": beanie_top, "-y": gen_tex(HEM, 8, 8, "cloth", seed=13)})
    # 头灯（3D 像素方块）
    m.vbox((0, 2.36, 0.345), (0.24, 0.13, 0.085), color="#2b302d", style="metal", seed=14)
    m.vbox((0, 2.36, 0.395), (0.14, 0.082, 0.035), color="#ffe0a0", style="glow", emit=1.0, seed=15,
           faces={k: gen_tex("#ffe0a0", 2, 1, "glow", seed=15, emit=1.0) for k in ("+z", "-z", "+x", "-x", "+y", "-y")})

    # ---------------- 躯干（8×12 像素贴图） ----------------
    tp = {"T": TEAL, "t": TEAL_L, "d": TEAL_D, "O": OLIVE, "o": OLIVE_L, "u": OLIVE_D,
          "A": (AMBER, 0.09), "a": (AMBER_L, 0.13), "Z": "#122e32", "P": "#1a4c51",
          "K": HEM, "W": PACK_L}
    torso_f = pix([
        "OOTTTTOO",
        "OoTTTTOO",
        "OOTtZtOO",
        "OOTtZtOO",
        "OOTtZtOO",
        "AaAAAAaA",
        "AaAAAAaA",
        "tTTTTTTt",
        "TPPTTPPT",
        "TPPTTPPT",
        "dTTTTTTd",
        "KKdTTdKK",
    ], tp)
    torso_b = pix([
        "OOTTTTOO",
        "OoTTTTOO",
        "tTTTTTTt",
        "TTtTTtTT",
        "TTTTTTTT",
        "AaAAAAaA",
        "AaAAAAaA",
        "TTTTTTTT",
        "tTTTTTTt",
        "TTTTTTTT",
        "dTTTTTTd",
        "KKdTTdKK",
    ], tp)
    torso_s = pix([
        "OOTT", "OoTT", "TTtT", "TTTT", "tTTT", "AaAA", "AaAA", "TTTT", "TPPT", "TPPT", "dTTd", "KKKK",
    ], tp)
    m.vbox((0, 1.35, 0), (0.60, 0.90, 0.30), style="cloth", seed=21, faces={
        "+z": torso_f, "-z": torso_b, "+x": torso_s, "-x": torso_s,
        "+y": gen_tex(OLIVE, 8, 4, "cloth", seed=22), "-y": gen_tex(HEM, 8, 4, "cloth", seed=23)})
    # 腰带 + 带扣 + 侧包/工具罐
    m.vbox((0, 1.02, 0), (0.63, 0.10, 0.33), color=LEATHER, style="leather", seed=24)
    m.vbox((0, 1.02, 0.176), (0.11, 0.085, 0.035), color=AMBER, style="metal", emit=0.12, seed=25)
    m.vbox((0.36, 0.985, 0.07), (0.15, 0.19, 0.17), color=PACK_D, style="leather", seed=26,
           bands=[(0, 1, PACK, 0.0), (1, 2, PACK_L, 0.0)])
    m.vbox((-0.37, 1.0, 0.03), (0.12, 0.17, 0.14), color="#3f4b47", style="metal", seed=27,
           bands=[(0, 1, "#6f7c76", 0.0)])

    # ---------------- 背包（6×8 像素 + 睡垫卷 + 肩带） ----------------
    kp = {"L": PACK_L, "l": "#b9a36b", "P": PACK, "p": "#917c4c", "D": PACK_D, "d": "#3e3220",
          "A": (AMBER, 0.09), "a": (AMBER_L, 0.13)}
    pack_back = pix([
        "LLLLLL",
        "LlLLlL",
        "PPPPPP",
        "PAaaAP",
        "PAaaAP",
        "PPpPPP",
        "DDDDDD",
        "dDDDDd",
    ], kp)
    pack_side = pix(["LLL", "LLL", "PPP", "AAa", "AAa", "PPP", "DDD", "ddd"], kp)
    m.vbox((0, 1.50, -0.285), (0.45, 0.60, 0.27), style="cloth", seed=31, faces={
        "+z": gen_tex(PACK_D, 6, 8, "cloth", seed=32), "-z": pack_back,
        "+x": pack_side, "-x": pack_side,
        "+y": gen_tex(PACK_L, 6, 3, "cloth", seed=33), "-y": gen_tex(PACK_D, 6, 3, "cloth", seed=34)})
    # 睡垫卷
    roll_pal = {"T": "#2f7d82", "t": "#46a3a6", "A": (AMBER, 0.14), "d": "#1c4f53"}
    roll_tex = pix(["tTATtTA", "TTATtAT"], roll_pal)
    roll_top = pix(["tTTTtTT", "TtTTTtT", "TTtTTtT", "tTTTtTT"], roll_pal)
    m.vbox((0, 1.90, -0.31), (0.51, 0.16, 0.27), style="cloth", seed=35, faces={
        "+z": roll_tex, "-z": roll_tex, "+x": roll_tex, "-x": roll_tex,
        "+y": roll_top, "-y": gen_tex("#1c4f53", 7, 3, "cloth", seed=36)})
    # 双肩带
    for sx in (1, -1):
        m.vbox((0.19 * sx, 1.735, 0.163), (0.065, 0.28, 0.03), color=LEATHER, style="leather", seed=37 + sx)
        m.vbox((0.19 * sx, 1.815, 0.02), (0.065, 0.045, 0.36), color=LEATHER, style="leather", seed=39 + sx)
        m.vbox((0.19 * sx, 1.735, -0.16), (0.065, 0.26, 0.03), color=LEATHER, style="leather", seed=41 + sx)

    # ---------------- 手臂（4×12 长方体） ----------------
    ap = {"O": OLIVE, "o": OLIVE_L, "T": TEAL, "t": TEAL_L, "d": TEAL_D,
          "A": (AMBER, 0.09), "a": (AMBER_L, 0.13), "S": SKIN, "s": SKIN_D}
    arm_tex = pix([
        "OOoO", "OOoO", "TTtT", "TtTT", "TTTT", "tTTT",
        "AaAA", "AaAA", "TTTT", "dTTd", "SssS", "SSsS",
    ], ap)
    arm_top = gen_tex(OLIVE, 4, 4, "cloth", seed=51)
    arm_bot = gen_tex(SKIN_D, 4, 4, "skin", seed=52)
    arm_faces = {"+z": arm_tex, "-z": arm_tex, "+x": arm_tex, "-x": arm_tex, "+y": arm_top, "-y": arm_bot}

    # 左臂自然垂摆
    m.push(pos=(-0.45, 1.80, 0.0), rot=(-12, 0, -5))
    m.vbox((0, -0.45, 0), (0.30, 0.90, 0.30), style="cloth", seed=53, faces=arm_faces)
    m.pop()

    # 右臂持枪前伸（约 -48° 斜下前指）
    m.push(pos=(0.45, 1.80, 0.02), rot=(-48, 0, 0))
    m.vbox((0, -0.45, 0), (0.30, 0.90, 0.30), style="cloth", seed=53, faces=arm_faces)
    # 手枪（沿手臂 -y 方向为枪口）
    gp = {"s": STEEL, "S": STEEL_L, "d": STEEL_D, "A": (AMBER, 0.2), "a": (AMBER_L, 0.3), "g": "#3b352a"}
    gun_side = pix([
        "sss", "sSs", "sss", "sss", "sAs", "sss", "dsd", "sss", "dss",
    ], gp)
    gun_top = pix(["sssS", "sSss", "sssA", "ssss", "dsdd"], gp)
    gun_end = pix(["sds", "sds"], gp)
    gun_pal = {"s": "#8b9793", "S": "#cfd7d2", "d": "#3c4542", "g": "#332c23", "A": (AMBER, 0.2)}
    gun_s2 = pix(["dsd", "sSs", "sss", "sss", "sAs", "sss", "dsd", "sss", "dss"], gun_pal)
    m.vbox((0, -1.05, 0.035), (0.17, 0.50, 0.16), style="steel", seed=61, faces={
        "+x": gun_s2, "-x": gun_s2, "+y": gun_top, "-y": gen_tex("#3c4542", 2, 6, "steel", seed=62),
        "+z": gun_end, "-z": gen_tex("#3c4542", 2, 6, "steel", seed=63)})
    m.vbox((0, -1.335, 0.035), (0.115, 0.09, 0.11), color="#333b39", style="metal", seed=64)
    m.vbox((0, -1.39, 0.035), (0.07, 0.035, 0.07), color="#ffd98a", style="glow", emit=1.0, seed=65)
    m.vbox((0, -0.905, -0.105), (0.145, 0.17, 0.15), color="#3a3025", style="leather", seed=66)   # 握把
    m.vbox((0, -1.13, -0.075), (0.115, 0.18, 0.09), color="#333b39", style="metal", seed=67)      # 枪灯
    m.vbox((0, -1.235, -0.075), (0.085, 0.04, 0.07), color="#ffe0a0", style="glow", emit=1.0, seed=68)
    m.vbox((0, -0.84, 0.135), (0.055, 0.07, 0.05), color="#2b3230", style="metal", seed=69)       # 照门
    m.pop()

    # ---------------- 双腿（4×12 长方体，微错步） ----------------
    lp = {"P": PANTS, "p": PANTS_L, "K": KNEE, "k": OLIVE_L, "B": BOOT, "b": BOOT_L, "D": SOLE, "d": "#2a211b"}
    leg_f = pix([
        "PpPP", "PPPP", "pPPP", "PPPP", "PPpP", "KKKK", "KkKK", "PPPP", "pPPP", "BBBB", "BbBB", "DDDD",
    ], lp)
    leg_b = pix([
        "PPPP", "pPPP", "PPPP", "PPpP", "PPPP", "KKKK", "KKkK", "PPPP", "pPPP", "BBBB", "BBdB", "DDDD",
    ], lp)
    leg_s = pix([
        "PPPP", "pPPP", "PPPP", "PPPP", "pPPP", "KKKK", "KkKK", "PPPP", "PPPP", "BBBB", "BBbB", "DDDD",
    ], lp)
    for sx, fz, sd in ((1, 0.045, 71), (-1, -0.045, 75)):
        m.vbox((0.154 * sx, 0.45, fz), (0.30, 0.90, 0.30), style="cloth", seed=sd, faces={
            "+z": leg_f, "-z": leg_b, "+x": leg_s, "-x": leg_s,
            "+y": gen_tex(PANTS, 4, 4, "cloth", seed=sd + 1), "-y": gen_tex(SOLE, 4, 4, "rubber", seed=sd + 2)})
    return m


# --------------------------------------------------------------------------- #
# Minecraft 体素角色：泄漏感染者 WALKER
# --------------------------------------------------------------------------- #

def build_walker() -> Model:
    """泄漏感染者：灰绿工装 + 脏黄反光背心 + 歪斜安全帽 + 荧光眼 + 前伸双臂 + 泄漏罐。"""
    m = Model()
    SUIT, SUIT_L, SUIT_D = "#6f7c5d", "#8a9776", "#4d5941"
    VEST, VEST_L = "#c6c64c", "#e4e070"
    REF, REF_L = "#f2efc0", "#fffbd6"
    HAT, HAT_L, HAT_D = "#e6b738", "#ffe07a", "#a87d24"
    SKIN, SKIN_D = "#9faa84", "#7c886b"
    LIME, LIME_L = "#c8ff4a", "#edffa0"
    BOOT, BOOT_L, SOLE = "#2b3029", "#40483c", "#151815"
    METAL, METAL_D, RUST = "#6b7a6c", "#3e4a40", "#9a6234"
    CLOTH, DIRT, DARK, LEATHER = "#d2caa8", "#6b5f36", "#2e3325", "#3a3527"

    # ---------------- 双腿（右腿撕裂露感染组织） ----------------
    lp = {"S": SUIT, "s": SUIT_L, "d": SUIT_D, "B": BOOT, "b": BOOT_L, "D": SOLE,
          "K": SKIN, "k": SKIN_D, "L": (LIME, 0.85), "M": (LIME_L, 1.0), "W": DIRT}
    leg_torn_f = pix([
        "SSsS", "SsSS", "SSSS", "sSSS", "SSsS", "WsSS", "SSsS", "KLLK", "KKKK", "BBBB", "BbBB", "DDDD",
    ], lp)
    leg_torn_s = pix([
        "SsSS", "SSsS", "sSSS", "SSSS", "SsSS", "sSWs", "sSSS", "KMKK", "KKKK", "BBBB", "BbBB", "DDDD",
    ], lp)
    leg_torn_b = pix([
        "SSsS", "SsSS", "sSSS", "SSSS", "SSsS", "sSSS", "SSsS", "KKKK", "kKKK", "BBBB", "BBdB", "DDDD",
    ], lp)
    leg_norm_f = pix([
        "SSsS", "SsSS", "sSSS", "SSSS", "SsSS", "SSsS", "sSSS", "SSSS", "SSsS", "BBBB", "BbBB", "DDDD",
    ], lp)
    leg_norm_b = pix([
        "SSsS", "SsSS", "SSSS", "sSSS", "SSsS", "sSSS", "SSsS", "sSSS", "SSSS", "BBBB", "BBdB", "DDDD",
    ], lp)
    for sx, fz, sd in ((1, 0.05, 101), (-1, -0.05, 105)):
        m.vbox((0.154 * sx, 0.45, fz), (0.30, 0.90, 0.30), style="cloth", seed=sd, faces={
            "+z": leg_torn_f if sx > 0 else leg_norm_f,
            "-z": leg_torn_b if sx > 0 else leg_norm_b,
            "+x": leg_torn_s if sx > 0 else leg_norm_f,
            "-x": leg_norm_f,
            "+y": gen_tex(SUIT, 4, 4, "cloth", seed=sd + 1),
            "-y": gen_tex(SOLE, 4, 4, "rubber", seed=sd + 2)})

    # ---------------- 躯干（前倾 8°，高可视背心） ----------------
    m.push(pos=(0, 0.90, 0), rot=(8, 0, 2))
    vp = {"V": VEST, "v": VEST_L, "S": SUIT, "s": SUIT_L, "R": (REF, 0.10), "r": (REF_L, 0.14),
          "D": DIRT, "K": DARK, "d": SUIT_D}
    torso_f = pix([
        "SVVVVVVS",
        "SVRVVRVS",
        "SVRVVRVS",
        "SVRDVRVS",
        "SVRVVRVS",
        "SvRVVvRS",
        "SvVVVVvS",
        "SvDVVvDS",
        "SRRRRRRS",
        "SvVVVVvS",
        "SDvVVvDS",
        "KKDDDDKK",
    ], vp)
    torso_b = pix([
        "SVVVVVVS",
        "SVvVVvVS",
        "SVRVVRVS",
        "SVRVVRVS",
        "SvRVVvRS",
        "SVRVVRVS",
        "SvVVVVvS",
        "SVVVVVVS",
        "SRRRRRRS",
        "SvDVVvVS",
        "SDvVVvDS",
        "KKDDDDKK",
    ], vp)
    torso_s = pix([
        "SVVS", "SVVS", "VvVV", "VVVV", "VRRV", "VVVV", "vVVv", "VVVV", "RRRR", "VvVV", "DVVD", "KKKK",
    ], vp)
    m.vbox((0, 0.45, 0), (0.60, 0.90, 0.30), style="cloth", seed=111, faces={
        "+z": torso_f, "-z": torso_b, "+x": torso_s, "-x": torso_s,
        "+y": gen_tex(SUIT, 8, 4, "cloth", seed=112), "-y": gen_tex(DARK, 8, 4, "cloth", seed=113)})
    # 腰带 + 发光样本瓶 + 工具包
    m.vbox((0, 0.055, 0), (0.64, 0.10, 0.34), color=LEATHER, style="leather", seed=114)
    m.vbox((0, 0.055, 0.176), (0.10, 0.075, 0.035), color=METAL, style="metal", seed=115)
    m.vbox((0.365, 0.02, 0.11), (0.10, 0.20, 0.13), color=LIME, style="glow", emit=0.85, seed=116)
    m.vbox((0.365, 0.14, 0.11), (0.12, 0.05, 0.15), color=METAL_D, style="metal", seed=117)
    m.vbox((-0.365, 0.04, 0.06), (0.14, 0.18, 0.17), color=RUST, style="leather", seed=118,
           bands=[(0, 1, "#c27a3e", 0.0)])

    # ---------------- 头部（8×8 像素病容 + 歪安全帽） ----------------
    hp = {"S": SKIN, "s": SKIN_D, "G": "#4c553a", "g": "#697352", "D": "#343c2a",
          "e": (LIME_L, 1.0), "E": (LIME, 0.95), "M": "#2b2018", "T": "#d8d2b0", "L": "#bcc6a0"}
    face_f = pix([
        "GGGGGGGG",
        "GgGGGGgG",
        "SSSSSSSS",
        "SDDSSDDS",
        "SEESSEES",
        "SsSSSSsS",
        "SMMTTMMS",
        "sSMMMMSs",
    ], hp)
    face_s = pix([
        "GGGGGGGG",
        "GGgGGGGG",
        "GGGGGGGG",
        "GGGSSGGG",
        "GGGSSGGG",
        "GGGSsGGG",
        "GGSSSSGG",
        "SSSSSSSS",
    ], hp)
    face_b = pix([
        "GGGGGGGG",
        "GGgGGGGG",
        "GGGGGGGG",
        "GGgGGGGG",
        "GGGGGGGG",
        "GGGGgGGG",
        "GGGGGGGG",
        "sSSSSSSs",
    ], hp)
    head_top = gen_tex("#4c553a", 8, 8, "cloth", seed=121)
    head_bot = gen_tex(SKIN_D, 8, 8, "skin", seed=122)
    m.vbox((0, 1.20, 0.02), (0.60, 0.60, 0.60), style="skin", seed=123, faces={
        "+z": face_f, "-z": face_b, "+x": face_s, "-x": face_s, "+y": head_top, "-y": head_bot})
    # 嘴角垂落的荧光涎液（小方块）
    m.vbox((0.04, 1.065, 0.337), (0.055, 0.085, 0.04), color=LIME, style="glow", emit=0.9, seed=124)
    # 歪斜的像素安全帽（阶梯方块，低矮贴合头顶）
    m.push(pos=(0, 1.565, 0.02), rot=(5, 0, -11))
    hat_pal = {"Y": HAT, "y": HAT_L, "d": HAT_D}
    hat_crown_tex = pix(["yYYYYYy", "YYyYYYY", "YyYYYyY"], hat_pal)
    hat_brim_tex = pix(["yYYYYYYy"], hat_pal)
    hat_top = pix(["YYyYYYY", "YyYYyYY", "YYYyYYY", "yYYYYYy", "YYyYYYY", "YYYYyYY", "yYYYYYy"], hat_pal)
    m.vbox((0, 0.015, 0.0), (0.56, 0.14, 0.56), style="metal", seed=125, faces={
        "+z": hat_crown_tex, "-z": hat_crown_tex, "+x": hat_crown_tex, "-x": hat_crown_tex,
        "+y": hat_top, "-y": gen_tex(HAT_D, 7, 7, "metal", seed=126)})
    m.vbox((0, 0.105, 0.0), (0.15, 0.065, 0.58), color=HAT_L, style="metal", seed=127)
    m.vbox((0, -0.045, 0.045), (0.70, 0.065, 0.74), style="metal", seed=128, faces={
        "+z": hat_brim_tex, "-z": hat_brim_tex, "+x": hat_brim_tex, "-x": hat_brim_tex,
        "+y": gen_tex(HAT_L, 9, 9, "metal", seed=129), "-y": gen_tex(HAT_D, 9, 9, "metal", seed=130)})
    m.vbox((0, 0.03, 0.288), (0.26, 0.06, 0.03), color="#3b3a24", style="leather", seed=131)     # 帽前贴纸/污带
    m.vbox((0.265, 0.0, 0.20), (0.05, 0.07, 0.11), color=LIME, style="glow", emit=0.6, seed=132)
    m.vbox((-0.20, 0.04, 0.282), (0.08, 0.045, 0.03), color=LIME, style="glow", emit=0.55, seed=133)
    m.pop()

    # ---------------- 双臂前伸（经典僵尸爪） ----------------
    ap = {"S": SUIT, "s": SUIT_L, "d": SUIT_D, "R": (REF, 0.10), "r": (REF_L, 0.14),
          "K": SKIN, "k": SKIN_D, "L": (LIME, 0.8), "M": (LIME_L, 1.0)}
    arm_tex = pix([
        "SSsS", "SsSS", "SSSS", "RrRR", "RrRR", "sSSS", "SSsS", "dSSd", "kKKk", "KLKk", "kKKk", "KKKK",
    ], ap)
    arm_top = gen_tex(SUIT, 4, 4, "cloth", seed=141)
    arm_bot = gen_tex(SKIN_D, 4, 4, "skin", seed=142)
    arm_faces = {"+z": arm_tex, "-z": arm_tex, "+x": arm_tex, "-x": arm_tex, "+y": arm_top, "-y": arm_bot}
    hand_tex = gen_tex(SKIN, 2, 2, "skin", seed=143)

    def walker_arm(sx: int, rx: float, rz: float):
        m.push(pos=(0.45 * sx, 0.90, 0.01), rot=(rx, 0, rz))
        m.vbox((0, -0.45, 0), (0.30, 0.90, 0.30), style="cloth", seed=144, faces=arm_faces)
        # 张开的三根方块手指 + 拇指
        for fx in (-0.09, 0.0, 0.09):
            m.vbox((fx, -0.965, -0.02), (0.075, 0.15, 0.11), color=SKIN, style="skin", seed=145 + int(fx * 100))
        m.vbox((0.155, -0.79, 0.0), (0.07, 0.13, 0.11), color=SKIN_D, style="skin", seed=148)
        m.vbox((0.11, -0.78, 0.125), (0.055, 0.09, 0.055), color=LIME, style="glow", emit=0.75, seed=149)
        m.pop()

    walker_arm(1, -80, 5)
    walker_arm(-1, -68, -6)

    # ---------------- 背部泄漏罐 + 软管 ----------------
    cp = {"m": METAL, "d": METAL_D, "L": (LIME, 0.85), "l": (LIME_L, 1.0), "R": RUST, "p": "#c27a3e"}
    tank_back = pix([
        "mmdm",
        "mddm",
        "mLLm",
        "mLlm",
        "mLLm",
        "mddm",
        "mpRm",
    ], cp)
    tank_side = pix(["mmd", "mdd", "mLL", "mLl", "mLL", "mdd", "mRm"], cp)
    m.vbox((-0.10, 0.50, -0.34), (0.30, 0.52, 0.22), style="metal", seed=151, faces={
        "+z": gen_tex(METAL_D, 4, 7, "metal", seed=152), "-z": tank_back,
        "+x": tank_side, "-x": tank_side,
        "+y": gen_tex(METAL, 4, 3, "metal", seed=153), "-y": gen_tex(METAL_D, 4, 3, "metal", seed=154)})
    m.vbox((-0.10, 0.795, -0.34), (0.13, 0.07, 0.13), color=METAL_D, style="metal", seed=155)
    m.vbox((0.0, 0.855, -0.25), (0.09, 0.07, 0.14), color=DARK, style="rubber", seed=156)
    m.vbox((0.10, 0.885, -0.15), (0.09, 0.07, 0.12), color=DARK, style="rubber", seed=157)
    # 斜跨固定带
    m.vbox((0.0, 0.55, -0.165), (0.66, 0.07, 0.025), color=LEATHER, style="leather", seed=158, rot=(0, 0, 28))

    m.pop()   # 躯干
    return m


# --------------------------------------------------------------------------- #
# Minecraft 体素角色：裂爪猎手 HUNTER
# --------------------------------------------------------------------------- #

def build_hunter() -> Model:
    """裂爪猎手：紫红瘦长体素 + 品红发光眼 + 双前肢巨型方块镰爪 + 骨刺。"""
    m = Model()
    PLUM_D, PLUM, PLUM_L = "#33193f", "#4f245f", "#6d3282"
    MAG, MAG_D, MAG_L = "#d63a8a", "#8f2c66", "#ff6cc4"
    CLAW, CLAW_D, CLAW_TIP = "#f2cde6", "#c58cb8", "#ff9ae0"
    CLOTH, CLOTH_D = "#5a1f52", "#391436"
    EYE = "#ff5fd0"
    RE = 0.16

    # ---------------- 双腿（细长 + 趾爪） ----------------
    lp = {"P": PLUM, "p": PLUM_L, "d": PLUM_D, "M": MAG_D, "m": (MAG, 0.2),
          "C": CLAW_D, "c": CLAW, "K": "#241030", "D": "#1a0c22"}
    leg_f = pix([
        "PpPP", "PPPP", "pPPP", "PPPP", "PPpP", "MMmM", "PpPP", "dPPd", "dPPP", "KDDK", "KccK", "DccD",
    ], lp)
    leg_b = pix([
        "PPpP", "PPPP", "pPPP", "PPPP", "PpPP", "MMmM", "PPPd", "dPPd", "dPPP", "KDDK", "KDDK", "DDDD",
    ], lp)
    leg_s = pix([
        "PPpP", "pPPP", "PPPP", "pPPP", "PPPP", "MMmM", "PPpP", "dPPd", "dPPP", "KDDK", "KccK", "DDDD",
    ], lp)
    for sx, fz, sd in ((1, 0.06, 201), (-1, -0.06, 205)):
        m.vbox((0.154 * sx, 0.45, fz), (0.30, 0.90, 0.30), style="cloth", seed=sd, faces={
            "+z": leg_f, "-z": leg_b, "+x": leg_s, "-x": leg_s,
            "+y": gen_tex(PLUM, 4, 4, "cloth", seed=sd + 1),
            "-y": gen_tex("#1a0c22", 4, 4, "rubber", seed=sd + 2)})
        # 趾爪（方块）与踵刺
        for dx in (-0.095, 0.0, 0.095):
            m.vbox((0.154 * sx + dx, 0.045, fz + 0.235), (0.075, 0.085, 0.15),
                   color=CLAW, style="bone", seed=210 + int(dx * 100) + sd, bands=[(0, 1, "#fff0fa", 0.0)])
        m.vbox((0.154 * sx, 0.11, fz - 0.20), (0.11, 0.13, 0.13), color=CLAW_D, style="bone", seed=211 + sd, rot=(-22, 0, 0))

    # ---------------- 躯干（前倾 10°） ----------------
    m.push(pos=(0, 0.90, 0), rot=(10, 0, 0))
    tp = {"P": PLUM, "p": PLUM_L, "d": PLUM_D, "M": MAG_D, "m": (MAG, 0.22), "E": (EYE, 0.9),
          "K": "#1a0c22", "R": (MAG_L, 0.35)}
    torso_f = pix([
        "pPPPPPPp",
        "PPPPPPPP",
        "PppPPppP",
        "PMpPPpMP",
        "PpPEEPpP",
        "PpPEEPpP",
        "PMpPPpMP",
        "PppPPppP",
        "PPPMMPPP",
        "PPPPPPPP",
        "dPPPPPPd",
        "KdPPPPdK",
    ], tp)
    torso_b = pix([
        "pPPPPPPp",
        "PPPPPPPP",
        "PPPpPpPP",
        "PPPMpPPP",
        "PPPpPpPP",
        "PPPMpPPP",
        "PPPpPpPP",
        "PPPPPPPP",
        "dPPMMPPd",
        "dPPPPPPd",
        "dPPPPPPd",
        "KdPPPPdK",
    ], tp)
    torso_s = pix([
        "pPPd", "PPpP", "PPPP", "PMpP", "PPPP", "PpPP", "PPPP", "PMpP", "PPPP", "dPPP", "dPPd", "KdPK",
    ], tp)
    m.vbox((0, 0.45, 0), (0.60, 0.90, 0.30), style="cloth", seed=221, faces={
        "+z": torso_f, "-z": torso_b, "+x": torso_s, "-x": torso_s,
        "+y": gen_tex(PLUM_L, 8, 4, "cloth", seed=222), "-y": gen_tex("#1a0c22", 8, 4, "cloth", seed=223)})
    # 腰带 + 腰扣魔晶 + 破布腰布（前/后/侧）
    m.vbox((0, 0.045, 0), (0.64, 0.10, 0.34), color="#2a1436", style="leather", seed=224,
           bands=[(0, 1, MAG_D, 0.1)])
    m.vbox((0, 0.045, 0.177), (0.09, 0.07, 0.035), color=MAG_L, style="glow", emit=0.85, seed=225)
    cl = {"C": CLOTH, "c": "#7a2b6c", "D": CLOTH_D, "M": MAG_D}
    cloth_f = pix(["cCCC", "CCCC", "MCCC", "CCCC", "CCMC", "CDCC", "DDCD", "DDDD"], cl)
    cloth_b = pix(["CCCC", "cCCC", "CCMC", "CCCC", "CMCC", "CCCD", "DCDC", "DDDD"], cl)
    m.vbox((0, -0.08, 0.185), (0.22, 0.32, 0.05), style="cloth", seed=226, faces={
        "+z": cloth_f, "-z": cloth_b, "+x": cloth_f, "-x": cloth_f,
        "+y": gen_tex(CLOTH, 3, 3, "cloth", seed=227), "-y": gen_tex(CLOTH_D, 3, 3, "cloth", seed=228)})
    m.vbox((-0.15, -0.12, -0.185), (0.17, 0.44, 0.05), style="cloth", seed=229, faces={
        "+z": cloth_f, "-z": cloth_b, "+x": cloth_f, "-x": cloth_f,
        "+y": gen_tex(CLOTH_D, 3, 3, "cloth", seed=230), "-y": gen_tex(CLOTH_D, 3, 3, "cloth", seed=231)})
    m.vbox((0.15, -0.06, -0.185), (0.15, 0.36, 0.05), style="cloth", seed=232, faces={
        "+z": cloth_f, "-z": cloth_b, "+x": cloth_f, "-x": cloth_f,
        "+y": gen_tex(CLOTH, 3, 3, "cloth", seed=233), "-y": gen_tex(CLOTH_D, 3, 3, "cloth", seed=234)})

    # 肩甲（紫红方块 + 骨刺）
    sp = {"P": PLUM_L, "p": PLUM, "M": MAG_D, "m": (MAG, 0.25), "C": CLAW_D, "c": CLAW}
    pad_tex = pix(["PPMP", "PpPP", "MPPM", "PPPp"], sp)
    for sx in (1, -1):
        m.vbox((0.47 * sx, 0.905, 0.02), (0.30, 0.15, 0.42), style="metal", seed=235 + sx, faces={
            "+z": pad_tex, "-z": pad_tex, "+x": pad_tex, "-x": pad_tex,
            "+y": gen_tex(MAG_D, 4, 6, "metal", seed=237 + sx), "-y": gen_tex(PLUM_D, 4, 6, "metal", seed=239 + sx)})
        # 阶梯骨刺（向外上方）
        m.vbox((0.60 * sx, 1.03, -0.02), (0.14, 0.24, 0.16), color=CLAW_D, style="bone", seed=241 + sx,
               rot=(0, 0, -28 * sx), bands=[(0, 1, "#fff0fa", 0.0)])
        m.vbox((0.73 * sx, 1.19, -0.05), (0.10, 0.20, 0.12), color=CLAW, style="bone", seed=243 + sx,
               rot=(0, 0, -36 * sx), bands=[(0, 1, CLAW_TIP, 0.2)])
        m.vbox((0.50 * sx, 1.00, -0.20), (0.12, 0.20, 0.13), color=PLUM_L, style="metal", seed=245 + sx,
               rot=(-20, 0, -18 * sx), bands=[(0, 1, MAG, 0.2)])
    # 背脊骨刺
    for k, (yy, zz, ss) in enumerate(((0.76, -0.21, 0.16), (0.58, -0.20, 0.14), (0.40, -0.19, 0.12))):
        m.vbox((0, yy, zz), (ss, ss, ss + 0.02), color=CLAW_D if k else CLAW, style="bone", seed=247 + k,
               rot=(-26, 0, 0), bands=[(0, 1, CLAW_TIP, 0.15)])

    # ---------------- 头部（8×8 像素脸 + 后掠头冠/耳鳍） ----------------
    m.push(pos=(0, 1.20, 0.05), rot=(-7, 0, 0))
    hp = {"P": PLUM, "p": PLUM_L, "d": PLUM_D, "K": "#1a0c22", "E": (EYE, 1.0), "e": (MAG_L, 1.0),
          "F": "#f8e8f4", "M": "#2a0f2a", "m": (MAG, 0.25)}
    face_f = pix([
        "pPPPPPPp",
        "PPPPPPPP",
        "PPpPPPpP",
        "PKKPPKKP",
        "PEEPPEEP",
        "PpPPPPpP",
        "PMFMMFMP",
        "pMMMMMMp",
    ], hp)
    face_s = pix([
        "pPPPPPPp",
        "PPPPPPPP",
        "PPpPPmPP",
        "PPPPpPPP",
        "PPPmPPPP",
        "PPpPPPPp",
        "PPPPPPPp",
        "dPPPPPPd",
    ], hp)
    face_b = pix([
        "pPPPPPPp",
        "PPPPPPPP",
        "PPPmPPPP",
        "PPmPPmPP",
        "PPPPPPPP",
        "PPPmPPPP",
        "PPpPPPpP",
        "dPPPPPPd",
    ], hp)
    m.vbox((0, 0, 0), (0.60, 0.60, 0.60), style="cloth", seed=251, faces={
        "+z": face_f, "-z": face_b, "+x": face_s, "-x": face_s,
        "+y": gen_tex(PLUM_L, 8, 8, "cloth", seed=252), "-y": gen_tex("#1a0c22", 8, 8, "cloth", seed=253)})
    # 后掠头冠（三阶方块）与侧耳鳍
    crest_pal = {"P": PLUM_L, "p": PLUM, "M": MAG_D, "m": (MAG, 0.3), "C": CLAW, "c": CLAW_TIP}
    crest_tex = pix(["pPPM", "PPmP", "MPPP", "PpMP"], crest_pal)
    for dx0, yy, zz, w, h, dp, ang0, col in (
            (0.0, 0.34, -0.10, 0.22, 0.26, 0.32, -30, PLUM_L),
            (0.0, 0.48, -0.29, 0.16, 0.22, 0.24, -44, MAG_D),
            (0.0, 0.57, -0.45, 0.10, 0.16, 0.18, -56, MAG)):
        m.vbox((dx0, yy, zz), (w, h, dp), color=col, style="leather", seed=254 + int(yy * 100),
               rot=(ang0, 0, 0), bands=[(0, 1, MAG_L if col == MAG else MAG, 0.3)])
    for sx in (1, -1):
        m.vbox((0.31 * sx, 0.12, 0.0), (0.11, 0.26, 0.28), color=PLUM_L, style="metal", seed=261 + sx,
               rot=(0, 0, -24 * sx), bands=[(0, 1, MAG, 0.25)])
        m.vbox((0.41 * sx, 0.31, -0.03), (0.085, 0.20, 0.15), color=CLAW_D, style="bone", seed=263 + sx,
               rot=(0, 0, -36 * sx), bands=[(0, 1, CLAW_TIP, 0.15)])
        m.vbox((0.13 * sx, 0.33, 0.10), (0.10, 0.20, 0.12), color=CLAW_D, style="bone", seed=265 + sx,
               rot=(0, 0, -14 * sx))
    m.pop()   # 头
    m.pop()   # 躯干

    # ---------------- 上臂 + 巨型方块镰爪（世界坐标） ----------------
    def claw_arm(sx: int, rx: float, rz: float, lift: float):
        sy = 1.783 + lift
        m.push(pos=(0.45 * sx, sy, 0.19), rot=(rx, 0, rz))
        # 上臂（短） + 腕甲
        arm_pal = {"P": PLUM, "p": PLUM_L, "M": MAG_D, "m": (MAG, 0.25), "K": MAG_L}
        arm_tex = pix(["PpPP", "PPPP", "pPPP", "MMMM", "MmMM", "PPpP", "PPPP", "KPPK"], arm_pal)
        m.vbox((0, -0.22, 0), (0.30, 0.44, 0.30), style="cloth", seed=271,
               faces={k: arm_tex for k in ("+z", "-z", "+x", "-x")} |
                     {"+y": gen_tex(PLUM_L, 4, 4, "cloth", seed=272), "-y": gen_tex(PLUM_D, 4, 4, "cloth", seed=273)})
        m.vbox((0, -0.46, 0), (0.35, 0.12, 0.35), color=MAG_D, style="metal", seed=274,
               bands=[(0, 1, MAG_L, 0.25)])
        # 主镰刃（三阶方块 + 钩尖）
        claw_pal = {"C": CLAW, "c": "#fff0fa", "d": CLAW_D, "t": CLAW_TIP, "M": (MAG, 0.3)}
        blade1_tex = pix([
            "cCCd", "CCCC", "CCdC", "CCCC", "CCCC", "dCCd", "tCCt", "tCCt",
        ], claw_pal)
        m.vbox((0, -0.77, 0.08), (0.17, 0.48, 0.42), style="bone", seed=275, faces={
            "+x": blade1_tex, "-x": blade1_tex, "+z": blade1_tex, "-z": blade1_tex,
            "+y": gen_tex("#fff0fa", 2, 6, "bone", seed=276), "-y": gen_tex(CLAW_D, 2, 6, "bone", seed=277)})
        m.vbox((-0.035 * sx, -1.07, 0.21), (0.14, 0.34, 0.32), color=CLAW, style="bone", seed=278,
               rot=(-16, 0, 0), bands=[(0, 1, "#fff0fa", 0.0)])
        m.vbox((-0.085 * sx, -1.27, 0.35), (0.095, 0.26, 0.20), color=CLAW_TIP, style="bone", seed=279,
               rot=(-36, 0, 0), bands=[(0, 1, "#ffd0f2", 0.1)])
        # 下副爪
        m.vbox((0, -0.82, -0.16), (0.13, 0.40, 0.20), color=CLAW_D, style="bone", seed=280, rot=(18, 0, 0))
        m.vbox((0, -1.07, -0.28), (0.085, 0.22, 0.13), color=CLAW, style="bone", seed=281, rot=(30, 0, 0),
               bands=[(0, 1, CLAW_TIP, 0.15)])
        # 品红血槽（发光细条）
        m.vbox((0.092 * sx, -0.78, 0.12), (0.035, 0.40, 0.10), color=MAG_L, style="glow", emit=0.8, seed=282)
        m.vbox((-0.03 * sx + 0.072 * sx, -1.06, 0.24), (0.03, 0.28, 0.07), color=MAG_L, style="glow", emit=0.8, seed=283,
               rot=(-16, 0, 0))
        m.pop()

    claw_arm(1, -46, 8, 0.0)
    claw_arm(-1, -42, -9, -0.04)
    return m


# --------------------------------------------------------------------------- #
# Minecraft 体素角色：双焰祭司 PRIEST
# --------------------------------------------------------------------------- #

def build_priest() -> Model:
    """双焰祭司：钟形暗红长袍 + 方块兜帽 + 发光余烬眼 + 双手方块火焰 + 余烬。"""
    m = Model()
    ROBE_D, ROBE, ROBE_L = "#3d1017", "#6d1f23", "#8f2c27"
    CAPE, CAPE_L = "#2c0c11", "#48141a"
    GOLD, GOLD_D = "#e2a242", "#966628"
    SKIN, SKIN_D = "#b08d78", "#7d6052"
    BOOT = "#261a17"
    FIRE_R, FIRE_O, FIRE_Y = "#e2401c", "#ff7d26", "#ffcf52"
    RE = 0.12

    def firebox(center, size, seed, rot=None, pal=None, px=0.05, hot=True, gain=0.86):
        tw = max(1, min(12, int(round(size[0] / px))))
        th = max(1, min(12, int(round(size[1] / px))))
        tex = fire_tex(tw, th, seed=seed, pal=pal or FIRE_PAL, hot_bottom=hot)
        m.vbox(center, size, style="glow", emit=gain, rot=rot, mat="glow", seam=0.0,
               faces={k: tex for k in ("+z", "-z", "+x", "-x", "+y", "-y")})

    # ---------------- 靴尖 + 钟形长袍（三阶方块） ----------------
    for sx in (1, -1):
        m.vbox((0.16 * sx, 0.045, 0.35), (0.18, 0.09, 0.16), color=BOOT, style="leather", seed=301 + sx)
    rp = {"R": ROBE, "r": ROBE_L, "d": ROBE_D, "D": "#2a0b10", "G": GOLD, "g": GOLD_D,
          "E": ("#ffb24a", 0.85), "e": ("#ffd27a", 0.95), "h": "#b63e2c"}
    t1_f = pix([
        "dRRGrEErGRRd",
        "dRRGreerGRRd",
        "dRRGrEErGRRd",
        "dRRGrrrrGRRd",
        "gGGGgGGgGGGg",
    ], rp)
    t1_b = pix([
        "dRRRRRRRRRRd",
        "dRrRRRrRRRRd",
        "dRRRErRRrRRd",
        "dRRrRRERRrRd",
        "gGGgGGGGgGGg",
    ], rp)
    t1_s = pix([
        "dRRRRRRd",
        "RRrRRrRR",
        "RRRRRRRR",
        "dRRrRRRd",
        "gGGGGGGg",
    ], rp)
    m.vbox((0, 0.2175, 0), (0.90, 0.375, 0.60), style="cloth", seed=302, faces={
        "+z": t1_f, "-z": t1_b, "+x": t1_s, "-x": t1_s,
        "+y": gen_tex(ROBE_D, 12, 8, "cloth", seed=303), "-y": gen_tex("#1c080c", 12, 8, "cloth", seed=304)})
    t2_f = pix([
        "dRGrEErGRd",
        "dRGreerGRd",
        "dRGrEErGRd",
        "gGGgGGgGGg",
    ], rp)
    t2_b = pix([
        "dRRRrRRRRd",
        "dRRErRRrRd",
        "dRRrRRRRRd",
        "gGGgGGgGGg",
    ], rp)
    t2_s = pix([
        "dRRRRRd",
        "RRrRRRR",
        "RRRRrRR",
        "gGGGGGg",
    ], rp)
    m.vbox((0, 0.54, -0.01), (0.75, 0.27, 0.525), style="cloth", seed=305, faces={
        "+z": t2_f, "-z": t2_b, "+x": t2_s, "-x": t2_s,
        "+y": gen_tex(ROBE, 10, 7, "cloth", seed=306), "-y": gen_tex(ROBE_D, 10, 7, "cloth", seed=307)})
    t3_f = pix([
        "dRGEEGRd",
        "dRGEEGRd",
        "dRGeEGRd",
        "dRRrrRRd",
        "gGGGGGGg",
    ], rp)
    t3_b = pix([
        "dRRrRRRd",
        "dRRErRRd",
        "dRRRrRRd",
        "dRRrRRRd",
        "gGGGGGGg",
    ], rp)
    t3_s = pix([
        "dRRRd",
        "RRrRR",
        "RrRRR",
        "dRRRd",
        "gGGGg",
    ], rp)
    m.vbox((0, 0.795, -0.02), (0.60, 0.24, 0.375), style="cloth", seed=308, faces={
        "+z": t3_f, "-z": t3_b, "+x": t3_s, "-x": t3_s,
        "+y": gen_tex(ROBE, 8, 5, "cloth", seed=309), "-y": gen_tex(ROBE_D, 8, 5, "cloth", seed=310)})

    # ---------------- 躯干（8×10 像素长袍 + 余烬胸饰） ----------------
    tp = {"R": ROBE, "r": ROBE_L, "d": ROBE_D, "G": GOLD, "g": GOLD_D,
          "E": ("#ffb24a", 0.85), "e": ("#ffd27a", 0.95), "h": "#b63e2c"}
    torso_f = pix([
        "dRrrrrRd",
        "dRrGGrRd",
        "dRrEerRd",
        "dRrEerRd",
        "dRrrrrRd",
        "dRGGGGRd",
        "dRrEErRd",
        "dRrEerRd",
        "dRrrrrRd",
        "gGGGGGGg",
    ], tp)
    torso_b = pix([
        "dRrrrrRd",
        "dRrRrrRd",
        "dRrrErrR",
        "dRrrRrRd",
        "dRrRrrRd",
        "dRrrrrRd",
        "dRrRErRd",
        "dRrRrrRd",
        "dRrrrrRd",
        "gGGGGGGg",
    ], tp)
    torso_s = pix([
        "dRRd", "RrRR", "RRRR", "RRrR", "RERR", "RRRR", "RrRR", "RRRR", "dRRd", "gGGg",
    ], tp)
    m.vbox((0, 1.3575, 0), (0.60, 0.885, 0.30), style="cloth", seed=311, faces={
        "+z": torso_f, "-z": torso_b, "+x": torso_s, "-x": torso_s,
        "+y": gen_tex(ROBE_D, 8, 4, "cloth", seed=312), "-y": gen_tex("#1c080c", 8, 4, "cloth", seed=313)})
    # 绳结腰带 + 发光挂坠
    m.vbox((0, 0.965, 0), (0.64, 0.10, 0.34), color=GOLD_D, style="cloth", seed=314,
           bands=[(1, 2, GOLD, 0.08)])
    m.vbox((0.16, 0.94, 0.175), (0.12, 0.10, 0.06), color=GOLD, style="metal", seed=315)
    m.vbox((0.18, 0.83, 0.19), (0.07, 0.14, 0.045), color=GOLD_D, style="cloth", seed=316)
    m.vbox((0.19, 0.75, 0.20), (0.09, 0.10, 0.07), color=FIRE_O, style="glow", emit=0.9, seed=317)
    m.vbox((-0.17, 0.88, 0.185), (0.065, 0.20, 0.045), color=GOLD_D, style="cloth", seed=318)
    m.vbox((-0.18, 0.76, 0.19), (0.08, 0.12, 0.06), color=GOLD, style="cloth", seed=319)

    # 肩部披肩 + 金扣 + 余烬
    m.vbox((0, 1.80, 0), (0.74, 0.13, 0.44), color="#4b141a", style="cloth", seed=320)
    m.vbox((0, 1.745, 0.205), (0.68, 0.045, 0.035), color=GOLD_D, style="metal", seed=321)
    for sx in (1, -1):
        m.vbox((0.38 * sx, 1.69, 0.02), (0.12, 0.26, 0.42), color=ROBE_D, style="cloth", seed=322 + sx,
               bands=[(0, 1, GOLD_D, 0.05)])
        m.vbox((0.31 * sx, 1.77, 0.23), (0.10, 0.09, 0.06), color=GOLD, style="metal", seed=324 + sx)
        m.vbox((0.31 * sx, 1.77, 0.265), (0.05, 0.05, 0.025), color=FIRE_Y, style="glow", emit=0.9, seed=326 + sx)

    # ---------------- 背后披风（像素余烬裂纹 + 破边） ----------------
    cp = {"C": CAPE, "c": CAPE_L, "d": "#210a0e", "G": GOLD_D, "E": ("#ff8a2a", 0.65), "e": ("#ffd27a", 0.75)}
    cape_b = pix([
        "dCCCCCCCCd",
        "dCcCCCCcCd",
        "dCCCCcCCCd",
        "dCCcCECCCd",
        "dCCCCCcCCd",
        "dCCECCCcCd",
        "dCcCCCCCCd",
        "dCCCcCCECd",
        "dCCCCCCcCd",
        "dCcCCCCCCd",
        "dCCCCcCCEd",
        "gGGgGGgGGg",
    ], cp)
    cape_f = pix([
        "dCCCCCCCCd",
        "dCcCCCCCCd",
        "dCCCCcCCcd",
        "dCCcCCCCcd",
        "dCCCCCCCCd",
        "dCCEcCCCCd",
        "dCCCCCCcCd",
        "dCcCCCECCd",
        "dCCCCCCCCd",
        "dCCcCCCCCd",
        "dCCCCCCCCd",
        "dCCCCcCCcd",
    ], cp)
    m.vbox((0, 1.22, -0.25), (0.76, 1.10, 0.10), style="cloth", seed=331, faces={
        "+z": cape_f, "-z": cape_b, "+x": gen_tex(CAPE, 4, 14, "cloth", seed=332),
        "-x": gen_tex(CAPE, 4, 14, "cloth", seed=333),
        "+y": gen_tex(CAPE_L, 10, 4, "cloth", seed=334), "-y": gen_tex(CAPE, 10, 4, "cloth", seed=335)})
    for dx, yy, hh, sd in ((-0.27, 0.58, 0.28, 336), (0.0, 0.52, 0.38, 337), (0.27, 0.60, 0.24, 338)):
        m.vbox((dx, yy, -0.255), (0.22, hh, 0.09), style="cloth", seed=sd, faces={
            "+z": cape_f, "-z": cape_b, "+x": gen_tex(CAPE, 4, 5, "cloth", seed=sd + 10),
            "-x": gen_tex(CAPE, 4, 5, "cloth", seed=sd + 11),
            "+y": gen_tex(CAPE, 3, 3, "cloth", seed=sd + 12), "-y": gen_tex(GOLD_D, 3, 3, "cloth", seed=sd + 13)})

    # ---------------- 头部 + 方块兜帽 ----------------
    hp = {"H": "#4a141a", "h": "#6b1f23", "D": "#1b0b0f", "d": "#2c1015", "S": SKIN, "s": SKIN_D,
          "E": ("#ffd05c", 1.0), "e": ("#fff0b0", 1.0)}
    face_f = pix([
        "HHHHHHHH",
        "HDDDDDDH",
        "DDDDDDDD",
        "DdDDDDdD",
        "DEEDDEED",
        "DDDDDDDD",
        "DdSSSSdD",
        "DdsSSsdD",
    ], hp)
    hood_side = pix([
        "HHHHHHHH",
        "HhhHHHHH",
        "HHHHhHHH",
        "HHHHHHHH",
        "HhHHHHHH",
        "HHHHHhHH",
        "HHHHHHHH",
        "hHHHHHHh",
    ], hp)
    hood_back = pix([
        "HHHHHHHH",
        "HhHHHHhH",
        "HHHHHHHH",
        "HHHhHHHH",
        "HHHHHHHH",
        "HhHHHHHH",
        "HHHHHhHH",
        "hHHHHHHh",
    ], hp)
    m.vbox((0, 2.10, 0.04), (0.60, 0.60, 0.60), style="cloth", seed=341, faces={
        "+z": face_f, "-z": hood_back, "+x": hood_side, "-x": hood_side,
        "+y": gen_tex("#51171d", 8, 8, "cloth", seed=342), "-y": gen_tex("#1c080c", 8, 8, "cloth", seed=343)})
    # 兜帽外壳（方块拼合）
    m.vbox((0, 2.46, 0.0), (0.74, 0.13, 0.74), color="#56181e", style="cloth", seed=344,
           bands=[(1, 2, GOLD_D, 0.06)])
    for sx in (1, -1):
        m.vbox((0.35 * sx, 2.13, 0.0), (0.13, 0.66, 0.74), color="#4a141a", style="cloth", seed=345 + sx)
    m.vbox((0, 2.13, -0.32), (0.74, 0.66, 0.13), color="#4a141a", style="cloth", seed=347)
    # 兜帽前框（金边）+ 帽檐余烬符印
    m.vbox((0, 2.40, 0.33), (0.74, 0.14, 0.10), color="#5e1b20", style="cloth", seed=348)
    for sx in (1, -1):
        m.vbox((0.33 * sx, 2.10, 0.33), (0.11, 0.46, 0.10), color="#5e1b20", style="cloth", seed=349 + sx)
        m.vbox((0.20 * sx, 1.825, 0.33), (0.26, 0.10, 0.10), color="#5e1b20", style="cloth", seed=351 + sx)
    m.vbox((0, 2.34, 0.385), (0.52, 0.045, 0.025), color=GOLD, style="metal", seed=353, emit=0.08)
    for sx in (1, -1):
        m.vbox((0.275 * sx, 2.11, 0.385), (0.045, 0.44, 0.025), color=GOLD, style="metal", seed=354 + sx, emit=0.08)
    m.vbox((0, 2.435, 0.386), (0.15, 0.11, 0.03), color=FIRE_Y, style="glow", emit=0.92, seed=356)
    m.vbox((0, 2.435, 0.404), (0.07, 0.06, 0.02), color="#fff2b4", style="glow", emit=1.0, seed=357)
    # 兜帽尖（三阶方块向后下垂）
    m.vbox((0, 2.55, -0.10), (0.42, 0.18, 0.34), color="#56181e", style="cloth", seed=358, rot=(-22, 0, 0))
    m.vbox((0, 2.66, -0.27), (0.28, 0.16, 0.26), color="#3d1017", style="cloth", seed=359, rot=(-36, 0, 0))
    m.vbox((0, 2.74, -0.42), (0.15, 0.14, 0.19), color="#2c0c11", style="cloth", seed=360, rot=(-48, 0, 0),
           bands=[(0, 1, GOLD_D, 0.06)])

    # ---------------- 双臂（宽袖, 前伸 55°）+ 双手方块火焰 ----------------
    ap = {"R": ROBE, "r": ROBE_L, "d": ROBE_D, "G": GOLD, "g": GOLD_D, "h": "#b63e2c"}
    sleeve_tex = pix([
        "RrRR", "RRrR", "RRRR", "rRRR", "RRRR", "RrRR", "RRRR", "RRrR",
    ], ap)
    cuff_tex = pix([
        "rRRr", "RRRR", "GGGG", "gGGg", "RRRR", "rRRr",
    ], ap)
    for sx, lift in ((1, 0.0), (-1, -0.03)):
        m.push(pos=(0.45 * sx, 1.78 + lift, 0.02), rot=(-55, 0, 6 * sx))
        m.vbox((0, -0.26, 0), (0.34, 0.52, 0.34), style="cloth", seed=361, faces={
            "+z": sleeve_tex, "-z": sleeve_tex, "+x": sleeve_tex, "-x": sleeve_tex,
            "+y": gen_tex(ROBE_L, 4, 4, "cloth", seed=362), "-y": gen_tex(ROBE_D, 4, 4, "cloth", seed=363)})
        m.vbox((0, -0.68, 0), (0.43, 0.36, 0.46), style="cloth", seed=364, faces={
            "+z": cuff_tex, "-z": cuff_tex, "+x": cuff_tex, "-x": cuff_tex,
            "+y": gen_tex(ROBE_L, 5, 5, "cloth", seed=365), "-y": gen_tex("#160709", 5, 5, "cloth", seed=366)})
        m.vbox((0, -0.92, 0.02), (0.23, 0.15, 0.25), color=SKIN, style="skin", seed=367 + sx)
        for fx in (-0.075, 0.0, 0.075):
            m.vbox((fx, -1.03, 0.05), (0.065, 0.12, 0.12), color=SKIN_D, style="skin", seed=368 + sx + int(fx * 100))
        m.pop()

    # 双焰（方块火焰，下热上冷）
    for sx, lift in ((1, 0.0), (-1, 0.04)):
        bx, by, bz = 0.46 * sx, 1.36 + lift, 0.80 + 0.02 * lift
        firebox((bx, by, bz), (0.38, 0.28, 0.34), seed=371 + sx, rot=(0, 12 * sx, -5 * sx), gain=0.82,
                pal=("#7a140c", "#9a1f10", "#b82a14", "#d63a18", "#ee501c", "#ff6a22", "#ff8a2a", "#ffab3a"))
        firebox((bx + 0.015 * sx, by + 0.21, bz), (0.33, 0.28, 0.31), seed=373 + sx, rot=(0, 8 * sx, -6 * sx), gain=0.88,
                pal=("#9a1f10", "#b82a14", "#d63a18", "#ee501c", "#ff6a22", "#ff8a2a", "#ffab3a", "#ffcf52"))
        firebox((bx + 0.04 * sx, by + 0.41, bz - 0.01), (0.25, 0.28, 0.25), seed=375 + sx, rot=(0, 0, -8 * sx),
                pal=("#e8481c", "#ff6420", "#ff8228", "#ffab3a", "#ffcf52", "#ffe07a"), gain=0.95)
        firebox((bx + 0.075 * sx, by + 0.61, bz - 0.02), (0.17, 0.25, 0.17), seed=377 + sx, rot=(0, 0, -12 * sx),
                pal=("#ff8228", "#ffab3a", "#ffcf52", "#ffe07a", "#fff0a8"), gain=1.0)
        firebox((bx + 0.11 * sx, by + 0.78, bz - 0.03), (0.10, 0.17, 0.10), seed=379 + sx, rot=(0, 0, -16 * sx),
                pal=("#ffab3a", "#ffcf52", "#ffe07a", "#fff0a8"), gain=1.0)
        # 侧焰舌
        firebox((bx + 0.25 * sx, by + 0.30, bz), (0.11, 0.24, 0.11), seed=381 + sx, rot=(0, 0, -20 * sx),
                pal=("#e8481c", "#ff6420", "#ff8228", "#ffab3a", "#ffcf52"), gain=0.86)
        firebox((bx - 0.17 * sx, by + 0.30, bz + 0.01), (0.10, 0.22, 0.10), seed=383 + sx, rot=(0, 0, 16 * sx),
                pal=("#ff8228", "#ffab3a", "#ffcf52", "#ffe07a"), gain=0.9)
        # 炽热内核（朝前）
        firebox((bx, by + 0.13, bz + 0.17), (0.20, 0.22, 0.045), seed=385 + sx,
                pal=("#ffcf52", "#ffe07a", "#fff0a8", "#fff7cf"), gain=1.0)

    # 飘散余烬（小方块）
    embers = [(0.86, 1.86, 0.74, 0.09), (0.14, 2.03, 0.84, 0.075), (-0.88, 1.90, 0.72, 0.095),
              (-0.20, 2.22, 0.66, 0.08), (0.78, 2.24, 0.60, 0.075), (-0.72, 2.26, 0.58, 0.08),
              (0.34, 1.16, 0.92, 0.06), (-0.36, 0.96, 0.76, 0.065), (0.98, 1.52, 0.52, 0.07),
              (-1.0, 1.58, 0.54, 0.07), (0.0, 1.86, 0.90, 0.06), (0.52, 2.27, 0.48, 0.06),
              (-0.54, 2.30, 0.46, 0.06), (0.10, 1.42, 0.96, 0.055)]
    for i, (ex, ey, ez, es) in enumerate(embers):
        firebox((ex, ey, ez), (es, es, es), seed=400 + i, rot=(0, 45, 24), px=0.04, gain=0.95,
                pal=("#ea4a1c", "#ff6420", "#ff8228", "#ffab3a", "#ffcf52"))
    return m


# --------------------------------------------------------------------------- #
# Minecraft 体素角色：覆甲搬运工 BRUTE
# --------------------------------------------------------------------------- #

def build_brute() -> Model:
    """覆甲搬运工：宽体橄榄重甲 + 橙色大护肩 + 货箱甲片 + 胸腹余温格栅 + 背部货箱 + 信号灯。"""
    m = Model()
    ARM_D, ARM, ARM_L = "#3b4029", "#5b6237", "#7c834a"
    STEEL_D, STEEL, STEEL_L = "#2b302b", "#535b51", "#7c8579"
    ORA, ORA_L, ORA_D = "#e8842e", "#ffa94e", "#a6551c"
    SKIN, SKIN_D = "#b59c7e", "#86705a"
    RUST, RUST_D, CARGO = "#7a5a34", "#4f3a24", "#6b6a3c"
    BOOT, BOOT_L, SOLE = "#262a23", "#454b3f", "#131511"
    HAZ, DARK, LEATHER = "#f2d58a", "#1e211b", "#2c271d"
    BEACON = "#ffb04a"

    # ---------------- 双腿（5×11×6 像素块，宽站姿 + 护膝/钢靴） ----------------
    lp = {"A": ARM, "a": ARM_L, "d": ARM_D, "O": ORA, "o": ORA_L, "K": STEEL_D, "k": STEEL,
          "B": BOOT, "b": BOOT_L, "D": SOLE}
    leg_f = pix([
        "dAAAd", "aAAAd", "dAAAd", "AAaAA", "OoOOO", "OOOOo", "AAAAa", "dAAAd", "BBbBB", "BbBBB", "DDDDD",
    ], lp)
    leg_s = pix([
        "dAAaAd", "dAAaAd", "dAAAAd", "AAAaAA", "OOoOOO", "OOOOoO", "AAaAAd", "dAAaAd", "BBbBBB", "BBbBBB", "DDDDDD",
    ], lp)
    leg_b = pix([
        "dAAAd", "dAAaA", "AAAaA", "AAaAA", "OOoOO", "OoOOO", "AAaAA", "dAAAd", "BBBBB", "BbBBB", "DDDDD",
    ], lp)
    for sx, fz, sd in ((1, 0.04, 501), (-1, -0.04, 505)):
        m.vbox((0.215 * sx, 0.4125, fz), (0.375, 0.825, 0.45), style="metal", seed=sd, faces={
            "+z": leg_f, "-z": leg_b, "+x": leg_s, "-x": leg_s,
            "+y": gen_tex(ARM_D, 5, 6, "metal", seed=sd + 1), "-y": gen_tex(SOLE, 5, 6, "rubber", seed=sd + 2)})
        # 立体膝甲 + 钢靴头
        m.vbox((0.215 * sx, 0.51, fz + 0.245), (0.27, 0.17, 0.08), color=ORA, style="metal", seed=sd + 3,
               bands=[(0, 1, ORA_L, 0.0), (2, 3, ORA_D, 0.0)])
        m.vbox((0.215 * sx, 0.085, fz + 0.30), (0.41, 0.16, 0.16), color=STEEL_D, style="metal", seed=sd + 4,
               bands=[(0, 1, STEEL, 0.0)])
        m.vbox((0.215 * sx, 0.085, fz + 0.385), (0.30, 0.07, 0.025), color=ORA_D, style="metal", emit=0.08, seed=sd + 5)
        m.vbox((0.215 * sx, 0.035, fz + 0.06), (0.43, 0.07, 0.62), color=SOLE, style="rubber", seed=sd + 6)

    # ---------------- 躯干（上宽下厚, 前倾 4°） ----------------
    m.push(pos=(0, 0.825, 0), rot=(4, 0, 0))
    tp = {"A": ARM, "a": ARM_L, "d": ARM_D, "h": "#9aa05e", "O": ORA, "o": ORA_L, "q": ORA_D,
          "K": STEEL_D, "k": STEEL, "V": (BEACON, 0.9), "v": ("#ffe0a0", 1.0), "H": DARK, "L": HAZ}
    torso_f = pix([
        "ddAAAAAAAAAd",
        "dAaAAAAAAAAA",
        "dkAaAAAAaAkd",
        "dAAOAAAAOAAd",
        "dAAAOAAOAAAd",
        "dAAAKkVVKKAd",
        "dAAAKkVVKKAd",
        "dAAAKkkkkKAd",
        "dkAaAAAAaAkd",
        "dHOHOHOHOHOd",
        "dOHOHOHOHOHd",
        "ddHHHHHHHHdd",
    ], tp)
    torso_b = pix([
        "ddAAAAAAAAAd",
        "dAaAAAAAAAAd",
        "dAAAAAAAAAAd",
        "dAAaAAAAaAAd",
        "dAAAAAAAAAAd",
        "dAAaAAAAaAAd",
        "dAAAAAAAAAAd",
        "dAAaAAAAaAAd",
        "dAAAAAAAAAAd",
        "dHOHOHOHOHOd",
        "dOHOHOHOHOHd",
        "ddHHHHHHHHdd",
    ], tp)
    torso_s = pix([
        "dAAAaAd", "dAAAAAd", "aAAAaAA", "dAAAaAd", "dAAaAAd", "dAAaAAd",
        "dAAAAAd", "aAAAaAA", "dAAAaAd", "OHOHOHO", "HOHOHOH", "ddddddd",
    ], tp)
    m.vbox((0, 0.48, 0), (0.90, 0.96, 0.525), style="metal", seed=511, faces={
        "+z": torso_f, "-z": torso_b, "+x": torso_s, "-x": torso_s,
        "+y": gen_tex(ARM_D, 12, 7, "metal", seed=512), "-y": gen_tex(DARK, 12, 7, "metal", seed=513)})
    # 胸口大甲板（略凸出）+ 铆钉 + 余温格栅
    m.vbox((0, 0.56, 0.275), (0.72, 0.46, 0.045), color=ARM_L, style="metal", seed=514,
           bands=[(0, 1, "#909a56", 0.0), (5, 6, ARM, 0.0)])
    for sx in (1, -1):
        m.vbox((0.30 * sx, 0.73, 0.305), (0.07, 0.07, 0.025), color=STEEL_D, style="metal", seed=515 + sx)
        m.vbox((0.30 * sx, 0.39, 0.305), (0.07, 0.07, 0.025), color=STEEL_D, style="metal", seed=517 + sx)
        m.vbox((0.19 * sx, 0.60, 0.30), (0.30, 0.085, 0.025), color=ORA, style="metal", seed=519 + sx, rot=(0, 0, -26 * sx),
               bands=[(0, 1, ORA_L, 0.1)])
    m.vbox((0, 0.47, 0.305), (0.30, 0.15, 0.03), color=STEEL_D, style="metal", seed=521)
    for i in range(3):
        m.vbox((0, 0.425 + i * 0.045, 0.325), (0.23, 0.022, 0.015), color=BEACON, style="glow", emit=0.88, seed=522 + i)

    # 腰带 + 带扣 + 甲裙 + 垂链 + 工具包
    m.vbox((0, 0.045, 0), (0.96, 0.12, 0.60), color=LEATHER, style="leather", seed=525)
    m.vbox((0, 0.045, 0.315), (0.24, 0.14, 0.05), color=STEEL, style="metal", seed=526)
    m.vbox((0, 0.045, 0.345), (0.11, 0.085, 0.03), color=ORA, style="metal", emit=0.1, seed=527)
    tp2 = {"A": ARM, "a": ARM_L, "d": ARM_D, "O": ORA, "o": ORA_L, "h": "#9aa05e"}
    tasset = pix(["aAAAa", "AAhAA", "AAhAA", "aAAAa", "OOoOO"], tp2)
    for sx in (1, -1):
        m.vbox((0.27 * sx, -0.13, 0.305), (0.36, 0.34, 0.08), style="metal", seed=528 + sx, faces={
            "+z": tasset, "-z": tasset, "+x": tasset, "-x": tasset,
            "+y": gen_tex(ARM, 5, 5, "metal", seed=530 + sx), "-y": gen_tex(ORA_D, 5, 5, "metal", seed=532 + sx)})
        m.vbox((0.50 * sx, -0.10, 0.04), (0.12, 0.34, 0.44), color=ARM_D, style="metal", seed=534 + sx,
               bands=[(0, 1, ARM_L, 0.0), (3, 4, ORA, 0.05)])
        m.vbox((0.27 * sx, -0.13, -0.305), (0.36, 0.34, 0.08), style="metal", seed=536 + sx, faces={
            "+z": tasset, "-z": tasset, "+x": tasset, "-x": tasset,
            "+y": gen_tex(ARM, 5, 5, "metal", seed=538 + sx), "-y": gen_tex(ORA_D, 5, 5, "metal", seed=540 + sx)})
    m.vbox((0, -0.16, 0.31), (0.20, 0.28, 0.075), color=ARM_D, style="metal", seed=542, bands=[(3, 4, ORA, 0.1)])
    # 垂挂铁链（像素方块）
    for i in range(3):
        m.vbox((-0.38, -0.05 - i * 0.085, 0.31), (0.085, 0.10, 0.075), color=STEEL if i % 2 == 0 else STEEL_D,
               style="metal", seed=543 + i, rot=(0, 0, 16 * (1 if i % 2 else -1)))
    m.vbox((-0.43, -0.32, 0.32), (0.13, 0.16, 0.09), color=STEEL_D, style="metal", seed=547, rot=(0, 0, 18))
    m.vbox((0.40, 0.02, 0.29), (0.16, 0.22, 0.13), color=RUST, style="leather", seed=548, bands=[(0, 1, "#9c7244", 0.0)])

    # ---------------- 橙色大护肩（双层阶梯）+ 左肩货箱角钢 ----------------
    for sx in (1, -1):
        m.vbox((0.68 * sx, 0.79, 0.02), (0.48, 0.24, 0.64), color=ORA_D, style="metal", seed=551 + sx,
               bands=[(0, 1, ORA, 0.0), (3, 4, "#8a4418", 0.0)])
        m.vbox((0.68 * sx, 0.925, 0.02), (0.54, 0.16, 0.68), color=ORA, style="metal", seed=553 + sx,
               bands=[(0, 1, ORA_L, 0.06)])
        m.vbox((0.68 * sx, 1.03, 0.02), (0.38, 0.08, 0.50), color=ORA_L, style="metal", seed=555 + sx)
        # 护肩警示条 + 铆钉
        m.vbox((0.68 * sx, 0.925, 0.37), (0.44, 0.065, 0.035), color=DARK, style="metal", seed=557 + sx)
        for kx in (-0.14, 0.0, 0.14):
            m.vbox((0.68 * sx + kx, 0.925, 0.395), (0.085, 0.065, 0.025), color=HAZ, style="metal", emit=0.07, seed=559 + sx)
        for kx, kz in ((0.23, 0.33), (-0.23, 0.33)):
            m.vbox((0.68 * sx + kx, 1.02, 0.02 + kz), (0.055, 0.045, 0.055), color=STEEL_D, style="metal", seed=561 + sx)
    m.vbox((-0.68, 1.085, -0.10), (0.44, 0.075, 0.46), color=RUST_D, style="metal", seed=563,
           bands=[(0, 1, RUST, 0.0), (2, 3, RUST_D, 0.0)])
    m.vbox((-0.89, 1.085, -0.31), (0.09, 0.12, 0.10), color=STEEL, style="metal", seed=564)
    m.vbox((-0.47, 1.085, -0.31), (0.09, 0.12, 0.10), color=STEEL, style="metal", seed=565)
    m.vbox((-0.68, 1.035, 0.10), (0.43, 0.05, 0.05), color=STEEL, style="metal", seed=566)

    # ---------------- 头部 + 头盔 + 呼吸面罩 ----------------
    m.push(pos=(0, 1.25, 0.06), rot=(0, 0, 0))
    hp = {"H": "#59603a", "h": "#7c834a", "S": SKIN, "s": SKIN_D, "B": "#3b4029",
          "E": ("#ffb055", 0.95), "D": STEEL_D, "d": "#1c1f1b", "O": ORA, "o": ORA_L}
    face_f = pix([
        "HHHHHHHH",
        "HhHHHHhH",
        "SSSSSSSS",
        "SBBSSBBS",
        "SEESSEES",
        "SSsSSsSS",
        "DdDDDDdD",
        "DDdDDdDD",
    ], hp)
    face_s = pix([
        "HHHHHHHH",
        "HhHHHHhH",
        "SSSSHHHH",
        "SSSHHHHH",
        "SSsHHHHH",
        "SSSSHHHH",
        "BBBBBBBB",
        "sSSSSSSs",
    ], hp)
    face_b = pix([
        "HHHHHHHH",
        "HHhHHHHH",
        "HHHHHHHH",
        "SSSSSSSS",
        "sSSSSSSs",
        "BBBBBBBB",
        "BBBBBBBB",
        "sSSSSSSs",
    ], hp)
    m.vbox((0, 0, 0), (0.45, 0.45, 0.45), style="skin", seed=571, faces={
        "+z": face_f, "-z": face_b, "+x": face_s, "-x": face_s,
        "+y": gen_tex("#4b5230", 6, 6, "cloth", seed=572), "-y": gen_tex(SKIN_D, 6, 6, "skin", seed=573)})
    # 头盔（橄榄）+ 橙色盔条 + 帽檐 + 护耳
    m.vbox((0, 0.29, 0.0), (0.52, 0.15, 0.50), color="#59603a", style="metal", seed=574,
           bands=[(0, 1, "#7c834a", 0.0), (1, 2, "#454b2c", 0.0)])
    m.vbox((0, 0.30, 0.258), (0.16, 0.10, 0.035), color=ORA, style="metal", emit=0.1, seed=575)
    m.vbox((0, 0.235, 0.275), (0.50, 0.06, 0.15), color="#454b2c", style="metal", seed=576)
    for sx in (1, -1):
        m.vbox((0.245 * sx, 0.09, 0.0), (0.065, 0.24, 0.33), color=ARM_D, style="metal", seed=577 + sx,
               bands=[(0, 1, ARM, 0.0)])
        m.vbox((0.28 * sx, 0.09, 0.02), (0.03, 0.12, 0.15), color=STEEL, style="metal", emit=0.05, seed=579 + sx)
    # 呼吸面罩 + 滤罐
    m.vbox((0, -0.085, 0.24), (0.34, 0.18, 0.11), color=STEEL_D, style="metal", seed=581,
           bands=[(0, 1, STEEL, 0.0), (1, 2, DARK, 0.0)])
    for i in range(3):
        m.vbox((-0.08 + i * 0.08, -0.085, 0.305), (0.04, 0.055, 0.02), color=DARK, style="metal", seed=582 + i)
    for sx in (1, -1):
        m.vbox((0.20 * sx, -0.09, 0.255), (0.145, 0.16, 0.16), color=STEEL, style="metal", seed=585 + sx,
               bands=[(0, 1, STEEL_L, 0.0), (2, 3, STEEL_D, 0.0)])
        m.vbox((0.20 * sx, -0.09, 0.345), (0.11, 0.12, 0.035), color=ORA, style="metal", emit=0.12, seed=587 + sx)
        m.vbox((0.20 * sx, -0.005, 0.255), (0.10, 0.03, 0.10), color=STEEL_D, style="metal", seed=589 + sx)
    m.pop()   # 头

    # ---------------- 巨臂（粗护手 + 货箱钢板 + 橙指节拳套） ----------------
    ap = {"A": ARM, "a": ARM_L, "d": ARM_D, "O": ORA, "o": ORA_L, "q": ORA_D, "K": STEEL_D, "k": STEEL}
    arm_tex = pix([
        "dAAAAAd", "aAAAAAd", "dAAaAAd", "dAAAAAd",
        "OoOOOoO", "OOoOOoO",
        "dAAAAAd", "dAAaAAd", "aAAAAAd", "dAAAAAd",
        "kKKKkKK", "dKdKKdK",
    ], ap)
    arm_side = pix([
        "dAAaAAd", "dAAAAAd", "aAAAaAA", "dAAaAAd",
        "OOoOOoO", "OOoOOoO",
        "dAAaAAd", "dAAAAAd", "dAAaAAd", "dAAAAAd",
        "kKKKkKK", "dKdKKdK",
    ], ap)
    fist_tex = pix([
        "KkKKKkK", "kKKkKKK", "KKKkKKk", "KKKKKKK", "OoOOOoO", "KKKKKKK",
    ], ap)
    rust_pal = {"R": RUST, "r": RUST_D, "O": ORA, "o": ORA_L, "K": STEEL_D, "k": STEEL, "H": DARK}
    plate_tex = pix([
        "kRRRrRRk", "RrRRRrRR", "RRrRRRrR", "rRRRrRRr", "OoOoOoOo", "RRrRRRrR", "rRRRrRRr", "kRRRrRRk",
    ], rust_pal)
    for sx, rx, rz in ((1, -36, 7), (-1, -32, -8)):
        m.push(pos=(0.66 * sx, 0.86, 0.02), rot=(rx, 0, rz))
        m.vbox((0, -0.36, 0), (0.42, 0.72, 0.44), style="metal", seed=591 + sx, faces={
            "+z": arm_tex, "-z": arm_tex, "+x": arm_side, "-x": arm_side,
            "+y": gen_tex(ARM_D, 5, 6, "metal", seed=593 + sx), "-y": gen_tex(STEEL_D, 5, 6, "metal", seed=595 + sx)})
        m.vbox((0, -0.86, 0.0), (0.47, 0.30, 0.49), color=ARM_L, style="metal", seed=597 + sx,
               bands=[(0, 1, "#929c58", 0.0), (1, 2, ORA_D, 0.05)])
        m.vbox((0, -1.13, 0.03), (0.47, 0.34, 0.47), style="metal", seed=599 + sx, faces={
            "+z": fist_tex, "-z": fist_tex, "+x": fist_tex, "-x": fist_tex,
            "+y": gen_tex(STEEL, 6, 6, "metal", seed=601 + sx), "-y": gen_tex(STEEL_D, 6, 6, "metal", seed=603 + sx)})
        for kx in (-0.145, 0.0, 0.145):
            m.vbox((kx, -1.13, 0.265), (0.11, 0.16, 0.06), color=ORA, style="metal", emit=0.08, seed=605 + sx)
        m.vbox((0.245 * sx, -1.06, 0.10), (0.12, 0.18, 0.20), color=STEEL, style="metal", seed=607 + sx)
        # 外侧货箱钢板（波纹）
        m.vbox((0.265 * sx, -0.83, 0.02), (0.12, 0.50, 0.46), style="metal", seed=609 + sx, faces={
            "+z": plate_tex, "-z": plate_tex, "+x": plate_tex, "-x": plate_tex,
            "+y": gen_tex(RUST, 2, 6, "metal", seed=611 + sx), "-y": gen_tex(RUST_D, 2, 6, "metal", seed=613 + sx)})
        m.vbox((0.33 * sx, -0.83, 0.02), (0.025, 0.42, 0.06), color=ORA, style="metal", emit=0.1, seed=615 + sx)
        m.pop()

    # ---------------- 背部货箱壳 + 波纹 + 警示带 + 角件 + 信号灯 ----------------
    cp = {"C": CARGO, "c": "#878553", "d": "#4e4d2c", "G": STEEL_D, "g": STEEL, "R": RUST, "r": RUST_D,
          "O": ORA, "H": DARK, "P": "#d9cfae", "p": "#a89c78"}
    pack_back = pix([
        "gCCcCCcCCcg",
        "GCcCCcCCcCG",
        "GOHOHOHOHOG",
        "GOHOHOHOHOG",
        "GCCcCCcCCCG",
        "GCcCCcCCcCG",
        "GCCcCCcCCCG",
        "GCPPccPPcCG",
        "GCcPPccPcCG",
        "GCCcCCcCCCG",
        "gGGGGGGGGGg",
    ], cp)
    pack_side = pix([
        "gCCg", "GcCG", "GOHG", "GOHG", "GcCG", "gCCg", "GcCG", "GccG", "GGCG", "GcCG", "gGGg",
    ], cp)
    pack_top = pix([
        "gGGGGGGGGGg", "GCcCCcCCcCG", "GCcCCcCCcCG", "gGGGGGGGGGg",
    ], cp)
    m.vbox((0, 0.48, -0.42), (0.84, 0.84, 0.28), style="metal", seed=621, faces={
        "+z": gen_tex(RUST_D, 11, 11, "metal", seed=622), "-z": pack_back,
        "+x": pack_side, "-x": pack_side, "+y": pack_top, "-y": gen_tex(STEEL_D, 11, 4, "metal", seed=623)})
    for sx in (1, -1):
        for yy, zz in ((0.90, -0.42), (0.06, -0.42)):
            m.vbox((0.42 * sx, yy, zz), (0.11, 0.11, 0.12), color=STEEL, style="metal", seed=624 + sx)
    # 货箱顶信号灯
    m.vbox((-0.26, 0.965, -0.42), (0.17, 0.11, 0.17), color=STEEL_D, style="metal", seed=626)
    m.vbox((-0.26, 1.07, -0.42), (0.13, 0.11, 0.13), color=BEACON, style="glow", emit=1.0, seed=627)
    m.vbox((-0.26, 1.135, -0.42), (0.15, 0.04, 0.15), color=STEEL_D, style="metal", seed=628)
    # 背部斜跨固定带
    for sx in (1, -1):
        m.vbox((0.30 * sx, 0.48, -0.18), (0.08, 0.86, 0.05), color=LEATHER, style="leather", seed=629 + sx, rot=(0, 0, 0))

    m.pop()   # 躯干
    return m


# --------------------------------------------------------------------------- #
# Minecraft 体素角色：猩红狂王 KING（320×384，大首领）
# --------------------------------------------------------------------------- #

def build_king() -> Model:
    """猩红狂王：巨型体素方块人 + 暗金王冠/骨角 + 熔橙胸核 + 右臂巨型方块斩刀 + 破披风。"""
    m = Model()
    CRIM_D, CRIM, CRIM_L, CRIM_HI = "#4b1116", "#7e1d21", "#a52a2b", "#c93a32"
    GOLD_D, GOLD, GOLD_L = "#6f4f1e", "#b8872f", "#ecc25a"
    BONE, BONE_D = "#e8dcc0", "#b8a98a"
    IRON, IRON_L, STEEL = "#241c1d", "#3c3132", "#6d6a66"
    CAPE, CAPE_L = "#3e1016", "#5a1820"
    MOLT, MOLT_HOT = "#ff7a22", "#ffd05a"
    K = "#1a1214"

    # ---------------- 双腿（7×15×8 像素块，重甲钢靴） ----------------
    lp = {"C": CRIM, "c": CRIM_L, "d": CRIM_D, "I": IRON, "i": IRON_L, "G": GOLD_D, "g": GOLD,
          "O": (MOLT, 0.85), "o": (MOLT_HOT, 0.95), "S": STEEL, "K": K, "B": BONE}
    leg_f = pix([
        "dCCcCCd",
        "cCCcCCc",
        "CCcCCcC",
        "dCCcCCd",
        "GGgGgGG",
        "GgGGGgG",
        "dCCcCCd",
        "CCcCCcC",
        "cCCcCCc",
        "IIiIiII",
        "IIiIiII",
        "IiKiiKI",
        "GGgGgGG",
        "IIiIiII",
        "KKKKKKK",
    ], lp)
    leg_s = pix([
        "dCCcCCd",
        "cCCcCCc",
        "CCcCCcC",
        "dCCcCCd",
        "GGgGgGG",
        "GgGGGgG",
        "CCcCCcC",
        "dCCcCCd",
        "IICcCII",
        "IIiIiII",
        "IIiIiII",
        "IiKiiKI",
        "GGgGgGG",
        "IIiIiII",
        "KKKKKKK",
    ], lp)
    leg_b = pix([
        "dCCcCCd",
        "cCCcCCc",
        "CCcCCcC",
        "dCCcCCd",
        "GGgGgGG",
        "GgGGGgG",
        "dCCcCCd",
        "CCcCCcC",
        "cCCcCCc",
        "IIiIiII",
        "IIiIiII",
        "IiKiiKI",
        "GGgGgGG",
        "IIiIiII",
        "KKKKKKK",
    ], lp)
    for sx, fz, sd in ((1, 0.05, 701), (-1, -0.05, 705)):
        m.vbox((0.37 * sx, 0.75, fz), (0.70, 1.50, 0.80), style="metal", px=0.10, seed=sd, faces={
            "+z": leg_f, "-z": leg_b, "+x": leg_s, "-x": leg_s,
            "+y": gen_tex(CRIM_D, 7, 8, "metal", seed=sd + 1),
            "-y": gen_tex("#140d0e", 7, 8, "rubber", seed=sd + 2)})
        # 立体护膝（暗金 + 骨刺）与钢靴头
        m.vbox((0.37 * sx, 0.84, 0.44), (0.36, 0.26, 0.10), color=GOLD_D, style="metal", px=0.07, seed=sd + 3,
               bands=[(0, 1, GOLD, 0.05), (2, 3, GOLD_D, 0.0)])
        m.vbox((0.37 * sx, 0.95, 0.54), (0.18, 0.26, 0.16), color=BONE, style="bone", px=0.06, seed=sd + 4, rot=(-18, 0, 0),
               bands=[(0, 1, "#fff6e0", 0.0)])
        m.vbox((0.37 * sx, 1.12, 0.65), (0.11, 0.20, 0.12), color=BONE_D, style="bone", px=0.05, seed=sd + 5, rot=(-32, 0, 0))
        m.vbox((0.37 * sx, 0.16, fz + 0.50), (0.72, 0.28, 0.24), color=IRON, style="metal", px=0.08, seed=sd + 6,
               bands=[(0, 1, IRON_L, 0.0), (2, 3, GOLD_D, 0.0)])
        m.vbox((0.37 * sx, 0.085, fz + 0.62), (0.42, 0.11, 0.035), color=GOLD, style="metal", px=0.06, emit=0.08, seed=sd + 7)

    # ---------------- 躯干（14×14×8 像素巨型重甲） ----------------
    tp = {"C": CRIM, "c": CRIM_L, "d": CRIM_D, "h": CRIM_HI, "G": GOLD_D, "g": GOLD, "R": GOLD_L,
          "I": IRON, "i": IRON_L, "O": (MOLT, 0.85), "o": (MOLT_HOT, 0.95), "K": K}
    torso_f = pix([
        "ddCCCCCCCCCCdd",
        "dCChCCCCCCChCd",
        "dCchCCCCCCchCd",
        "dCCcCgGGGgcCCd",
        "dCChCIIIIIIcCd",
        "dCChCIoOOoIcCd",
        "dCCcCIOOOoIcCd",
        "dCCcCIoOOoIcCd",
        "dCChCIIIIIIcCd",
        "dCccOooOcccCCd",
        "dCCcCCCCCCcCCd",
        "dCCcCgGGGgcCCd",
        "dgGGGGGGGGGGgd",
        "dIIiIIIIIIiIId",
    ], tp)
    # 上面的 14 字符行中个别行可能少 1 列，下面用等长版本覆盖
    torso_f = pix([
        "ddCCCCCCCCCCdd",
        "dCChCCCCCCChCd",
        "dCchCCCCCCchCd",
        "dCCcCgGGGgcCCd",
        "dCChCIIIIIIcCd",
        "dCChCIoOOoIcCd",
        "dCCcCIOOOoIcCd",
        "dCCcCIoOOoIcCd",
        "dCChCIIIIIIcCd",
        "dCccOooOcccCCd",
        "dCCcCCCCCCcCCd",
        "dCCcCgGGGgcCCd",
        "dgGGGGGGGGGGgd",
        "dIIiIIIIIIiIId",
    ], tp)
    torso_b = pix([
        "ddCCCCCCCCCCdd",
        "dCChCCCCCCChCd",
        "dCCcCCCCCCcCCd",
        "dCCcCCgGgCCcCd",
        "dCChCCGGGGCChCd",
        "dCCcCCgGGgCcCCd",
        "dCCcCCCggCCcCCd",
        "dCChCCCGGCCChCd",
        "dCCcCCgGGgCcCCd",
        "dCCcCCCCCCcCCd",
        "dCCcCCCCCCcCCd",
        "dCCcCgGGGgcCCd",
        "dgGGGGGGGGGGgd",
        "dIIiIIIIIIiIId",
    ], tp)
    torso_s = pix([
        "dCCCcCd", "dCChCCd", "CCcCCcC", "dCCcCCd", "dCCcCCd", "CChCCCc", "dCCcCCd",
        "dCCcCCd", "CCcCCcC", "dCCcCCd", "dCCcCCd", "dgGGGgd", "gGGGGGg", "dIIiIId",
    ], tp)
    for f, name in ((torso_f, "f"), (torso_b, "b"), (torso_s, "s")):
        pass
    m.vbox((0, 2.20, 0), (1.40, 1.40, 0.80), style="metal", px=0.10, seed=711, faces={
        "+z": torso_f, "-z": torso_b, "+x": torso_s, "-x": torso_s,
        "+y": gen_tex(CRIM_D, 14, 8, "metal", seed=712), "-y": gen_tex(IRON, 14, 8, "metal", seed=713)})

    # 熔橙胸核：暗铁/暗金框 + 双层发光方块 + 胸口熔裂纹
    frame_pal = {"g": GOLD_D, "R": GOLD, "I": IRON, "i": IRON_L, "O": (MOLT, 0.8), "o": (MOLT_HOT, 1.0)}
    core_frame = pix([
        "gRIIIIRg",
        "RIIIIIIR",
        "IIOOOOII",
        "IIOooOII",
        "IIOooOII",
        "IIOOOOII",
        "RIIIIIIR",
        "gRIIIIRg",
    ], frame_pal)
    m.vbox((0, 2.34, 0.43), (0.66, 0.66, 0.13), style="metal", px=0.08, seed=714, faces={
        "+z": core_frame, "-z": core_frame, "+x": core_frame, "-x": core_frame,
        "+y": gen_tex(GOLD_D, 7, 7, "metal", seed=715), "-y": gen_tex(IRON, 7, 7, "metal", seed=716)})
    m.vbox((0, 2.34, 0.48), (0.46, 0.46, 0.09), color=MOLT, style="glow", emit=0.92, seed=717,
           faces={k: fire_tex(5, 5, seed=718, pal=("#c93418", "#e84a1c", "#ff6a22", "#ff8a2a", "#ffb340", "#ffd866")) for k in ("+z", "-z", "+x", "-x", "+y", "-y")})
    m.vbox((0, 2.34, 0.515), (0.28, 0.28, 0.07), color=MOLT_HOT, style="glow", emit=1.0, seed=719,
           faces={k: fire_tex(4, 4, seed=720, pal=("#ff8a2a", "#ffb340", "#ffd866", "#fff0a8", "#fffbe6")) for k in ("+z", "-z", "+x", "-x", "+y", "-y")})
    m.vbox((0, 2.34, 0.545), (0.12, 0.12, 0.035), color="#fff6cc", style="glow", emit=1.0, seed=721)
    # 胸口熔裂纹（发光小方块）
    for cx, cy, cz, w, h, ang in ((0.44, 2.62, 0.415, 0.18, 0.065, -18), (0.58, 2.50, 0.40, 0.12, 0.055, -42),
                                  (0.44, 2.04, 0.415, 0.16, 0.06, 16), (0.58, 2.14, 0.40, 0.11, 0.05, 38),
                                  (-0.44, 2.62, 0.415, 0.18, 0.065, 18), (-0.58, 2.50, 0.40, 0.12, 0.055, 42),
                                  (-0.44, 2.04, 0.415, 0.16, 0.06, -16), (-0.58, 2.14, 0.40, 0.11, 0.05, -38),
                                  (0.30, 2.82, 0.415, 0.12, 0.05, 30), (-0.30, 2.82, 0.415, 0.12, 0.05, -30)):
        m.vbox((cx, cy, cz), (w, h, 0.035), color=MOLT, style="glow", emit=0.85, px=0.05, seed=722, rot=(0, 0, ang))

    # 腰带 + 金扣 + 熔核 + 甲裙 / 战袍 / 侧甲
    m.vbox((0, 1.56, 0), (1.46, 0.15, 0.87), color=IRON, style="metal", px=0.10, seed=724,
           bands=[(0, 1, IRON_L, 0.0), (1, 2, GOLD_D, 0.08)])
    m.vbox((0, 1.56, 0.465), (0.30, 0.21, 0.08), color=GOLD, style="metal", px=0.07, seed=725,
           bands=[(0, 1, GOLD_L, 0.1)])
    m.vbox((0, 1.56, 0.51), (0.13, 0.11, 0.035), color=MOLT_HOT, style="glow", emit=0.95, seed=726)
    tas_pal = {"C": CRIM, "c": CRIM_L, "d": CRIM_D, "G": GOLD, "g": GOLD_D, "O": (MOLT, 0.8), "o": (MOLT_HOT, 0.95)}
    tas_tex = pix([
        "dCCCCd", "CCcCcC", "dCCCCd", "CCcCcC", "dgGGgd", "GGggGG", "dCCCCd", "dCCCCd",
    ], tas_pal)
    for sx in (1, -1):
        m.vbox((0.37 * sx, 1.24, 0.44), (0.44, 0.52, 0.10), style="metal", px=0.075, seed=727 + sx, faces={
            "+z": tas_tex, "-z": tas_tex, "+x": tas_tex, "-x": tas_tex,
            "+y": gen_tex(CRIM, 6, 6, "metal", seed=729 + sx), "-y": gen_tex(GOLD_D, 6, 6, "metal", seed=731 + sx)})
        m.vbox((0.37 * sx, 1.24, -0.44), (0.44, 0.52, 0.10), style="metal", px=0.075, seed=733 + sx, faces={
            "+z": tas_tex, "-z": tas_tex, "+x": tas_tex, "-x": tas_tex,
            "+y": gen_tex(CRIM, 6, 6, "metal", seed=735 + sx), "-y": gen_tex(GOLD_D, 6, 6, "metal", seed=737 + sx)})
        m.vbox((0.78 * sx, 1.26, 0.06), (0.14, 0.44, 0.62), color=CRIM_D, style="metal", px=0.08, seed=739 + sx,
               bands=[(0, 1, CRIM, 0.0), (3, 4, GOLD_D, 0.08)])
    # 中央战袍（暗红布料 + 金边 + 余烬符文）
    tab = {"D": CAPE, "d": "#2a0b10", "C": CAPE_L, "G": GOLD_D, "g": GOLD, "E": (MOLT, 0.8), "e": (MOLT_HOT, 0.95)}
    tab_tex = pix([
        "gDDDDDDg", "DDEeeEDD", "DDEooEDD", "DDDeeDDD", "dDDDDDDd", "DDEeeEDD", "DDEooEDD", "DDDeeDDD", "dDDDDDDd",
    ], tab)
    m.vbox((0, 1.13, 0.46), (0.30, 0.72, 0.07), style="cloth", px=0.075, seed=741, faces={
        "+z": tab_tex, "-z": tab_tex, "+x": gen_tex(CAPE, 3, 8, "cloth", seed=742), "-x": gen_tex(CAPE, 3, 8, "cloth", seed=743),
        "+y": gen_tex(CAPE_L, 4, 3, "cloth", seed=744), "-y": gen_tex(GOLD_D, 4, 3, "cloth", seed=745)})

    # ---------------- 破披风（背后，暗红像素 + 余烬边） ----------------
    cp = {"C": CAPE, "c": CAPE_L, "d": "#2a0b10", "E": (MOLT, 0.7), "e": (MOLT_HOT, 0.85), "G": GOLD_D}
    cape_long = pix([
        "dCCcCCCCcCd",
        "dCCCCcCCCCd",
        "dCcCCCCCCcd",
        "dCCCCECCCcd",
        "dCCcCCCCCCd",
        "dCCCCCCcCCd",
        "dCECCCCCCCd",
        "dCCcCCCcCCd",
        "dCCCCCCCCEd",
        "dCcCCCCCCcd",
        "dCCCCcCCCCd",
        "dGGGGGGGGGd",
    ], cp)
    cape_flat = pix([
        "dCCcCCCCcCd",
        "dCCCCcCCCCd",
        "dCcCCCCCCcd",
        "dCCCCCCcCCd",
        "dCCcCCCCCCd",
        "dCCCCECCCcd",
        "dCcCCCCCCcd",
        "dCCCCcCCCCd",
        "dGGGGGGGGGd",
    ], cp)
    for dx, yy, hh, w, ang, sd in ((-0.44, 2.12, 1.56, 0.46, 4, 751), (0.02, 2.02, 1.76, 0.48, -2, 753), (0.46, 2.14, 1.50, 0.44, -5, 755)):
        m.vbox((dx, yy, -0.56 - 0.02 * (sd - 751)), (w, hh, 0.10), style="cloth", px=0.085, seed=sd, rot=(5, 0, ang), faces={
            "+z": cape_flat, "-z": cape_long, "+x": gen_tex(CAPE, 2, 12, "cloth", seed=sd + 1),
            "-x": gen_tex(CAPE, 2, 12, "cloth", seed=sd + 2),
            "+y": gen_tex(CAPE_L, 4, 3, "cloth", seed=sd + 3), "-y": gen_tex(CAPE, 4, 3, "cloth", seed=sd + 4)})
    for dx, yy, hh, w, sd in ((-0.52, 1.12, 0.46, 0.28, 757), (-0.16, 1.02, 0.56, 0.28, 759),
                              (0.22, 1.08, 0.50, 0.28, 761), (0.58, 1.18, 0.38, 0.24, 763)):
        m.vbox((dx, yy, -0.585), (w, hh, 0.09), style="cloth", px=0.085, seed=sd, rot=(4, 0, 0), faces={
            "+z": cape_flat, "-z": cape_long, "+x": gen_tex(CAPE, 2, 5, "cloth", seed=sd + 1),
            "-x": gen_tex(CAPE, 2, 5, "cloth", seed=sd + 2),
            "+y": gen_tex(CAPE, 3, 3, "cloth", seed=sd + 3), "-y": gen_tex(GOLD_D, 3, 3, "cloth", seed=sd + 4)})

    # ---------------- 巨型肩甲 + 骨刺 ----------------
    pad_pal = {"C": CRIM, "c": CRIM_L, "d": CRIM_D, "h": CRIM_HI, "G": GOLD_D, "g": GOLD, "R": GOLD_L, "I": IRON}
    pad_tex = pix([
        "dCCcCCCCd", "CCcCCCCCC", "CCCCcCCCC", "gGGGGGGGg", "dCCcCCCCd", "CChCCCCcC",
    ], pad_pal)
    pad_top = pix([
        "dCCCcCCCd", "CCcCCCCCC", "CCCCcCCCC", "gGGGGGGGg",
    ], pad_pal)
    for sx in (1, -1):
        m.vbox((1.02 * sx, 2.86, 0.02), (0.66, 0.34, 0.92), style="metal", px=0.085, seed=771 + sx,
               bands=[(0, 1, CRIM_L, 0.0), (2, 3, GOLD_D, 0.08)])
        m.vbox((1.02 * sx, 3.05, 0.02), (0.76, 0.26, 0.96), style="metal", px=0.085, seed=773 + sx, faces={
            "+z": pad_tex, "-z": pad_tex, "+x": pad_tex, "-x": pad_tex,
            "+y": pad_top, "-y": gen_tex(CRIM_D, 9, 8, "metal", seed=775 + sx)})
        m.vbox((1.02 * sx, 3.22, 0.02), (0.54, 0.12, 0.72), color=CRIM_HI, style="metal", px=0.08, seed=777 + sx,
               bands=[(0, 1, CRIM_L, 0.0)])
        m.vbox((1.04 * sx, 2.72, 0.02), (0.70, 0.10, 0.98), color=GOLD_D, style="metal", px=0.08, seed=779 + sx,
               bands=[(0, 1, GOLD, 0.08)])
        # 正面金饰/宝石像素
        m.vbox((1.02 * sx, 3.05, 0.505), (0.34, 0.16, 0.035), color=GOLD, style="metal", px=0.06, seed=781 + sx,
               bands=[(0, 1, GOLD_L, 0.1)])
        m.vbox((1.02 * sx, 3.05, 0.53), (0.10, 0.10, 0.03), color=MOLT_HOT, style="glow", emit=0.9, seed=783 + sx)
        # 肩骨刺（三阶，外上方）
        for (px_, py_, pz_, w, h, dp, ang, col, sd) in (
                (1.08, 3.22, -0.06, 0.27, 0.32, 0.28, 6, BONE, 785),
                (1.17, 3.42, -0.10, 0.18, 0.26, 0.20, 12, BONE, 787),
                (1.24, 3.58, -0.13, 0.10, 0.18, 0.13, 16, "#fff6e0", 789)):
            m.vbox((px_ * sx, py_, pz_), (w, h, dp), color=col, style="bone", px=0.06, seed=sd + sx, rot=(0, 0, -ang * sx),
                   bands=[(0, 1, "#fff6e0", 0.0)])
        m.vbox((0.90 * sx, 3.32, -0.34), (0.19, 0.34, 0.22), color=BONE_D, style="bone", px=0.06, seed=791 + sx,
               rot=(-16, 0, -8 * sx))

    # ---------------- 头部（8×8 像素熔眼 + 獠牙）+ 王冠 + 骨角 ----------------
    hp = {"C": CRIM, "c": CRIM_L, "d": CRIM_D, "R": CRIM_HI, "I": IRON, "i": IRON_L,
          "E": ("#ffb347", 1.0), "e": ("#ffe7a0", 1.0), "B": BONE, "M": "#1a0c0d", "G": GOLD_D, "g": GOLD}
    face_f = pix([
        "CccCCccC",
        "CIIIIIIC",
        "CIICCIIC",
        "CEECCEEC",
        "CCCCCCCC",
        "CCdCCdCC",
        "CBMMMMBC",
        "dCBMMBCd",
    ], hp)
    face_b = pix([
        "dCCcCCCC",
        "CCcCCCCC",
        "CCCCcCCC",
        "CCcCCCCC",
        "CCCCCCcC",
        "CCcCCCCC",
        "dCCCCCCd",
        "dCCCCCCd",
    ], hp)
    face_s = pix([
        "dCCcCCCC",
        "CCcCCCCC",
        "CCCCcCCC",
        "CCcCCCCC",
        "CCCCCCcC",
        "CCcCCCCC",
        "dCCCCCCd",
        "dCCCCCCd",
    ], hp)
    m.vbox((0, 3.35, 0.06), (0.90, 0.90, 0.90), style="cloth", px=0.10, seed=801, faces={
        "+z": face_f, "-z": face_b, "+x": face_s, "-x": face_s,
        "+y": gen_tex(CRIM, 8, 8, "metal", seed=802), "-y": gen_tex("#140d0e", 8, 8, "cloth", seed=803)})
    # 下颌獠牙（立体骨牙）
    for sx in (1, -1):
        m.vbox((0.24 * sx, 3.06, 0.52), (0.11, 0.26, 0.11), color=BONE, style="bone", px=0.05, seed=804 + sx,
               rot=(-10, 0, 6 * sx), bands=[(0, 1, "#fff6e0", 0.0)])
    # 暗金王冠（冠环 + 多枚阶梯冠齿 + 熔橙宝石）
    crown_pal = {"G": GOLD_D, "g": GOLD, "R": GOLD_L, "o": (MOLT, 0.8), "e": (MOLT_HOT, 0.95), "I": IRON}
    band_tex = pix(["GgRRgGGg", "GGgGgGgG", "GgGGgGgG", "gGGgGGGg"], crown_pal)
    m.vbox((0, 3.86, 0.06), (0.98, 0.20, 0.98), style="metal", px=0.08, seed=811, faces={
        "+z": band_tex, "-z": band_tex, "+x": band_tex, "-x": band_tex,
        "+y": gen_tex(GOLD_D, 8, 8, "metal", seed=812), "-y": gen_tex(IRON, 8, 8, "metal", seed=813)})
    for sx in (1, -1):
        m.vbox((0.49 * sx, 3.86, 0.06), (0.035, 0.11, 0.11), color=MOLT_HOT, style="glow", emit=0.9, seed=814 + sx)
    m.vbox((0, 3.87, 0.56), (0.16, 0.14, 0.035), color=MOLT_HOT, style="glow", emit=0.95, seed=816)
    m.vbox((0, 3.87, 0.578), (0.07, 0.07, 0.02), color="#fff6cc", style="glow", emit=1.0, seed=817)
    # 冠齿：前中 / 前侧 / 外侧 / 侧后 / 后
    spikes = [
        (0.0, 4.14, 0.50, 0.22, 0.42, 0.22, 0, GOLD, 0.15),
        (0.0, 4.42, 0.50, 0.11, 0.20, 0.11, 0, GOLD_L, 0.3),
        (0.30, 4.08, 0.46, 0.16, 0.36, 0.16, 8, GOLD, 0.15),
        (0.30, 4.32, 0.46, 0.09, 0.18, 0.09, 8, GOLD_L, 0.3),
        (-0.30, 4.08, 0.46, 0.16, 0.36, 0.16, -8, GOLD, 0.15),
        (-0.30, 4.32, 0.46, 0.09, 0.18, 0.09, -8, GOLD_L, 0.3),
        (0.48, 4.00, 0.32, 0.14, 0.30, 0.14, 12, GOLD_D, 0.08),
        (0.48, 4.20, 0.32, 0.08, 0.16, 0.08, 12, GOLD, 0.2),
        (-0.48, 4.00, 0.32, 0.14, 0.30, 0.14, -12, GOLD_D, 0.08),
        (-0.48, 4.20, 0.32, 0.08, 0.16, 0.08, -12, GOLD, 0.2),
        (0.56, 4.00, 0.02, 0.14, 0.30, 0.14, 16, GOLD_D, 0.08),
        (-0.56, 4.00, 0.02, 0.14, 0.30, 0.14, -16, GOLD_D, 0.08),
        (0.26, 3.98, -0.38, 0.15, 0.26, 0.15, 0, GOLD_D, 0.08),
        (-0.26, 3.98, -0.38, 0.15, 0.26, 0.15, 0, GOLD_D, 0.08),
        (0.0, 4.00, -0.46, 0.17, 0.30, 0.17, 0, GOLD, 0.15),
        (0.0, 4.20, -0.46, 0.09, 0.16, 0.09, 0, GOLD_L, 0.3),
    ]
    for i, (sx_, sy_, sz_, w, h, dp, ang, cc, em_) in enumerate(spikes):
        m.vbox((sx_, sy_, sz_), (w, h, dp), color=cc, style="gold", px=0.055, seed=820 + i, rot=(0, 0, ang),
               emit=em_, bands=[(0, 1, GOLD_L, max(em_, 0.25))])
    # 骨角（三阶向外上方弯曲）
    for sx in (1, -1):
        for (px_, py_, pz_, w, h, dp, ang, col, sd) in (
                (0.54, 3.60, 0.02, 0.25, 0.28, 0.28, 24, BONE, 851),
                (0.76, 3.80, -0.02, 0.20, 0.26, 0.22, 36, BONE, 853),
                (0.93, 4.00, -0.08, 0.14, 0.24, 0.16, 44, BONE, 855),
                (1.05, 4.17, -0.12, 0.09, 0.17, 0.10, 50, "#fff6e0", 857)):
            m.vbox((px_ * sx, py_, pz_), (w, h, dp), color=col, style="bone", px=0.055, seed=sd + sx, rot=(0, 0, -ang * sx),
                   bands=[(0, 1, "#fff6e0", 0.0)])

    # ---------------- 右臂：巨型方块斩刀 ----------------
    ap = {"C": CRIM, "c": CRIM_L, "d": CRIM_D, "G": GOLD_D, "g": GOLD, "R": GOLD_L, "I": IRON, "i": IRON_L,
          "O": (MOLT, 0.85), "o": (MOLT_HOT, 0.95), "S": STEEL, "K": K}
    arm_tex = pix([
        "dCCCcCd", "CCcCCCC", "CChCCcC", "dCCcCCd", "CCcCCcC", "dCCCCCd",
        "GGgGgGG", "GgGGGgG", "dCCcCCd", "CCcCCcC", "dCCcCCd", "GGgGgGG",
    ], ap)
    blade_pal = {"I": IRON, "i": IRON_L, "C": CRIM_D, "c": CRIM, "G": GOLD_D, "g": GOLD, "R": GOLD_L,
                 "O": (MOLT, 0.88), "o": (MOLT_HOT, 0.98), "S": STEEL}
    # 刀身侧面像素图（8 宽 × 14 高；列 0 = 刀前缘，行 13 = 刃底）
    blade_profile = pix([
        "gGGGGGGd",
        "GgRRRRgG",
        "GgIiCCig",
        "sGiiCOCi",
        "ssIiCOCi",
        "sSIiCCiI",
        "sSIiiiiI",
        "sSiiiiII",
        "OSiiiiII",
        "OOiiiiII",
        "OOiiiiiI",
        "oOOiiiiI",
        "ooOOiiiI",
        "doOOOIIK",
    ], blade_pal)
    blade_profile_flip = (np.fliplr(blade_profile[0]).copy(), np.fliplr(blade_profile[1]).copy())
    blade_edge = pix([
        "gGg", "gRg", "GIG", "Iii", "Iii", "Iii", "Iii", "Iii", "Oii", "OOi", "OOi", "oOi", "oOi", "dOK",
    ], blade_pal)
    # 右臂（前伸 48°，握持刀柄）
    m.push(pos=(1.02, 2.80, 0.02), rot=(-48, 0, 6))
    m.vbox((0, -0.60, 0), (0.60, 1.20, 0.60), style="metal", px=0.085, seed=871, faces={
        "+z": arm_tex, "-z": arm_tex, "+x": arm_tex, "-x": arm_tex,
        "+y": gen_tex(CRIM_D, 8, 8, "metal", seed=872), "-y": gen_tex(IRON, 8, 8, "metal", seed=873)})
    m.vbox((0.33, -0.78, 0.0), (0.12, 0.38, 0.46), color=GOLD_D, style="metal", px=0.07, seed=874,
           bands=[(0, 1, GOLD, 0.1), (3, 4, GOLD_D, 0.0)])
    m.vbox((0, -1.27, 0.0), (0.68, 0.24, 0.68), color=GOLD_D, style="metal", px=0.075, seed=875,
           bands=[(0, 1, GOLD, 0.12), (2, 3, GOLD_L, 0.15)])
    m.pop()

    # 巨型斩刀（宽刃握于体前右侧：刀身高 1.12、厚 0.24、向前探出；暗金刀脊 + 熔橙刃口）
    m.vbox((1.14, 1.62, 1.12), (0.24, 1.12, 0.66), style="metal", px=0.08, seed=876, rot=(-6, 0, 0), faces={
        "+x": blade_profile, "-x": blade_profile_flip, "+z": blade_edge, "-z": blade_edge,
        "+y": gen_tex(GOLD_D, 3, 8, "metal", seed=877), "-y": gen_tex(MOLT_HOT, 3, 8, "glow", seed=878, emit=0.95)})
    m.vbox((1.10, 1.56, 1.52), (0.20, 0.94, 0.26), style="metal", px=0.08, seed=879, rot=(-12, 0, 0), faces={
        "+x": blade_profile, "-x": blade_profile_flip, "+z": blade_edge, "-z": blade_edge,
        "+y": gen_tex(GOLD_D, 3, 8, "metal", seed=880), "-y": gen_tex(MOLT_HOT, 3, 8, "glow", seed=881, emit=0.95)})
    # 前缘上挑钩 + 下钩
    m.vbox((1.06, 2.12, 1.64), (0.17, 0.36, 0.23), color=GOLD, style="gold", px=0.065, seed=882, rot=(-26, 0, 0),
           bands=[(0, 1, GOLD_L, 0.15), (1, 2, GOLD, 0.08)])
    m.vbox((1.08, 1.15, 1.68), (0.19, 0.30, 0.17), color=IRON, style="metal", px=0.065, seed=883, rot=(16, 0, 0),
           bands=[(0, 1, IRON_L, 0.0), (3, 4, MOLT, 0.85)])
    # 暗金刀脊（上缘）+ 熔橙刃口（下缘/前缘）+ 侧面熔纹
    m.vbox((1.14, 2.215, 1.12), (0.32, 0.13, 0.74), color=GOLD_D, style="gold", px=0.065, seed=884, rot=(-6, 0, 0),
           bands=[(0, 1, GOLD, 0.12), (1, 2, GOLD_L, 0.2)])
    m.vbox((1.14, 1.035, 1.12), (0.28, 0.08, 0.70), color=MOLT_HOT, style="glow", emit=0.94, seed=885, rot=(-6, 0, 0))
    m.vbox((1.09, 1.50, 1.695), (0.23, 0.64, 0.065), color=MOLT, style="glow", emit=0.92, seed=886, rot=(-12, 0, 0))
    m.vbox((1.265, 1.62, 1.00), (0.04, 0.48, 0.28), color=MOLT, style="glow", emit=0.9, seed=887, rot=(-6, 0, 0))
    m.vbox((1.265, 1.72, 1.36), (0.04, 0.28, 0.14), color=MOLT_HOT, style="glow", emit=0.92, seed=888, rot=(-12, 0, 0))
    # 刀柄护手 + 熔核
    m.vbox((1.14, 1.89, 0.84), (0.46, 0.32, 0.28), color=GOLD_D, style="gold", px=0.07, seed=889,
           bands=[(0, 1, GOLD, 0.15), (2, 3, GOLD_L, 0.2)])
    m.vbox((1.14, 1.89, 0.995), (0.13, 0.13, 0.04), color=MOLT_HOT, style="glow", emit=0.95, seed=890)

    # ---------------- 左臂：巨拳 + 骨指虎 ----------------
    m.push(pos=(-1.02, 2.80, 0.02), rot=(-26, 0, 1))
    m.vbox((0, -0.60, 0), (0.60, 1.20, 0.60), style="metal", px=0.085, seed=891, faces={
        "+z": arm_tex, "-z": arm_tex, "+x": arm_tex, "-x": arm_tex,
        "+y": gen_tex(CRIM_D, 8, 8, "metal", seed=892), "-y": gen_tex(IRON, 8, 8, "metal", seed=893)})
    m.vbox((-0.33, -0.78, 0.0), (0.12, 0.38, 0.46), color=GOLD_D, style="metal", px=0.07, seed=894,
           bands=[(0, 1, GOLD, 0.1), (3, 4, GOLD_D, 0.0)])
    m.vbox((0, -1.40, 0.02), (0.70, 0.46, 0.72), color=IRON, style="metal", px=0.085, seed=895,
           bands=[(0, 1, IRON_L, 0.0), (2, 3, GOLD_D, 0.1), (3, 4, IRON_L, 0.0)])
    fist_map = pix(["IiKiiKiI", "iKiiKiKi", "KiiKiiKi", "GGgGGgGG", "IiKiiKiI", "IiiKiiKI"], ap)
    m.vbox((0, -1.78, 0.08), (0.74, 0.44, 0.72), style="metal", px=0.085, seed=896, faces={
        "+z": fist_map, "-z": fist_map, "+x": fist_map, "-x": fist_map,
        "+y": gen_tex(IRON_L, 8, 8, "metal", seed=897), "-y": gen_tex(IRON, 8, 8, "metal", seed=898)})
    for kx in (-0.24, 0.0, 0.24):
        m.vbox((kx, -2.10, 0.12), (0.15, 0.34, 0.17), color=BONE, style="bone", px=0.055, seed=899, rot=(-10, 0, 0),
               bands=[(0, 1, "#fff6e0", 0.0)])
        m.vbox((kx, -2.32, 0.20), (0.09, 0.18, 0.11), color="#fff6e0", style="bone", px=0.045, seed=900, rot=(-24, 0, 0))
    m.vbox((0.34, -1.86, 0.12), (0.14, 0.32, 0.16), color=BONE_D, style="bone", px=0.055, seed=901, rot=(-18, 0, 18))
    m.vbox((0, -1.78, 0.44), (0.26, 0.32, 0.05), color=MOLT, style="glow", emit=0.86, seed=902)
    m.pop()
    return m


# --------------------------------------------------------------------------- #
# 角色注册表（其余角色在下方继续定义）
# --------------------------------------------------------------------------- #

CHARS = {}


def register(name, builder, target_h, canvas=(200, 240), anchor=(100, 222), shadow_rx=42.0,
             target_w=176.0, margin=6.0, max_ss=None, **kw):
    CHARS[name] = dict(builder=builder, target_h=target_h, canvas=canvas, anchor=anchor,
                       shadow_rx=shadow_rx, target_w=target_w, margin=margin, **kw)


register("survivor", build_survivor, target_h=164, shadow_rx=46.0, target_w=178.0, shadow_peak=0.62, bloom_gain=0.95)
register("walker", build_walker, target_h=154, shadow_rx=45.0, target_w=180.0, shadow_peak=0.62, bloom_gain=1.0)
register("hunter", build_hunter, target_h=156, shadow_rx=48.0, target_w=190.0, shadow_peak=0.62, bloom_gain=1.05)
register("priest", build_priest, target_h=170, shadow_rx=48.0, target_w=186.0, shadow_peak=0.62, bloom_gain=1.05)
register("brute", build_brute, target_h=186, shadow_rx=60.0, target_w=192.0, shadow_peak=0.66, bloom_gain=1.0)
register("king", build_king, target_h=300, canvas=(320, 384), anchor=(160, 354), shadow_rx=100.0, target_w=288.0,
         margin=8.0, shadow_peak=0.68, bloom_gain=1.05)


# --------------------------------------------------------------------------- #
# 生成与预览
# --------------------------------------------------------------------------- #

def fit_scale(model: Model, cfg, elev=40.0):
    max_h, max_l, max_r, per = render_bounds(model.faces, elev=elev)
    W, H = cfg["canvas"]
    ax, ay = cfg["anchor"]
    mg = cfg["margin"]
    avail_w = cfg["target_w"] * 0.5
    s = cfg["target_h"] / max_h
    s = min(s, (ax - mg) / max(max_l, 1e-6), (W - ax - mg) / max(max_r, 1e-6), avail_w / max(max_l, max_r, 1e-6) if avail_w else 1e9)
    below_max = max(p[1] for p in per)
    if below_max > 1e-4:
        s = min(s, (H - ay - mg) / below_max)
    return s, max_h, max_l, max_r


def render_character(name: str, out_dir: Path, ss: int = 3):
    cfg = CHARS[name]
    model = cfg["builder"]()
    extra = cfg.get("extra_faces", None)
    if extra:
        model.faces.extend(extra)
    s, max_h, max_l, max_r = fit_scale(model, cfg)
    W, H = cfg["canvas"]
    ax, ay = cfg["anchor"]
    out_dir.mkdir(parents=True, exist_ok=True)
    imgs = []
    for i in range(8):
        yaw = (2 - i) * 45.0
        im = render_sprite(
            model.faces, yaw, (W, H), (ax, ay), s, ss=ss,
            shadow_rx=cfg["shadow_rx"], shadow_peak=cfg.get("shadow_peak", 0.56),
            bloom_gain=cfg.get("bloom_gain", 1.0), inner_strength=cfg.get("inner_strength", 1.0),
            emit_gain=cfg.get("emit_gain", 1.45),
        )
        im.save(out_dir / f"{name}_{i}.png")
        imgs.append(im)
    return imgs, s


def load_font(size: int, bold: bool = False):
    cands = []
    if bold:
        cands += [Path("C:/Windows/Fonts/msyhbd.ttc"), Path("C:/Windows/Fonts/msyhbd.ttf")]
    cands += [ROOT.parent.parent / "scenes" / "fonts" / "AlibabaPuHuiTi-3-55-Regular.ttf",
              Path("C:/Windows/Fonts/msyh.ttc"), Path("C:/Windows/Fonts/simhei.ttf")]
    for c in cands:
        try:
            if Path(c).exists():
                return ImageFont.truetype(str(c), size)
        except Exception:
            pass
    return ImageFont.load_default()


# --------------------------------------------------------------------------- #
# 胸像 / 阵容插画 / 部件规格导出 / 预览总览
# --------------------------------------------------------------------------- #

DISPLAY = {
    "survivor": (110, 132, "夜班幸存者", "NIGHT-WATCH SURVIVOR", "#f3b04a"),
    "walker": (104, 125, "泄漏感染者", "LEAKER", "#c8ff4a"),
    "hunter": (104, 125, "裂爪猎手", "CLAW HUNTER", "#ff6cc4"),
    "priest": (108, 130, "双焰祭司", "TWINFLAME PRIEST", "#ff9a3a"),
    "brute": (132, 158, "覆甲搬运工", "ARMORED PORTER", "#e8842e"),
    "king": (240, 288, "猩红狂王", "CRIMSON KING", "#ffcf52"),
}


def rr_mask(box, rad, S=384):
    m = Image.new("L", (S, S), 0)
    ImageDraw.Draw(m).rounded_rectangle(box, radius=rad, fill=255)
    return np.asarray(m, np.float32) / 255.0


def make_portrait(out_dir: Path) -> Path:
    """128×128 幸存者胸像徽章：Minecraft 风 3D 体素胸像 + 深色底 + 琥珀轮廓/描边。"""
    S = 384
    model = build_survivor()
    render = render_sprite(
        model.faces, yaw_deg=15.0, canvas=(S, 560), anchor=(0.0, 0.0), scale=252.0,
        ss=2, elev=9.0, shadow=False, align="origin", origin=(192.0, 700.0),
        bloom_gain=1.06, inner_strength=1.0, outline_k=1.6, emit_gain=1.35, ao_ref=2.2,
    )
    bb = render.getbbox()
    top_cut = max(0, bb[1] - 20)
    bust = render.crop((0, top_cut, S, min(render.height, top_cut + 344)))   # 头顶留 20px 余量 → 胸口
    bust_a = np.asarray(bust, np.float32) / 255.0

    yy, xx = np.mgrid[0:S, 0:S].astype(np.float32)
    # ---- 深青底 + 像素格 + 暖光 ----
    t = np.clip(yy / S, 0.0, 1.0)
    top = np.array([30, 68, 73], np.float32)
    bot = np.array([8, 20, 23], np.float32)
    bg = top[None, None, :] * (1 - t[..., None]) + bot[None, None, :] * t[..., None]
    d = np.sqrt((xx - 192) ** 2 + (yy - 150) ** 2) / 235.0
    bg += np.array([26, 60, 60], np.float32)[None, None, :] * (np.clip(1 - d, 0, 1) ** 2)[..., None] * 1.0
    d2 = np.sqrt((xx - 66) ** 2 + (yy - 46) ** 2) / 190.0
    bg += np.array([255, 172, 82], np.float32)[None, None, :] * (np.clip(1 - d2, 0, 1) ** 2.2)[..., None] * 0.36
    blk = ((xx // 24).astype(int) + (yy // 24).astype(int)) % 2
    bg += blk[..., None].astype(np.float32) * 2.6 - 0.8
    streak = np.exp(-(((xx * 0.55 + yy * 0.45) - 128) / 52.0) ** 2) * np.clip(1 - yy / S, 0, 1)
    bg += np.array([255, 196, 110], np.float32)[None, None, :] * streak[..., None] * 0.08
    rr = np.sqrt(((xx - 192) / 215.0) ** 2 + ((yy - 192) / 215.0) ** 2)
    bg *= np.clip(1.13 - 0.38 * rr ** 2, 0.52, 1.12)[..., None]
    bg = np.clip(bg, 0, 255).astype(np.uint8)

    outer = rr_mask((3, 3, S - 4, S - 4), 70)
    inner = rr_mask((16, 16, S - 17, S - 17), 58)
    ring = np.clip(outer - inner, 0, 1)
    ink_ring = np.clip(outer - rr_mask((8, 8, S - 9, S - 9), 65), 0, 1)

    # ---- 胸像贴片（暖光轮廓 + 投影） ----
    layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    layer.paste(bust, (0, 16))
    la = np.asarray(layer, np.float32) / 255.0
    a = la[..., 3]
    al = Image.fromarray((a * 255).astype(np.uint8), "L")
    dil = np.asarray(al.filter(ImageFilter.MaxFilter(11)).filter(ImageFilter.GaussianBlur(2.4)), np.float32) / 255.0
    rim = np.clip(dil - a, 0.0, 1.0)
    shadow_b = np.asarray(al.filter(ImageFilter.GaussianBlur(14.0)), np.float32) / 255.0
    shadow_b = np.roll(shadow_b, 8, axis=0) * 0.55

    out = bg.astype(np.float32) / 255.0
    out = out * (1.0 - (np.clip(shadow_b, 0, 0.7) * 0.55 * inner)[..., None])
    # 琥珀暖轮廓（人物背后；左上更亮）
    lt = np.exp(-(((xx - 58) / 195.0) ** 2 + ((yy - 40) / 160.0) ** 2)).astype(np.float32)
    rim_rgb = np.array([1.0, 0.72, 0.34], np.float32)
    rim_w = np.clip(rim * (0.50 + 0.85 * lt), 0.0, 1.0)
    out = out * (1 - (rim_w * 0.95 * inner)[..., None]) + rim_rgb[None, None, :] * (rim_w * 0.95 * inner)[..., None]
    # 胸像叠在背景上（只显示在徽章内）+ 左上来暖光
    ba = a * inner
    bl = np.clip(la[..., :3] + np.array([0.15, 0.08, 0.02], np.float32)[None, None, :] * (lt * 0.9)[..., None], 0.0, 1.0)
    out = out * (1 - ba[..., None]) + bl * ba[..., None]
    # 底部轻微压暗，让胸像融入深色底
    fade = np.clip((yy - 300) / 84.0, 0, 1) * inner
    out = out * (1 - fade[..., None] * 0.38)
    # 琥珀环（左上亮 → 右下深）
    tt = np.clip((xx + yy) / (2.0 * S), 0, 1)
    ring_col = (np.array([1.0, 0.80, 0.44], np.float32)[None, None, :] * (1 - tt[..., None])
                + np.array([0.82, 0.50, 0.16], np.float32)[None, None, :] * tt[..., None])
    out = out * (1 - ring[..., None]) + ring_col * ring[..., None]
    # 顶部高光弧
    hi = np.exp(-(((xx - 120) / 120.0) ** 2 + ((yy - 12) / 8.0) ** 2)) * ring
    out = out + np.array([1.0, 0.93, 0.74], np.float32)[None, None, :] * (hi * 0.55)[..., None]
    # 外圈墨线 + 内圈细暗线
    ink = np.array([0.03, 0.05, 0.06], np.float32)
    out = out * (1 - ink_ring[..., None] * 0.92) + ink[None, None, :] * ink_ring[..., None] * 0.92
    inner_line = np.clip(rr_mask((13, 13, S - 14, S - 14), 60) - rr_mask((17, 17, S - 18, S - 18), 57), 0, 1)
    out = out * (1 - inner_line[..., None] * 0.6) + ink[None, None, :] * inner_line[..., None] * 0.6

    arr = np.zeros((S, S, 4), np.uint8)
    arr[..., :3] = np.clip(np.round(out * 255.0), 0, 255).astype(np.uint8)
    arr[..., 3] = np.clip(np.round(outer * 255.0), 0, 255).astype(np.uint8)
    arr[arr[..., 3] == 0, :3] = 0
    im = Image.fromarray(arr, "RGBA").resize((128, 128), Image.Resampling.LANCZOS)
    out_path = out_dir / "portrait_survivor.png"
    im.save(out_path)
    return out_path


def render_pose(name: str, yaw_deg: float, target_h: float, ss: int = 3, pad_x: int = 16, pad_top: int = 16):
    """按指定朝向/高度渲染单体（透明底 + 接触阴影），用于菜单阵容插画。"""
    cfg = CHARS[name]
    model = cfg["builder"]()
    allv = np.concatenate([f.verts for f in model.faces], axis=0)
    cosE, sinE = math.cos(math.radians(40.0)), math.sin(math.radians(40.0))
    Wv = allv @ rot_y(math.radians(yaw_deg)).T
    sy = -Wv[:, 1] * cosE + Wv[:, 2] * sinE
    sx = Wv[:, 0]
    foot = allv[:, 1] <= 0.03
    anchor_rel = float(sy[foot].max())
    above = anchor_rel - float(sy.min())
    below = float(sy.max()) - anchor_rel
    s = target_h / (above + below)
    left, right = float(-sx.min()), float(sx.max())
    srx = cfg["shadow_rx"] * (target_h / cfg["target_h"])
    pad_bot = 18 + int(srx * 0.29) + 4
    W = int(math.ceil((left + right) * s)) + 2 * pad_x + 4
    H = int(math.ceil((above + below) * s)) + pad_top + pad_bot + 4
    anchor = (pad_x + 2 + left * s, pad_top + 2 + above * s)
    im = render_sprite(model.faces, yaw_deg, (W, H), anchor, s, ss=ss, elev=40.0,
                       shadow_rx=srx, shadow_peak=cfg.get("shadow_peak", 0.62),
                       bloom_gain=cfg.get("bloom_gain", 1.0), emit_gain=cfg.get("emit_gain", 1.45))
    return im, anchor, s


def make_lineup(out_dir: Path) -> Path:
    """菜单 / 图鉴用 6 角色 3D 感阵容插画（1800×720 透明底 RGBA）。"""
    W, H = 1840, 700
    canvas = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    glow = np.zeros((H, W, 4), np.float32)
    for cx, gy, rx, ry, col, al in ((250, 640, 330, 64, (36, 118, 116), 0.30), (840, 632, 480, 70, (120, 66, 44), 0.26),
                                    (1520, 646, 360, 74, (210, 86, 36), 0.24)):
        r = np.sqrt(((xx - cx) / rx) ** 2 + ((yy - gy - 4) / ry) ** 2)
        g = (np.clip(1 - r, 0, 1) ** 2) * al
        glow[..., :3] += np.array(col, np.float32)[None, None, :] * g[..., None]
        glow[..., 3] = np.maximum(glow[..., 3], g)
    canvas.alpha_composite(Image.fromarray(np.clip(glow, 0, 255).astype(np.uint8), "RGBA"))
    placements = [
        ("walker", -14.0, 290, 520, 600),
        ("hunter", -22.0, 278, 720, 596),
        ("priest", -8.0, 318, 905, 612),
        ("brute", -14.0, 340, 1135, 636),
        ("king", 9.0, 492, 1515, 648),
        ("survivor", 17.0, 366, 214, 642),
    ]
    for name, yaw, th, cx, gy in placements:
        im, anchor, s = render_pose(name, yaw, th, ss=3)
        canvas.alpha_composite(im, (int(cx - anchor[0]), int(gy - anchor[1])))
    out_path = out_dir / "menu_lineup.png"
    canvas.save(out_path)
    return out_path


def export_spec(out_path: Path) -> Path:
    """导出 6 个角色的方块部件清单（模型空间包围盒，米制，脚底 y=0，面朝 +Z）。"""
    chars = {}
    for name, cfg in CHARS.items():
        m = cfg["builder"]()
        parts = [dict(name=f"{name}_{i:03d}", **p) for i, p in enumerate(m.parts)]
        allv = np.concatenate([f.verts for f in m.faces], axis=0)
        dw, dh = DISPLAY[name][0], DISPLAY[name][1]
        chars[name] = {
            "display": {"w": dw, "h": dh},
            "canvas": {"w": cfg["canvas"][0], "h": cfg["canvas"][1], "anchor": [cfg["anchor"][0], cfg["anchor"][1]]},
            "bounds": {
                "min": [round(float(v), 3) for v in allv.min(axis=0)],
                "max": [round(float(v), 3) for v in allv.max(axis=0)],
            },
            "height": round(float(allv[:, 1].max()), 3),
            "partCount": len(parts),
            "parts": parts,
        }
    spec = {
        "schema": "zc-characters-spec/1",
        "units": "m",
        "facing": "+Z",
        "up": "+Y",
        "groundY": 0.0,
        "note": ("Minecraft 风体素角色方块部件布局（由 tools/gen_characters.py 的同一套 3D 模型编译）。"
                 "每个角色由若干长方体部件组成；pos 为模型空间包围盒中心，size 为 xyz 尺寸（米），"
                 "y=0 为脚底、面朝 +Z、+X 为角色左侧（正对镜头时画面右侧）；rot 为欧拉角（度，R=Ry·Rx·Rz，仅旋转件给出），"
                 "color 为像素贴图平均 sRGB 色，material 为面料/金属等风格提示，emissive>0 表示自发光件（眼睛/火焰/熔核/信号灯/反光条）。"
                 "供引擎实时 3D mesh 对齐造型、比例与配色参考。"),
        "characters": chars,
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(spec, ensure_ascii=False, indent=1), encoding="utf-8")
    return out_path


def _panel(W: int, H: int, top, bot, radius: int = 22, grain: float = 4.0, glows=(), lines=True):
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    t = np.clip(yy / max(1, H - 1), 0, 1)[..., None]
    arr = np.array(top, np.float32)[None, None, :] * (1 - t) + np.array(bot, np.float32)[None, None, :] * t
    rng = np.random.default_rng(2024)
    arr = arr + rng.normal(0, grain, (H, W, 1)).astype(np.float32)
    for gx, gy, gr, col, al in glows:
        d = np.sqrt((xx - gx) ** 2 + (yy - gy) ** 2) / gr
        arr += np.array(col, np.float32)[None, None, :] * (np.clip(1 - d, 0, 1) ** 2)[..., None] * al
    if lines:
        arr += (((xx // 36).astype(int) + (yy // 36).astype(int)) % 2)[..., None] * 2.0
    arr = np.clip(arr, 0, 255).astype(np.uint8)
    im = Image.fromarray(arr, "RGB").convert("RGBA")
    mask = Image.new("L", (W, H), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, W - 1, H - 1), radius=radius, fill=255)
    im.putalpha(mask)
    return im


def make_sheet(imgs_by_name: dict, out_path: Path, portrait_path: Path | None = None):
    """最终预览总览：深色底 8 方向（近实机缩放）+ 浅色底 8 方向（alpha/阴影检查）。"""
    SW = 1560
    order = ["survivor", "walker", "hunter", "priest", "brute", "king"]
    # 版面参数
    PX, PW = 20, SW - 40
    LABEL_W = 186
    CELL_W = (PW - LABEL_W - 26) / 8.0
    HEADER_H = 108
    COLH = 30
    dark_specs = {n: (1.06 if n != "king" else 0.86) for n in order}
    light_specs = {n: 0.72 for n in order}
    row_h_dark = {n: int(DISPLAY[n][1] * dark_specs[n]) + 28 for n in order}
    row_h_light = {n: int(DISPLAY[n][1] * light_specs[n]) + 24 for n in order}
    dark_h = 12 + COLH + sum(row_h_dark.values()) + 8
    light_h = 60 + COLH + sum(row_h_light.values()) + 8
    FOOT = 74
    SH = HEADER_H + dark_h + 18 + light_h + FOOT + 14
    sheet = Image.new("RGBA", (SW, SH), (10, 19, 21, 255))
    yy = np.linspace(0, 1, SH, dtype=np.float32)[:, None, None]
    base = np.array([13, 25, 28], np.float32)[None, None, :] * (1 - yy) + np.array([7, 14, 16], np.float32)[None, None, :] * yy
    sheet = Image.fromarray(np.broadcast_to(base, (SH, SW, 3)).astype(np.uint8), "RGB").convert("RGBA")
    d = ImageDraw.Draw(sheet)
    f_title = load_font(38, bold=True)
    f_sub = load_font(15)
    f_h2 = load_font(20, bold=True)
    f_cn = load_font(22, bold=True)
    f_en = load_font(11, bold=True)
    f_sm = load_font(12)
    f_xs = load_font(11)
    f_col = load_font(13, bold=True)
    f_big = load_font(64, bold=True)

    # ---------------- Header ----------------
    d.text((32, 18), "僵尸危机", font=f_big, fill=(255, 196, 106, 255))
    d.text((304, 30), "角色精灵 · Minecraft 体素 3D", font=f_title, fill=(242, 234, 216, 255))
    d.text((306, 78), "ZOMBIE CRISIS · 6 CHARACTERS × 8 DIRECTIONS · VOXEL-CUBE 3D RENDERER (40° ORTHO, 3× SS, INK OUTLINE + BLOOM)", font=f_sub, fill=(139, 180, 176, 255))
    d.rectangle((32, 104, SW - 32, 105), fill=(46, 76, 78, 255))
    if portrait_path and Path(portrait_path).exists():
        pim = Image.open(portrait_path).convert("RGBA").resize((84, 84), Image.Resampling.LANCZOS)
        sheet.alpha_composite(pim, (SW - 250, 12))
        d.text((SW - 158, 34), "portrait_survivor.png", font=f_sm, fill=(255, 214, 150, 255))
        d.text((SW - 158, 52), "128×128 · HUD 徽章 · 胸像", font=f_xs, fill=(150, 176, 172, 255))
        d.text((SW - 158, 68), "menu_lineup.png 1840×700", font=f_xs, fill=(150, 176, 172, 255))

    # ---------------- 深色底 8 方向 ----------------
    py = HEADER_H
    panel = _panel(PW, dark_h, (30, 52, 55), (23, 42, 45), radius=22, grain=3.5,
                   glows=((120, dark_h - 30, 380, (240, 170, 80), 0.16), (PW - 140, 40, 420, (70, 160, 160), 0.14)))
    sheet.alpha_composite(panel, (PX, py))
    dd = ImageDraw.Draw(sheet)
    dd.text((PX + 22, py + 14), "深色底 · 8 方向（接近实机显示尺寸）", font=f_h2, fill=(255, 214, 150, 255))
    dd.text((PX + PW - 420, py + 20), "DARK BG · 8 DIRECTIONS · NEAR IN-GAME SIZE", font=f_en, fill=(150, 180, 176, 255))
    col_y = py + 46
    dir_labels = ["0 · E 右", "1 · SE 右下", "2 · S 下", "3 · SW 左下", "4 · W 左", "5 · NW 左上", "6 · N 上", "7 · NE 右上"]
    for c, lab in enumerate(dir_labels):
        cx = PX + 20 + LABEL_W + c * CELL_W + CELL_W * 0.5
        dd.text((cx, col_y + 8), lab, font=f_col, fill=(178, 214, 210, 255), anchor="mm")
    ry = col_y + COLH
    for n in order:
        dw, dh, cn, en, accent = DISPLAY[n]
        rh = row_h_dark[n]
        # 行底纹
        dd.rounded_rectangle((PX + 10, ry + 2, PX + PW - 10, ry + rh - 2), radius=12, fill=(15, 29, 31, 120))
        dd.rectangle((PX + 14, ry + 12, PX + 18, ry + rh - 12), fill=accent)
        dd.text((PX + 28, ry + 14), cn, font=f_cn, fill=(242, 234, 216, 255))
        dd.text((PX + 28, ry + 44), en, font=f_en, fill=(160, 186, 182, 255))
        dd.text((PX + 28, ry + 62), f"显示 ≈ {dw}×{dh}px", font=f_sm, fill=(255, 214, 150, 255))
        if n == "king":
            dd.text((PX + 28, ry + 80), "画布 320×384 · 锚点 (160,354)", font=f_xs, fill=(150, 176, 172, 255))
            dd.text((PX + 28, ry + 96), "大首领 · 本行 0.86× 显示尺寸", font=f_xs, fill=(150, 176, 172, 255))
        else:
            dd.text((PX + 28, ry + 80), "画布 200×240 · 锚点 (100,222)", font=f_xs, fill=(150, 176, 172, 255))
            dd.text((PX + 28, ry + 96), "3D 体素模型 · 同模型旋转 8 向", font=f_xs, fill=(150, 176, 172, 255))
        sc = dark_specs[n]
        for i, im in enumerate(imgs_by_name[n]):
            w2, h2 = max(1, int(round(dw * sc))), max(1, int(round(dh * sc)))
            im2 = im.resize((w2, h2), Image.Resampling.LANCZOS)
            cell_x = PX + 20 + LABEL_W + i * CELL_W
            sheet.alpha_composite(im2, (int(cell_x + (CELL_W - w2) / 2), int(ry + 6)))
            # 方向角标
            dd.text((cell_x + CELL_W * 0.5, ry + rh - 11), f"{i}", font=f_xs, fill=(120, 148, 146, 255), anchor="mm")
        ry += rh

    # ---------------- 浅色底 8 方向 ----------------
    ly = HEADER_H + dark_h + 18
    lpanel = _panel(PW, light_h, (232, 228, 216), (203, 198, 184), radius=22, grain=4.0,
                    glows=((PW - 160, 40, 420, (255, 244, 214), 0.35),), lines=True)
    sheet.alpha_composite(lpanel, (PX, ly))
    dd = ImageDraw.Draw(sheet)
    dd.text((PX + 22, ly + 14), "浅色底 · 8 方向（alpha / 接触阴影 / 描边检查）", font=f_h2, fill=(26, 38, 38, 255))
    dd.text((PX + PW - 430, ly + 20), "LIGHT BG · ALPHA / SHADOW / OUTLINE CHECK", font=f_en, fill=(92, 108, 104, 255))
    col_y = ly + 44
    for c, lab in enumerate(dir_labels):
        cx = PX + 20 + LABEL_W + c * CELL_W + CELL_W * 0.5
        dd.text((cx, col_y + 8), lab, font=f_col, fill=(40, 60, 58, 255), anchor="mm")
    ry = col_y + COLH
    for n in order:
        dw, dh, cn, en, accent = DISPLAY[n]
        rh = row_h_light[n]
        dd.rounded_rectangle((PX + 10, ry + 2, PX + PW - 10, ry + rh - 2), radius=12, fill=(255, 255, 255, 70))
        dd.rectangle((PX + 14, ry + 10, PX + 18, ry + rh - 10), fill=accent)
        dd.text((PX + 28, ry + 12), cn, font=f_cn, fill=(24, 34, 34, 255))
        dd.text((PX + 28, ry + 42), f"{en} · {int(dw*light_specs[n])}×{int(dh*light_specs[n])}px", font=f_xs, fill=(88, 100, 96, 255))
        dd.text((PX + 28, ry + 58), "0.72× 显示尺寸", font=f_xs, fill=(110, 94, 62, 255))
        sc = light_specs[n]
        for i, im in enumerate(imgs_by_name[n]):
            w2, h2 = max(1, int(round(dw * sc))), max(1, int(round(dh * sc)))
            im2 = im.resize((w2, h2), Image.Resampling.LANCZOS)
            cell_x = PX + 20 + LABEL_W + i * CELL_W
            sheet.alpha_composite(im2, (int(cell_x + (CELL_W - w2) / 2), int(ry + 4)))
        ry += rh

    # ---------------- Footer ----------------
    fy = HEADER_H + dark_h + 18 + light_h + 16
    d = ImageDraw.Draw(sheet)
    d.rectangle((32, fy, SW - 32, fy + 1), fill=(46, 76, 78, 255))
    d.text((32, fy + 10), "生成：cd games/zombie-crisis && python tools/gen_characters.py · 自写 3D 体素渲染器（正交俯角 40°、Z-buffer、法线光照、16×16 级像素贴图、墨线描边、HDR 泛光、接触阴影、3× 超采样）· 确定性可重跑",
           font=f_sm, fill=(158, 186, 182, 255))
    d.text((32, fy + 30), "说明：8 方向由同一体素模型旋转渲染（0=E 右 … 7=NE 右上），脚底锚点固定；实机角色为引擎实时 3D mesh，本套资源用于菜单/图鉴/插画。配套：portrait_survivor.png · menu_lineup.png · characters_spec.json",
           font=f_sm, fill=(158, 186, 182, 255))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    sheet.convert("RGB").save(out_path, optimize=True)


def dev_sheet(imgs_by_name: dict, out_path: Path):
    """开发期快速 8 方向检查图（--only 模式）。"""
    cw, ch = 210, 250
    names = [n for n in CHARS if n in imgs_by_name]
    W = 40 + cw * 8
    H = 80 + (ch + 20) * len(names)
    bg = Image.new("RGB", (W, H), (28, 48, 50))
    d = ImageDraw.Draw(bg)
    f = load_font(18)
    for r, n in enumerate(names):
        y = 60 + r * (ch + 20)
        for i, im in enumerate(imgs_by_name[n]):
            x = 20 + i * cw + (cw - im.width) // 2
            bg.paste(im, (x, y), im)
        d.text((24, y + 4), n, font=f, fill=(255, 220, 150))
    bg.save(out_path)


def check_assets(out_dir: Path) -> int:
    """检查角色精灵 / 胸像 / 阵容插画 / 部件清单的尺寸、透明底、脚底锚点与画布边界。"""
    errors: list[str] = []
    ok = True
    names = ["survivor", "walker", "hunter", "priest", "brute", "king"]
    for n in names:
        cw, ch = (320, 384) if n == "king" else (200, 240)
        ax, ay = (160, 354) if n == "king" else (100, 222)
        for i in range(8):
            p = out_dir / f"{n}_{i}.png"
            if not p.exists():
                errors.append(f"missing {p.name}")
                continue
            im = Image.open(p)
            if im.size != (cw, ch):
                errors.append(f"{p.name}: size {im.size} != {(cw, ch)}")
            if im.mode != "RGBA":
                errors.append(f"{p.name}: mode {im.mode} != RGBA")
            a = np.asarray(im)
            alpha = a[..., 3]
            if alpha[0, 0] or alpha[0, -1] or alpha[-1, 0] or alpha[-1, -1]:
                errors.append(f"{p.name}: corners not transparent")
            solid = alpha > 228                     # 阴影最高 alpha≈204，高于此值视为实体/描边（墨线 α≈245、实体 255）
            ys = np.where(solid.any(axis=1))[0]
            if len(ys) == 0:
                errors.append(f"{p.name}: empty")
                continue
            bottom = int(ys.max())
            if abs(bottom - ay) > 3:
                errors.append(f"{p.name}: foot bottom row {bottom} != anchor y {ay}")
            rows = solid[max(0, bottom - 6):bottom + 1]
            xs = np.where(rows.any(axis=0))[0]
            if len(xs):
                cx = (xs.min() + xs.max()) * 0.5
                if abs(cx - ax) > 24:
                    errors.append(f"{p.name}: foot center x {cx:.0f} vs anchor x {ax}")
            ys2 = np.where((alpha > 0).any(axis=1))[0]
            xs2 = np.where((alpha > 0).any(axis=0))[0]
            if xs2.min() < 2 or xs2.max() > cw - 3 or ys2.min() < 2 or ys2.max() > ch - 3:
                errors.append(f"{p.name}: content touches canvas edge bbox=({xs2.min()},{ys2.min()},{xs2.max()},{ys2.max()})")
            # 主体（alpha>175）不越界
            ys3 = np.where(solid.any(axis=1))[0]
            xs3 = np.where(solid.any(axis=0))[0]
            if xs3.min() < 0 or xs3.max() > cw - 1 or ys3.min() < 0:
                errors.append(f"{p.name}: body out of canvas")
    p = out_dir / "portrait_survivor.png"
    if not p.exists():
        errors.append("missing portrait_survivor.png")
    else:
        im = Image.open(p)
        if im.size != (128, 128) or im.mode != "RGBA":
            errors.append(f"portrait: {im.size} {im.mode}")
    p = out_dir / "menu_lineup.png"
    if not p.exists():
        errors.append("missing menu_lineup.png")
    else:
        im = Image.open(p)
        if im.mode != "RGBA" or im.size[0] < 1600:
            errors.append(f"lineup: {im.size} {im.mode}")
    p = ASSETS / "models" / "characters_spec.json"
    if not p.exists():
        errors.append("missing assets/models/characters_spec.json")
    else:
        try:
            spec = json.loads(p.read_text(encoding="utf-8"))
            for n in names:
                c = spec["characters"][n]
                if not c["parts"]:
                    errors.append(f"spec {n}: no parts")
                for part in c["parts"]:
                    for key in ("name", "size", "pos", "color"):
                        if key not in part:
                            errors.append(f"spec {n}: part missing {key}")
                            break
                if abs(c["bounds"]["min"][1]) > 1e-6:
                    errors.append(f"spec {n}: feet not at y=0 ({c['bounds']['min'][1]})")
        except Exception as exc:
            errors.append(f"spec parse error: {exc}")
    if errors:
        ok = False
        print(f"[gen_characters] CHECK FAILED ({len(errors)} issues):")
        for e in errors[:30]:
            print("  -", e)
    else:
        print("[gen_characters] CHECK OK: 48 sprites (200x240 / 320x384 RGBA, foot anchors 222 / 354), portrait 128x128, lineup, spec; corners transparent, content inside canvas.")
    return 0 if ok else 1


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="逗号分隔角色名（开发用，仅渲染精灵与简易拼图）")
    ap.add_argument("--out", default=str(OUT_CHARS))
    ap.add_argument("--sheet", default=str(SHOTS / "art_characters.png"))
    ap.add_argument("--no-sheet", action="store_true")
    ap.add_argument("--ss", type=int, default=3)
    ap.add_argument("--skip-lineup", action="store_true")
    ap.add_argument("--check", action="store_true", help="不生成，仅检查已落盘的角色资源")
    args = ap.parse_args(argv)

    out_dir = Path(args.out)
    if args.check:
        return check_assets(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    names = [n for n in CHARS if (not args.only or n in args.only.split(","))]
    imgs = {}
    for n in names:
        ims, s = render_character(n, out_dir, ss=args.ss)
        imgs[n] = ims
        print(f"[gen_characters] {n}: 8 dirs -> {out_dir} (scale={s:.2f}px/unit)")
    if not args.only:
        p = make_portrait(out_dir)
        print(f"[gen_characters] portrait -> {p}")
        if not args.skip_lineup:
            lp = make_lineup(out_dir)
            print(f"[gen_characters] lineup -> {lp}")
        sp = export_spec(ASSETS / "models" / "characters_spec.json")
        print(f"[gen_characters] spec -> {sp}")
    if not args.no_sheet:
        sheet_path = Path(args.sheet)
        sheet_path.parent.mkdir(parents=True, exist_ok=True)
        if args.only:
            dev_sheet(imgs, sheet_path)
        else:
            make_sheet(imgs, sheet_path, out_dir / "portrait_survivor.png")
        print(f"[gen_characters] sheet -> {sheet_path}")
    if not args.only:
        return check_assets(out_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
