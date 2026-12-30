#!/usr/bin/env python3
"""Generate scenes/bathroom/models/bathroom.mqm (MQM v1 runtime model).

Layout (Y-up, metres):
  room x[-2.2, 2.2], y[0, 2.7], z[-2.2, 3.2]
  back wall z=-2.2: left shower (sage tile) / right walnut fluted feature wall
  mirror on the back wall is a real portal: everything in front of the wall is
  duplicated mirrored across z=-2.2 behind it (z' = -z - 4.4), forming the
  reflected virtual room seen through the opening.
All fixtures (toilet, floating vanity + vessel basin, rain shower, shelf, stool,
window, door, downlights, decor) are built from MQM primitives and operators.
The whole model is generated deterministically; no external model files.

Usage (repo root):
    python3 scenes/bathroom/tools/gen_model.py
"""
from __future__ import annotations

import math
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "models" / "bathroom.mqm"

X0, X1 = -2.2, 2.2
Y0, Y1 = 0.0, 2.7
Z0, Z1 = -2.2, 3.2
ZM = Z0                      # mirror plane = inner face of the back wall
REFLECT_OFFSET = 2.0 * ZM    # z' = -z + 2*ZM
HOLE = (-0.74, 0.50, 1.04, 1.98)  # mirror opening (x0, x1, y0, y1)
MX = 0.5 * (HOLE[0] + HOLE[1])
MY = 0.5 * (HOLE[2] + HOLE[3])
SPLIT_X = -0.92              # shower | feature-wall boundary
SHOWER_GLASS_X = -0.92
SHOWER_RETURN_Z = -1.25
TX = 1.46                    # toilet centre X
VX = -0.12                   # vanity centre X
CT_TOP = 0.85                # countertop top Y


# ---------------------------------------------------------------------------
# small formatting helpers
# ---------------------------------------------------------------------------
def fmt(v: float, nd: int = 4) -> str:
    s = f"{v:.{nd}f}".rstrip("0").rstrip(".")
    if s in ("", "-0"):
        s = "0"
    return s


def pt(x: float, y: float, z: float) -> str:
    return f"({fmt(x)}, {fmt(y)}, {fmt(z)})"


def rgb(hex_color: str) -> str:
    return f'"{hex_color}"'


def circle_pts(r: float, n: int = 10) -> list[tuple[float, float]]:
    return [(r * math.cos(2 * math.pi * i / n), r * math.sin(2 * math.pi * i / n)) for i in range(n)]


def sweep_expr(profile: list[tuple[float, float]], path: list[tuple[float, float, float]]) -> str:
    prof = "[" + ", ".join(f"({fmt(u)}, {fmt(v)})" for u, v in profile) + "]"
    pp = "[" + ", ".join(pt(x, y, z) for x, y, z in path) + "]"
    return f"sweep({prof}, {pp})"


def loft_expr(sections: list[tuple[float, float, float, float, float]], segs: int = 24) -> str:
    """sections: (y, cx, cz, rx, rz) -> elliptical rings in XZ, CCW."""
    parts = []
    for y, cx, cz, rx, rz in sections:
        pts = []
        for i in range(segs):
            a = 2 * math.pi * i / segs
            pts.append(f"({fmt(cx + rx * math.cos(a))}, {fmt(cz + rz * math.sin(a))})")
        parts.append(f"({fmt(y)}, [{', '.join(pts)}])")
    return f"loft([{', '.join(parts)}], segs={segs})"


def rounded_rect_profile(cx: float, cz: float, w: float, d: float, r: float, n: int = 5):
    pts = []
    corners = [
        (cx + w / 2 - r, cz - d / 2 + r, -90.0),
        (cx + w / 2 - r, cz + d / 2 - r, 0.0),
        (cx - w / 2 + r, cz + d / 2 - r, 90.0),
        (cx - w / 2 + r, cz - d / 2 + r, 180.0),
    ]
    for ccx, ccz, a0 in corners:
        for k in range(n + 1):
            a = math.radians(a0 + 90.0 * k / n)
            pts.append((ccx + r * math.cos(a), ccz + r * math.sin(a)))
    return pts


def extrude_xz(profile, y0: float, y1: float) -> str:
    pts = ", ".join(f"({fmt(x)}, {fmt(z)})" for x, z in profile)
    return f'extrude2d([{pts}], {fmt(y0)}, {fmt(y1)}, plane="xz")'


def inst_expr(proto: str, at, rot=None, scale: float | None = None) -> str:
    a = "[" + ", ".join(pt(*p) for p in at) + "]"
    args = [proto, f"at={a}"]
    if rot is not None:
        if isinstance(rot[0], (int, float)):
            r = pt(*rot)
        else:
            r = "[" + ", ".join(pt(*p) for p in rot) + "]"
        args.append(f"rot={r}")
    if scale is not None:
        args.append(f"scale={fmt(scale)}")
    return f"inst({', '.join(args)})"


# ---------------------------------------------------------------------------
# builder
# ---------------------------------------------------------------------------
class ModelBuilder:
    def __init__(self) -> None:
        self.lines: list[str] = []
        self.materials: list[str] = []
        self.parts: list[tuple[str, str, bool]] = []  # name, group, reflect
        self.helpers: list[str] = []
        self.names: set[str] = set()
        self.reflect_names: list[str] = []

    def comment(self, text: str = "") -> None:
        self.lines.append(("# " + text).rstrip())

    def mat(self, name: str, **kw) -> None:
        fields = [f'"{name}"']
        for k, v in kw.items():
            if isinstance(v, str) and v.startswith("#"):
                fields.append(f'{k}="{v}"')
            elif isinstance(v, str):
                fields.append(f'{k}="{v}"')
            elif isinstance(v, bool):
                fields.append(f"{k}={'true' if v else 'false'}")
            elif isinstance(v, tuple):
                fields.append(f"{k}=({', '.join(fmt(x, 5) for x in v)})")
            else:
                fields.append(f"{k}={fmt(v, 5)}")
        self.materials.append("mat(" + ", ".join(fields) + ")")

    def _emit(self, name: str, base: str, ops: list[str], mat: str | None) -> None:
        assert name not in self.names, f"duplicate name {name}"
        self.names.add(name)
        self.lines.append(f"{name} = {base}")
        for op in ops:
            self.lines.append("    | " + op)
        if mat:
            self.lines.append(f'    | mat("{mat}")')

    def helper(self, name: str, base: str, ops: list[str] | None = None, mat: str | None = None) -> None:
        assert name.startswith("_"), name
        self._emit(name, base, list(ops or []), mat)
        self.helpers.append(name)

    def part(self, name: str, base: str, ops: list[str] | None = None, *,
             mat: str, group: str, reflect: bool = True) -> None:
        assert not name.startswith("_"), name
        all_ops = list(ops or [])
        all_ops.append(f'group("{group}")')
        self._emit(name, base, all_ops, mat)
        self.parts.append((name, group, reflect))
        if reflect:
            self.reflect_names.append(name)

    def finish(self) -> str:
        out: list[str] = []
        out.append("# bathroom.mqm — generated by tools/gen_model.py; edit the generator, not this file.")
        out.append("# Y-up, metres, sRGB material colours. Mirror portal: reflected copies live at z' = -z - 4.4.")
        out.append("version 1")
        out.append("")
        out.append("# ---- material palette (display sRGB) ----")
        out.extend(self.materials)
        out.append("")
        out.extend(self.lines)
        out.append("")
        out.append("# ============================================================================")
        out.append("# Mirror portal: reflected copy of every above-floor object, grouped under")
        out.append("# \"reflection\". Mirror plane is z = -2.2, so z' = -z - 4.4 lands every copy")
        out.append("# behind the back wall and is only visible through the mirror opening.")
        out.append("# ============================================================================")
        for name in self.reflect_names:
            out.append(f"refl_{name} = {name} | mirror(z) | move(0, 0, {fmt(REFLECT_OFFSET)}) | group(\"reflection\")")
        n_stmt = len(self.materials) + len(self.parts) + len(self.helpers) + len(self.reflect_names)
        print(f"generated {OUT}: {len(self.materials)} materials, {len(self.parts)} parts, "
              f"{len(self.helpers)} helpers, {len(self.reflect_names)} reflected copies, ~{n_stmt} statements")
        if n_stmt > 4096:
            raise SystemExit("statement budget exceeded")
        return "\n".join(out) + "\n"


