#!/usr/bin/env python3
"""Generate scenes/j20/models/j20.mqm - a Chengdu J-20 "Mighty Dragon" display model.

The asset is pure MQM v1 (runtime model DSL); this script is only the deterministic
authoring aid.  Coordinates: Y up, metres, nose towards +Z, aircraft centred at Z=0,
wheels on the Y=0 ground plane.  Colours are display sRGB.

Key references (from the supplied 3-view sheet): overall length 20.4 m, span 13.0 m,
canopy from 3.7-6.5 m behind the nose, canards on the rear cockpit / forward fuselage,
clipped delta main wing, twin outward-canted fins, all-moving tailplanes and twin
serrated nozzles.

Usage (repo root):
    python scenes/j20/tools/gen_j20.py
    python scenes/j20/tools/gen_j20.py --check
"""
from __future__ import annotations

import argparse
import math
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "models" / "j20.mqm"

# ---------------------------------------------------------------------------
# Global layout (metres)
# ---------------------------------------------------------------------------
NOSE_Z = 10.2             # nose station s=0; s -> world z = NOSE_Z - s
GROUND_Y = 0.0
WING_HALF_SPAN = 6.48


def z_of(s: float) -> float:
    return NOSE_Z - s


def fmt(v: float, nd: int = 4) -> str:
    s = f"{v:.{nd}f}".rstrip("0").rstrip(".")
    if s in ("", "-0"):
        s = "0"
    return s


def pt(x: float, y: float, z: float) -> str:
    return f"({fmt(x)}, {fmt(y)}, {fmt(z)})"


def p2(a: float, b: float) -> str:
    return f"({fmt(a)}, {fmt(b)})"


def tup3(x: float, y: float, z: float) -> str:
    return f"({fmt(x)}, {fmt(y)}, {fmt(z)})"


# ---------------------------------------------------------------------------
# Geometry helpers
# ---------------------------------------------------------------------------
def ellipse_pts(cx: float, cy: float, rx: float, ry: float, n: int = 16, phase: float = 0.0):
    pts = []
    for i in range(n):
        a = phase + 2.0 * math.pi * i / n
        pts.append((cx + rx * math.cos(a), cy + ry * math.sin(a)))
    return pts


def chamfer_rect(cx: float, cy: float, w: float, h: float, ch: float, n: int = 1):
    """Octagonal section (CCW in X->Y), n=1 gives a straight chamfer."""
    x0, x1 = cx - w / 2, cx + w / 2
    y0, y1 = cy - h / 2, cy + h / 2
    c = min(ch, w * 0.45, h * 0.45)
    pts = []
    for k in range(n + 1):
        t = k / n
        pts.append((x1 - c + c * t, y0))
    # easier: explicit 8-gon with duplicated interpolated corners
    poly = [
        (x1, y0 + c),
        (x1, y1 - c),
        (x1 - c, y1),
        (x0 + c, y1),
        (x0, y1 - c),
        (x0, y0 + c),
        (x0 + c, y0),
        (x1 - c, y0),
    ]
    del pts
    return poly


def fuse_section(W: float, yb: float, yc: float, yt: float):
    """Stealth chined fuselage cross-section: wide chine, faceted shoulders, flat belly."""
    th = yt - yc
    bh = yc - yb
    return [
        (W, yc),
        (0.925 * W, yc + 0.52 * th),
        (0.70 * W, yt - 0.075 * th),
        (0.37 * W, yt - 0.005 * th),
        (0.0, yt + 0.018 * th),
        (-0.37 * W, yt - 0.005 * th),
        (-0.70 * W, yt - 0.075 * th),
        (-0.925 * W, yc + 0.52 * th),
        (-W, yc),
        (-0.86 * W, yc - 0.40 * bh),
        (-0.57 * W, yb + 0.035 * bh),
        (-0.24 * W, yb - 0.004 * bh),
        (0.0, yb - 0.014 * bh),
        (0.24 * W, yb - 0.004 * bh),
        (0.57 * W, yb + 0.035 * bh),
        (0.86 * W, yc - 0.40 * bh),
    ]


def canopy_arch(w: float, h: float):
    """Arch cross-section (x, dz) around the canopy base; CCW."""
    return [
        (w, 0.0),
        (0.965 * w, 0.34 * h),
        (0.84 * w, 0.67 * h),
        (0.60 * w, 0.90 * h),
        (0.28 * w, 0.985 * h),
        (0.0, h),
        (-0.28 * w, 0.985 * h),
        (-0.60 * w, 0.90 * h),
        (-0.84 * w, 0.67 * h),
        (-0.965 * w, 0.34 * h),
        (-w, 0.0),
        (-0.55 * w, -0.07 * h),
        (0.0, -0.09 * h),
        (0.55 * w, -0.07 * h),
    ]


def star_pts(cu: float, cv: float, R: float, inner: float = 0.40, n: int = 5):
    """PLAAF five-point star in a 2D (u, v) plane, main point towards +v."""
    pts = []
    for i in range(2 * n):
        ang = math.radians(90.0) + math.pi * i / n
        r = R if i % 2 == 0 else R * inner
        pts.append((cu + r * math.cos(ang), cv + r * math.sin(ang)))
    return pts


def _interp_strip(x0: float, z0: float, x1: float, z1: float, width: float, n: int = 5,
                  toward_negative: bool = False):
    """Strip of constant Z-width over the line (x0,z0)-(x1,z1); returned as (x,z) quad."""
    top = []
    bot = []
    for k in range(n + 1):
        t = k / n
        x = x0 + (x1 - x0) * t
        z = z0 + (z1 - z0) * t
        top.append((x, z))
        bot.append((x, z - width if toward_negative else z + width))
    return top + list(reversed(bot))


# ---------------------------------------------------------------------------
# Builder
# ---------------------------------------------------------------------------
class Builder:
    def __init__(self) -> None:
        self.header: list[str] = []
        self.materials: list[str] = []
        self.lines: list[str] = []
        self.used_names: set[str] = set()
        self.part_count = 0
        self.mat_count = 0

    # ---- raw emission ----
    def comment(self, text: str = "") -> None:
        self.lines.append(("# " + text).rstrip())

    def raw(self, text: str) -> None:
        self.lines.append(text)

    def mat(self, name: str, **kw) -> None:
        fields = [f'"{name}"']
        for k, v in kw.items():
            if isinstance(v, str):
                fields.append(f'{k}="{v}"')
            elif isinstance(v, bool):
                fields.append(f"{k}={'true' if v else 'false'}")
            elif isinstance(v, tuple):
                fields.append(f"{k}=({', '.join(fmt(x, 5) for x in v)})")
            else:
                fields.append(f"{k}={fmt(v, 5)}")
        self.materials.append("mat(" + ", ".join(fields) + ")")
        self.mat_count += 1

    def _check_name(self, name: str) -> None:
        if name in self.used_names:
            raise RuntimeError(f"duplicate MQM name: {name}")
        self.used_names.add(name)

    def emit(self, name: str, expr: str, ops: list[str] | None = None, *,
             mat: str | None = None, group: str | None = None, helper: bool = False) -> None:
        self._check_name(name)
        self.lines.append(f"{name} = {expr}")
        for op in ops or []:
            self.lines.append("    | " + op)
        if mat:
            self.lines.append(f'    | mat("{mat}")')
        if group:
            self.lines.append(f'    | group("{group}")')
        if not helper and not name.startswith("_"):
            self.part_count += 1

    def sym(self, name: str, expr: str, ops: list[str] | None = None, *,
            mat: str | None = None, group: str | None = None) -> None:
        """Emit a starboard part (name_r) and its port mirror (name_l)."""
        self.emit(f"{name}_r", expr, ops, mat=mat, group=group)
        self.emit(f"{name}_l", f"{name}_r", ["mirror(x)"])

    def part(self, name: str, expr: str, ops: list[str] | None = None, *,
             mat: str, group: str) -> None:
        self.emit(name, expr, ops, mat=mat, group=group)

    def helper(self, name: str, expr: str, ops: list[str] | None = None, *,
               mat: str | None = None, group: str | None = None) -> None:
        self.emit(name, expr, ops, mat=mat, group=group, helper=True)

    def finish(self) -> str:
        out: list[str] = []
        out.append("# j20.mqm - Chengdu J-20 'Mighty Dragon' / Black Eagle display model")
        out.append("# Generated by tools/gen_j20.py; edit the generator, not this generated file.")
        out.append("# MQM v1, Y-up, metres. Nose +Z (z=+10.2), tail -Z, wheels on y=0.")
        out.append("# Groups: airframe, cockpit, intakes, wings, canards, stabilators, fins,")
        out.append("#         engines, gear, sensors, markings")
        out.append("version 1")
        out.append("")
        out.append("# ============================================================================")
        out.append("# MATERIAL PALETTE (display sRGB; converted to linear by the MQM compiler)")
        out.append("# ============================================================================")
        out.extend(self.materials)
        out.append("")
        out.extend(self.lines)
        out.append("")
        return "\n".join(out) + "\n"


