"""生成 samples/jumps 的 home.scn（首页）、game.scn（游戏主页面）与 prefabs/box.prefab.json（微信小游戏《跳一跳》3D 等距复刻）。

视觉参考（微信小游戏《跳一跳》的干净等距 3D 风格）：
  · 正交（等距）Camera3D：yaw 45° / pitch 35.264°（经典 isometric 2:1 菱形），
    结构投影无透视收缩；相机只随"当前块↔下一块"中点平移，不旋转（orbit_controls=false）。
  · 背景 = Camera3D clear_color 的柔和纯色（脚本按进度在浅青/浅黄/浅绿/浅紫间缓慢过渡）。
  · 方块：4 个槽（3 个可见 + 1 个过渡重叠）都实例化同一个独立 prefab（prefabs/box.prefab.json，1.5×1.5×1.0 PBR Cube +
    普通/特殊装饰子节点），沿 XZ 网格逐块前进；普通块带三种风格
    plain / band（白色夹层条）/ dots（白色圆点），特殊块井盖（金属环+盖板）、
    便利店（红白雨棚+招牌）、音乐盒（黑胶唱片+金环）。
  · 角色：深蓝小棋子（圆柱底座 + 圆锥身 + 颈部环 + 球形头），随蓄力压扁/落地回弹，
    起跳绕本地 X 轴前空翻。
  · 方向光 + 实时阴影（软 PCF）：阴影落到画面左下方；无天空盒/背景贴图。
  · HUD 用 2D Label/贴图叠在 3D 之上：左上角块状灰色数字分数、飘字 "+N"、
    菜单/结算面板；没有原版之外的蓄力条/连击条/右上角最高分。

home.scn 节点与 home.js、game.scn 节点与 game.js 的命名一一对应；
修改构图请同时改 home.js / game.js 顶部的同名常量。

生成三个文件：首页 home.scn、游戏主页面 game.scn、方块模板 prefabs/box.prefab.json。

用法：python tools/make_jumps_scene.py [--home-out …] [--game-out …] [--prefab-out …]
"""
from __future__ import annotations

import argparse
import json
import math
import os

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
OUT_HOME = os.path.join(ROOT, "samples", "jumps", "home.scn")
OUT_GAME = os.path.join(ROOT, "samples", "jumps", "game.scn")
BOX_PREFAB_REL = "prefabs/box.prefab.json"
BOX_PREFAB_OUT = os.path.join(ROOT, "samples", "jumps", BOX_PREFAB_REL)
FONT = "../../scenes/fonts/AlibabaPuHuiTi-3-55-Regular.ttf"

W, H = 480, 800

# ---- 3D 构图参数（home.js / game.js 中保持同名常量）----
# 游戏主页面的方块槽数量：上一块 + 当前块 + 后续 1 块 + 1 个过渡槽
# （game.js 里旧桩退场与新桩长出可以重叠；可见范围仍只提前显示 1 个桩）
BOX_POOL = 4
BOX_SIZE = 1.5
BOX_HEIGHT = 1.0
CHAR_PIVOT_Y = 0.70
CAM_PITCH = math.atan(1.0 / math.sqrt(2.0))     # 35.264°：等距
CAM_YAW = math.pi / 4.0                         # 45°
CAM_DIST = 22.0
ORTHO_H = 9.6                                   # 正交相机纵向可见高度（世界单位）
CAM_TARGET_Y = 0.45                             # 看向对中点上方 0.45，使对中点在画面中心略偏下

PALETTE = {
    "green":  (0.10, 0.45, 0.22),
    "orange": (0.86, 0.32, 0.04),
    "yellow": (0.84, 0.68, 0.06),
    "pink":   (0.80, 0.34, 0.38),
    "sky":    (0.14, 0.42, 0.82),
    "cream":  (0.66, 0.66, 0.62),
}
SPECIAL_COLOR = {
    "manhole": (0.25, 0.29, 0.35),
    "store":   (0.03, 0.36, 0.28),
    "music":   (0.16, 0.09, 0.34),
}
BG_CYAN = (0.878, 0.949, 0.953)


