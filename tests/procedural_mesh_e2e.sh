#!/usr/bin/env bash
# 运行时程序化网格上传端到端（host.mesh_upload + render.MeshRenderer.mesh_path = "runtime://<id>"）：
#   scenes/procedural_mesh/probe.scn（+probe.js）在 on_start 里用 JS 生成两个网格（金字塔 / 八面体）
#   并上传，把 mesh_path 指到 "runtime://<handle>"；随后走正常 PBR 网格渲染链。
#   ① 非法尺寸 / 非三角列表 / 越界索引 → -1；合法上传返回递增句柄（1,2）；
#   ② --shot 结构断言：金字塔暖色在左、八面体冷色在右、地面/背景正常（不是空画面）；
#   ③ 阴影/CSM：同帧 MAQUE_SHADOW=0 对照，阴影开启时地面像素变暗（>500 像素、全部变暗）；
#   ④ 视锥剔除：PROBE_CULL=1 把两个运行时网格移出视野 → gfx culled draws frustum=2 && csm=4；
#   ⑤ 拾取：scene_raycast / scene_sphere_overlap / scene_sphere_cast / scene_obb_overlap / scene_pick
#      全部命中运行时网格（OBB bounds = 上传时算的本地 AABB），空处 -1；
#   ⑥ 生命周期：PROBE_RELOAD=1 在第 4 帧 director_load_scene 重载场景 →
#      "asset caches cleared ... 2 uploaded"、旧句柄 1,2 不别名、新上传句柄 3,4，重载后拾取仍命中；
#   ⑦ 旧句柄：stale.scn 静态写 mesh_path="runtime://1"（未上传）→ 警告并跳过，不回落 cube，
#      画面只有背景色（且不尝试按 VFS 读取/预载）。
#   ⑧ 确定性：同一帧两次渲染逐字节一致。
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"
PLAYER="$1"; SCN="$2"; WORK="$3"

_mq_is_windows() { case "$(uname -s 2>/dev/null || echo unknown)" in MINGW*|MSYS*|CYGWIN*) return 0 ;; *) return 1 ;; esac; }
if ! _mq_is_windows && [ -z "${DISPLAY:-}" ] && [ -z "${WAYLAND_DISPLAY:-}" ]; then
    echo "procedural_mesh_e2e: skip（无显示环境）"
    exit 77
fi
[ -f "$SCN" ] || { echo "procedural_mesh_e2e: skip（缺 $SCN）"; exit 77; }
DIR="$(dirname "$SCN")"
fail() { echo "procedural_mesh_e2e: FAIL $*" >&2; exit 1; }

rm -rf "$WORK"; mkdir -p "$WORK"
unset MAQUE_HEADLESS MAQUE_PRESENT MAQUE_CAPTURE MAQUE_CAPTURE_WGPU MAQUE_CAPTURE_FRAMES \
      MAQUE_MAX_FRAMES MAQUE_IMGUI MAQUE_SHOT MAQUE_SHOT_SEQ MAQUE_ENV_IBL MAQUE_RENDER3D_INFO \
      MAQUE_SHADOW MAQUE_CULL MAQUE_CULL_INFO PROBE_RELOAD PROBE_CULL 2>/dev/null || true
export MAQUE_WINDOW=0x0

no_pipeline_error() {
    if grep -qiE 'validation|WGSL|pipeline.*error|shader.*error' "$1"; then
        cat "$1"; fail "$2 shader/管线错误"
    fi
}

# ① + ② 基准上传/渲染/拾取
timeout 90 "$PLAYER" --shot "$WORK/probe.ppm" --shot-frame 4 --frames 5 "$SCN" >"$WORK/probe.txt" 2>&1 \
    || { cat "$WORK/probe.txt"; fail "probe 场景渲染失败"; }
grep -q "runtime: shot" "$WORK/probe.txt" || { cat "$WORK/probe.txt"; fail "probe 截图未写出"; }
no_pipeline_error "$WORK/probe.txt" probe
grep -q "invalid=-1,-1,-1" "$WORK/probe.txt" || { cat "$WORK/probe.txt"; fail "非法上传未全部返回 -1"; }
grep -q "mesh_upload handle=1 mesh=1 verts=18 tris=6" "$WORK/probe.txt" || { cat "$WORK/probe.txt"; fail "金字塔上传日志不符"; }
grep -q "mesh_upload handle=2 mesh=2 verts=24 tris=8" "$WORK/probe.txt" || { cat "$WORK/probe.txt"; fail "八面体上传日志不符"; }
grep -q "upload pyramid h1=1 verts=18 tris=6 octahedron h2=2 verts=24 tris=8" "$WORK/probe.txt" \
    || { cat "$WORK/probe.txt"; fail "JS 句柄解码/递增不符"; }