# ---------------------------------------------------------------------------
# Geometry data
# ---------------------------------------------------------------------------
# Fuselage cross-sections (station s from nose, half-width, belly, chine waterline, top).
FUSE_SECTIONS = [
    (1.80, 0.430, 1.595, 1.910, 2.245),
    (2.40, 0.565, 1.530, 1.920, 2.340),
    (3.00, 0.700, 1.460, 1.930, 2.435),
    (3.65, 0.840, 1.380, 1.940, 2.535),
    (4.30, 0.975, 1.310, 1.950, 2.620),
    (5.00, 1.105, 1.235, 1.960, 2.660),
    (5.80, 1.245, 1.155, 1.975, 2.675),
    (6.50, 1.390, 1.090, 1.990, 2.665),
    (7.20, 1.535, 1.035, 2.000, 2.640),
    (8.00, 1.690, 1.000, 2.010, 2.600),
    (8.80, 1.825, 0.980, 2.020, 2.565),
    (9.60, 1.935, 0.960, 2.030, 2.530),
    (10.50, 2.025, 0.945, 2.030, 2.490),
    (11.50, 2.070, 0.940, 2.020, 2.450),
    (12.50, 2.040, 0.940, 2.010, 2.410),
    (13.50, 1.930, 0.950, 1.990, 2.360),
    (14.50, 1.750, 0.970, 1.960, 2.310),
    (15.50, 1.560, 1.000, 1.920, 2.250),
    (16.50, 1.370, 1.040, 1.870, 2.170),
    (17.50, 1.180, 1.090, 1.815, 2.075),
    (18.40, 0.985, 1.155, 1.770, 1.965),
    (19.05, 0.820, 1.230, 1.735, 1.850),
]

RADOME_SECTIONS = [
    (0.00, 0.022, 1.900, 1.920, 1.940),
    (0.25, 0.072, 1.862, 1.920, 1.985),
    (0.60, 0.148, 1.812, 1.920, 2.040),
    (1.00, 0.232, 1.752, 1.918, 2.102),
    (1.40, 0.322, 1.685, 1.915, 2.170),
    (1.82, 0.436, 1.590, 1.910, 2.250),
]

# Bubble canopy: station, half-width, height above base.
CANOPY_BASE = 2.548
CANOPY_SECTIONS = [
    (3.68, 0.050, 0.045),
    (3.92, 0.205, 0.175),
    (4.30, 0.370, 0.325),
    (4.75, 0.500, 0.430),
    (5.20, 0.560, 0.480),
    (5.65, 0.555, 0.450),
    (6.04, 0.485, 0.365),
    (6.36, 0.350, 0.250),
    (6.58, 0.180, 0.125),
    (6.76, 0.040, 0.032),
]


def wing_xform(root_x: float, root_y: float, anhedral_deg: float):
    a = math.radians(anhedral_deg)
    return [f"rot(0, 0, {fmt(-anhedral_deg)})", f"move(0, {fmt(root_y + root_x * math.sin(a))}, 0)"]


def fin_xform(root_x: float, root_y: float, root_z: float, cant_deg: float):
    return [f"rot(0, 0, {fmt(-cant_deg)})", f"move({fmt(root_x)}, {fmt(root_y)}, {fmt(root_z)})"]


# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------
def build() -> str:
    b = Builder()

    # ---- materials ----
    b.comment("RAM / graphite paint, satin finish with cool highlights")
    b.mat("ram", color="#343a41", metallic=0.20, roughness=0.44)
    b.mat("ram_panel", color="#3e454d", metallic=0.20, roughness=0.43)
    b.mat("ram_edge", color="#515a63", metallic=0.34, roughness=0.33)
    b.mat("ram_dark", color="#242a30", metallic=0.28, roughness=0.46)
    b.mat("ram_fin", color="#262c32", metallic=0.12, roughness=0.58)
    b.mat("radome", color="#434a51", metallic=0.16, roughness=0.46)
    b.mat("canopy_glass", color="#27251f", metallic=0.52, roughness=0.095,
          clearcoat=0.80, clearcoat_roughness=0.04, env_intensity=1.85, shading_model="physical")
    b.mat("frame", color="#15171a", metallic=0.55, roughness=0.34)
    b.mat("sensor", color="#0c1218", metallic=0.72, roughness=0.07,
          clearcoat=1.0, clearcoat_roughness=0.02, env_intensity=2.5, shading_model="physical")
    b.mat("intake_black", color="#06080a", metallic=0.0, roughness=0.92)
    b.mat("nozzle_metal", color="#49423a", metallic=0.86, roughness=0.36)
    b.mat("nozzle_dark", color="#252321", metallic=0.78, roughness=0.46)
    b.mat("nozzle_inner", color="#0d0d0e", metallic=0.20, roughness=0.68)
    b.mat("exhaust_cone", color="#5b5145", metallic=0.86, roughness=0.32)
    b.mat("steel", color="#9aa0a6", metallic=0.92, roughness=0.30)
    b.mat("hub", color="#6f757b", metallic=0.86, roughness=0.32)
    b.mat("tire", color="#0b0c0d", roughness=0.88)
    b.mat("gear_paint", color="#a4a8a4", metallic=0.18, roughness=0.50)
    b.mat("gear_bay", color="#8b908c", metallic=0.10, roughness=0.64)
    b.mat("pld_red", color="#c72025", metallic=0.10, roughness=0.42)
    b.mat("pld_gold", color="#f2b21b", metallic=0.35, roughness=0.34)
    b.mat("marking_gray", color="#a7adb4", metallic=0.06, roughness=0.55)
    b.mat("lamp_white", color="#fff5dc", emissive="#fff1c7", emissive_strength=2.2, roughness=0.3)
    b.mat("lamp_red", color="#ff2d22", emissive="#ff2418", emissive_strength=2.6, roughness=0.3)
    b.mat("lamp_green", color="#2dff72", emissive="#1df069", emissive_strength=2.4, roughness=0.3)

    # =======================================================================
    # 1. AIRFRAME
    # =======================================================================
    b.comment("")
    b.comment("===== 1. FUSELAGE =====")

    # Loft cross-sections are authored in (x, world-y) and run along +Y stations;
    # rot(-90,0,0) maps station -> -Z and section vertical -> +Y, then +10.2 m in Z.
    zops = ["rot(-90, 0, 0)", "move(0, 0, 10.2)"]

    radome_sections = [(s, fuse_section(W, yb, yc, yt)) for s, W, yb, yc, yt in RADOME_SECTIONS]
    radome_expr = "loft([" + ", ".join(
        "(" + fmt(s) + ", [" + ", ".join(p2(x, y) for x, y in pts) + "])" for s, pts in radome_sections
    ) + "])"
    b.part("radome", radome_expr, zops + ["smooth(38)"], mat="radome", group="airframe")

    fuse_sections = [(s, fuse_section(W, yb, yc, yt)) for s, W, yb, yc, yt in FUSE_SECTIONS]
    fuse_expr = "loft([" + ", ".join(
        "(" + fmt(s) + ", [" + ", ".join(p2(x, y) for x, y in pts) + "])" for s, pts in fuse_sections
    ) + "])"
    b.part("fuselage", fuse_expr, zops + ["smooth(38)"], mat="ram", group="airframe")

    # thin raised panel seams wrapped around the fuselage
    def fuse_at(s: float):
        secs = FUSE_SECTIONS
        for i in range(len(secs) - 1):
            s0, w0, b0, c0, t0 = secs[i]
            s1, w1, b1, c1, t1 = secs[i + 1]
            if s0 <= s <= s1:
                u = (s - s0) / (s1 - s0)
                return (w0 + (w1 - w0) * u, b0 + (b1 - b0) * u,
                        c0 + (c1 - c0) * u, t0 + (t1 - t0) * u)
        return secs[-1][1:]

    for i, ss in enumerate((8.94, 11.82, 13.48)):
        ring = []
        for ds in (-0.005, 0.005):
            W, yb, yc, yt = fuse_at(ss + ds)
            ring.append((ss + ds, fuse_section(W + 0.0025, yb - 0.0025, yc, yt + 0.004)))
        ring_expr = "loft([" + ", ".join(
            "(" + fmt(s) + ", [" + ", ".join(p2(x, y) for x, y in pts) + "])" for s, pts in ring
        ) + "])"
        b.part(f"fuse_seam_{i}", ring_expr, zops + ["smooth(38)"], mat="ram_dark", group="airframe")

    # ---- dorsal spine / canopy fairing ----
    spine_sections = [
        (6.42, 0.285, 0.075),
        (6.62, 0.335, 0.155),
        (6.98, 0.300, 0.130),
        (7.55, 0.225, 0.085),
        (8.25, 0.115, 0.035),
    ]
    spine = "loft([" + ", ".join(
        "(" + fmt(s) + ", [" + ", ".join(
            p2(x, CANOPY_BASE + 0.035 + dz) for x, dz in canopy_arch(w, h)[:11]
        ) + "])" for s, w, h in spine_sections
    ) + "])"
    b.part("dorsal_spine", spine, zops + ["smooth(48)"], mat="ram", group="airframe")

    # ---- chin / EOTS fairing and EO window ----
    b.part("eots_window",
           "sphere(0.160, segs=32, rings=16)",
           ["scale(1.00, 0.62, 1.82)", "move(0, 1.455, 6.95)", "smooth(55)"],
           mat="sensor", group="sensors")
    # faceted EOTS frame collar
    b.part("eots_frame",
           "sphere(0.175, segs=24, rings=12)",
           ["scale(1.0, 0.40, 1.66)", "move(0, 1.505, 6.93)", "smooth(30)"],
           mat="ram_dark", group="sensors")

    # =======================================================================
    # 2. COCKPIT
    # =======================================================================
    b.comment("")
    b.comment("===== 2. BUBBLE CANOPY =====")
    can_sections = []
    for s, w, h in CANOPY_SECTIONS:
        arch = canopy_arch(w, h)
        can_sections.append((s, [(x, CANOPY_BASE + dz) for x, dz in arch]))
    canopy_expr = "loft([" + ", ".join(
        "(" + fmt(s) + ", [" + ", ".join(p2(x, y) for x, y in pts) + "])" for s, pts in can_sections
    ) + "])"
    b.part("canopy_glass", canopy_expr, zops + ["smooth(58)"], mat="canopy_glass", group="cockpit")

    # dark canopy gasket / sill (slightly wider, low arch)
    skirt_sections = []
    for s, w, h in CANOPY_SECTIONS:
        arch = canopy_arch(w + 0.030, min(h * 0.6, 0.10))
        skirt_sections.append((s, [(x, CANOPY_BASE + dz - 0.010) for x, dz in arch]))
    skirt_expr = "loft([" + ", ".join(
        "(" + fmt(s) + ", [" + ", ".join(p2(x, y) for x, y in pts) + "])" for s, pts in skirt_sections
    ) + "])"
    b.part("canopy_sill", skirt_expr, zops + ["smooth(35)"], mat="frame", group="cockpit")

    # helper: interpolate canopy section at a station
    def canopy_at(s: float):
        cs = CANOPY_SECTIONS
        for i in range(len(cs) - 1):
            s0, w0, h0 = cs[i]
            s1, w1, h1 = cs[i + 1]
            if s0 <= s <= s1:
                t = (s - s0) / (s1 - s0)
                return w0 + (w1 - w0) * t, h0 + (h1 - h0) * t
        return cs[-1][1], cs[-1][2]

    def canopy_bow(s: float, r: float = 0.024, lift: float = 1.012):
        w, h = canopy_at(s)
        # follow the real arch cross-section, slightly lifted so the bow sits proud of the glass
        path = [(x * lift, CANOPY_BASE + dz * lift + 0.002, z_of(s)) for x, dz in canopy_arch(w, h)[:11]]
        prof = [(r, 0.0), (0.0, r * 0.8), (-r, 0.0), (0.0, -r * 0.8)]
        return "sweep([" + ", ".join(p2(u, v) for u, v in prof) + "], [" + ", ".join(pt(*p) for p in path) + "])"

    b.part("canopy_bow_front", canopy_bow(4.02), ["smooth(60)"], mat="frame", group="cockpit")
    b.part("canopy_bow_rear", canopy_bow(5.90), ["smooth(60)"], mat="frame", group="cockpit")

    # side gasket rail following the canopy footprint (right side, then mirrored)
    rail_path = []
    for s, w, h in CANOPY_SECTIONS:
        rail_path.append((w + 0.018, CANOPY_BASE + 0.012, z_of(s)))
    rail_prof = [(0.022, 0.0), (0.0, 0.016), (-0.022, 0.0), (0.0, -0.016)]
    b.sym("canopy_rail",
          "sweep([" + ", ".join(p2(u, v) for u, v in rail_prof) + "], [" + ", ".join(pt(*p) for p in rail_path) + "])",
          ["smooth(55)"], mat="frame", group="cockpit")

    # =======================================================================
    # 3. INTAKES / DSI
    # =======================================================================
    b.comment("")
    b.comment("===== 3. DSI INTAKES =====")
    # faceted intake shoulder body (lofted along the station axis)
    intake_sections = [
        (6.30, 1.295, 1.455, 0.475, 0.555),
        (7.05, 1.325, 1.465, 0.515, 0.600),
        (7.90, 1.365, 1.480, 0.555, 0.640),
        (8.90, 1.410, 1.500, 0.600, 0.675),
        (9.90, 1.445, 1.520, 0.635, 0.700),
        (10.85, 1.455, 1.540, 0.645, 0.710),
        (11.55, 1.405, 1.550, 0.585, 0.665),
    ]

    def intake_section(cx: float, cy: float, w: float, h: float):
        return [
            (cx + w, cy + 0.10 * h),
            (cx + 0.80 * w, cy + 0.69 * h),
            (cx + 0.28 * w, cy + 0.98 * h),
            (cx - 0.32 * w, cy + 0.98 * h),
            (cx - 0.82 * w, cy + 0.66 * h),
            (cx - w, cy + 0.12 * h),
            (cx - w, cy - 0.26 * h),
            (cx - 0.78 * w, cy - 0.79 * h),
            (cx - 0.22 * w, cy - h),
            (cx + 0.34 * w, cy - h),
            (cx + 0.82 * w, cy - 0.70 * h),
            (cx + w, cy - 0.20 * h),
        ]

    intake_expr = "loft([" + ", ".join(
        "(" + fmt(s) + ", [" + ", ".join(p2(x, y) for x, y in intake_section(cx, cy, w, h)) + "])"
        for s, cx, cy, w, h in intake_sections
    ) + "])"
    b.sym("intake_body", intake_expr, zops + ["smooth(32)"], mat="ram", group="intakes")

    # dark inlet face and chamfered lip frame.  plane="xy" extrudes along +Z.
    lip_cx, lip_cy = 1.295, 1.455
    outer_oct = chamfer_rect(lip_cx, lip_cy, 0.890, 1.085, 0.082)
    inner_oct = chamfer_rect(lip_cx, lip_cy, 0.816, 1.004, 0.068)
    outer_oct_s = "[" + ", ".join(p2(x, y) for x, y in outer_oct) + "]"
    inner_oct_s = "[" + ", ".join(p2(x, y) for x, y in inner_oct) + "]"
    b.sym("intake_lip", f"extrude2d({outer_oct_s}, 3.900, 4.035, plane=\"xy\", holes=[{inner_oct_s}])",
          ["smooth(20)"], mat="ram_panel", group="intakes")
    b.sym("intake_cavity", f"extrude2d({outer_oct_s}, 3.862, 3.902, plane=\"xy\")",
          [], mat="intake_black", group="intakes")
    # dark recessed ramp just inside the opening (gives the inlet depth)
    b.sym("intake_ramp",
          "box(0.560, 0.045, 0.360)",
          ["rot(-14, 0, 0)", "move(1.295, 1.365, 3.790)"],
          mat="nozzle_dark", group="intakes")

    # DSI bump (smooth compression ramp ahead of the lip, inboard side)
    b.sym("dsi_bump", "sphere(1.0, segs=40, rings=20)",
          ["scale(0.235, 0.360, 0.660)", "move(0.955, 1.770, 4.615)", "smooth(60)"],
          mat="ram", group="intakes")

    # =======================================================================
    # 4. WINGS
    # =======================================================================
    b.comment("")
    b.comment("===== 4. CLIPPED DELTA WING =====")
    WING = dict(root_x=1.85, root_le=0.70, tip_x=6.48, tip_le=-5.74, root_te=-5.35, tip_te=-7.34,
                root_y=2.02, anhedral=2.5, t=0.150)
    wx = wing_xform(WING["root_x"], WING["root_y"], WING["anhedral"])
    wing_profile = [(WING["root_x"], WING["root_le"]), (WING["tip_x"], WING["tip_le"]),
                    (WING["tip_x"], WING["tip_te"]), (WING["root_x"], WING["root_te"])]
    wing_pts = "[" + ", ".join(p2(x, z) for x, z in wing_profile) + "]"
    b.sym("wing", f"extrude2d({wing_pts}, {fmt(-WING['t']/2)}, {fmt(WING['t']/2)}, plane=\"xz\")",
          ["bevel(all, 0.034)"] + wx + ["smooth(36)"], mat="ram", group="wings")

    root_x, tip_x = WING["root_x"], WING["tip_x"]
    tl = (WING["root_le"], WING["tip_le"])
    tt = (WING["root_te"], WING["tip_te"])

    def zle(x):
        return WING["root_le"] + (x - root_x) / (tip_x - root_x) * (WING["tip_le"] - WING["root_le"])

    def zte(x):
        return WING["root_te"] + (x - root_x) / (tip_x - root_x) * (WING["tip_te"] - WING["root_te"])

    top_y = WING["t"] / 2

    # leading-edge RAM strip on upper surface
    le_w = 0.34
    le_poly = _interp_strip(2.60, zle(2.60), tip_x - 0.05, zle(tip_x - 0.05), le_w, 6, True)
    b.sym("wing_le_strip",
          f"extrude2d([{', '.join(p2(x, z) for x, z in le_poly)}], {fmt(top_y + 0.0008)}, {fmt(top_y + 0.006)}, plane=\"xz\")",
          wx, mat="ram_edge", group="wings")

    # trailing-edge flaperon / aileron overlay
    fl_x0, fl_x1, fl_w = 2.62, 6.32, 0.66
    fl_poly = _interp_strip(fl_x0, zte(fl_x0) + fl_w, fl_x1, zte(fl_x1) + fl_w, -fl_w, 6)
    # _interp_strip with negative width shifts "top" to the inner side; return explicit polygon
    fl_poly = [(fl_x0 + (fl_x1 - fl_x0) * k / 6, zte(fl_x0 + (fl_x1 - fl_x0) * k / 6) + fl_w) for k in range(7)]
    fl_poly += [(fl_x1 - (fl_x1 - fl_x0) * k / 6, zte(fl_x1 - (fl_x1 - fl_x0) * k / 6) - 0.01) for k in range(7)]
    b.sym("wing_flaperon",
          f"extrude2d([{', '.join(p2(x, z) for x, z in fl_poly)}], {fmt(top_y + 0.0010)}, {fmt(top_y + 0.0065)}, plane=\"xz\")",
          wx, mat="ram_panel", group="wings")

    # chordwise panel seams / control-surface hinge
    for i, sx in enumerate((2.55, 3.78, 5.02, 6.06)):
        z0, z1 = zle(sx) + 0.24, zte(sx) - 0.18
        seam_poly = [(sx - 0.013, z0), (sx + 0.013, z0), (sx + 0.013, z1), (sx - 0.013, z1)]
        b.sym(f"wing_seam_{i}",
              f"extrude2d([{', '.join(p2(x, z) for x, z in seam_poly)}], {fmt(top_y + 0.0012)}, {fmt(top_y + 0.0045)}, plane=\"xz\")",
              wx, mat="ram_dark", group="wings")
    hinge_poly = [(fl_x0, zte(fl_x0) + fl_w - 0.02), (fl_x1, zte(fl_x1) + fl_w - 0.02),
                  (fl_x1, zte(fl_x1) + fl_w + 0.02), (fl_x0, zte(fl_x0) + fl_w + 0.02)]
    b.sym("wing_hinge",
          f"extrude2d([{', '.join(p2(x, z) for x, z in hinge_poly)}], {fmt(top_y + 0.0014)}, {fmt(top_y + 0.0050)}, plane=\"xz\")",
          wx, mat="ram_dark", group="wings")

    # PLAAF star on the upper wing (gold border, red field)
    star_cx, star_cz = 4.42, -4.12
    gold = star_pts(star_cx, star_cz, 0.760, inner=0.42)
    red = star_pts(star_cx, star_cz, 0.645, inner=0.42)
    b.sym("wing_star_gold",
          f"extrude2d([{', '.join(p2(x, z) for x, z in gold)}], {fmt(top_y + 0.0020)}, {fmt(top_y + 0.0090)}, plane=\"xz\")",
          wx, mat="pld_gold", group="markings")
    b.sym("wing_star_red",
          f"extrude2d([{', '.join(p2(x, z) for x, z in red)}], {fmt(top_y + 0.0085)}, {fmt(top_y + 0.0155)}, plane=\"xz\")",
          wx, mat="pld_red", group="markings")

    # wingtip formation / navigation lights
    b.part("wingtip_nav_r", "sphere(0.070, segs=16, rings=8)",
           ["scale(0.55, 0.70, 1.25)", "move(6.505, 1.845, -7.25)"],
           mat="lamp_red", group="lights")
    b.part("wingtip_nav_l", "sphere(0.070, segs=16, rings=8)",
           ["scale(0.55, 0.70, 1.25)", "move(-6.505, 1.845, -7.25)"],
           mat="lamp_green", group="lights")

    # =======================================================================
    # 5. CANARDS
    # =======================================================================
    b.comment("")
    b.comment("===== 5. CANARDS =====")
    CAN = dict(root_x=1.72, tip_x=4.15, root_le=4.42, tip_le=1.85, root_te=2.35, tip_te=0.60,
               root_y=2.15, anhedral=1.8, t=0.110)
    cax = wing_xform(CAN["root_x"], CAN["root_y"], CAN["anhedral"])
    can_profile = [(CAN["root_x"], CAN["root_le"]), (CAN["tip_x"], CAN["tip_le"]),
                   (CAN["tip_x"], CAN["tip_te"]), (CAN["root_x"] + 0.08, CAN["root_te"])]
    b.sym("canard",
          f"extrude2d([{', '.join(p2(x, z) for x, z in can_profile)}], {fmt(-CAN['t']/2)}, {fmt(CAN['t']/2)}, plane=\"xz\")",
          ["bevel(all, 0.027)"] + cax + ["smooth(34)"], mat="ram", group="canards")

    c_rx, c_tx = CAN["root_x"], CAN["tip_x"]

    def czle(x):
        return CAN["root_le"] + (x - CAN["root_x"]) / (CAN["tip_x"] - CAN["root_x"]) * (CAN["tip_le"] - CAN["root_le"])

    def czte(x):
        return CAN["root_te"] + (x - (CAN["root_x"] + 0.08)) / (CAN["tip_x"] - (CAN["root_x"] + 0.08)) * (CAN["tip_te"] - CAN["root_te"])

    ct = CAN["t"] / 2
    c_le = _interp_strip(2.10, czle(2.10), c_tx - 0.04, czle(c_tx - 0.04), 0.22, 5, True)
    b.sym("canard_le_strip",
          f"extrude2d([{', '.join(p2(x, z) for x, z in c_le)}], {fmt(ct + 0.0007)}, {fmt(ct + 0.0052)}, plane=\"xz\")",
          cax, mat="ram_edge", group="canards")
    cfl_x0, cfl_x1, cfl_w = 2.55, 4.06, 0.34
    cfl = [(cfl_x0 + (cfl_x1 - cfl_x0) * k / 4, czte(cfl_x0 + (cfl_x1 - cfl_x0) * k / 4) + cfl_w) for k in range(5)]
    cfl += [(cfl_x1 - (cfl_x1 - cfl_x0) * k / 4, czte(cfl_x1 - (cfl_x1 - cfl_x0) * k / 4) - 0.008) for k in range(5)]
    b.sym("canard_trailing_panel",
          f"extrude2d([{', '.join(p2(x, z) for x, z in cfl)}], {fmt(ct + 0.0008)}, {fmt(ct + 0.0056)}, plane=\"xz\")",
          cax, mat="ram_panel", group="canards")
    for i, sx in enumerate((2.45, 3.22, 3.86)):
        z0, z1 = czle(sx) + 0.20, czte(sx) - 0.13
        seam = [(sx - 0.011, z0), (sx + 0.011, z0), (sx + 0.011, z1), (sx - 0.011, z1)]
        b.sym(f"canard_seam_{i}",
              f"extrude2d([{', '.join(p2(x, z) for x, z in seam)}], {fmt(ct + 0.0010)}, {fmt(ct + 0.0042)}, plane=\"xz\")",
              cax, mat="ram_dark", group="canards")

    # =======================================================================
    # 6. VERTICAL TAILS
    # =======================================================================
    b.comment("")
    b.comment("===== 6. CANTED TWIN FINS =====")
    FIN = dict(root_x=1.98, root_y=2.04, root_z=-6.85, cant=29.0, h=2.48,
               root_chord=1.95, tip_chord=0.77, sweep=1.95, t=0.100)
    fx = fin_xform(FIN["root_x"], FIN["root_y"], FIN["root_z"], FIN["cant"])
    # local (y,z): root LE (0,0), tip LE (h,-sweep), tip TE (h,-sweep-tip_chord), root TE (0,-root_chord)
    fin_profile = [(0.0, 0.0), (FIN["h"], -FIN["sweep"]), (FIN["h"], -FIN["sweep"] - FIN["tip_chord"]),
                   (0.0, -FIN["root_chord"])]
    b.sym("fin",
          f"extrude2d([{', '.join(p2(y, z) for y, z in fin_profile)}], {fmt(-FIN['t']/2)}, {fmt(FIN['t']/2)}, plane=\"yz\")",
          ["bevel(all, 0.025)"] + fx + ["smooth(34)"], mat="ram_fin", group="fins")

    ft = FIN["t"] / 2
    fh = FIN["h"]

    def fin_le(y):
        return -FIN["sweep"] * (y / fh)

    def fin_te(y):
        return -FIN["root_chord"] - (FIN["sweep"] + FIN["tip_chord"] - FIN["root_chord"]) * (y / fh)

    # outer-face leading-edge strip (local +X face)
    fle_y0 = 0.20
    fle = [(fle_y0 + (fh - fle_y0) * k / 6, fin_le(fle_y0 + (fh - fle_y0) * k / 6)) for k in range(7)]
    fle += [(fle_y0 + (fh - fle_y0) * k / 6, fin_le(fle_y0 + (fh - fle_y0) * k / 6) - 0.20) for k in range(6, -1, -1)]
    b.sym("fin_le_strip",
          f"extrude2d([{', '.join(p2(y, z) for y, z in fle)}], {fmt(ft + 0.0007)}, {fmt(ft + 0.0055)}, plane=\"yz\")",
          fx, mat="ram_edge", group="fins")
    # rudder / trailing-edge panel on outer face
    fr0, fr1, frw = 0.16, fh - 0.10, 0.34
    fr = [(fr0 + (fr1 - fr0) * k / 6, fin_te(fr0 + (fr1 - fr0) * k / 6) + frw) for k in range(7)]
    fr += [(fr1 - (fr1 - fr0) * k / 6, fin_te(fr1 - (fr1 - fr0) * k / 6) + 0.01) for k in range(7)]
    b.sym("fin_rudder",
          f"extrude2d([{', '.join(p2(y, z) for y, z in fr)}], {fmt(ft + 0.0008)}, {fmt(ft + 0.0058)}, plane=\"yz\")",
          fx, mat="ram_panel", group="fins")
    for i, sy in enumerate((0.62, 1.35)):
        z0, z1 = fin_le(sy) - 0.12, fin_te(sy) + 0.14
        seam = [(sy - 0.011, z0), (sy + 0.011, z0), (sy + 0.011, z1), (sy - 0.011, z1)]
        b.sym(f"fin_seam_{i}",
              f"extrude2d([{', '.join(p2(y, z) for y, z in seam)}], {fmt(ft + 0.0010)}, {fmt(ft + 0.0044)}, plane=\"yz\")",
              fx, mat="ram_dark", group="fins")

    # PLAAF star on the outer fin face
    fsy, fsz = 1.38, -1.77
    for tag, R, x0, x1, mat in (("gold", 0.455, ft + 0.0020, ft + 0.0090, "pld_gold"),
                                ("red", 0.386, ft + 0.0085, ft + 0.0155, "pld_red")):
        star = star_pts(fsy, fsz, R, inner=0.42)
        b.sym(f"fin_star_{tag}",
              f"extrude2d([{', '.join(p2(y, z) for y, z in star)}], {fmt(x0)}, {fmt(x1)}, plane=\"yz\")",
              fx, mat=mat, group="markings")

    # =======================================================================
    # 7. TAILPLANES
    # =======================================================================
    b.comment("")
    b.comment("===== 7. ALL-MOVING TAILPLANES =====")
    STAB = dict(root_x=1.82, tip_x=3.16, root_le=-5.10, tip_le=-8.55, root_te=-7.90, tip_te=-10.05,
                root_y=1.98, anhedral=1.2, t=0.088)
    stx = wing_xform(STAB["root_x"], STAB["root_y"], STAB["anhedral"])
    stab_profile = [(STAB["root_x"], STAB["root_le"]), (STAB["tip_x"], STAB["tip_le"]),
                    (STAB["tip_x"], STAB["tip_te"]), (STAB["root_x"], STAB["root_te"])]
    b.sym("stabilator",
          f"extrude2d([{', '.join(p2(x, z) for x, z in stab_profile)}], {fmt(-STAB['t']/2)}, {fmt(STAB['t']/2)}, plane=\"xz\")",
          ["bevel(all, 0.022)"] + stx + ["smooth(34)"], mat="ram", group="stabilators")

    s_rx, s_tx = STAB["root_x"], STAB["tip_x"]

    def szle(x):
        return STAB["root_le"] + (x - s_rx) / (s_tx - s_rx) * (STAB["tip_le"] - STAB["root_le"])

    def szte(x):
        return STAB["root_te"] + (x - s_rx) / (s_tx - s_rx) * (STAB["tip_te"] - STAB["root_te"])

    st = STAB["t"] / 2
    sle = _interp_strip(2.12, szle(2.12), s_tx - 0.04, szle(s_tx - 0.04), 0.19, 5, True)
    b.sym("stabilator_le_strip",
          f"extrude2d([{', '.join(p2(x, z) for x, z in sle)}], {fmt(st + 0.0007)}, {fmt(st + 0.0050)}, plane=\"xz\")",
          stx, mat="ram_edge", group="stabilators")
    sfl_x0, sfl_x1, sfl_w = 2.30, 3.08, 0.44
    sfl = [(sfl_x0 + (sfl_x1 - sfl_x0) * k / 4, szte(sfl_x0 + (sfl_x1 - sfl_x0) * k / 4) + sfl_w) for k in range(5)]
    sfl += [(sfl_x1 - (sfl_x1 - sfl_x0) * k / 4, szte(sfl_x1 - (sfl_x1 - sfl_x0) * k / 4) - 0.01) for k in range(5)]
    b.sym("stabilator_trailing_panel",
          f"extrude2d([{', '.join(p2(x, z) for x, z in sfl)}], {fmt(st + 0.0008)}, {fmt(st + 0.0054)}, plane=\"xz\")",
          stx, mat="ram_panel", group="stabilators")
    for i, sx in enumerate((2.45, 2.89)):
        z0, z1 = szle(sx) + 0.18, szte(sx) - 0.10
        seam = [(sx - 0.010, z0), (sx + 0.010, z0), (sx + 0.010, z1), (sx - 0.010, z1)]
        b.sym(f"stabilator_seam_{i}",
              f"extrude2d([{', '.join(p2(x, z) for x, z in seam)}], {fmt(st + 0.0010)}, {fmt(st + 0.0042)}, plane=\"xz\")",
              stx, mat="ram_dark", group="stabilators")

    # =======================================================================
    # 8. ENGINE NACELLES / NOZZLES
    # =======================================================================
    b.comment("")
    b.comment("===== 8. TWIN ENGINES & SERRATED NOZZLES =====")
    ENG_X, ENG_Y = 1.08, 1.735
    nac_sections = [
        (11.20, 0.735),
        (12.40, 0.760),
        (14.00, 0.770),
        (15.80, 0.760),
        (17.20, 0.735),
        (18.15, 0.705),
        (18.80, 0.675),
    ]
    nac_expr = "loft([" + ", ".join(
        "(" + fmt(s) + ", [" + ", ".join(p2(x, y) for x, y in ellipse_pts(ENG_X, ENG_Y, r, r * 0.94, 18)) + "])"
        for s, r in nac_sections
    ) + "])"
    b.sym("engine_nacelle", nac_expr, zops + ["smooth(48)"], mat="ram", group="engines")

    # nozzle outer shroud (front s=18.80 -> rear s=20.00)
    b.sym("nozzle_shroud",
          "cone(0.575, 0.690, 1.280, segs=36)",
          ["rot(90, 0, 0)", f"move({fmt(ENG_X)}, {fmt(ENG_Y)}, -9.270)", "smooth(50)"],
          mat="nozzle_metal", group="engines")
    # rings around nozzle
    for i, (zc, rr) in enumerate(((-8.78, 0.688), (-9.24, 0.660), (-9.68, 0.625))):
        b.sym(f"nozzle_ring_{i}",
              "torus(1.0, 0.030, segs=36, rings=8)",
              [f"scale({fmt(rr)}, 1, {fmt(rr)})", "rot(90, 0, 0)",
               f"move({fmt(ENG_X)}, {fmt(ENG_Y)}, {fmt(zc)})", "smooth(55)"],
              mat="nozzle_metal", group="engines")
    # dark exhaust throat + turbine cone
    b.sym("exhaust_throat",
          "cyl(0.500, 0.080, segs=36)",
          ["rot(90, 0, 0)", f"move({fmt(ENG_X)}, {fmt(ENG_Y)}, -9.885)", "smooth(40)"],
          mat="nozzle_inner", group="engines")
    b.sym("exhaust_turbine_ring",
          "torus(0.285, 0.062, segs=32, rings=10)",
          ["rot(90, 0, 0)", f"move({fmt(ENG_X)}, {fmt(ENG_Y)}, -9.925)", "smooth(55)"],
          mat="nozzle_dark", group="engines")
    b.sym("exhaust_cone",
          "cone(0.022, 0.145, 0.600, segs=28)",
          ["rot(90, 0, 0)", f"move({fmt(ENG_X)}, {fmt(ENG_Y)}, -9.700)", "smooth(50)"],
          mat="exhaust_cone", group="engines")

    # serrated stealth petal crown: 20 shallow chevron plates around each nozzle rim.
    petal_prof = [(0.585, 0.020), (0.655, 0.020), (0.665, -0.095), (0.620, -0.285), (0.580, -0.110)]
    b.helper("_petal",
             f"extrude2d([{', '.join(p2(x, z) for x, z in petal_prof)}], -0.040, 0.040, plane=\"xz\")",
             [], mat="nozzle_metal")
    for side, ex in (("r", ENG_X), ("l", -ENG_X)):
        ats = ", ".join(tup3(ex, ENG_Y, -9.700) for _ in range(20))
        rots = ", ".join(tup3(0, 0, 360.0 * k / 20) for k in range(20))
        b.part(f"nozzle_petals_{side}", f"inst(_petal, at=[{ats}], rot=[{rots}])",
               [], mat="nozzle_metal", group="engines")

    # central tail sting between the nozzles
    b.part("tail_sting",
           "cone(0.165, 0.300, 1.250, segs=28)",
           ["rot(90, 0, 0)", "move(0, 1.735, -9.360)", "smooth(45)"],
           mat="nozzle_dark", group="engines")

    # ventral weapons-bay doors (flush, slightly proud of the belly)
    b.sym("weapons_bay_door",
           "box(0.680, 0.032, 3.300)",
           ["bevel(all, 0.012)", "move(0.395, 0.946, -1.850)"],
           mat="ram_panel", group="airframe")
    b.part("weapons_bay_seam",
           "box(0.028, 0.020, 3.300)",
           ["move(0.0, 0.930, -1.850)"],
           mat="ram_dark", group="airframe")

    # =======================================================================
    # 9. LANDING GEAR
    # =======================================================================
    b.comment("")
    b.comment("===== 9. LANDING GEAR (gear down, wheels on y=0) =====")
    # streamlined main-gear sponsons under the wing roots (house the wheel bays)
    sponson_sections = [
        (11.55, 0.080, 0.070),
        (11.95, 0.235, 0.195),
        (12.55, 0.310, 0.270),
        (13.10, 0.320, 0.280),
        (13.75, 0.285, 0.245),
        (14.45, 0.100, 0.080),
    ]
    sponson_expr = "loft([" + ", ".join(
        "(" + fmt(s) + ", [" + ", ".join(p2(x, y) for x, y in ellipse_pts(2.10, 1.660, rx, ry, 16)) + "])"
        for s, rx, ry in sponson_sections
    ) + "])"
    b.sym("gear_sponson", sponson_expr, zops + ["smooth(48)"], mat="ram", group="gear")

    # --- nose gear ---
    NOSE_GEAR_Z = 4.90
    NOSE_WHEEL_R = 0.336
    b.part("nose_tire",
           "torus(0.222, 0.114, segs=28, rings=12)",
           ["rot(0, 0, 90)", f"move(0, {fmt(NOSE_WHEEL_R)}, {fmt(NOSE_GEAR_Z)})", "smooth(55)"],
           mat="tire", group="gear")
    b.part("nose_hub",
           "cyl(0.155, 0.185, segs=24)",
           ["rot(0, 0, 90)", f"move(0, {fmt(NOSE_WHEEL_R)}, {fmt(NOSE_GEAR_Z)})", "smooth(40)"],
           mat="hub", group="gear")
    b.part("nose_axle",
           "cyl(0.036, 0.320, segs=16)",
           ["rot(0, 0, 90)", f"move(0, {fmt(NOSE_WHEEL_R)}, {fmt(NOSE_GEAR_Z)})"],
           mat="steel", group="gear")
    b.part("nose_gear_top",
           "cyl(0.078, 0.560, segs=18)",
           [f"move(0, 1.040, {fmt(NOSE_GEAR_Z)})", "smooth(40)"],
           mat="gear_paint", group="gear")
    b.part("nose_gear_piston",
           "cyl(0.046, 0.480, segs=16)",
           [f"move(0, 0.560, {fmt(NOSE_GEAR_Z)})"],
           mat="steel", group="gear")
    b.part("nose_gear_collar",
           "torus(0.082, 0.026, segs=24, rings=8)",
           [f"move(0, 0.765, {fmt(NOSE_GEAR_Z)})", "smooth(50)"],
           mat="gear_paint", group="gear")
    b.part("nose_torque_link",
           "box(0.040, 0.270, 0.055)",
           ["rot(-30, 0, 0)", f"move(0, 0.690, {fmt(NOSE_GEAR_Z - 0.110)})"],
           mat="gear_paint", group="gear")
    b.part("nose_torque_link_2",
           "box(0.036, 0.250, 0.050)",
           ["rot(24, 0, 0)", f"move(0, 0.535, {fmt(NOSE_GEAR_Z - 0.125)})"],
           mat="steel", group="gear")
    b.part("nose_gear_bay",
           "box(0.340, 0.030, 0.580)",
           [f"move(0, 1.255, {fmt(NOSE_GEAR_Z)})"],
           mat="intake_black", group="gear")
    # open nose-gear doors (two small panels hinged on the bay edges)
    b.sym("nose_gear_door",
           "box(0.028, 0.330, 0.640)",
           ["rot(0, 0, 12)", f"move(0.245, 1.105, {fmt(NOSE_GEAR_Z)})"],
           mat="ram_panel", group="gear")
    b.part("nose_landing_light",
           "sphere(0.060, segs=16, rings=8)",
           ["scale(1.0, 1.0, 0.55)", f"move(0, 0.850, {fmt(NOSE_GEAR_Z + 0.090)})"],
           mat="lamp_white", group="lights")

    # --- main gear ---
    MAIN_Z = -2.80
    MAIN_X = 2.10
    MAIN_WHEEL_R = 0.470
    b.sym("main_tire",
           "torus(0.312, 0.158, segs=32, rings=14)",
           ["rot(0, 0, 90)", f"move({fmt(MAIN_X)}, {fmt(MAIN_WHEEL_R)}, {fmt(MAIN_Z)})", "smooth(55)"],
           mat="tire", group="gear")
    b.sym("main_hub",
           "cyl(0.205, 0.250, segs=24)",
           ["rot(0, 0, 90)", f"move({fmt(MAIN_X)}, {fmt(MAIN_WHEEL_R)}, {fmt(MAIN_Z)})", "smooth(40)"],
           mat="hub", group="gear")
    b.sym("main_axle",
           "cyl(0.050, 0.390, segs=16)",
           ["rot(0, 0, 90)", f"move({fmt(MAIN_X)}, {fmt(MAIN_WHEEL_R)}, {fmt(MAIN_Z)})"],
           mat="steel", group="gear")
    b.sym("main_gear_oleo",
           "cyl(0.095, 0.520, segs=20)",
           [f"move({fmt(MAIN_X)}, 1.115, {fmt(MAIN_Z)})", "smooth(45)"],
           mat="gear_paint", group="gear")
    b.sym("main_gear_piston",
           "cyl(0.058, 0.470, segs=18)",
           [f"move({fmt(MAIN_X)}, 0.635, {fmt(MAIN_Z)})"],
           mat="steel", group="gear")
    b.sym("main_gear_collar",
           "torus(0.096, 0.028, segs=24, rings=8)",
           [f"move({fmt(MAIN_X)}, 0.865, {fmt(MAIN_Z)})", "smooth(50)"],
           mat="gear_paint", group="gear")
    b.sym("main_torque_link",
           "box(0.046, 0.280, 0.060)",
           ["rot(-28, 0, 0)", f"move({fmt(MAIN_X)}, 0.770, {fmt(MAIN_Z - 0.130)})"],
           mat="gear_paint", group="gear")
    b.sym("main_torque_link_2",
           "box(0.040, 0.260, 0.052)",
           ["rot(22, 0, 0)", f"move({fmt(MAIN_X)}, 0.585, {fmt(MAIN_Z - 0.110)})"],
           mat="steel", group="gear")
    b.sym("main_gear_drag_brace",
           "cyl(0.032, 0.700, segs=12)",
           ["rot(0, 0, 34)", f"move({fmt(MAIN_X - 0.175)}, 0.935, {fmt(MAIN_Z + 0.100)})"],
           mat="gear_paint", group="gear")
    b.sym("main_gear_bay",
           "box(0.420, 0.030, 0.820)",
           [f"move({fmt(MAIN_X)}, 1.365, {fmt(MAIN_Z)})"],
           mat="intake_black", group="gear")

    # =======================================================================
    # 10. SMALL DETAILS
    # =======================================================================
    b.comment("")
    b.comment("===== 10. SENSORS, VENTS, LIGHTS =====")
    # low-visibility PLAAF serial "2011" on both sides of the forward fuselage.
    # The stencil is laid out separately for each side so it reads left-to-right from
    # both sides (port and starboard numbers are not mirror images of each other).
    def serial_at(side: int):
        hs: list[tuple[float, float, float]] = []
        vs: list[tuple[float, float, float]] = []
        cs: list[tuple[float, float, float]] = []
        for idx, ch in enumerate("2011"):
            # starboard: 2 near the nose; port: 2 near the tail, so both read 2-0-1-1
            zc = side * (0.3375 - 0.225 * idx)
            left = side * 0.0625

            def h(y: float) -> None:
                hs.append((0.0, y, zc))

            def v(y: float, rel: int) -> None:
                vs.append((0.0, y, zc + rel * left))

            if ch == "2":
                h(0.1275); h(0.0); h(-0.1275)
                v(0.06375, -1); v(-0.06375, 1)
            elif ch == "0":
                h(0.1275); h(-0.1275)
                v(0.06375, 1); v(0.06375, -1)
                v(-0.06375, 1); v(-0.06375, -1)
            elif ch == "1":
                v(0.06375, -1); v(-0.06375, -1); cs.append((0.0, 0.0, zc - left))
        return hs, vs, cs

    b.helper("_serial_h", "box(0.012, 0.045, 0.170)", [], mat="marking_gray")
    # verticals overlap the horizontal bars by 5 mm so anti-aliasing leaves no hairlines
    b.helper("_serial_v", "box(0.012, 0.0925, 0.045)", [], mat="marking_gray")
    b.helper("_serial_c", "box(0.012, 0.060, 0.045)", [], mat="marking_gray")
    for side, tag in ((1, "r"), (-1, "l")):
        hs, vs, cs = serial_at(side)
        ops = [f"rot(0, {fmt(-13 * side)}, 0)",
               f"move({fmt(0.642 * side)}, 2.100, 7.350)"]
        h_at = "[" + ", ".join(pt(*p) for p in hs) + "]"
        v_at = "[" + ", ".join(pt(*p) for p in vs) + "]"
        c_at = "[" + ", ".join(pt(*p) for p in cs) + "]"
        b.emit(f"serial_h_{tag}", f"inst(_serial_h, at={h_at})", ops, mat="marking_gray", group="markings")
        b.emit(f"serial_v_{tag}", f"inst(_serial_v, at={v_at})", ops, mat="marking_gray", group="markings")
        b.emit(f"serial_c_{tag}", f"inst(_serial_c, at={c_at})", ops, mat="marking_gray", group="markings")

    # swept blade antennae on the dorsal centreline
    blade_profile = [(0.0, 0.0), (0.0, -0.24), (0.13, -0.225), (0.13, -0.12)]
    b.part("blade_antenna_1",
           f"extrude2d([{', '.join(p2(y, z) for y, z in blade_profile)}], -0.016, 0.016, plane=\"yz\")",
           ["move(0.0, 2.585, 1.48)", "smooth(25)"], mat="ram_dark", group="airframe")
    b.part("blade_antenna_2",
           f"extrude2d([{', '.join(p2(y * 0.80, z * 0.80) for y, z in blade_profile)}], -0.013, 0.013, plane=\"yz\")",
           ["move(0.0, 2.460, -1.55)", "smooth(25)"], mat="ram_dark", group="airframe")

    # DAS windows: nose side / upper spine / lower chin
    b.sym("das_nose_side",
           "sphere(1.0, segs=16, rings=8)",
           ["scale(0.018, 0.065, 0.120)", "move(0.466, 2.055, 8.16)", "smooth(55)"],
           mat="sensor", group="sensors")
    b.sym("das_mid_side",
           "sphere(1.0, segs=16, rings=8)",
           ["scale(0.020, 0.080, 0.140)", "move(0.932, 2.165, 5.94)", "smooth(55)"],
           mat="sensor", group="sensors")
    b.part("das_top_front",
           "sphere(1.0, segs=16, rings=8)",
           ["scale(0.115, 0.022, 0.155)", "move(0, 2.397, 7.52)", "smooth(55)"],
           mat="sensor", group="sensors")
    b.part("das_top_aft",
           "sphere(1.0, segs=16, rings=8)",
           ["scale(0.095, 0.020, 0.130)", "move(0, 2.455, 6.78)", "smooth(55)"],
           mat="sensor", group="sensors")
    b.part("das_belly",
           "sphere(1.0, segs=16, rings=8)",
           ["scale(0.100, 0.018, 0.135)", "move(0, 1.615, 8.48)", "smooth(55)"],
           mat="sensor", group="sensors")

    # refuelling probe door (starboard upper nose, ahead of the canopy)
    probe = [(0.26, 6.15), (0.36, 6.42), (0.56, 6.42), (0.66, 6.15), (0.56, 5.88), (0.36, 5.88)]
    b.part("probe_door",
           f"extrude2d([{', '.join(p2(x, z) for x, z in probe)}], 2.555, 2.592, plane=\"xz\")",
           ["smooth(24)"], mat="ram_panel", group="airframe")
    b.part("probe_tip",
           "cyl(0.024, 0.240, segs=12)",
           ["rot(90, 0, 0)", "move(0.46, 2.545, 6.53)"],
           mat="steel", group="airframe")

    # ventral fins under the engine nacelles
    # local plane yz: (y, z), root at y=0; negative y is down/outboard after the Z cant.
    vent_profile = [(0.0, 0.0), (0.0, -0.45), (-0.62, -0.95), (-0.62, -0.62)]
    b.sym("ventral_fin",
           f"extrude2d([{', '.join(p2(y, z) for y, z in vent_profile)}], -0.026, 0.026, plane=\"yz\")",
           ["rot(0, 0, 18)", "move(1.24, 1.14, -7.72)", "smooth(32)"],
           mat="ram_dark", group="airframe")

    # tail-plane actuator fairings on the upper nacelle
    b.sym("stab_actuator",
           "sphere(1.0, segs=24, rings=12)",
           ["scale(0.160, 0.090, 0.620)", "move(1.62, 2.250, -6.86)", "smooth(55)"],
           mat="ram", group="stabilators")

    # navigation light on fin tip (white) and tail cone light
    b.sym("fin_nav_light",
           "sphere(0.050, segs=12, rings=6)",
           ["scale(0.70, 0.70, 1.15)", "move(3.185, 4.220, -9.31)"],
           mat="lamp_white", group="lights")

    # static wicks / pitot probes on the nose
    b.part("pitot",
           "cyl(0.014, 0.560, segs=10)",
           ["rot(90, 0, 0)", "move(0, 1.920, 10.42)"],
           mat="steel", group="airframe")
    b.part("pitot_base",
           "cone(0.045, 0.026, 0.180, segs=14)",
           ["rot(90, 0, 0)", "move(0, 1.920, 10.245)"],
           mat="ram_dark", group="airframe")

    # all-moving tailplane / wing tip static dischargers (subtle)
    for i, (xx, yy, zz) in enumerate(((6.40, 1.855, -5.92), (6.40, 1.855, -7.18))):
        b.sym(f"wingtip_wick_{i}", "cyl(0.010, 0.170, segs=8)",
              ["rot(90, 0, 0)", f"move({fmt(xx)}, {fmt(yy)}, {fmt(zz)})"],
              mat="nozzle_dark", group="airframe")

    return b.finish()


def main() -> None:
    ap = argparse.ArgumentParser(description="Generate J-20 MQM model")
    ap.add_argument("--check", action="store_true", help="only verify the existing output is up to date")
    args = ap.parse_args()
    text = build()
    if args.check:
        current = OUT.read_text(encoding="utf-8") if OUT.exists() else ""
        if current != text:
            raise SystemExit(f"{OUT} is out of date; rerun the generator")
        print(f"{OUT}: up to date ({len(text)} bytes)")
        return
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(text, encoding="utf-8")
    nstmt = sum(1 for ln in text.splitlines() if ln and not ln.startswith((" ", "#")))
    print(f"generated {OUT}: {len(text)} bytes, {nstmt} top-level statements")


if __name__ == "__main__":
    main()