def T2(x, y):
    return {"type": "scn.Transform2D", "x": x, "y": y}


def T3(pos=None, rot=None, scale=None):
    local = {}
    if pos is not None:
        local["position"] = {"x": pos[0], "y": pos[1], "z": pos[2]}
    if rot is not None:
        local["rotation"] = {"x": rot[0], "y": rot[1], "z": rot[2]}
    if scale is not None:
        local["scale"] = {"x": scale[0], "y": scale[1], "z": scale[2]}
    return {"type": "scene.Transform3D", "local": local}


def mesh(geom, size, segs=None, cast=1, recv=True, frustum=True, **extra):
    c = {"type": "render.MeshRenderer", "geometry": geom,
         "geometry_size": {"x": size[0], "y": size[1], "z": size[2]}}
    if segs is not None:
        c["geometry_segments"] = {"x": segs[0], "y": segs[1], "z": segs[2]}
    if cast != 1:
        c["cast_shadow"] = cast
    if not recv:
        c["receive_shadow"] = False
    if not frustum:
        c["frustum_culled"] = False
    c.update(extra)
    return c


def mat(color, metallic=0.0, roughness=0.5, **extra):
    m = {"type": "asset.PbrMaterial",
         "base_color": {"r": color[0], "g": color[1], "b": color[2], "a": color[3] if len(color) > 3 else 1.0},
         "metallic": metallic, "roughness": roughness}
    m.update(extra)
    return m


def label_entity(name, top, text, size, *, align="ui::Align::Center", width=480, x=0,
                 lx=0, color=(1.0, 1.0, 1.0), a=1.0, bold=False, outline=None,
                 shadow=None, z=20, wrap=None):
    comp = {"type": "scn.Label", "x": lx, "y": 0, "z": z, "text": text, "font": FONT,
            "font_size": float(size), "max_width": float(width), "align": align,
            "r": float(color[0]), "g": float(color[1]), "b": float(color[2]), "a": float(a)}
    if bold:
        comp["bold"] = True
    if wrap:
        comp["wrap"] = wrap
    if outline:
        osz, (orr, og, ob, oa) = outline
        comp.update(outline_size=float(osz), outline_r=orr, outline_g=og, outline_b=ob, outline_a=oa)
    if shadow:
        sx, sy, (sr, sg, sb, sa) = shadow
        comp.update(shadow_x=float(sx), shadow_y=float(sy), shadow_r=sr, shadow_g=sg,
                    shadow_b=sb, shadow_a=sa)
    return {"name": name, "components": [T2(x, H - top), comp]}


def sprite_entity(name, x, y, w, h, texture=None, color=(1.0, 1.0, 1.0), width=None, height=None):
    c = {"type": "scn.Sprite", "width": float(width if width is not None else w),
         "height": float(height if height is not None else h),
         "r": float(color[0]), "g": float(color[1]), "b": float(color[2])}
    if texture:
        c["texture"] = texture
    return {"name": name, "components": [T2(x, y), c]}


NAVY_OUTLINE = (0.07, 0.13, 0.32, 0.95)