grep -q "assign pyramid=3 set=1 octahedron=4 set=1" "$WORK/probe.txt" || { cat "$WORK/probe.txt"; fail "mesh_path 赋值失败"; }
grep -qE "pick e1=3 ray=3 d=4\.75 sphere=3 obb=3 scast=3 miss=-1 screen=3 ok=1" "$WORK/probe.txt" \
    || { cat "$WORK/probe.txt"; fail "运行时网格拾取（ray/sphere/obb/screen）未全部命中"; }

# ⑧ 确定性：同一帧重复渲染逐字节一致
timeout 90 "$PLAYER" --shot "$WORK/probe2.ppm" --shot-frame 4 --frames 5 "$SCN" >"$WORK/probe2.txt" 2>&1 \
    || { cat "$WORK/probe2.txt"; fail "probe 二次渲染失败"; }
cmp -s "$WORK/probe.ppm" "$WORK/probe2.ppm" || fail "两次渲染不一致（非确定性）"

# ③ 阴影/CSM 对照：关阴影后同一帧应更亮（阴影区域全部变暗）
timeout 90 env MAQUE_SHADOW=0 "$PLAYER" --shot "$WORK/noshadow.ppm" --shot-frame 4 --frames 5 "$SCN" \
    >"$WORK/noshadow.txt" 2>&1 || { cat "$WORK/noshadow.txt"; fail "MAQUE_SHADOW=0 渲染失败"; }
grep -q "runtime: shot" "$WORK/noshadow.txt" || { cat "$WORK/noshadow.txt"; fail "无阴影截图未写出"; }

# ④ 视锥剔除（bounds 来自上传网格的 create_mesh）
timeout 90 env PROBE_CULL=1 MAQUE_CULL_INFO=1 "$PLAYER" --shot "$WORK/cull.ppm" --shot-frame 2 --frames 3 "$SCN" \
    >"$WORK/cull.txt" 2>&1 || { cat "$WORK/cull.txt"; fail "视锥剔除探针运行失败"; }
grep -qE "gfx: culled draws 2/[0-9]+ view=0 \(frustum=2 dist=0 small=0 occ=0 shadow=[0-9]+ csm=4" "$WORK/cull.txt" \
    || { cat "$WORK/cull.txt"; fail "运行时网格未按上传 bounds 被视锥剔除（或 CSM 未启用）"; }

# ⑤ 生命周期：重载清空 + 重新上传得到更大句柄 + 拾取仍命中
timeout 90 env PROBE_RELOAD=1 "$PLAYER" --shot "$WORK/reload.ppm" --shot-frame 8 --frames 9 "$SCN" \
    >"$WORK/reload.txt" 2>&1 || { cat "$WORK/reload.txt"; fail "重载探针运行失败"; }
grep -q "runtime: shot" "$WORK/reload.txt" || { cat "$WORK/reload.txt"; fail "重载后截图未写出"; }
grep -q "reload old=1,2" "$WORK/reload.txt" || { cat "$WORK/reload.txt"; fail "未触发场景重载"; }
grep -qE "asset caches cleared on scene switch \([^)]*2 uploaded\)" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载未释放运行时上传网格（缺 2 uploaded）"; }
grep -q "mesh_upload handle=3 mesh=3 verts=18 tris=6" "$WORK/reload.txt" || { cat "$WORK/reload.txt"; fail "重载后未重新上传（旧句柄被复用？）"; }
grep -q "mesh_upload handle=4 mesh=4 verts=24 tris=8" "$WORK/reload.txt" || { cat "$WORK/reload.txt"; fail "重载后八面体句柄不符"; }
grep -qE "pick e1=8 ray=8 d=4\.75 sphere=8 obb=8 scast=8 miss=-1 screen=8 ok=1" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载后运行时网格拾取失败（bounds/handle 丢失？）"; }

# ⑦ 旧句柄不回落内建 cube，也不按 VFS 预载
timeout 90 "$PLAYER" --shot "$WORK/stale.ppm" --frames 2 "$DIR/stale.scn" >"$WORK/stale.txt" 2>&1 \
    || { cat "$WORK/stale.txt"; fail "stale 场景运行失败"; }