def build() -> str:
    b = ModelBuilder()

    # -----------------------------------------------------------------------
    # materials
    # -----------------------------------------------------------------------
    b.comment("white vitreous china (physical clearcoat for a glossy glaze)")
    b.mat("ceramic", color="#f4f1ea", roughness=0.15, clearcoat=0.55, clearcoat_roughness=0.07,
          shading_model="physical")
    b.mat("ceramic_soft", color="#e7e0d3", roughness=0.55)
    b.comment("metals")
    b.mat("brass", color="#c9a35d", metallic=0.93, roughness=0.27)
    b.mat("brass_aged", color="#9e7d49", metallic=0.9, roughness=0.40)
    b.mat("matte_black", color="#1a1b1d", metallic=0.25, roughness=0.55)
    b.comment("architectural surfaces (UVs are in metres; uv_scale turns them into tile repeats)")
    b.mat("ceiling_white", color="#f4f0e8", roughness=0.96)
    b.comment("rough hand-trowelled mineral plaster: near-full roughness + colour and normal detail")
    b.mat("wall_plaster", color="#f7f3eb", roughness=0.97, base_color_texture="textures/wall_plaster.png",
          normal_texture="textures/wall_plaster_n.png", normal_scale=0.70, uv_scale=(0.46, 0.46))
    b.mat("floor_slate", color="#ffffff", roughness=0.68, base_color_texture="textures/floor_slate.png",
          normal_texture="textures/floor_slate_n.png", normal_scale=0.75, uv_scale=(0.8333, 0.8333))
    b.mat("tile_sage", color="#ffffff", roughness=0.22, clearcoat=0.34, clearcoat_roughness=0.10,
          shading_model="physical", base_color_texture="textures/sage_tile.png",
          normal_texture="textures/sage_tile_n.png", normal_scale=0.8, uv_scale=(1.6667, 0.8333))
    b.mat("tile_sage_dark", color="#4c6157", roughness=0.34, clearcoat=0.15, clearcoat_roughness=0.14,
          shading_model="physical")
    b.mat("wood_walnut", color="#ffffff", roughness=0.60, base_color_texture="textures/walnut.png",
          uv_scale=(1.4, 0.5))
    b.mat("wood_dark", color="#2c1c13", roughness=0.80)
    b.mat("quartz", color="#ffffff", roughness=0.34, base_color_texture="textures/quartz.png",
          normal_texture="textures/quartz_n.png", normal_scale=0.35, uv_scale=(1.1111, 1.1111))
    b.mat("trim_white", color="#e6e0d5", roughness=0.72)
    b.comment("textiles (same woven linen texture tinted by base colour)")
    for mname, col in (("linen_white", "#f1ebdf"), ("linen_cream", "#dbcbb2"),
                       ("linen_sage", "#94a08d"), ("linen_sand", "#b3a188")):
        b.mat(mname, color=col, roughness=0.96, base_color_texture="textures/linen.png",
              normal_texture="textures/linen_n.png", normal_scale=0.50, uv_scale=(8.3333, 8.3333))
    b.comment("glass, mirror overlay and luminous surfaces")
    b.mat("glass", color="#c4dedc", alpha=0.20, alpha_mode="blend", roughness=0.025, env_intensity=3.2,
          double_sided=True)
    b.mat("glass_frost", color="#d8e7e5", alpha=0.44, alpha_mode="blend", roughness=0.68, env_intensity=2.0,
          double_sided=True)
    b.mat("mirror_glass", color="#eaf3f3", alpha=0.04, alpha_mode="blend", roughness=0.02, env_intensity=2.0,
          double_sided=True)
    b.mat("emissive_warm", color="#ffe7bd", emissive="#ffd199", emissive_strength=3.6, roughness=0.5)
    b.mat("emissive_halo", color="#ffdcad", emissive="#ffc982", emissive_strength=3.0, roughness=0.55)
    # blend material: renders as frosted glass but casts no shadow (alpha_mode=Blend),
    # so daylight passes through the real wall opening behind it
    b.mat("window_frost", color="#3c4042", alpha=0.97, alpha_mode="blend", double_sided=True,
          emissive="#eef2ef", emissive_strength=0.9, emissive_texture="textures/window_frost.png",
          roughness=0.50, uv_scale=(0.9091, 0.7353), uv_offset=(0.5, 0.5))
    b.mat("art_print", color="#ffffff", roughness=0.90,
          base_color_texture="textures/art_print.png", uv_scale=(1.1628, 1.1628), uv_offset=(0.5, 0.5))
    b.comment("decor")
    b.mat("amber_glass", color="#8c4f1e", roughness=0.18, clearcoat=0.5, clearcoat_roughness=0.10,
          shading_model="physical")
    b.mat("amber_light", color="#c2843e", roughness=0.20, clearcoat=0.45, clearcoat_roughness=0.12,
          shading_model="physical")
    b.mat("paper", color="#f1ece2", roughness=0.95)
    b.mat("seam", color="#77746d", roughness=0.60)
    b.mat("plant_green", color="#3f5d3e", roughness=0.62)
    b.mat("plant_green_light", color="#6d8a5b", roughness=0.62)
    b.mat("soil", color="#261b13", roughness=0.95)
    b.mat("pot_ceramic", color="#cdc4b4", roughness=0.60)
    b.mat("candle_wax", color="#efe2c8", roughness=0.68)
    b.mat("wick", color="#1b1712", roughness=0.92)
    b.comment("soft alpha-blended contact-shadow blobs for grounding fixtures on the floor")
    b.mat("contact_shadow", color="#000000", alpha=0.55, alpha_mode="blend", roughness=1.0,
          base_color_texture="textures/contact_shadow.png", uv_offset=(0.5, 0.5))
    b.mat("contact_shadow_soft", color="#000000", alpha=0.34, alpha_mode="blend", roughness=1.0,
          base_color_texture="textures/contact_shadow.png", uv_offset=(0.5, 0.5))

    # -----------------------------------------------------------------------
    # 1. room shell (floor, ceiling, walls) — all reflected except the back wall
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 1. room shell =====")
    b.part("room_floor", "box(4.4, 0.08, 5.4)", ["move(0, -0.04, 0.5)"],
           mat="floor_slate", group="room")
    b.part("ceiling", "box(4.4, 0.06, 5.4)", ["move(0, 2.73, 0.5)"],
           mat="ceiling_white", group="room")
    # right wall with a real window opening: z[-0.55, 0.55], y[1.08, 2.44]
    b.part("wall_right_b", "box(0.15, 1.08, 5.4)", ["move(2.275, 0.54, 0.5)"],
           mat="wall_plaster", group="room")
    b.part("wall_right_t", "box(0.15, 0.26, 5.4)", ["move(2.275, 2.57, 0.5)"],
           mat="wall_plaster", group="room")
    b.part("wall_right_front", "box(0.15, 1.36, 2.65)", ["move(2.275, 1.76, 1.875)"],
           mat="wall_plaster", group="room")
    b.part("wall_right_back", "box(0.15, 1.36, 1.65)", ["move(2.275, 1.76, -1.375)"],
           mat="wall_plaster", group="room")
    b.part("wall_left_tile", "box(0.15, 2.7, 1.0)", ["move(-2.275, 1.35, -1.7)"],
           mat="tile_sage", group="room")
    b.part("wall_left_plaster", "box(0.15, 2.7, 4.4)", ["move(-2.275, 1.35, 1.0)"],
           mat="wall_plaster", group="room")
    b.part("wall_front", "box(4.4, 2.7, 0.15)", ["move(0.0, 1.35, 3.275)"],
           mat="wall_plaster", group="room")

    # -----------------------------------------------------------------------
    # 2. back wall: shower sage tile, walnut feature wall with mirror opening, fluted slats
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 2. back wall (not reflected: it is the mirror plane itself) =====")
    b.part("backwall_tile", "box(1.28, 2.7, 0.15)", ["move(-1.56, 1.35, -2.275)"],
           mat="tile_sage", group="backwall", reflect=False)
    hx0, hx1, hy0, hy1 = HOLE
    # wood backing around the mirror hole
    for name, sx, sy, cx, cy in (
        ("backwall_wood_l", hx0 - (-0.92), 2.7, 0.5 * (-0.92 + hx0), 1.35),
        ("backwall_wood_r", 2.2 - hx1, 2.7, 0.5 * (hx1 + 2.2), 1.35),
        ("backwall_wood_b", hx1 - hx0, hy0, 0.5 * (hx0 + hx1), 0.5 * hy0),
        ("backwall_wood_t", hx1 - hx0, 2.7 - hy1, 0.5 * (hx0 + hx1), 0.5 * (hy1 + 2.7)),
    ):
        b.part(name, f"box({fmt(sx)}, {fmt(sy)}, 0.15)", [f"move({fmt(cx)}, {fmt(cy)}, -2.275)"],
               mat="wood_dark", group="backwall", reflect=False)

    # fluted walnut slats: full height outside the mirror frame footprint, split above/below it
    slat_idx = 0
    slat_x = -0.895
    frame_x0, frame_x1 = -0.805, 0.565
    frame_y0, frame_y1 = 0.97, 2.05
    while slat_x <= 2.181:
        if frame_x0 <= slat_x <= frame_x1:
            for y0, h in ((0.0, frame_y0), (frame_y1, Y1 - frame_y1)):
                b.part(f"slat_{slat_idx:02d}", f"cyl(0.023, {fmt(h)}, segs=8, y0={fmt(y0)})",
                       ["smooth(60)", f"move({fmt(slat_x)}, 0, -2.178)"], mat="wood_walnut",
                       group="backwall", reflect=False)
                slat_idx += 1
        else:
            b.part(f"slat_{slat_idx:02d}", "cyl(0.023, 2.7, segs=8, y0=0)",
                   ["smooth(60)", f"move({fmt(slat_x)}, 0, -2.178)"], mat="wood_walnut",
                   group="backwall", reflect=False)
            slat_idx += 1
        slat_x += 0.050
    b.part("backwall_divider", "box(0.014, 2.7, 0.025)", ["move(-0.92, 1.35, -2.185)"],
           mat="brass_aged", group="backwall", reflect=False)

    # -----------------------------------------------------------------------
    # 3. mirror: brass frame, halo strip, dark reveal lining, faint glass overlay
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 3. mirror portal frame (hole x[-0.74,0.50], y[1.04,1.98]) =====")
    for name, sx, sy, cx, cy in (
        ("mirror_frame_l", 0.05, 1.03, -0.76, 1.51),
        ("mirror_frame_r", 0.05, 1.03, 0.52, 1.51),
        ("mirror_frame_b", 1.23, 0.05, MX, 1.02),
        ("mirror_frame_t", 1.23, 0.05, MX, 2.00),
    ):
        b.part(name, f"box({fmt(sx)}, {fmt(sy)}, 0.06)", [f"move({fmt(cx)}, {fmt(cy)}, -2.17)"],
               mat="brass", group="mirror", reflect=False)
    for name, sx, sy, cx, cy in (
        ("mirror_halo_l", 0.012, 1.07, -0.799, 1.51),
        ("mirror_halo_r", 0.012, 1.07, 0.559, 1.51),
        ("mirror_halo_b", 1.346, 0.012, MX, 0.981),
        ("mirror_halo_t", 1.346, 0.012, MX, 2.039),
    ):
        b.part(name, f"box({fmt(sx)}, {fmt(sy)}, 0.010)", [f"move({fmt(cx)}, {fmt(cy)}, -2.148)"],
               mat="emissive_halo", group="mirror", reflect=False)
    # reveal lining inside the wall opening
    for name, sx, sy, cx, cy in (
        ("mirror_reveal_l", 0.012, 0.94, hx0 + 0.006, MY),
        ("mirror_reveal_r", 0.012, 0.94, hx1 - 0.006, MY),
        ("mirror_reveal_b", 1.24, 0.012, MX, hy0 + 0.006),
        ("mirror_reveal_t", 1.24, 0.012, MX, hy1 - 0.006),
    ):
        b.part(name, f"box({fmt(sx)}, {fmt(sy)}, 0.15)", [f"move({fmt(cx)}, {fmt(cy)}, -2.275)"],
               mat="matte_black", group="mirror", reflect=False)
    b.part("mirror_glass", "box(1.23, 0.93, 0.002)", [f"move({fmt(MX)}, {fmt(MY)}, -2.146)"],
           mat="mirror_glass", group="mirror", reflect=False)

    # -----------------------------------------------------------------------
    # 4. frosted window on the right wall (daylight + garden silhouettes)
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 4. frosted window on right wall (x=2.2) =====")
    b.part("window_pane", "box(0.008, 1.36, 1.10)", ["move(2.275, 1.76, 0.0)"],
           mat="window_frost", group="window")
    for name, sx, sy, sz, cx, cy, cz in (
        ("window_frame_b", 0.045, 0.04, 1.20, 2.1775, 1.06, 0.0),
        ("window_frame_t", 0.045, 0.04, 1.20, 2.1775, 2.46, 0.0),
        ("window_frame_f", 0.045, 1.36, 0.045, 2.1775, 1.76, -0.5775),
        ("window_frame_k", 0.045, 1.36, 0.045, 2.1775, 1.76, 0.5775),
        ("window_mullion_v", 0.035, 1.36, 0.028, 2.175, 1.76, 0.0),
        ("window_mullion_h1", 0.035, 0.028, 1.02, 2.175, 1.64, 0.0),
        ("window_mullion_h2", 0.035, 0.028, 1.02, 2.175, 2.08, 0.0),
        ("window_sill", 0.11, 0.03, 1.26, 2.145, 1.065, 0.0),
    ):
        mat = "quartz" if name == "window_sill" else "matte_black"
        b.part(name, f"box({fmt(sx)}, {fmt(sy)}, {fmt(sz)})", [f"move({fmt(cx)}, {fmt(cy)}, {fmt(cz)})"],
               mat=mat, group="window")

    # -----------------------------------------------------------------------
    # 5. front wall door (visible mainly in the mirror reflection)
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 5. front wall door (seen in the mirror) =====")
    for name, sx, sy, cx, cy in (
        ("door_casing_l", 0.05, 2.15, 0.125, 1.075),
        ("door_casing_r", 0.05, 2.15, 1.075, 1.075),
        ("door_casing_t", 1.0, 0.05, 0.60, 2.125),
    ):
        b.part(name, f"box({fmt(sx)}, {fmt(sy)}, 0.03)", [f"move({fmt(cx)}, {fmt(cy)}, 3.185)"],
               mat="trim_white", group="door")
    b.part("door_slab", "box(0.86, 2.08, 0.045)", ["move(0.60, 1.04, 3.180)"],
           mat="wood_walnut", group="door")
    for name, cy in (("door_groove_1", 0.78), ("door_groove_2", 1.46)):
        b.part(name, "box(0.80, 0.008, 0.004)", [f"move(0.60, {fmt(cy)}, 3.155)"],
               mat="wood_dark", group="door")
    b.part("door_rosette", "cyl(0.028, 0.018, segs=20)", ["rot(90, 0, 0)", "move(0.27, 1.02, 3.146)"],
           mat="brass", group="door")
    b.part("door_lever", "box(0.11, 0.016, 0.016)", ["move(0.325, 1.02, 3.132)"],
           mat="brass", group="door")

    # -----------------------------------------------------------------------
    # 5b. framed abstract print on the front wall (visible in the mirror reflection)
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 5b. framed print on the front wall (seen only in the mirror) =====")
    b.part("art_mat", "box(1.00, 1.00, 0.012)", ["move(-1.15, 1.75, 3.189)"],
           mat="trim_white", group="art")
    b.part("art_image", "box(0.86, 0.86, 0.008)", ["move(-1.15, 1.75, 3.1785)"],
           mat="art_print", group="art")
    for name, sx, sy, cx, cy in (
        ("art_frame_l", 0.05, 1.10, -1.675, 1.75),
        ("art_frame_r", 0.05, 1.10, -0.625, 1.75),
        ("art_frame_b", 1.00, 0.05, -1.15, 1.225),
        ("art_frame_t", 1.00, 0.05, -1.15, 2.275),
    ):
        b.part(name, f"box({fmt(sx)}, {fmt(sy)}, 0.045)", [f"move({fmt(cx)}, {fmt(cy)}, 3.18)"],
               mat="wood_walnut", group="art")

    # -----------------------------------------------------------------------
    # 6. bath mat in front of the vanity
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 6. bath mat =====")
    b.part("mat_border", extrude_xz(rounded_rect_profile(-0.12, -1.06, 1.14, 0.46, 0.07), 0.001, 0.017),
           [], mat="linen_sand", group="floor_decor")
    b.part("mat_center", extrude_xz(rounded_rect_profile(-0.12, -1.06, 1.02, 0.34, 0.06), 0.017, 0.024),
           [], mat="linen_cream", group="floor_decor")
    # soft contact shadows (unit boxes scaled in XZ so the blob texture maps once)
    b.part("shadow_vanity", "box(1.0, 0.002, 1.0)",
           ["scale(1.50, 1.0, 0.80)", f"move({fmt(VX)}, 0.0015, -1.80)"],
           mat="contact_shadow_soft", group="floor_decor")
    b.part("shadow_toilet", "box(1.0, 0.002, 1.0)",
           ["scale(0.70, 1.0, 1.00)", f"move({fmt(TX)}, 0.0015, -1.73)"],
           mat="contact_shadow", group="floor_decor")
    b.part("shadow_stool", "box(1.0, 0.002, 1.0)",
           ["scale(0.76, 1.0, 0.76)", "move(1.56, 0.0015, 0.08)"],
           mat="contact_shadow_soft", group="floor_decor")

    # -----------------------------------------------------------------------
    # 6b. brass towel rail with two hanging towels on the left plaster wall
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 6b. towel rail on left wall (x=-2.2) =====")
    b.part("towel_rail_bar", "cyl(0.012, 0.62, segs=16)", ["rot(90, 0, 0)", "move(-2.12, 1.32, -0.60)"],
           mat="brass", group="towel_rail")
    for i, z in enumerate((-0.85, -0.35)):
        b.part(f"towel_rail_bracket_{i}", "cyl(0.012, 0.085, segs=16)",
               ["rot(0, 0, 90)", f"move(-2.158, 1.32, {fmt(z)})"], mat="brass", group="towel_rail")
    b.part("towel_white", "box(0.020, 0.60, 0.40)",
           ["bevel(all, 0.008)", "move(-2.104, 1.045, -0.60)"], mat="linen_white", group="towel_rail")
    b.part("towel_white_fold", "box(0.030, 0.035, 0.40)",
           ["bevel(all, 0.010)", "move(-2.104, 1.334, -0.60)"], mat="linen_white", group="towel_rail")
    b.part("towel_white_band", "box(0.022, 0.055, 0.402)",
           ["move(-2.103, 0.875, -0.60)"], mat="linen_sage", group="towel_rail")
    b.part("towel_sage", "box(0.020, 0.58, 0.40)",
           ["bevel(all, 0.008)", "move(-2.136, 1.055, -0.60)"], mat="linen_sage", group="towel_rail")
    b.part("towel_sage_fold", "box(0.030, 0.035, 0.40)",
           ["bevel(all, 0.010)", "move(-2.136, 1.334, -0.60)"], mat="linen_sage", group="towel_rail")
    # slim brass wall sconce above the towel rail (opal tube + warm point light in the .scn)
    b.part("sconce_plate", "box(0.018, 0.34, 0.06)", ["move(-2.191, 1.90, -0.60)"],
           mat="brass", group="sconce")
    b.part("sconce_arm", "box(0.10, 0.020, 0.026)", ["move(-2.145, 1.93, -0.60)"],
           mat="brass", group="sconce")
    b.part("sconce_tube", "cyl(0.034, 0.30, segs=24)", ["move(-2.10, 1.745, -0.60)"],
           mat="emissive_halo", group="sconce")
    b.part("sconce_cap_t", "cyl(0.038, 0.024, segs=20)", ["move(-2.10, 1.907, -0.60)"],
           mat="brass", group="sconce")
    b.part("sconce_cap_b", "cyl(0.038, 0.024, segs=20)", ["move(-2.10, 1.583, -0.60)"],
           mat="brass", group="sconce")

    # -----------------------------------------------------------------------
    # 7. shower: L-shaped glass, rain head, wall mixer, hand shower, niche with bottles, drain
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 7. walk-in shower (x[-2.2,-0.92], z[-2.2,-1.25]) =====")
    # glass panels
    b.part("glass_main", "box(0.012, 2.04, 0.95)", ["move(-0.92, 1.06, -1.725)"],
           mat="glass", group="shower")
    b.part("glass_return", "box(0.58, 2.04, 0.012)", ["move(-1.21, 1.06, -1.25)"],
           mat="glass", group="shower")
    b.part("glass_band_main", "box(0.016, 0.11, 0.95)", ["move(-0.92, 1.06, -1.725)"],
           mat="glass_frost", group="shower")
    b.part("glass_band_return", "box(0.58, 0.11, 0.016)", ["move(-1.21, 1.06, -1.25)"],
           mat="glass_frost", group="shower")
    # brass channels / posts / stabiliser bars
    for name, base, ops, mat in (
        ("glass_channel_main", "box(0.032, 0.028, 0.95)", ["move(-0.92, 0.014, -1.725)"], "brass"),
        ("glass_channel_return", "box(0.58, 0.028, 0.032)", ["move(-1.21, 0.014, -1.25)"], "brass"),
        ("glass_wall_profile", "box(0.026, 2.04, 0.022)", ["move(-0.92, 1.06, -2.189)"], "brass_aged"),
        ("glass_corner_post", "box(0.030, 2.08, 0.030)", ["move(-0.92, 1.04, -1.25)"], "brass"),
        ("glass_edge_profile", "box(0.014, 2.04, 0.024)", ["move(-1.50, 1.06, -1.25)"], "brass_aged"),
    ):
        b.part(name, base, ops, mat=mat, group="shower")
    b.part("glass_handle", "cyl(0.012, 0.42, segs=16)", ["move(-1.44, 1.10, -1.222)"],
           mat="brass", group="shower")
    for i, y in enumerate((0.95, 1.25)):
        b.part(f"glass_handle_standoff_{i}", "cyl(0.008, 0.026, segs=10)",
               ["rot(90, 0, 0)", f"move(-1.44, {fmt(y)}, -1.232)"], mat="brass", group="shower")

    # rain shower head
    arm_path = [(-2.19, 2.20, -1.72), (-2.10, 2.225, -1.72), (-1.93, 2.225, -1.72),
                (-1.85, 2.205, -1.72), (-1.81, 2.18, -1.72)]
    b.part("shower_arm", sweep_expr(circle_pts(0.018, 10), arm_path), [],
           mat="brass", group="shower")
    b.part("shower_head_body", "cyl(0.19, 0.022, segs=48)", ["move(-1.80, 2.166, -1.72)"],
           mat="brass", group="shower")
    b.part("shower_head_face", "cyl(0.165, 0.006, segs=48)", ["move(-1.80, 2.152, -1.72)"],
           mat="brass_aged", group="shower")
    b.helper("_nozzle", "cyl(0.008, 0.012, segs=8)", mat="brass_aged")
    nozzle_at = [(-1.80, 2.143, -1.72)]
    for ring_r, count in ((0.062, 6), (0.124, 12)):
        for i in range(count):
            a = 2 * math.pi * (i + 0.5 * (count == 12)) / count
            nozzle_at.append((-1.80 + ring_r * math.cos(a), 2.143, -1.72 + ring_r * math.sin(a)))
    b.part("shower_nozzles", inst_expr("_nozzle", nozzle_at), [], mat="brass", group="shower")

    # wall mixer + lever + outlet + hose
    b.part("shower_mixer_plate", "cyl(0.075, 0.020, segs=32)", ["rot(0, 0, 90)", "move(-2.185, 1.15, -1.72)"],
           mat="brass", group="shower")
    b.part("shower_mixer_body", "cyl(0.042, 0.075, segs=24)", ["rot(0, 0, 90)", "move(-2.145, 1.15, -1.72)"],
           mat="brass", group="shower")
    b.part("shower_mixer_lever", "box(0.10, 0.018, 0.024)", ["move(-2.085, 1.128, -1.714)"],
           mat="brass", group="shower")
    b.part("shower_outlet", "cyl(0.038, 0.020, segs=24)", ["rot(0, 0, 90)", "move(-2.185, 0.94, -1.72)"],
           mat="brass", group="shower")
    hose_path = [(-2.17, 0.94, -1.72), (-2.12, 0.83, -1.69), (-2.06, 0.76, -1.60),
                 (-2.03, 0.82, -1.50), (-2.06, 1.02, -1.44), (-2.11, 1.24, -1.41), (-2.14, 1.44, -1.40)]
    b.part("shower_hose", sweep_expr(circle_pts(0.0075, 8), hose_path), [],
           mat="brass_aged", group="shower")
    b.part("shower_rail", "cyl(0.011, 0.74, segs=16)", ["move(-2.165, 1.45, -1.40)"],
           mat="brass", group="shower")
    for i, y in enumerate((1.16, 1.74)):
        b.part(f"shower_rail_bracket_{i}", "cyl(0.010, 0.06, segs=12)",
               ["rot(0, 0, 90)", f"move(-2.18, {fmt(y)}, -1.40)"], mat="brass_aged", group="shower")
    b.part("shower_handset_handle", "cyl(0.016, 0.22, segs=20)", ["move(-2.13, 1.54, -1.37)"],
           mat="brass", group="shower")
    b.part("shower_handset_head", "cyl(0.052, 0.022, segs=28)", ["move(-2.13, 1.672, -1.37)"],
           mat="brass", group="shower")
    b.part("shower_handset_face", "cyl(0.042, 0.006, segs=28)", ["move(-2.13, 1.659, -1.37)"],
           mat="matte_black", group="shower")
    b.part("shower_handset_clamp", "box(0.05, 0.04, 0.055)", ["move(-2.15, 1.62, -1.385)"],
           mat="brass_aged", group="shower")

    # shallow display niche with brass frame on the tile wall
    b.part("niche_back", "box(0.64, 0.38, 0.012)", ["move(-1.64, 1.39, -2.184)"],
           mat="tile_sage_dark", group="shower")
    for name, sx, sy, cx, cy in (
        ("niche_frame_l", 0.03, 0.44, -1.975, 1.39),
        ("niche_frame_r", 0.03, 0.44, -1.305, 1.39),
        ("niche_frame_b", 0.64, 0.03, -1.64, 1.185),
        ("niche_frame_t", 0.64, 0.03, -1.64, 1.595),
    ):
        b.part(name, f"box({fmt(sx)}, {fmt(sy)}, 0.08)", [f"move({fmt(cx)}, {fmt(cy)}, -2.15)"],
               mat="brass", group="shower")
    b.part("niche_shelf", "box(0.64, 0.020, 0.070)", ["move(-1.64, 1.395, -2.144)"],
           mat="quartz", group="shower")
    b.part("niche_led", "box(0.60, 0.010, 0.010)", ["move(-1.64, 1.574, -2.121)"],
           mat="emissive_halo", group="shower")

    # amber apothecary bottles (body + brass cap pairs)
    def bottle(name: str, x: float, y0: float, z: float, r: float, h_body: float,
               h_cap: float, body_mat: str, neck_r: float | None = None, group: str = "shower") -> None:
        b.part(f"{name}_body", f"cyl({fmt(r)}, {fmt(h_body)}, segs=24)", [f"move({fmt(x)}, {fmt(y0)}, {fmt(z)})"],
               mat=body_mat, group=group)
        b.part(f"{name}_cap", f"cyl({fmt(neck_r or r * 0.45)}, {fmt(h_cap)}, segs=16, y0={fmt(y0 + h_body)})",
               [f"move({fmt(x)}, 0, {fmt(z)})"], mat="brass", group=group)

    bottle("niche_bottle_a", -1.84, 1.20, -2.148, 0.032, 0.115, 0.026, "amber_glass", 0.013)
    bottle("niche_bottle_b", -1.84, 1.405, -2.148, 0.026, 0.085, 0.020, "amber_light", 0.011)
    bottle("niche_bottle_c", -1.70, 1.405, -2.146, 0.030, 0.065, 0.024, "amber_glass", 0.013)
    b.part("niche_candle", "cyl(0.028, 0.055, segs=20)", ["move(-1.44, 1.4325, -2.145)"],
           mat="candle_wax", group="shower")
    b.part("niche_wick", "cyl(0.003, 0.014, segs=6)", ["move(-1.44, 1.466, -2.145)"],
           mat="wick", group="shower")

    # linear floor drain
    b.part("shower_drain", "box(0.62, 0.006, 0.07)", ["move(-1.56, 0.004, -2.12)"],
           mat="brass", group="shower")
    b.part("shower_drain_slots", "box(0.045, 0.003, 0.038)",
           ["array(7, (0.082, 0, 0))", "move(-1.815, 0.0085, -2.12)"],
           mat="matte_black", group="shower")

    # -----------------------------------------------------------------------
    # 8. floating walnut vanity + vessel basin + brass gooseneck faucet + mirror-side decor
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 8. floating vanity, vessel basin, faucet =====")
    b.part("vanity_cabinet", "box(1.30, 0.38, 0.48)", [f"move({fmt(VX)}, 0.61, -1.94)"],
           mat="wood_walnut", group="vanity")
    for name, cx in (("vanity_door_l", -0.448), ("vanity_door_r", 0.208)):
        b.part(name, "box(0.644, 0.35, 0.028)",
               ["bevel(all, 0.006)", f"move({fmt(cx)}, 0.61, -1.684)"],
               mat="wood_walnut", group="vanity")
        b.part(name + "_pull", "box(0.16, 0.018, 0.024)",
               [f"move({fmt(cx)}, 0.752, -1.657)"], mat="brass", group="vanity")
    b.part("vanity_led", "box(1.24, 0.012, 0.018)", [f"move({fmt(VX)}, 0.408, -1.735)"],
           mat="emissive_halo", group="vanity")
    b.part("countertop", "box(1.34, 0.05, 0.56)",
           [f"move({fmt(VX)}, 0.825, -1.92)"],
           mat="quartz", group="vanity")
    b.part("counter_upstand", "box(1.32, 0.06, 0.02)", [f"move({fmt(VX)}, 0.88, -2.19)"],
           mat="quartz", group="vanity")

    # vessel basin: rounded box with a rounded-corner cavity cut from the top
    b.helper("_basin_outer", "box(0.58, 0.13, 0.38)", ["bevel(all, 0.042)"])
    b.helper("_basin_cut", "box(0.50, 0.20, 0.30)", ["bevel(vertical, 0.048)", "move(0, 0.070, 0)"])
    b.part("basin", "_basin_outer", ["cut(_basin_cut)", "smooth(55)", f"move({fmt(VX)}, 0.915, -1.87)"],
           mat="ceramic", group="vanity")
    b.part("basin_drain", "cyl(0.022, 0.006, segs=20)", [f"move({fmt(VX)}, 0.887, -1.87)"],
           mat="brass", group="vanity")

    # gooseneck faucet
    b.part("faucet_base", "cyl(0.030, 0.016, segs=24, y0=0.85)", [f"move({fmt(VX)}, 0, -2.09)"],
           mat="brass", group="vanity")
    neck = [(VX, 0.86, -2.09), (VX, 0.97, -2.09), (VX, 1.035, -2.075), (VX, 1.070, -2.045),
            (VX, 1.070, -1.995), (VX, 1.050, -1.960), (VX, 1.015, -1.945), (VX, 0.995, -1.945)]
    b.part("faucet_neck", sweep_expr(circle_pts(0.014, 10), neck), [],
           mat="brass", group="vanity")
    b.part("faucet_nozzle", "cyl(0.016, 0.022, segs=16)", [f"move({fmt(VX)}, 0.984, -1.945)"],
           mat="brass", group="vanity")
    b.part("faucet_handle_riser", "cyl(0.018, 0.070, segs=16, y0=0.85)", [f"move({fmt(VX + 0.09)}, 0, -2.09)"],
           mat="brass", group="vanity")
    b.part("faucet_handle_lever", "box(0.018, 0.014, 0.095)",
           [f"move({fmt(VX + 0.09)}, 0.928, -2.055)"], mat="brass", group="vanity")

    # amber soap dispenser on the left of the basin
    b.part("soap_body", "cyl(0.032, 0.12, segs=24, y0=0.85)", ["move(-0.65, 0, -2.01)"],
           mat="amber_glass", group="vanity")
    b.part("soap_shoulder", "cone(0.032, 0.014, 0.03, segs=24)", ["move(-0.65, 0.985, -2.01)"],
           mat="amber_glass", group="vanity")
    b.part("soap_pump", "cyl(0.011, 0.040, segs=12, y0=0.998)", ["move(-0.65, 0, -2.01)"],
           mat="brass", group="vanity")
    b.part("soap_spout", "box(0.012, 0.012, 0.055)", ["move(-0.65, 1.038, -1.987)"],
           mat="brass", group="vanity")

    # small ceramic vase with three eucalyptus sprigs on the right of the basin
    vase_profile = [(0, 0), (0.030, 0), (0.048, 0.05), (0.050, 0.09), (0.034, 0.135),
                    (0.022, 0.16), (0.024, 0.175), (0, 0.175)]
    prof = "[" + ", ".join(f"({fmt(r)}, {fmt(y)})" for r, y in vase_profile) + "]"
    b.part("vase", f"revolve({prof}, segs=32)", ["smooth(60)", "move(0.36, 0.85, -2.04)"],
           mat="ceramic_soft", group="vanity")
    sprig_paths = [
        [(0.36, 1.012, -2.04), (0.34, 1.13, -2.03), (0.30, 1.25, -2.01), (0.27, 1.33, -2.00)],
        [(0.36, 1.012, -2.04), (0.39, 1.14, -2.05), (0.43, 1.25, -2.03), (0.46, 1.31, -2.01)],
        [(0.36, 1.012, -2.04), (0.365, 1.16, -2.06), (0.35, 1.28, -2.08), (0.34, 1.39, -2.07)],
    ]
    for i, path in enumerate(sprig_paths):
        b.part(f"sprig_stem_{i}", sweep_expr(circle_pts(0.0035, 8), path), [],
               mat="plant_green", group="vanity")
    b.helper("_euc_leaf_a", "sphere(0.030, segs=12, rings=6)", ["scale(1.0, 0.26, 0.64)"],
             mat="plant_green_light")
    b.helper("_euc_leaf_b", "sphere(0.027, segs=12, rings=6)", ["scale(1.0, 0.26, 0.64)"],
             mat="plant_green")
    euc_a = [
        ((0.328, 1.145, -2.025), (18, 0, 32)), ((0.297, 1.205, -2.010), (-16, 0, -28)),
        ((0.300, 1.262, -2.010), (14, 0, 22)), ((0.277, 1.315, -2.003), (-20, 0, -38)),
        ((0.395, 1.118, -2.050), (12, 0, 42)), ((0.420, 1.196, -2.040), (-18, 0, -20)),
        ((0.438, 1.258, -2.020), (16, 0, 30)), ((0.459, 1.302, -2.012), (-12, 0, -35)),
        ((0.352, 1.180, -2.062), (24, 0, 20)), ((0.352, 1.305, -2.078), (-22, 0, -24)),
    ]
    euc_b = [
        ((0.357, 1.230, -2.072), (10, 0, 45)), ((0.342, 1.362, -2.072), (-10, 0, -30)),
        ((0.316, 1.160, -2.030), (20, 0, -15)), ((0.405, 1.160, -2.048), (-15, 0, 25)),
        ((0.443, 1.240, -2.028), (20, 0, -20)), ((0.287, 1.288, -2.005), (10, 0, 38)),
    ]
    b.part("sprig_leaves_a", inst_expr("_euc_leaf_a", [p for p, _ in euc_a], rot=[r for _, r in euc_a]),
           [], mat="plant_green_light", group="vanity")
    b.part("sprig_leaves_b", inst_expr("_euc_leaf_b", [p for p, _ in euc_b], rot=[r for _, r in euc_b]),
           [], mat="plant_green", group="vanity")

    # -----------------------------------------------------------------------
    # 9. toilet: lofted one-piece bowl, seat, lid, beveled cistern, flush plate, paper holder
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 9. toilet =====")
    bowl_sections = [
        (0.000, TX, -1.79, 0.140, 0.215),
        (0.050, TX, -1.79, 0.155, 0.235),
        (0.180, TX, -1.79, 0.168, 0.255),
        (0.300, TX, -1.76, 0.185, 0.300),
        (0.380, TX, -1.73, 0.197, 0.335),
        (0.420, TX, -1.73, 0.202, 0.342),
        (0.430, TX, -1.73, 0.198, 0.338),
    ]
    b.part("toilet_bowl", loft_expr(bowl_sections), ["smooth(65)"], mat="ceramic", group="toilet")
    seam_sections = [
        (0.424, TX, -1.73, 0.204, 0.345),
        (0.434, TX, -1.73, 0.204, 0.345),
    ]
    b.part("toilet_seam", loft_expr(seam_sections), ["smooth(40)"], mat="seam", group="toilet")
    seat_sections = [
        (0.432, TX, -1.73, 0.196, 0.334),
        (0.438, TX, -1.73, 0.207, 0.348),
        (0.458, TX, -1.73, 0.207, 0.348),
        (0.465, TX, -1.73, 0.198, 0.337),
    ]
    b.part("toilet_seat", loft_expr(seat_sections), ["smooth(65)"], mat="ceramic", group="toilet")
    lid_sections = [
        (0.462, TX, -1.73, 0.193, 0.333),
        (0.470, TX, -1.73, 0.203, 0.344),
        (0.500, TX, -1.73, 0.202, 0.342),
        (0.518, TX, -1.73, 0.185, 0.318),
        (0.530, TX, -1.73, 0.140, 0.245),
        (0.536, TX, -1.73, 0.080, 0.150),
    ]
    b.part("toilet_lid", loft_expr(lid_sections), ["smooth(65)"], mat="ceramic", group="toilet")
    for i, dx in enumerate((-0.115, 0.115)):
        b.part(f"toilet_hinge_{i}", "cyl(0.014, 0.050, segs=12)",
               ["rot(0, 0, 90)", f"move({fmt(TX + dx)}, 0.467, -2.035)"],
               mat="brass", group="toilet")
    b.part("toilet_tank", "box(0.40, 0.40, 0.16)",
           ["bevel(all, 0.028)", "smooth(50)", f"move({fmt(TX)}, 0.68, -2.12)"],
           mat="ceramic", group="toilet")
    b.part("toilet_tank_lid", "box(0.43, 0.032, 0.18)",
           ["bevel(all, 0.012)", "smooth(50)", f"move({fmt(TX)}, 0.896, -2.11)"],
           mat="ceramic", group="toilet")
    b.part("toilet_flush_plate", "box(0.12, 0.006, 0.058)", [f"move({fmt(TX)}, 0.915, -2.10)"],
           mat="brass", group="toilet")
    for i, dx in enumerate((-0.026, 0.026)):
        b.part(f"toilet_flush_btn_{i}", "cyl(0.018, 0.008, segs=20)",
               [f"move({fmt(TX + dx)}, 0.919, -2.10)"], mat="brass_aged", group="toilet")

    # toilet paper holder on the right wall
    b.part("paper_holder_plate", "box(0.012, 0.10, 0.06)", ["move(2.193, 0.78, -1.52)"],
           mat="brass_aged", group="toilet")
    b.part("paper_holder_arm", "cyl(0.008, 0.11, segs=10)", ["rot(0, 0, 90)", "move(2.135, 0.78, -1.52)"],
           mat="brass", group="toilet")
    b.part("paper_roll", "cyl(0.055, 0.105, segs=28)", ["rot(90, 0, 0)", "move(2.085, 0.726, -1.52)"],
           mat="paper", group="toilet")
    b.part("paper_holder_cap", "cyl(0.013, 0.012, segs=14)", ["rot(90, 0, 0)", "move(2.085, 0.726, -1.460)"],
           mat="brass", group="toilet")

    # -----------------------------------------------------------------------
    # 10. floating shelf above the toilet: snake plant, amber bottles, folded towels
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 10. floating shelf + snake plant + bottles + towels =====")
    b.part("shelf_slab", "box(1.06, 0.045, 0.20)",
           ["bevel(all, 0.008)", "move(1.38, 1.46, -2.10)"], mat="wood_walnut", group="shelf")
    pot_prof = [(0, 0), (0.055, 0), (0.068, 0.035), (0.073, 0.115), (0.068, 0.15), (0.060, 0.16), (0, 0.16)]
    pot_str = "[" + ", ".join(f"({fmt(r)}, {fmt(y)})" for r, y in pot_prof) + "]"
    b.part("plant_pot", f"revolve({pot_str}, segs=32)",
           ["smooth(60)", "move(1.74, 1.4825, -2.10)"], mat="pot_ceramic", group="shelf")
    b.part("plant_soil", "cyl(0.058, 0.008, segs=24, y0=1.637)", ["move(1.74, 0, -2.10)"],
           mat="soil", group="shelf")

    b.helper("_blade_tall", "extrude2d([(-0.020,0),(0.020,0),(0.028,0.11),(0.026,0.24),(0.016,0.35),"
                            "(0.004,0.42),(-0.006,0.40),(-0.017,0.29),(-0.026,0.16),(-0.028,0.07)], "
                            "-0.007, 0.007, plane=\"xy\")", ["smooth(50)"], mat="plant_green")
    b.helper("_blade_mid", "extrude2d([(-0.019,0),(0.019,0),(0.026,0.09),(0.023,0.20),(0.012,0.29),"
                           "(0.0,0.34),(-0.010,0.31),(-0.021,0.20),(-0.025,0.08)], "
                           "-0.006, 0.006, plane=\"xy\")", ["smooth(50)"], mat="plant_green_light")
    b.helper("_blade_low", "extrude2d([(-0.018,0),(0.018,0),(0.024,0.07),(0.021,0.16),(0.010,0.24),"
                           "(-0.002,0.27),(-0.012,0.23),(-0.022,0.14),(-0.023,0.06)], "
                           "-0.006, 0.006, plane=\"xy\")", ["smooth(50)"], mat="plant_green")
    base_y = 1.640
    tall_at = [(1.712, base_y, -2.096), (1.762, base_y, -2.086), (1.786, base_y, -2.112), (1.694, base_y, -2.118)]
    tall_rot = [(10, 0, -12), (-7, 0, 8), (9, 0, 15), (-11, 0, -16)]
    mid_at = [(1.726, base_y, -2.118), (1.778, base_y, -2.072), (1.802, base_y, -2.096), (1.700, base_y, -2.070)]
    mid_rot = [(16, 0, -22), (14, 0, 24), (18, 0, 12), (18, 0, -14)]
    low_at = [(1.750, base_y, -2.128), (1.684, base_y, -2.104), (1.818, base_y, -2.120)]
    low_rot = [(20, 0, 4), (17, 0, -26), (16, 0, 28)]
    b.part("plant_blades_tall", inst_expr("_blade_tall", tall_at, rot=tall_rot), [],
           mat="plant_green", group="shelf")
    b.part("plant_blades_mid", inst_expr("_blade_mid", mid_at, rot=mid_rot), [],
           mat="plant_green_light", group="shelf")
    b.part("plant_blades_low", inst_expr("_blade_low", low_at, rot=low_rot), [],
           mat="plant_green", group="shelf")

    bottle("shelf_bottle_a", 1.03, 1.4825, -2.09, 0.032, 0.13, 0.028, "amber_glass", 0.013, group="shelf")
    bottle("shelf_bottle_b", 1.16, 1.4825, -2.08, 0.026, 0.09, 0.022, "amber_light", 0.011, group="shelf")
    b.part("shelf_towel_a", "box(0.22, 0.045, 0.15)",
           ["bevel(all, 0.014)", "move(1.40, 1.505, -2.095)"], mat="linen_white", group="shelf")
    b.part("shelf_towel_b", "box(0.22, 0.042, 0.15)",
           ["bevel(all, 0.013)", "rot(0, 5, 0)", "move(1.40, 1.549, -2.095)"],
           mat="linen_sage", group="shelf")

    # -----------------------------------------------------------------------
    # 11. walnut & brass stool with folded towels (right foreground)
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 11. stool with folded towels =====")
    b.part("stool_seat", "cyl(0.20, 0.038, segs=36, y0=0.435)", ["move(1.56, 0, 0.08)"],
           mat="wood_walnut", group="stool")
    b.helper("_stool_leg", "cyl(0.011, 0.435, segs=16, y0=0)", mat="brass")
    b.part("stool_legs", inst_expr("_stool_leg", [(1.43, 0, -0.05), (1.69, 0, -0.05),
                                                 (1.43, 0, 0.21), (1.69, 0, 0.21)]),
           [], mat="brass", group="stool")
    b.part("stool_ring", "torus(0.145, 0.006, segs=36, rings=8)", ["move(1.56, 0.16, 0.08)"],
           mat="brass", group="stool")
    b.part("stool_towel_a", "box(0.30, 0.052, 0.21)",
           ["bevel(all, 0.016)", "move(1.56, 0.499, 0.08)"], mat="linen_white", group="stool")
    b.part("stool_towel_b", "box(0.28, 0.048, 0.20)",
           ["bevel(all, 0.015)", "rot(0, 7, 0)", "move(1.56, 0.548, 0.08)"],
           mat="linen_sage", group="stool")

    # -----------------------------------------------------------------------
    # 12. recessed ceiling downlights
    # -----------------------------------------------------------------------
    b.comment("")
    b.comment("===== 12. ceiling downlights =====")
    dl_at = [(-1.55, 2.692, -1.62), (-0.12, 2.692, -1.55), (1.42, 2.692, -1.30), (0.55, 2.692, 0.75)]
    b.helper("_dl_ring", "torus(0.066, 0.012, segs=28, rings=8)", mat="trim_white")
    b.helper("_dl_disc", "cyl(0.054, 0.008, segs=28)", mat="emissive_warm")
    b.part("ceiling_rings", inst_expr("_dl_ring", dl_at), [], mat="trim_white", group="ceiling")
    b.part("ceiling_lamps", inst_expr("_dl_disc", dl_at), [], mat="emissive_warm", group="ceiling")

    return b.finish()


def main() -> None:
    text = build()
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(text, encoding="utf-8")
    print("wrote", OUT, f"({len(text) / 1024:.1f} KiB, {len(text.splitlines())} lines)")


if __name__ == "__main__":
    main()