def build_box_prefab():
    """独立方块 prefab（samples/jumps/prefabs/box.prefab.json 的唯一模板）。

    根节点名 "root"：场景里用 {source: prefabs/box.prefab.json, name_prefix: "box_0_"} 平级展开后，
    根名变成 box_0_root；子节点沿用模板里的名字（cube / band_* / dot_* / store_* / ...），
    因此 game.js（首页则是 home.js）通过 node_find_child(根, 名字) 找各部件
    （顶层只有一个 prefab 根被加重前缀）。
    """
    cream = (0.88, 0.85, 0.78)
    dot_positions = [
        (0.755, -0.28, 0.24), (0.755, -0.28, -0.24), (0.755, -0.70, 0.0),
        (-0.24, -0.28, 0.755), (0.24, -0.28, 0.755), (0.0, -0.70, 0.755),
        (0.24, 0.0, 0.24), (-0.30, 0.0, -0.30),
    ]
    children = [
        {"name": "cube", "components": [
            T3(pos=(0.0, -BOX_HEIGHT * 0.5, 0.0)),
            mesh(0, (BOX_SIZE, BOX_HEIGHT, BOX_SIZE), segs=(1.0, 1.0, 1.0), cast=1, recv=True),
            mat(PALETTE["sky"], 0.0, 0.42),
        ]},
    ]
    # 普通块风格 A：白色夹层条（band）
    for bi, y in enumerate((-0.30, -0.72)):
        children.append({"name": f"band_{bi}", "components": [
            T3(pos=(0.0, y, 0.0)),
            mesh(0, (BOX_SIZE + 0.02, 0.11, BOX_SIZE + 0.02), segs=(1.0, 1.0, 1.0), cast=0, recv=True),
            mat(cream, 0.0, 0.55),
        ]})
    # 普通块风格 B：白色圆点（dots）
    for di, (x, y, z) in enumerate(dot_positions):
        children.append({"name": f"dot_{di}", "components": [
            T3(pos=(x, y, z)),
            mesh(1, (0.085, 0.085, 0.085), segs=(20.0, 10.0, 8.0), cast=0, recv=True),
            mat(cream, 0.0, 0.55),
        ]})
    # 井盖
    children.append({"name": "manhole_ring", "components": [
        T3(pos=(0.0, 0.035, 0.0), rot=(math.pi / 2, 0.0, 0.0)),
        mesh(5, (0.60, 0.055, 0.0), segs=(64.0, 12.0, 1.0), cast=0, recv=True),
        mat((0.42, 0.47, 0.56), 0.85, 0.32),
    ]})
    children.append({"name": "manhole_cap", "components": [
        T3(pos=(0.0, 0.025, 0.0)),
        mesh(3, (0.46, 0.045, 0.0), segs=(48.0, 1.0, 1.0), cast=0, recv=True),
        mat((0.18, 0.22, 0.29), 0.80, 0.38),
    ]})
    # 便利店：红白雨棚顶 + 正面招牌
    for i in range(5):
        z = -0.56 + i * 0.28
        col = (0.82, 0.10, 0.06) if i % 2 == 0 else (0.95, 0.87, 0.70)
        children.append({"name": f"store_strip_{i}", "components": [
            T3(pos=(0.0, 0.032, z)),
            mesh(0, (1.42, 0.055, 0.24), segs=(1.0, 1.0, 1.0), cast=0, recv=True),
            mat(col, 0.0, 0.52),
        ]})
    children.append({"name": "store_sign", "components": [
        T3(pos=(0.0, -0.24, 0.775)),
        mesh(0, (1.04, 0.22, 0.07), segs=(1.0, 1.0, 1.0), cast=0, recv=True),
        mat((0.96, 0.91, 0.78), 0.0, 0.5),
    ]})
    # 音乐盒：黑胶唱片 + 金环 + 中心标签
    children.append({"name": "music_disc", "components": [
        T3(pos=(0.0, 0.0225, 0.0)),
        mesh(3, (0.60, 0.045, 0.0), segs=(56.0, 1.0, 1.0), cast=0, recv=True),
        mat((0.022, 0.020, 0.038), 0.15, 0.22),
    ]})
    children.append({"name": "music_ring", "components": [
        T3(pos=(0.0, 0.055, 0.0), rot=(math.pi / 2, 0.0, 0.0)),
        mesh(5, (0.59, 0.032, 0.0), segs=(64.0, 10.0, 1.0), cast=0, recv=True),
        mat((0.85, 0.52, 0.12), 0.85, 0.26),
    ]})
    children.append({"name": "music_label", "components": [
        T3(pos=(0.0, 0.060, 0.0)),
        mesh(3, (0.18, 0.055, 0.0), segs=(40.0, 1.0, 1.0), cast=0, recv=True),
        mat((0.86, 0.22, 0.30), 0.10, 0.42),
    ]})
    return {"name": "box", "entities": [
        {"name": "root", "components": [T3(pos=(0.0, -30.0, 0.0))], "children": children},
    ]}