grep -q "runtime: shot" "$WORK/stale.txt" || { cat "$WORK/stale.txt"; fail "stale 截图未写出"; }
grep -q "runtime mesh 'runtime://1' missing" "$WORK/stale.txt" || { cat "$WORK/stale.txt"; fail "失效句柄未告警/跳过"; }
if grep -q "mesh preload 读不到" "$WORK/stale.txt"; then cat "$WORK/stale.txt"; fail "runtime:// 路径不应走 VFS 预载"; fi

# ② ③ ⑦ 像素断言
"$PY" - "$WORK" <<'PY' || exit 1
import sys
from pathlib import Path

work = Path(sys.argv[1])


def load(name):
    d = (work / f"{name}.ppm").read_bytes()
    magic, dims, _max, px = d.split(b'\n', 3)
    assert magic == b'P6', magic
    w, h = map(int, dims.split())
    return w, h, px


def rgb(px, w, x, y):
    i = (y * w + x) * 3
    return px[i], px[i + 1], px[i + 2]


def mean(px, w, cx, cy, r):
    n = 0
    s = [0, 0, 0]
    for y in range(cy - r, cy + r):
        for x in range(cx - r, cx + r):
            c = rgb(px, w, x, y)
            s[0] += c[0]; s[1] += c[1]; s[2] += c[2]
            n += 1
    return tuple(v / n for v in s)


# ---- 基准画面：960x540，背景深、地面亮、左暖金字塔、右冷八面体 ----
w, h, px = load('probe')
assert (w, h) == (960, 540), (w, h)
bg = rgb(px, w, 10, 10)
assert sum(bg) < 120, ('背景应偏暗', bg)
assert sum(rgb(px, w, 950, 10)) < 120, '右上角应为背景'
r, g, b = mean(px, w, 400, 430, 12)          # 金字塔面（暖色：R 明显大于 B）
assert r > 150 and r > b + 40, ('金字塔区域应为暖色', (r, g, b))
r2, g2, b2 = mean(px, w, 642, 370, 8)        # 八面体（冷色：B 明显大于 R）
assert b2 > 100 and b2 > r2 + 30, ('八面体区域应为冷色', (r2, g2, b2))
gr = mean(px, w, 100, 500, 8)                # 地面（亮灰）
assert min(gr) > 120, ('地面应被照亮', gr)
fg = 0
for y in range(0, h, 4):
    for x in range(0, w, 4):
        c = rgb(px, w, x, y)
        if abs(c[0] - bg[0]) + abs(c[1] - bg[1]) + abs(c[2] - bg[2]) > 25:
            fg += 1
assert fg > 3000, ('非背景像素过少（画面像空的）', fg)

# ---- 阴影/CSM：MAQUE_SHADOW=0 对照，阴影开启时地面像素全部变暗 ----
w2, h2, px2 = load('noshadow')
assert (w2, h2) == (w, h), (w2, h2)
diff = darker = on_ground = 0
for y in range(h):
    for x in range(w):
        a = rgb(px, w, x, y)
        b = rgb(px2, w, x, y)
        d = abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])
        if d > 12:
            diff += 1
            if sum(a) < sum(b):
                darker += 1
            if y > 380:
                on_ground += 1
assert diff > 500, ('阴影差异像素过少', diff)
assert darker == diff, ('阴影开启后应全部变暗', darker, diff)
assert on_ground * 10 >= diff * 9, ('阴影差异应集中在地面区域', on_ground, diff)

# ---- 重载后画面：与基准同结构（仍是非空 3D 画面） ----
wr, hr, pxr = load('reload')
assert (wr, hr) == (w, h), (wr, hr)
r, g, b = mean(pxr, wr, 400, 430, 12)
assert r > 150 and r > b + 40, ('重载后金字塔应重新渲染', (r, g, b))
r2, g2, b2 = mean(pxr, wr, 642, 370, 8)
assert b2 > 100 and b2 > r2 + 30, ('重载后八面体应重新渲染', (r2, g2, b2))

# ---- 旧句柄场景：只有背景色（没有回落 cube / 没有网格） ----
ws, hs, pxs = load('stale')
assert (ws, hs) == (320, 240), (ws, hs)
colors = set()
for y in range(0, hs, 2):
    for x in range(0, ws, 2):
        colors.add(rgb(pxs, ws, x, y))
assert len(colors) == 1, ('失效 runtime:// 句柄不应画出任何几何', sorted(colors)[:8])

print('procedural_mesh_e2e: pixels PASS')
PY

echo "procedural_mesh_e2e: PASS"