def build_boxes():
    """游戏场景里的方块槽：4 次实例化同一个 prefab（name_prefix 只作用于展开出的根节点）。"""
    return [{"source": BOX_PREFAB_REL, "name_prefix": f"box_{k}_"} for k in range(BOX_POOL)]


def build_home_boxes():
    """首页 3D 预览用的两个盒子（同一 prefab，两个实例）。"""
    return [{"source": BOX_PREFAB_REL, "name_prefix": f"box_{k}_"} for k in range(2)]


def build_char():
    # 深蓝小棋子（对照原版：圆头 + 颈环 + 钟形身体 + 圆底座；无围巾/金色装饰）
    body = mat((0.016, 0.028, 0.105), 0.10, 0.32, shading_model=1, clearcoat=0.35,
               clearcoat_roughness=0.22)
    head = mat((0.018, 0.032, 0.120), 0.12, 0.27, shading_model=1, clearcoat=0.55,
               clearcoat_roughness=0.14)
    base_mat = mat((0.010, 0.018, 0.060), 0.10, 0.38, shading_model=1, clearcoat=0.22,
                   clearcoat_roughness=0.25)
    collar = mat((0.024, 0.040, 0.135), 0.15, 0.30, shading_model=1, clearcoat=0.40,
                 clearcoat_roughness=0.20)
    p = CHAR_PIVOT_Y
    children = [
        {"name": "char_base", "components": [
            T3(pos=(0.0, 0.05 - p, 0.0)),
            mesh(3, (0.31, 0.10, 0.0), segs=(40.0, 1.0, 1.0)),
            base_mat,
        ]},
        {"name": "char_body", "components": [
            T3(pos=(0.0, 0.50 - p, 0.0)),
            mesh(4, (0.34, 0.80, 0.0), segs=(48.0, 1.0, 1.0)),
            body,
        ]},
        {"name": "char_collar", "components": [
            T3(pos=(0.0, 0.905 - p, 0.0), rot=(math.pi / 2, 0.0, 0.0)),
            mesh(5, (0.17, 0.05, 0.0), segs=(40.0, 12.0, 1.0)),
            collar,
        ]},
        {"name": "char_head", "components": [
            T3(pos=(0.0, 1.17 - p, 0.0)),
            mesh(1, (0.27, 0.27, 0.27), segs=(48.0, 24.0, 8.0)),
            head,
        ]},
    ]
    return {"name": "char_root", "components": [T3(pos=(0.0, CHAR_PIVOT_Y, 0.0))], "children": children}


def build_effects():
    ents = []
    # 落地扩散环池
    for i in range(3):
        ents.append({"name": f"fx_ring_{i}", "components": [
            T3(pos=(0.0, -20.0, 0.0), rot=(math.pi / 2, 0.0, 0.0)),
            mesh(5, (0.64, 0.032, 0.0), segs=(56.0, 10.0, 1.0), cast=0, recv=False),
            mat((0.95, 0.94, 0.88), 0.0, 1.0, shading_model=2, side=2, alpha_mode=2, opacity=1.0),
        ]})
    # 星火池
    for i in range(8):
        ents.append({"name": f"fx_spark_{i}", "components": [
            T3(pos=(0.0, -20.0, 0.0)),
            mesh(1, (0.085, 0.085, 0.085), segs=(16.0, 8.0, 8.0), cast=0, recv=False),
            mat((0.95, 0.94, 0.88), 0.0, 1.0, shading_model=2, side=2, alpha_mode=2, opacity=1.0),
        ]})
    return ents


def make_camera(focus_x=0.0, focus_z=0.0):
    cp, sp = math.cos(CAM_PITCH), math.sin(CAM_PITCH)
    cy, sy = math.cos(CAM_YAW), math.sin(CAM_YAW)
    off = (cp * sy * CAM_DIST, sp * CAM_DIST, cp * cy * CAM_DIST)
    return {
        "name": "camera",
        "components": [
            T3(pos=(focus_x + off[0], off[1] + CAM_TARGET_Y, focus_z + off[2]),
               rot=(-CAM_PITCH, CAM_YAW, 0.0)),
            {"type": "render.Camera3D", "projection": 1, "fov_y": 30.0, "ortho_height": ORTHO_H,
             "near": 0.1, "far": 100.0, "orbit_controls": False, "clear_mode": 1,
             "clear_color": {"r": BG_CYAN[0], "g": BG_CYAN[1], "b": BG_CYAN[2], "a": 1.0},
             "small_feature_cull_px": 0.0, "occlusion_culling": False},
        ],
    }


def make_sun():
    return {"name": "sun", "components": [
        T3(rot=(-0.90, 1.30, 0.0)),
        {"type": "render.Light", "intensity": 2.35,
         "color": {"r": 1.0, "g": 0.96, "b": 0.90, "a": 1.0},
         "shadow_mode": 2, "shadow_bias": 0.0007, "shadow_distance": 40.0,
         "shadow_cascades": 1, "shadow_resolution": 1024, "shadow_normal_bias": 0.02,
         "shadow_fade_distance": 0.0},
    ]}


def make_ground_shadow():
    # 背景地面：只显示阴影的 ShadowMaterial 平面（在方块底面 y=-1 处接住投影，不遮住 clear_color 的纯色背景）
    return {"name": "ground_shadow", "components": [
        T3(pos=(0.0, -1.005, 0.0), rot=(-math.pi / 2, 0.0, 0.0)),
        mesh(2, (140.0, 140.0, 0.0), segs=(1.0, 1.0, 1.0), cast=0, recv=True, frustum=False,
             occlusion_culled=False),
        mat((0.0, 0.0, 0.0), 0.0, 1.0, shading_model=9, alpha_mode=2, side=2, opacity=0.30),
    ]}


def build_home_ui():
    """首页（home.scn）专属 2D 界面：标题、玩法说明、最高分、开始提示。"""
    ents = []
    ents.append(sprite_entity("menu_overlay", 240, 400, 480, 800, "/art/menu_overlay.png"))
    ents.append(sprite_entity("title_logo", 240, 563, 420, 190, "/art/title.png"))
    ents.append(label_entity("menu_sub", 322, "微信小游戏 · 经典复刻", 22, a=0.96,
                             outline=(2, NAVY_OUTLINE)))
    ents.append(label_entity("menu_best", 30, "最高分 0", 22, x=24, width=240,
                             align="ui::Align::Begin", color=(0.33, 0.38, 0.40)))
    ents.append(label_entity("menu_rule1", 596, "按住屏幕蓄力，松开起跳", 24, a=0.98,
                             outline=(2, (0.07, 0.13, 0.32, 0.9))))
    ents.append(label_entity("menu_rule2", 630, "跳中盒子中心触发完美连击，特殊盒子奖励更多", 17, a=0.86,
                             outline=(2, (0.07, 0.13, 0.32, 0.8))))
    ents.append(label_entity("menu_prompt", 690, "点击屏幕 / 空格 开始游戏", 28,
                             color=(1.0, 0.9, 0.52), outline=(3, NAVY_OUTLINE)))
    ents.append(label_entity("menu_mute", 762, "最高分自动保存到本地 · 游戏中 Esc 返回首页", 15, a=0.72,
                             outline=(1, (0.07, 0.13, 0.32, 0.6))))
    return ents


def build_game_over_ui():
    """游戏主页面（game.scn）的结算面板（游戏进行时的 HUD 在 build_game_hud）。"""
    ents = []
    ents.append(sprite_entity("over_overlay", 240, 400, 480, 800, "/art/overlay.png"))
    ents.append(sprite_entity("over_panel", 240, 380, 430, 488, "/art/panel.png"))
    ents.append(label_entity("over_title", 236, "游戏结束", 44, color=(0.15, 0.22, 0.40), bold=True))
    ents.append(label_entity("over_score_cap", 300, "本局得分", 18, color=(0.42, 0.48, 0.63)))
    ents.append(label_entity("over_score", 324, "0", 86, color=(0.12, 0.19, 0.39), bold=True))
    ents.append(label_entity("over_stats", 432, "完美连击 ×0", 20, color=(0.42, 0.48, 0.63)))
    ents.append(label_entity("over_best", 476, "最高分 0", 24, color=(0.88, 0.47, 0.14)))
    ents.append(label_entity("over_new", 512, "新纪录！", 24, color=(0.97, 0.30, 0.42)))
    ents.append(label_entity("over_prompt", 584, "点击屏幕 / 空格 再来一次", 24, color=(0.16, 0.24, 0.45)))
    ents.append(label_entity("over_home_hint", 620, "Esc 返回首页", 16, color=(0.45, 0.50, 0.62)))
    return ents


def build_game_hud():
    """游戏主页面 HUD：左上角块状数字 + 飘字池（参照原版，只有分数）。"""
    ents = []
    for i in range(6):
        ents.append(sprite_entity(f"score_d{i}", 45 + i * 40, 748, 46, 64, "/art/digit_0.png"))
    for i in range(4):
        ents.append(label_entity(f"popup_{i}", 0, "", 36, width=300, lx=-150, z=30,
                                 color=(0.33, 0.38, 0.40)))
    return ents


ENV_FIELDS = {
    "env_color": {"r": 0.24, "g": 0.29, "b": 0.44, "a": 1.0},
    "env_intensity": 0.55,
    "env_sky_color": {"r": 0.42, "g": 0.58, "b": 0.95, "a": 1.0},
    "env_ground_color": {"r": 0.62, "g": 0.42, "b": 0.32, "a": 1.0},
    "env_highlight": 1.2,
    "env_rotation": 20.0,
}

HOME_PREVIEW_DIST = 2.6
HOME_FOCUS = (0.0, -HOME_PREVIEW_DIST * 0.5)


def build_home_scene():
    """首页（独立场景）：3D 预览（两个盒子 + 小棋子）+ 标题/玩法说明/开始提示。"""
    return {
        "title": "跳一跳 · 首页",
        "script": "home.js",
        "width": W,
        "height": H,
        "views": 1,
        "seed": 20260416,
        **ENV_FIELDS,
        "entities": [make_camera(*HOME_FOCUS), make_sun(), make_ground_shadow()]
                    + build_home_boxes() + [build_char()] + build_home_ui(),
    }


def build_game_scene():
    """游戏主页面（独立场景）：3D 玩法世界 + HUD + 结算面板（无首页元素）。"""
    return {
        "title": "跳一跳 · 游戏",
        "script": "game.js",
        "width": W,
        "height": H,
        "views": 1,
        "seed": 20260416,
        **ENV_FIELDS,
        "entities": [make_camera(0.0, 0.0), make_sun(), make_ground_shadow()]
                    + build_boxes() + [build_char()] + build_effects()
                    + build_game_over_ui() + build_game_hud(),
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--home-out", default=OUT_HOME)
    ap.add_argument("--game-out", default=OUT_GAME)
    ap.add_argument("--prefab-out", default=BOX_PREFAB_OUT)
    args = ap.parse_args()
    prefab = build_box_prefab()
    home = build_home_scene()
    game = build_game_scene()
    for path, obj in ((args.prefab_out, prefab), (args.home_out, home), (args.game_out, game)):
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(obj, f, ensure_ascii=False, indent=1)
            f.write("\n")
    print(f"box prefab  -> {args.prefab_out} ({len(prefab['entities'][0]['children'])} children)")
    print(f"home scene  -> {args.home_out} ({len(home['entities'])} root entities)")
    print(f"game scene  -> {args.game_out} ({len(game['entities'])} root entities)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
